#include <windows.h>
#include <atomic>
#include <cstdio>

#include "format.h"
#include "views.h"

namespace {

const COLORREF TRACK = RGB(52, 58, 76);
const COLORREF TEXT  = RGB(232, 235, 244);
const COLORREF MUTED = RGB(140, 148, 170);
const COLORREF GOOD  = RGB(61, 204, 135);

const COLORREF THREAD_COLORS[] = {
    RGB(76, 141, 255),  RGB(61, 204, 135),  RGB(255, 184, 77),  RGB(240, 96, 105),
    RGB(171, 122, 255), RGB(64, 208, 224),  RGB(255, 128, 191), RGB(190, 220, 80),
    RGB(255, 138, 76),  RGB(120, 160, 190), RGB(220, 200, 120), RGB(140, 110, 220),
    RGB(90, 170, 120),  RGB(200, 100, 160), RGB(100, 200, 255), RGB(180, 140, 110)};

COLORREF ColorOf(unsigned worker) { return THREAD_COLORS[worker % 16]; }

void Box(HDC dc, int x, int y, int w, int h, COLORREF color) {
    RECT r = {x, y, x + w, y + h};
    SetDCBrushColor(dc, color);
    FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

void Write(HDC dc, int x, int y, int w, int h, const std::wstring& text, COLORREF color,
           UINT align = DT_LEFT) {
    RECT r = {x, y, x + w, y + h};
    SetTextColor(dc, color);
    DrawTextW(dc, text.c_str(), -1, &r,
              align | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
}

std::wstring Decimal(double value) {
    wchar_t text[64];
    swprintf(text, 64, L"%.1f", value);
    return text;
}

// ---------------- benchmark ----------------

const int MAX_RESULTS = 8;
const int RUNS = 3;

struct Benchmark {
    std::atomic<bool> running{false};
    std::atomic<bool> failed{false};
    std::atomic<int>  count{0};
    unsigned          threads[MAX_RESULTS] = {};
    double            seconds[MAX_RESULTS] = {};
    uint64_t          bytes = 0;
    std::wstring      input;
    HWND              window = nullptr;
    UINT              message = 0;
} bench;

// Compresses once to a temporary file, which is deleted afterwards
bool TimedRun(unsigned threads, const std::wstring& output, double& seconds) {
    Stats stats;
    if (!PackPath(bench.input.c_str(), output.c_str(), threads, stats)) return false;
    DeleteFileW(output.c_str());
    seconds = stats.seconds;
    bench.bytes = stats.inputBytes;
    return true;
}

DWORD WINAPI BenchmarkMain(LPVOID) {
    std::wstring output = bench.input + L".bench-" + std::to_wstring(GetCurrentProcessId()) +
                          L"-" + std::to_wstring(GetTickCount()) + L".tmp";
    std::vector<unsigned> plan;
    unsigned most = DefaultThreads();
    for (unsigned t : {1u, 2u, 4u, 8u, 16u})
        if (t < most) plan.push_back(t);
    plan.push_back(most);

    double seconds = 0;
    bool ok = TimedRun(most, output, seconds);          // warm-up, not counted
    for (size_t i = 0; ok && i < plan.size() && i < MAX_RESULTS; i++) {
        double total = 0;
        for (int run = 0; ok && run < RUNS; run++) {
            ok = TimedRun(plan[i], output, seconds);
            total += seconds;
        }
        if (!ok) break;
        bench.threads[i] = plan[i];
        bench.seconds[i] = total / RUNS;
        bench.count = static_cast<int>(i) + 1;
        PostMessageW(bench.window, bench.message, 0, 0);
    }
    bench.failed = !ok;
    bench.running = false;
    PostMessageW(bench.window, bench.message, 1, 0);
    return 0;
}

}  // namespace

bool StartBenchmark(HWND window, const std::wstring& input, UINT message) {
    if (bench.running) return false;
    bench.window = window;
    bench.message = message;
    bench.input = input;
    bench.count = 0;
    bench.failed = false;
    bench.running = true;
    HANDLE thread = CreateThread(nullptr, 0, BenchmarkMain, nullptr, 0, nullptr);
    if (!thread) {
        bench.running = false;
        return false;
    }
    CloseHandle(thread);
    return true;
}

void DrawThreadView(HDC dc, const RECT& area, int dpi,
                    const std::vector<ThreadViewItem>& items, unsigned index) {
    auto S = [dpi](int v) { return MulDiv(v, dpi, 96); };
    int left = area.left + S(14), width = area.right - area.left - S(28);
    if (items.empty()) {
        Write(dc, left, area.top, width, area.bottom - area.top,
              L"Compress or decompress something to see the threads", MUTED, DT_CENTER);
        return;
    }
    const ThreadViewItem& item = items[index % items.size()];
    const Progress& p = *item.progress;
    int y = area.top + S(8);
    std::wstring header = item.name;
    if (items.size() > 1)
        header = L"(" + std::to_wstring(index % items.size() + 1) + L" of " +
                 std::to_wstring(items.size()) + L", click for next)   " + header;
    Write(dc, left, y, width, S(20), header, TEXT);
    y += S(26);

    uint64_t total = p.total;
    uint64_t blocks = total / ALIFZ_BLOCK_SIZE + (total % ALIFZ_BLOCK_SIZE ? 1 : 0);
    int shown = static_cast<int>(blocks < MAP_BLOCKS ? blocks : MAP_BLOCKS);
    int mapHeight = S(104);
    unsigned workers = p.workerCount;

    int cell = S(16);
    while (cell > 2 && ((shown + width / cell - 1) / (width / cell)) * cell > mapHeight) cell--;
    int columns = width / cell;
    int gap = cell > 5 ? 1 : 0;
    for (int i = 0; i < shown; i++) {
        unsigned owner = p.owner[i];
        COLORREF color = owner ? ColorOf(owner - 1) : TRACK;
        for (unsigned w = 0; !owner && w < workers; w++)
            if (p.workers[w].current == static_cast<uint64_t>(i) + 1) color = TEXT;
        int row = i / columns;
        if ((row + 1) * cell > mapHeight) break;
        Box(dc, left + (i % columns) * cell, y + row * cell, cell - gap, cell - gap, color);
    }
    y += mapHeight + S(4);
    Write(dc, left, y, width, S(18),
          L"Block map: " + std::to_wstring(blocks) + L" blocks of 1 MB, colored by worker thread" +
          (blocks > MAP_BLOCKS ? L" (first 4096 shown)" : L"") + L".  Plus 1 reader and 1 writer thread.",
          MUTED);
    y += S(24);

    const int columnAt[] = {0, 110, 230, 310, 400, 500};
    const wchar_t* titles[] = {L"Worker", L"Thread ID", L"Blocks", L"MB", L"Busy (ms)", L"Share of blocks"};
    for (int c = 0; c < 6; c++) Write(dc, left + S(columnAt[c]), y, S(110), S(18), titles[c], MUTED);
    y += S(20);

    int row = S(17);
    for (unsigned w = 0; w < workers && w < MAX_THREADS; w++) {
        if (y + row > area.bottom) break;
        const WorkerStat& stat = p.workers[w];
        uint64_t done = stat.blocks;
        Box(dc, left, y + S(4), S(10), S(10), ColorOf(w));
        Write(dc, left + S(18), y, S(90), row, L"Worker " + std::to_wstring(w + 1), TEXT);
        Write(dc, left + S(columnAt[1]), y, S(110), row, std::to_wstring(stat.id.load()), TEXT);
        Write(dc, left + S(columnAt[2]), y, S(70), row, std::to_wstring(done), TEXT);
        Write(dc, left + S(columnAt[3]), y, S(80), row, Decimal(stat.bytes / 1048576.0), TEXT);
        Write(dc, left + S(columnAt[4]), y, S(90), row, Decimal(stat.micros / 1000.0), TEXT);
        int space = width - S(columnAt[5]);
        if (space > 0 && blocks)
            Box(dc, left + S(columnAt[5]), y + S(5),
                static_cast<int>(static_cast<double>(space) * done / blocks), S(8), ColorOf(w));
        y += row;
    }
}

void DrawBenchmarkView(HDC dc, const RECT& area, int dpi) {
    auto S = [dpi](int v) { return MulDiv(v, dpi, 96); };
    int left = area.left + S(14), width = area.right - area.left - S(28);
    int count = bench.count;
    std::wstring status = L"Select a file or folder in the Files tab, then press Run Benchmark";
    if (bench.running) status = L"Benchmark running... " + std::to_wstring(count) + L" result(s) so far";
    else if (bench.failed) status = L"Benchmark failed. Check free disk space and file access.";
    else if (count) status = L"Compression speed, average of 3 runs (data may be cached in memory)";
    Write(dc, left, area.top + S(8), width, S(20), status, TEXT);
    if (!count) return;
    Write(dc, left, area.top + S(30), width, S(20), bench.input, MUTED);

    double best = 0;
    for (int i = 0; i < count; i++) {
        double speed = bench.bytes / 1048576.0 / bench.seconds[i];
        if (speed > best) best = speed;
    }
    int base = area.bottom - S(48);
    int tallest = base - area.top - S(100);
    int slot = width / count;
    for (int i = 0; i < count; i++) {
        double speed = bench.bytes / 1048576.0 / bench.seconds[i];
        int height = best > 0 ? static_cast<int>(tallest * speed / best) : 0;
        int x = left + i * slot;
        Box(dc, x + slot / 5, base - height, slot * 3 / 5, height, ColorOf(i));
        Write(dc, x, base - height - S(38), slot, S(18), Decimal(speed) + L" MB/s", TEXT, DT_CENTER);
        wchar_t gain[32];
        swprintf(gain, 32, L"%.2fx", bench.seconds[0] / bench.seconds[i]);
        Write(dc, x, base - height - S(20), slot, S(18), gain, GOOD, DT_CENTER);
        Write(dc, x, base + S(4), slot, S(18),
              std::to_wstring(bench.threads[i]) + (bench.threads[i] == 1 ? L" thread" : L" threads"),
              TEXT, DT_CENTER);
        wchar_t time[32];
        swprintf(time, 32, L"%.3f s", bench.seconds[i]);
        Write(dc, x, base + S(22), slot, S(18), time, MUTED, DT_CENTER);
    }
}