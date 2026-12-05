#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <dwmapi.h>
#include <atomic>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "compressor.h"

namespace {

enum Id { ID_ADD_FILES = 100, ID_ADD_FOLDER, ID_CLEAR, ID_FEWER, ID_MORE, ID_COMPRESS, ID_DECOMPRESS };
enum ItemState { WAITING, RUNNING, DONE, FAILED, SKIPPED };

const UINT     WM_BATCH_DONE = WM_APP + 1;
const unsigned MAX_PARALLEL  = 4;          // items processed at the same time

const COLORREF BACK    = RGB(18, 20, 28);
const COLORREF PANEL   = RGB(30, 34, 46);
const COLORREF TRACK   = RGB(52, 58, 76);
const COLORREF TEXT    = RGB(232, 235, 244);
const COLORREF MUTED   = RGB(140, 148, 170);
const COLORREF ACCENT  = RGB(76, 141, 255);
const COLORREF GOOD    = RGB(61, 204, 135);
const COLORREF BAD     = RGB(240, 96, 105);

struct Item {
    std::wstring     path;
    Progress         progress;
    Stats            stats;
    std::atomic<int> state{WAITING};
    unsigned         threads = 0;
    DWORD            coordinator = 0;      // Windows thread ID
};

HWND   window;
HFONT  normalFont, titleFont;
HBRUSH backBrush;
int    dpi = 96;
int    scroll = 0;

std::vector<std::unique_ptr<Item>> items;
unsigned              threadCount = 1;
bool                  running = false;
bool                  compressing = true;
std::atomic<size_t>   nextItem{0};
std::atomic<unsigned> activeCoordinators{0};
std::vector<HANDLE>   coordinators;
LARGE_INTEGER         startTime, endTime;
std::wstring          message = L"Add files or folders, or drag them into the window.";

int S(int value) { return MulDiv(value, dpi, 96); }

bool EndsWithAlifz(const std::wstring& path) {
    return path.size() > 6 && _wcsicmp(path.c_str() + path.size() - 6, L".alifz") == 0;
}

bool Exists(const std::wstring& path) {
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

// "name.ext" becomes "name (2).ext" if it is already taken
std::wstring FreeName(const std::wstring& wanted) {
    if (!Exists(wanted)) return wanted;
    size_t slash = wanted.find_last_of(L'\\');
    size_t dot = wanted.find_last_of(L'.');
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) dot = wanted.size();
    for (int n = 2; n < 1000; n++) {
        std::wstring name = wanted.substr(0, dot) + L" (" + std::to_wstring(n) + L")" + wanted.substr(dot);
        if (!Exists(name)) return name;
    }
    return wanted;
}

std::wstring Widen(const std::string& text) {
    int length = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    if (length <= 1) return L"";
    std::vector<wchar_t> buffer(length);
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, buffer.data(), length);
    return buffer.data();
}

void AddItem(std::wstring path) {
    while (path.size() > 3 && path.back() == L'\\') path.pop_back();
    for (const auto& item : items)
        if (_wcsicmp(item->path.c_str(), path.c_str()) == 0) return;
    auto item = std::make_unique<Item>();
    item->path = path;
    items.push_back(std::move(item));
}

void PickItems(bool folders) {
    IFileOpenDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&dialog))))
        return;
    DWORD options = 0;
    dialog->GetOptions(&options);
    options |= FOS_ALLOWMULTISELECT | FOS_FORCEFILESYSTEM;
    if (folders) options |= FOS_PICKFOLDERS;
    dialog->SetOptions(options);
    IShellItemArray* results = nullptr;
    if (SUCCEEDED(dialog->Show(window)) && SUCCEEDED(dialog->GetResults(&results))) {
        DWORD count = 0;
        results->GetCount(&count);
        for (DWORD i = 0; i < count; i++) {
            IShellItem* entry = nullptr;
            if (FAILED(results->GetItemAt(i, &entry))) continue;
            PWSTR path = nullptr;
            if (SUCCEEDED(entry->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                AddItem(path);
                CoTaskMemFree(path);
            }
            entry->Release();
        }
        results->Release();
    }
    dialog->Release();
}

void ProcessItem(Item& item) {
    item.coordinator = GetCurrentThreadId();
    if (!compressing && !EndsWithAlifz(item.path)) {
        item.state = SKIPPED;
        return;
    }
    item.state = RUNNING;
    std::wstring output;
    if (compressing) output = FreeName(item.path + L".alifz");
    else             output = FreeName(item.path.substr(0, item.path.size() - 6));

    bool ok = compressing
        ? PackPath(item.path.c_str(), output.c_str(), item.threads, item.stats)
        : UnpackPath(item.path.c_str(), output.c_str(), item.threads, item.stats);
    item.state = ok ? DONE : FAILED;
}

// Each coordinator thread handles one item at a time; the engine adds workers
DWORD WINAPI CoordinatorMain(LPVOID) {
    for (;;) {
        size_t index = nextItem++;
        if (index >= items.size()) break;
        ProcessItem(*items[index]);
    }
    if (--activeCoordinators == 0) PostMessageW(window, WM_BATCH_DONE, 0, 0);
    return 0;
}

void EnableButtons(bool enabled) {
    for (int id = ID_ADD_FILES; id <= ID_DECOMPRESS; id++)
        EnableWindow(GetDlgItem(window, id), enabled);
}

void StartBatch(bool compress) {
    if (running || items.empty()) return;
    compressing = compress;
    unsigned parallel = items.size() < MAX_PARALLEL ? static_cast<unsigned>(items.size()) : MAX_PARALLEL;
    if (parallel > threadCount) parallel = threadCount;
    unsigned each = threadCount / parallel;

    for (auto& item : items) {
        item->progress.done = 0;
        item->progress.total = 0;
        item->stats = Stats();
        item->stats.progress = &item->progress;
        item->threads = each;
        item->coordinator = 0;
        item->state = WAITING;
    }
    nextItem = 0;
    running = true;
    message = compress ? L"Compressing..." : L"Decompressing...";
    EnableButtons(false);
    QueryPerformanceCounter(&startTime);

    activeCoordinators = parallel;
    for (unsigned i = 0; i < parallel; i++) {
        HANDLE thread = CreateThread(nullptr, 0, CoordinatorMain, nullptr, 0, nullptr);
        if (thread) coordinators.push_back(thread);
        else if (--activeCoordinators == 0) PostMessageW(window, WM_BATCH_DONE, 0, 0);
    }
    SetTimer(window, 1, 40, nullptr);
}

void FinishBatch() {
    for (HANDLE thread : coordinators) {
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
    }
    coordinators.clear();
    QueryPerformanceCounter(&endTime);
    running = false;
    KillTimer(window, 1);
    EnableButtons(true);

    int done = 0, failed = 0, skipped = 0;
    for (auto& item : items) {
        int state = item->state;
        if (state == DONE) done++;
        if (state == FAILED) failed++;
        if (state == SKIPPED) skipped++;
    }
    message = L"Finished: " + std::to_wstring(done) + L" done, " + std::to_wstring(failed) +
              L" failed, " + std::to_wstring(skipped) + L" skipped.";
    if (failed) message += L"  Last error: " + Widen(RecentError());
    InvalidateRect(window, nullptr, FALSE);
}

void Fill(HDC dc, int x, int y, int w, int h, COLORREF color) {
    RECT r = {x, y, x + w, y + h};
    SetDCBrushColor(dc, color);
    FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

void Label(HDC dc, int x, int y, int w, int h, const std::wstring& text, COLORREF color,
           UINT align = DT_LEFT) {
    RECT r = {x, y, x + w, y + h};
    SetTextColor(dc, color);
    DrawTextW(dc, text.c_str(), -1, &r,
              align | DT_VCENTER | DT_SINGLELINE | DT_PATH_ELLIPSIS | DT_NOPREFIX);
}

std::wstring Number(double value, const wchar_t* unit) {
    wchar_t text[64];
    swprintf(text, 64, L"%.2f %ls", value, unit);
    return text;
}

void Paint(HDC dc, int width, int height) {
    Fill(dc, 0, 0, width, height, BACK);
    SetBkMode(dc, TRANSPARENT);
    SelectObject(dc, titleFont);
    Label(dc, S(20), S(10), width - S(40), S(36), L"Parallel File Compressor by Alif", TEXT);
    SelectObject(dc, normalFont);

    Label(dc, width - S(190), S(60), S(120), S(34),
          L"Threads: " + std::to_wstring(threadCount), TEXT, DT_CENTER);

    int top = S(108), rowHeight = S(58);
    int bottom = height - S(170);
    Fill(dc, S(20), top, width - S(40), bottom - top, PANEL);

    int visible = (bottom - top) / rowHeight;
    int last = static_cast<int>(items.size()) - visible;
    if (scroll > last) scroll = last;
    if (scroll < 0) scroll = 0;

    if (items.empty())
        Label(dc, S(20), top, width - S(40), bottom - top, L"Nothing added yet", MUTED, DT_CENTER);

    uint64_t done = 0, total = 0, in = 0, out = 0;
    int finished = 0;
    for (size_t i = 0; i < items.size(); i++) {
        Item& item = *items[i];
        int state = item.state;
        uint64_t d = item.progress.done, t = item.progress.total;
        done += d;
        total += t;
        if (state == DONE) {
            in += item.stats.inputBytes;
            out += item.stats.outputBytes;
        }
        if (state == DONE || state == FAILED || state == SKIPPED) finished++;

        int row = static_cast<int>(i) - scroll;
        if (row < 0 || row >= visible) continue;
        int y = top + row * rowHeight;
        double part = state == DONE ? 1.0 : (t ? static_cast<double>(d) / t : 0.0);

        std::wstring status = L"Waiting";
        COLORREF color = ACCENT;
        if (state == RUNNING) status = std::to_wstring(static_cast<int>(part * 100)) + L"%";
        if (state == DONE) { status = L"Done"; color = GOOD; }
        if (state == FAILED) { status = L"Failed"; color = BAD; }
        if (state == SKIPPED) status = L"Skipped (not .alifz)";

        Label(dc, S(34), y + S(6), width - S(270), S(22), item.path, TEXT);
        Label(dc, width - S(220), y + S(6), S(186), S(22), status, color, DT_RIGHT);
        Fill(dc, S(34), y + S(32), width - S(68), S(7), TRACK);
        Fill(dc, S(34), y + S(32), static_cast<int>((width - S(68)) * part), S(7), color);
        if (item.coordinator && state != SKIPPED)
            Label(dc, S(34), y + S(40), width - S(68), S(16),
                  L"Thread ID " + std::to_wstring(item.coordinator) + L"  +  " +
                  std::to_wstring(item.threads) + L" worker(s)", MUTED);
    }

    double seconds = 0;
    if (running || finished) {
        LARGE_INTEGER now = endTime, frequency;
        if (running) QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&frequency);
        seconds = static_cast<double>(now.QuadPart - startTime.QuadPart) / frequency.QuadPart;
    }
    double speed = seconds > 0 ? done / 1048576.0 / seconds : 0;

    int y = bottom + S(10);
    std::wstring summary = L"Items: " + std::to_wstring(finished) + L" / " + std::to_wstring(items.size()) +
                           L"     Processed: " + Number(done / 1048576.0, L"MB") +
                           L"     Time: " + Number(seconds, L"s") +
                           L"     Speed: " + Number(speed, L"MB/s");
    if (compressing && in > 0)
        summary += L"     Saved: " + Number(100.0 * (1.0 - static_cast<double>(out) / in), L"%");
    Label(dc, S(20), y, width - S(40), S(24), summary, TEXT);

    double overall = total ? static_cast<double>(done) / total : 0.0;
    Fill(dc, S(20), y + S(30), width - S(40), S(10), TRACK);
    Fill(dc, S(20), y + S(30), static_cast<int>((width - S(40)) * overall), S(10), ACCENT);
    Label(dc, S(20), y + S(46), width - S(40), S(24), message, MUTED);
}

void DrawButton(const DRAWITEMSTRUCT& info) {
    bool disabled = (info.itemState & ODS_DISABLED) != 0;
    bool pressed = (info.itemState & ODS_SELECTED) != 0;
    bool primary = info.CtlID == ID_COMPRESS || info.CtlID == ID_DECOMPRESS;
    COLORREF fill = disabled ? PANEL : (primary ? ACCENT : TRACK);
    if (pressed) fill = MUTED;
    SetDCBrushColor(info.hDC, fill);
    FillRect(info.hDC, &info.rcItem, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    wchar_t text[64];
    GetWindowTextW(info.hwndItem, text, 64);
    SetBkMode(info.hDC, TRANSPARENT);
    SelectObject(info.hDC, normalFont);
    SetTextColor(info.hDC, disabled ? MUTED : TEXT);
    RECT r = info.rcItem;
    DrawTextW(info.hDC, text, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

void Place(int id, int x, int y, int w, int h) {
    MoveWindow(GetDlgItem(window, id), x, y, w, h, TRUE);
}

void Layout(int width, int height) {
    Place(ID_ADD_FILES, S(20), S(60), S(110), S(34));
    Place(ID_ADD_FOLDER, S(140), S(60), S(110), S(34));
    Place(ID_CLEAR, S(260), S(60), S(80), S(34));
    Place(ID_FEWER, width - S(230), S(60), S(36), S(34));
    Place(ID_MORE, width - S(66), S(60), S(46), S(34));
    Place(ID_COMPRESS, width - S(330), height - S(60), S(150), S(42));
    Place(ID_DECOMPRESS, width - S(170), height - S(60), S(150), S(42));
}

void CreateButton(const wchar_t* text, int id) {
    CreateWindowW(L"BUTTON", text, WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 0, 0, window,
                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);
}

HFONT MakeFont(int points, int weight) {
    return CreateFontW(-MulDiv(points, dpi, 72), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
}

LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE:
        window = hwnd;
        CreateButton(L"Add Files", ID_ADD_FILES);
        CreateButton(L"Add Folder", ID_ADD_FOLDER);
        CreateButton(L"Clear", ID_CLEAR);
        CreateButton(L"-", ID_FEWER);
        CreateButton(L"+", ID_MORE);
        CreateButton(L"Compress", ID_COMPRESS);
        CreateButton(L"Decompress", ID_DECOMPRESS);
        DragAcceptFiles(hwnd, TRUE);
        return 0;
    case WM_SIZE:
        Layout(LOWORD(lParam), HIWORD(lParam));
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO* limits = reinterpret_cast<MINMAXINFO*>(lParam);
        limits->ptMinTrackSize = {S(760), S(520)};
        return 0;
    }
    case WM_COMMAND:
        if (running) return 0;
        switch (LOWORD(wParam)) {
        case ID_ADD_FILES:  PickItems(false); break;
        case ID_ADD_FOLDER: PickItems(true); break;
        case ID_CLEAR:      items.clear(); scroll = 0; message = L"List cleared."; break;
        case ID_FEWER:      if (threadCount > 1) threadCount--; break;
        case ID_MORE:       if (threadCount < MAX_THREADS) threadCount++; break;
        case ID_COMPRESS:   StartBatch(true); break;
        case ID_DECOMPRESS: StartBatch(false); break;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_DROPFILES: {
        HDROP drop = reinterpret_cast<HDROP>(wParam);
        if (!running) {
            UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
            for (UINT i = 0; i < count; i++) {
                std::vector<wchar_t> path(DragQueryFileW(drop, i, nullptr, 0) + 1);
                DragQueryFileW(drop, i, path.data(), static_cast<UINT>(path.size()));
                AddItem(path.data());
            }
        }
        DragFinish(drop);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_MOUSEWHEEL:
        scroll += GET_WHEEL_DELTA_WPARAM(wParam) > 0 ? -1 : 1;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_TIMER:
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_BATCH_DONE:
        FinishBatch();
        return 0;
    case WM_DRAWITEM:
        DrawButton(*reinterpret_cast<DRAWITEMSTRUCT*>(lParam));
        return TRUE;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        // Draw into memory first, so the window does not flicker
        PAINTSTRUCT paint;
        HDC screen = BeginPaint(hwnd, &paint);
        RECT r;
        GetClientRect(hwnd, &r);
        HDC memory = CreateCompatibleDC(screen);
        HBITMAP bitmap = CreateCompatibleBitmap(screen, r.right, r.bottom);
        HGDIOBJ old = SelectObject(memory, bitmap);
        Paint(memory, r.right, r.bottom);
        BitBlt(screen, 0, 0, r.right, r.bottom, memory, 0, 0, SRCCOPY);
        SelectObject(memory, old);
        DeleteObject(bitmap);
        DeleteDC(memory);
        EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_CLOSE:
        if (running) {
            MessageBoxW(hwnd, L"Please wait until the current work finishes.", L"Busy", MB_OK);
            return 0;
        }
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    SetProcessDPIAware();
    HDC screen = GetDC(nullptr);
    dpi = GetDeviceCaps(screen, LOGPIXELSX);
    ReleaseDC(nullptr, screen);
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;

    threadCount = DefaultThreads();
    normalFont = MakeFont(10, FW_NORMAL);
    titleFont = MakeFont(16, FW_SEMIBOLD);
    backBrush = CreateSolidBrush(BACK);

    WNDCLASSW type = {};
    type.lpfnWndProc = WindowProc;
    type.hInstance = instance;
    type.hCursor = LoadCursor(nullptr, IDC_ARROW);
    type.hbrBackground = backBrush;
    type.lpszClassName = L"AlifCompressor";
    RegisterClassW(&type);

    HWND created = CreateWindowW(type.lpszClassName, L"Alif Compressor",
                                 WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                                 CW_USEDEFAULT, CW_USEDEFAULT, S(900), S(640),
                                 nullptr, nullptr, instance, nullptr);
    if (!created) return 1;
    BOOL dark = TRUE;
    DwmSetWindowAttribute(created, 20, &dark, sizeof(dark));   // dark title bar
    ShowWindow(created, show);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    DeleteObject(normalFont);
    DeleteObject(titleFont);
    DeleteObject(backBrush);
    CoUninitialize();
    return 0;
}