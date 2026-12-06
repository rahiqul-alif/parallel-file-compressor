#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <dwmapi.h>
#include <atomic>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "compressor.h"
#include "views.h"
#include "image.h"
#include "preview.h"
#include "extract.h"

namespace {

enum Id { ID_ADD_FILES = 100, ID_ADD_FOLDER, ID_REMOVE, ID_CLEAR, ID_FEWER, ID_MORE,
          ID_COMPRESS, ID_DECOMPRESS, ID_SHOW, ID_SHOW_RESULT, ID_ADD_RESULT,
          ID_TAB_FILES, ID_TAB_THREADS, ID_TAB_BENCH, ID_TAB_CONTENTS, ID_BENCH, ID_PREVIEW, ID_ASSOC,
          ID_EXTRACT, ID_CSELECT, ID_BROWSE };
enum ItemState { IDLE, WAITING, RUNNING, DONE, FAILED };

const UINT     WM_BATCH_DONE = WM_APP + 1;
const wchar_t* const TITLE    = L"Parallel File Compressor by Alif";
const unsigned MAX_PARALLEL  = 8;          // items processed at the same time

const COLORREF BACK    = RGB(18, 20, 28);
const COLORREF PANEL   = RGB(30, 34, 46);
const COLORREF HOVER   = RGB(38, 43, 59);
const COLORREF CHOSEN  = RGB(44, 58, 92);
const COLORREF TRACK   = RGB(52, 58, 76);
const COLORREF TEXT    = RGB(232, 235, 244);
const COLORREF MUTED   = RGB(140, 148, 170);
const COLORREF ACCENT  = RGB(76, 141, 255);
const COLORREF GOOD    = RGB(61, 204, 135);
const COLORREF BAD     = RGB(240, 96, 105);

struct Item {
    std::wstring       path;
    std::wstring       output;
    std::wstring       kind;                  // "Folder" or the file size
    Progress           progress;
    Stats              stats;
    std::atomic<int>   state{IDLE};
    std::atomic<DWORD> coordinator{0};        // Windows thread ID
    unsigned           threads = 0;
    unsigned           custom = 0;            // chosen threads, 0 = Auto
    bool               selected = false;
    bool               inBatch = false;
    bool               compressed = false;    // what the last run did
};

HWND   window;
HFONT  normalFont, titleFont;
HBRUSH backBrush;
int    dpi = 96;
int    scroll = 0;
int    hover = -1;
bool   overCross = false;                  // mouse is on a remove button
int    tab = ID_TAB_FILES;
unsigned viewed = 0;                       // item shown in the Threads tab
const UINT WM_BENCH_UPDATE = WM_APP + 2;
int    anchor = -1;                        // start of a Shift selection

std::vector<std::unique_ptr<Item>> items;
std::vector<Item*>    batch;                // items being processed now
unsigned              threadCount = 1;
bool                  running = false;
bool                  compressing = true;
std::atomic<size_t>   nextItem{0};
std::atomic<unsigned> activeCoordinators{0};
std::vector<HANDLE>   coordinators;
LARGE_INTEGER         startTime, endTime;
std::wstring          message = L"Add files or folders, or drag them into the window.";

// "Contents" tab: what is inside the archive being browsed
std::wstring       contentsPath;
std::vector<Entry> contents;
std::vector<bool>  contentsChosen;
int                contentScroll = 0;
int                contentAnchor = -1;

// Extraction runs on its own thread
struct ExtractJob {
    std::wstring      archive, output;
    std::vector<bool> chosen;
    unsigned          threads = 1;
    Stats             stats;
    Progress          progress;
    std::atomic<bool> finished{false};
    bool              ok = false;
};
std::unique_ptr<ExtractJob> extractJob;
HANDLE                      extractThread = nullptr;
const UINT                  WM_EXTRACT_DONE = WM_APP + 3;

int S(int value) { return MulDiv(value, dpi, 96); }

bool EndsWithAlifz(const std::wstring& path) {
    return IsImageOutput(path) ||
           (path.size() > 6 && _wcsicmp(path.c_str() + path.size() - 6, L".alifz") == 0);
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

std::wstring Number(double value, const wchar_t* unit) {
    wchar_t text[64];
    swprintf(text, 64, L"%.2f %ls", value, unit);
    return text;
}

std::wstring SizeText(uint64_t bytes) {
    if (bytes < 1024) return std::to_wstring(bytes) + L" bytes";
    if (bytes < 1048576) return Number(bytes / 1024.0, L"KB");
    return Number(bytes / 1048576.0, L"MB");
}

std::wstring Describe(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA info;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info)) return L"Not found";
    if (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return L"Folder";
    return SizeText((static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow);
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
    item->kind = Describe(path);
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

bool IsBmp(const std::wstring& path) {
    return path.size() > 4 && _wcsicmp(path.c_str() + path.size() - 4, L".bmp") == 0;
}

// Supported BMP files are saved as .alifp, everything else as .alifz
const wchar_t* ArchiveType(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA data;
    ImageInfo image;
    if (IsBmp(path) && GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data) &&
        LoadBmpInfo(path, (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow, image))
        return L".alifp";
    return L".alifz";
}

void ProcessItem(Item& item) {
    item.coordinator = GetCurrentThreadId();
    item.state = RUNNING;
    if (compressing) item.output = FreeName(item.path + ArchiveType(item.path));
    else             item.output = FreeName(item.path.substr(0, item.path.size() - 6));

    bool ok = compressing
        ? PackPath(item.path.c_str(), item.output.c_str(), item.threads, item.stats)
        : UnpackPath(item.path.c_str(), item.output.c_str(), item.threads, item.stats);
    item.state = ok ? DONE : FAILED;
}

// Each coordinator thread handles one item at a time; the engine adds workers
DWORD WINAPI CoordinatorMain(LPVOID) {
    for (;;) {
        size_t index = nextItem++;
        if (index >= batch.size()) break;
        ProcessItem(*batch[index]);
    }
    if (--activeCoordinators == 0) PostMessageW(window, WM_BATCH_DONE, 0, 0);
    return 0;
}

int SelectedCount() {
    int count = 0;
    for (const auto& item : items) count += item->selected ? 1 : 0;
    return count;
}

// The selected items, or all items if nothing is selected, of the right type
std::vector<Item*> Targets(bool compress) {
    bool onlySelected = SelectedCount() > 0;
    std::vector<Item*> list;
    for (const auto& item : items)
        if ((!onlySelected || item->selected) && EndsWithAlifz(item->path) != compress)
            list.push_back(item.get());
    return list;
}

void SetButton(int id, const std::wstring& text, bool enabled) {
    HWND button = GetDlgItem(window, id);
    wchar_t old[64];
    GetWindowTextW(button, old, 64);
    if (text != old) {
        SetWindowTextW(button, text.c_str());
        InvalidateRect(button, nullptr, FALSE);
    }
    if ((IsWindowEnabled(button) != 0) != enabled) EnableWindow(button, enabled);
}

Item* BenchTarget() {
    std::vector<Item*> list = Targets(true);
    return list.empty() ? nullptr : list[0];
}

// Windows file types: extension, ProgID, description
const wchar_t* const KINDS[][3] = {
    {L".alifz", L"AlifCompressor.Archive", L"Alif compressed archive"},
    {L".alifp", L"AlifCompressor.Image",   L"Alif compressed image"}};

std::wstring ExePath() {
    wchar_t path[MAX_PATH * 2];
    DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH * 2);
    return std::wstring(path, length);
}

bool SetKey(const std::wstring& key, const std::wstring& value) {
    return RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), nullptr, REG_SZ, value.c_str(),
                           static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

bool IsAssociated() {
    wchar_t value[1024];
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER,
                     L"Software\\Classes\\AlifCompressor.Archive\\shell\\open\\command",
                     nullptr, RRF_RT_REG_SZ, nullptr, value, &size) != ERROR_SUCCESS)
        return false;
    return _wcsicmp(value, (L"\"" + ExePath() + L"\" \"%1\"").c_str()) == 0;
}

// Writes or removes the keys under HKEY_CURRENT_USER (no administrator rights needed)
bool SetAssociation(bool enable) {
    bool ok = true;
    std::wstring exe = ExePath();
    for (const auto& kind : KINDS) {
        std::wstring ext = std::wstring(L"Software\\Classes\\") + kind[0];
        std::wstring id = std::wstring(L"Software\\Classes\\") + kind[1];
        if (enable) {
            ok = SetKey(ext, kind[1]) && SetKey(id, kind[2]) &&
                 SetKey(id + L"\\DefaultIcon", L"\"" + exe + L"\",0") &&
                 SetKey(id + L"\\shell\\open\\command", L"\"" + exe + L"\" \"%1\"") && ok;
        } else {
            RegDeleteTreeW(HKEY_CURRENT_USER, ext.c_str());
            RegDeleteTreeW(HKEY_CURRENT_USER, id.c_str());
        }
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return ok;
}

// Button labels and states follow the current selection
void Refresh() {
    int selected = SelectedCount();
    size_t pack = Targets(true).size(), unpack = Targets(false).size();
    SetButton(ID_REMOVE, selected ? L"Remove (" + std::to_wstring(selected) + L")" : L"Remove",
              !running && selected > 0);
    SetButton(ID_CLEAR, L"Clear All", !running && !items.empty());
    SetButton(ID_FEWER, L"-", !running && threadCount > 1);
    SetButton(ID_MORE, L"+", !running && threadCount < MAX_THREADS);
    SetButton(ID_COMPRESS, L"Compress (" + std::to_wstring(pack) + L")", !running && pack > 0);
    SetButton(ID_DECOMPRESS, L"Decompress (" + std::to_wstring(unpack) + L")", !running && unpack > 0);
    SetButton(ID_BENCH, L"Run Benchmark", !running && BenchTarget() != nullptr);
    SetButton(ID_ASSOC, IsAssociated() ? L"Unlink file types" : L"Link file types", !running);
    size_t picked = 0;
    for (size_t i = 0; i < contentsChosen.size(); i++) picked += contentsChosen[i] ? 1 : 0;
    SetButton(ID_EXTRACT, L"Extract selected (" + std::to_wstring(picked) + L")", !running && picked > 0);
    SetButton(ID_CSELECT, picked > 0 && picked == contents.size() ? L"Clear selection" : L"Select all",
              !running && !contents.empty());
    ShowWindow(GetDlgItem(window, ID_EXTRACT), tab == ID_TAB_CONTENTS ? SW_SHOW : SW_HIDE);
    ShowWindow(GetDlgItem(window, ID_CSELECT), tab == ID_TAB_CONTENTS ? SW_SHOW : SW_HIDE);
    ShowWindow(GetDlgItem(window, ID_BENCH), tab == ID_TAB_BENCH ? SW_SHOW : SW_HIDE);
    InvalidateRect(window, nullptr, FALSE);
}

void SelectAll(bool value) {
    for (auto& item : items) item->selected = value;
}

void RemoveSelected() {
    if (running) return;
    batch.clear();
    for (size_t i = items.size(); i > 0; i--)
        if (items[i - 1]->selected) items.erase(items.begin() + (i - 1));
    anchor = hover = -1;
    message = L"Removed from the list. Files on disk were not touched.";
}

void StartBatch(bool compress) {
    if (running) return;
    std::vector<Item*> targets = Targets(compress);
    if (targets.empty()) return;
    extractJob.reset();
    batch = targets;
    viewed = 0;
    compressing = compress;
    unsigned parallel = batch.size() < MAX_PARALLEL ? static_cast<unsigned>(batch.size()) : MAX_PARALLEL;
    unsigned autos = 0;
    for (Item* item : batch) autos += item->custom ? 0 : 1;
    if (autos == batch.size() && parallel > threadCount) parallel = threadCount;
    unsigned sharing = autos < parallel ? autos : parallel;
    unsigned each = sharing && threadCount >= sharing ? threadCount / sharing : 1;

    for (auto& item : items) item->inBatch = false;
    for (Item* item : batch) {
        item->progress.Reset();
        item->stats = Stats();
        item->stats.progress = &item->progress;
        item->threads = item->custom ? item->custom : each;
        item->coordinator = 0;
        item->inBatch = true;
        item->compressed = compress;
        item->state = WAITING;
    }
    nextItem = 0;
    running = true;
    unsigned workers = 0;
    for (unsigned i = 0; i < parallel; i++) workers += batch[i]->threads;
    message = std::wstring(compress ? L"Compressing...  " : L"Decompressing...  ") +
              std::to_wstring(parallel) + L" at once, " + std::to_wstring(workers) +
              L" workers on " + std::to_wstring(DefaultThreads()) + L" processors";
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

    int done = 0, failed = 0;
    for (Item* item : batch) {
        if (item->state == DONE) done++;
        else failed++;
    }
    message = L"Finished: " + std::to_wstring(done) + L" done, " + std::to_wstring(failed) + L" failed.";
    if (failed) message += L"  Last error: " + Widen(RecentError());
    SetWindowTextW(window, TITLE);
    Refresh();
}

void StartBench() {
    Item* target = BenchTarget();
    if (running || !target) return;
    if (!StartBenchmark(window, target->path, WM_BENCH_UPDATE)) return;
    for (auto& item : items) item->inBatch = false;
    running = true;                        // blocks other work while measuring
    message = L"Benchmark running. Close other programs for steadier results.";
}

void FinishBench() {
    running = false;
    message = L"Benchmark finished.";
    SetWindowTextW(window, TITLE);
    Refresh();
}

void ShowInFolder(const std::wstring& path) {
    std::wstring arguments = L"/select,\"" + path + L"\"";
    ShellExecuteW(window, L"open", L"explorer.exe", arguments.c_str(), nullptr, SW_SHOWNORMAL);
}

struct ListArea { int top, bottom, row, visible; };

ListArea Area(int height) {
    ListArea area;
    area.top = S(146);
    area.bottom = height - S(170);
    area.row = S(58);
    area.visible = (area.bottom - area.top) / area.row;
    return area;
}

bool IsArchiveFile(const std::wstring& path) {
    return path.size() > 6 && _wcsicmp(path.c_str() + path.size() - 6, L".alifz") == 0;
}

// Reads the table of an archive and shows it in the Contents tab
void Browse(const std::wstring& path) {
    std::vector<Entry> entries;
    uint32_t kind = 0;
    if (!ListArchive(path.c_str(), entries, kind)) {
        message = L"Cannot read this archive: " + Widen(RecentError());
        return;
    }
    contentsPath = path;
    contents = std::move(entries);
    contentsChosen.assign(contents.size(), false);
    contentScroll = 0;
    contentAnchor = -1;
    tab = ID_TAB_CONTENTS;
    for (int id = ID_TAB_FILES; id <= ID_TAB_CONTENTS; id++)
        InvalidateRect(GetDlgItem(window, id), nullptr, FALSE);
}

// A folder also marks everything inside it (they follow it in the list)
void SetChosen(int index, bool value) {
    contentsChosen[index] = value;
    if (!contents[index].isFolder) return;
    std::wstring prefix = contents[index].path + L"\\";
    for (size_t j = static_cast<size_t>(index) + 1;
         j < contents.size() && contents[j].path.compare(0, prefix.size(), prefix) == 0; j++)
        contentsChosen[j] = value;
}

void ContentsClick(int x, int y) {
    SetFocus(window);
    RECT r;
    GetClientRect(window, &r);
    ListArea area = Area(r.bottom);
    int top = area.top + S(34), row = S(24);
    if (contentsPath.empty() || x < S(20) || x >= r.right - S(20) || y < top || y >= area.bottom) return;
    int index = (y - top) / row + contentScroll;
    int count = static_cast<int>(contents.size());
    if (index >= count) return;
    if (GetKeyState(VK_SHIFT) < 0 && contentAnchor >= 0 && contentAnchor < count) {
        int from = contentAnchor < index ? contentAnchor : index;
        int to = contentAnchor < index ? index : contentAnchor;
        for (int i = from; i <= to; i++) contentsChosen[i] = true;
    } else {
        SetChosen(index, !contentsChosen[index]);
    }
    contentAnchor = index;
}

std::wstring PickFolder() {
    std::wstring result;
    IFileOpenDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&dialog))))
        return result;
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    dialog->SetTitle(L"Choose where to put the extracted files");
    IShellItem* entry = nullptr;
    if (SUCCEEDED(dialog->Show(window)) && SUCCEEDED(dialog->GetResult(&entry))) {
        PWSTR path = nullptr;
        if (SUCCEEDED(entry->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
            result = path;
            CoTaskMemFree(path);
        }
        entry->Release();
    }
    dialog->Release();
    return result;
}

DWORD WINAPI ExtractMain(LPVOID param) {
    ExtractJob& job = *static_cast<ExtractJob*>(param);
    job.stats.progress = &job.progress;
    job.ok = ExtractEntries(job.archive.c_str(), job.output.c_str(), job.chosen, job.threads, job.stats);
    job.finished = true;
    PostMessageW(window, WM_EXTRACT_DONE, 0, 0);
    return 0;
}

void StartExtract() {
    if (running || contentsPath.empty()) return;
    size_t picked = 0;
    for (size_t i = 0; i < contentsChosen.size(); i++) picked += contentsChosen[i] ? 1 : 0;
    if (picked == 0) return;

    std::wstring parent = PickFolder();
    if (parent.empty()) return;
    if (parent.back() != L'\\') parent += L'\\';
    std::wstring base = contentsPath.substr(contentsPath.find_last_of(L'\\') + 1);
    size_t dot = base.find_last_of(L'.');
    if (dot != std::wstring::npos && dot > 0) base.resize(dot);

    auto job = std::make_unique<ExtractJob>();
    job->archive = contentsPath;
    job->output = FreeName(parent + base);          // a new folder, never an existing one
    job->chosen = contentsChosen;
    job->threads = threadCount;
    extractJob = std::move(job);

    for (auto& item : items) item->inBatch = false;
    running = true;
    message = L"Extracting into " + extractJob->output;
    QueryPerformanceCounter(&startTime);
    extractThread = CreateThread(nullptr, 0, ExtractMain, extractJob.get(), 0, nullptr);
    if (!extractThread) {
        running = false;
        message = L"Could not start the extraction.";
        return;
    }
    SetTimer(window, 1, 40, nullptr);
}

void FinishExtract() {
    if (extractThread) {
        WaitForSingleObject(extractThread, INFINITE);
        CloseHandle(extractThread);
        extractThread = nullptr;
    }
    QueryPerformanceCounter(&endTime);
    running = false;
    KillTimer(window, 1);
    SetWindowTextW(window, TITLE);
    if (extractJob && extractJob->ok) {
        message = L"Extracted " + std::to_wstring(extractJob->stats.files) + L" file(s) to " +
                  extractJob->output;
        ShowInFolder(extractJob->output);
    } else {
        message = L"Extraction failed: " + Widen(RecentError());
    }
    Refresh();
}

// Which item is under the mouse, or -1
int ItemAt(int x, int y) {
    RECT r;
    GetClientRect(window, &r);
    ListArea area = Area(r.bottom);
    if (tab != ID_TAB_FILES || x < S(20) || x >= r.right - S(20) || y < area.top) return -1;
    int row = (y - area.top) / area.row;
    int index = row + scroll;
    return row < area.visible && index < static_cast<int>(items.size()) ? index : -1;
}

// 1 = minus, 2 = value, 3 = plus, 0 = elsewhere
int ControlAt(int x, int y) {
    if (ItemAt(x, y) < 0) return 0;
    RECT r;
    GetClientRect(window, &r);
    ListArea area = Area(r.bottom);
    int inRow = (y - area.top) % area.row, from = x - (r.right - S(300));
    if (inRow < S(6) || inRow >= S(28) || from < 0 || from >= S(126)) return 0;
    return from < S(26) ? 1 : (from < S(100) ? 2 : 3);
}

void ChooseThreads(Item& item, int part) {
    if (running) return;
    if (part == 1 && item.custom > 0) item.custom--;
    if (part == 3 && item.custom < MAX_THREADS) item.custom++;
    if (part != 2) return;

    HMENU menu = CreatePopupMenu();
    for (unsigned n = 0; n <= MAX_THREADS; n++) {
        UINT flags = MF_STRING;
        if (n == item.custom) flags |= MF_CHECKED;
        if (n == 17) flags |= MF_MENUBARBREAK;
        std::wstring text = n ? std::to_wstring(n) : L"Auto";
        AppendMenuW(menu, flags, n + 1, text.c_str());
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 100, L"Use this for all files");
    POINT point;
    GetCursorPos(&point);
    int choice = TrackPopupMenu(menu, TPM_RETURNCMD, point.x, point.y, 0, window, nullptr);
    DestroyMenu(menu);

    if (choice == 100)
        for (auto& other : items) other->custom = item.custom;
    else if (choice > 0)
        item.custom = static_cast<unsigned>(choice - 1);
}

void Click(int x, int y) {
    SetFocus(window);
    int index = ItemAt(x, y);
    RECT r;
    GetClientRect(window, &r);
    if (index < 0) {
        ListArea area = Area(r.bottom);
        if (y >= area.top && y < area.bottom) SelectAll(false);
        return;
    }
    int part = ControlAt(x, y);
    if (part) { ChooseThreads(*items[index], part); return; }
    bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
    if (x >= r.right - S(60)) {                       // the cross removes one item
        if (running) return;
        batch.clear();
        items.erase(items.begin() + index);
        anchor = hover = -1;
        return;
    }
    if (shift && anchor >= 0 && anchor < static_cast<int>(items.size())) {
        if (!ctrl) SelectAll(false);
        int from = anchor < index ? anchor : index, to = anchor < index ? index : anchor;
        for (int i = from; i <= to; i++) items[i]->selected = true;
        return;
    }
    if (ctrl || x < S(62)) {                          // check box or Ctrl+click
        items[index]->selected = !items[index]->selected;
    } else {
        SelectAll(false);
        items[index]->selected = true;
    }
    anchor = index;
}

void ContextMenu(int x, int y) {
    int index = ItemAt(x, y);
    if (index < 0) return;
    if (!items[index]->selected) {
        SelectAll(false);
        items[index]->selected = true;
        anchor = index;
    }
    Refresh();
    Item* item = items[index].get();
    bool hasResult = item->state == DONE;
    auto flag = [](bool enabled) -> UINT { return enabled ? MF_STRING : MF_STRING | MF_GRAYED; };

    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, flag(!running && !Targets(true).empty()), ID_COMPRESS, L"Compress selected");
    AppendMenuW(menu, flag(!running && !Targets(false).empty()), ID_DECOMPRESS, L"Decompress selected");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, flag(!running && (IsBmp(item->path) || IsImageOutput(item->path))),
                ID_PREVIEW, L"Preview image");
    AppendMenuW(menu, flag(!running && IsArchiveFile(item->path)), ID_BROWSE, L"Browse contents");
    AppendMenuW(menu, MF_STRING, ID_SHOW, L"Show in folder");
    AppendMenuW(menu, flag(hasResult), ID_SHOW_RESULT, L"Show result in folder");
    AppendMenuW(menu, flag(hasResult), ID_ADD_RESULT, L"Add result to list");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, flag(!running), ID_REMOVE, L"Remove from list\tDel");

    POINT point = {x, y};
    ClientToScreen(window, &point);
    int choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, window, nullptr);
    DestroyMenu(menu);

    if (choice == ID_BROWSE) Browse(item->path);
    else if (choice == ID_PREVIEW) {
        if (!ShowPreview(window, item->path)) message = L"Cannot preview this image.";
    }
    else if (choice == ID_SHOW) ShowInFolder(item->path);
    else if (choice == ID_SHOW_RESULT) ShowInFolder(item->output);
    else if (choice == ID_ADD_RESULT) AddItem(item->output);
    else if (choice) SendMessageW(window, WM_COMMAND, choice, 0);
}

void KeyDown(WPARAM key) {
    int count = static_cast<int>(items.size());
    if (key == VK_DELETE) RemoveSelected();
    else if (key == VK_ESCAPE) SelectAll(false);
    else if (key == 'A' && GetKeyState(VK_CONTROL) < 0) SelectAll(true);
    else if ((key == VK_UP || key == VK_DOWN) && count > 0) {
        int next = anchor < 0 ? 0 : anchor + (key == VK_UP ? -1 : 1);
        if (next < 0) next = 0;
        if (next >= count) next = count - 1;
        SelectAll(false);
        items[next]->selected = true;
        anchor = next;
        RECT r;
        GetClientRect(window, &r);
        int visible = Area(r.bottom).visible;
        if (next < scroll) scroll = next;
        if (next >= scroll + visible) scroll = next - visible + 1;
    }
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

// A large remove button that turns red under the mouse
void DrawCross(HDC dc, int x, int y, bool rowHover) {
    int size = S(26);
    bool active = rowHover && !running;
    if (active) Fill(dc, x, y, size, size, overCross ? BAD : TRACK);
    HPEN pen = CreatePen(PS_SOLID, S(2), running ? TRACK : (active ? TEXT : MUTED));
    HGDIOBJ old = SelectObject(dc, pen);
    int a = S(7), b = size - S(7);
    MoveToEx(dc, x + a, y + a, nullptr);
    LineTo(dc, x + b, y + b);
    MoveToEx(dc, x + b, y + a, nullptr);
    LineTo(dc, x + a, y + b);
    SelectObject(dc, old);
    DeleteObject(pen);
}

void DrawContents(HDC dc, const RECT& view) {
    int left = view.left + S(14), right = view.right - S(14);
    if (contentsPath.empty()) {
        Label(dc, view.left, view.top, view.right - view.left, view.bottom - view.top,
              L"Right-click a .alifz file in the Files tab and choose Browse contents", MUTED, DT_CENTER);
        return;
    }
    Label(dc, left, view.top + S(6), right - left, S(22),
          contentsPath + L"   -   " + std::to_wstring(contents.size()) + L" items", TEXT);
    int top = view.top + S(34), row = S(24);
    int visible = (view.bottom - top) / row;
    int count = static_cast<int>(contents.size());
    if (contentScroll > count - visible) contentScroll = count - visible;
    if (contentScroll < 0) contentScroll = 0;
    for (int i = contentScroll; i < count && i < contentScroll + visible; i++) {
        const Entry& entry = contents[i];
        int y = top + (i - contentScroll) * row;
        if (contentsChosen[i]) Fill(dc, view.left, y, view.right - view.left, row, CHOSEN);
        Fill(dc, left, y + S(5), S(14), S(14), MUTED);
        Fill(dc, left + S(2), y + S(7), S(10), S(10), contentsChosen[i] ? ACCENT : PANEL);
        Label(dc, left + S(26), y, right - left - S(150), row, entry.path, entry.isFolder ? ACCENT : TEXT);
        Label(dc, right - S(110), y, S(110), row, entry.isFolder ? L"Folder" : SizeText(entry.size),
              MUTED, DT_RIGHT);
    }
    if (count > visible && visible > 0) {                    // scroll position
        int track = view.bottom - top;
        Fill(dc, view.right - S(8), top + track * contentScroll / count, S(4), track * visible / count, MUTED);
    }
}

void Paint(HDC dc, int width, int height) {
    Fill(dc, 0, 0, width, height, BACK);
    SetBkMode(dc, TRANSPARENT);
    SelectObject(dc, titleFont);
    Label(dc, S(20), S(10), width - S(40), S(36), TITLE, TEXT);
    SelectObject(dc, normalFont);

    Label(dc, width - S(190), S(60), S(120), S(34),
          L"Threads: " + std::to_wstring(threadCount), TEXT, DT_CENTER);

    ListArea area = Area(height);
    Fill(dc, S(20), area.top, width - S(40), area.bottom - area.top, PANEL);

    int count = static_cast<int>(items.size());
    if (scroll > count - area.visible) scroll = count - area.visible;
    if (scroll < 0) scroll = 0;

    if (items.empty())
        Label(dc, S(20), area.top, width - S(40), area.bottom - area.top,
              L"Drag files or folders here", MUTED, DT_CENTER);

    for (int i = scroll; i < count && i < scroll + area.visible; i++) {
        Item& item = *items[i];
        int state = item.state;
        int y = area.top + (i - scroll) * area.row;
        uint64_t d = item.progress.done, t = item.progress.total;
        double part = state == DONE ? 1.0 : (t ? static_cast<double>(d) / t : 0.0);

        if (item.selected || i == hover)
            Fill(dc, S(20), y, width - S(40), area.row, item.selected ? CHOSEN : HOVER);
        Fill(dc, S(32), y + S(11), S(14), S(14), MUTED);
        Fill(dc, S(34), y + S(13), S(10), S(10), item.selected ? ACCENT : PANEL);

        std::wstring status = L"Ready";
        COLORREF color = MUTED;
        if (state == WAITING) status = L"Waiting";
        if (state == RUNNING) { status = std::to_wstring(static_cast<int>(part * 100)) + L"%"; color = ACCENT; }
        if (state == DONE) { status = L"Done"; color = GOOD; }
        if (state == FAILED) { status = L"Failed"; color = BAD; }

        std::wstring detail = item.kind;
        if (state == RUNNING)
            detail += L"     Thread ID " + std::to_wstring(item.coordinator.load()) + L"  +  " +
                      std::to_wstring(item.threads) + L" worker(s)";
        if (state == DONE) {
            detail = SizeText(item.stats.inputBytes) + L"  \x2192  " + SizeText(item.stats.outputBytes) +
                     L"     " + Number(item.stats.seconds, L"s") + L"     Thread ID " +
                     std::to_wstring(item.coordinator.load()) + L"  +  " +
                     std::to_wstring(item.threads) + L" worker(s)";
        }

        Label(dc, S(58), y + S(6), width - S(366), S(22), item.path, TEXT);
        int cx = width - S(300);
        Fill(dc, cx, y + S(6), S(126), S(22), TRACK);
        Label(dc, cx, y + S(6), S(26), S(22), L"-", running ? MUTED : TEXT, DT_CENTER);
        Label(dc, cx + S(26), y + S(6), S(74), S(22),
              item.custom ? std::to_wstring(item.custom) + (item.custom == 1 ? L" thread" : L" threads")
                          : std::wstring(L"Auto"),
              item.custom ? ACCENT : MUTED, DT_CENTER);
        Label(dc, cx + S(100), y + S(6), S(26), S(22), L"+", running ? MUTED : TEXT, DT_CENTER);
        Label(dc, width - S(165), y + S(6), S(95), S(22), status, color, DT_RIGHT);
        DrawCross(dc, width - S(60), y + S(4), i == hover);
        Fill(dc, S(58), y + S(32), width - S(92), S(6), TRACK);
        Fill(dc, S(58), y + S(32), static_cast<int>((width - S(92)) * part), S(6),
             state == DONE ? GOOD : (state == FAILED ? BAD : ACCENT));
        Label(dc, S(58), y + S(40), width - S(92), S(17), detail, MUTED);
    }

    if (count > area.visible && area.visible > 0) {         // scroll position
        int track = area.bottom - area.top;
        Fill(dc, width - S(26), area.top + track * scroll / count, S(4),
             track * area.visible / count, MUTED);
    }

    if (tab != ID_TAB_FILES) {             // these tabs cover the file list
        RECT view = {S(20), area.top, width - S(20), area.bottom};
        Fill(dc, view.left, view.top, view.right - view.left, view.bottom - view.top, PANEL);
        if (tab == ID_TAB_THREADS) {
            std::vector<ThreadViewItem> shown;
            for (const auto& item : items)
                if (item->inBatch) shown.push_back({item->path, &item->progress});
            DrawThreadView(dc, view, dpi, shown, viewed);
        } else {
            if (tab == ID_TAB_CONTENTS) DrawContents(dc, view);
            else DrawBenchmarkView(dc, view, dpi);
        }
    }

    uint64_t done = 0, total = 0, in = 0, out = 0;
    int finished = 0, members = 0;
    for (const auto& entry : items) {
        Item& item = *entry;
        if (!item.inBatch) continue;
        members++;
        done += item.progress.done;
        total += item.progress.total;
        int state = item.state;
        if (state == DONE || state == FAILED) finished++;
        if (state == DONE && item.compressed) {
            in += item.stats.inputBytes;
            out += item.stats.outputBytes;
        }
    }

    if (extractJob) {                       // an extraction shows in the summary too
        done += extractJob->progress.done;
        total += extractJob->progress.total;
        members++;
        if (extractJob->finished) finished++;
    }
    double seconds = 0;
    if (members) {
        LARGE_INTEGER now = endTime, frequency;
        if (running) QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&frequency);
        seconds = static_cast<double>(now.QuadPart - startTime.QuadPart) / frequency.QuadPart;
    }
    double speed = seconds > 0 ? done / 1048576.0 / seconds : 0;

    int y = area.bottom + S(10);
    std::wstring summary = L"Done: " + std::to_wstring(finished) + L" / " + std::to_wstring(members) +
                           L"     Processed: " + Number(done / 1048576.0, L"MB") +
                           L"     Time: " + Number(seconds, L"s") +
                           L"     Speed: " + Number(speed, L"MB/s");
    if (in > 0)
        summary += L"     Saved: " + Number(100.0 * (1.0 - static_cast<double>(out) / in), L"%");
    Label(dc, S(20), y, width - S(40), S(24), summary, TEXT);

    double overall = total ? static_cast<double>(done) / total : 0.0;
    Fill(dc, S(20), y + S(30), width - S(40), S(10), TRACK);
    Fill(dc, S(20), y + S(30), static_cast<int>((width - S(40)) * overall), S(10), ACCENT);
    Label(dc, S(20), y + S(46), width - S(40), S(24), message, MUTED);
    Label(dc, S(20), height - S(52), width - S(380), S(24),
          L"Ctrl / Shift: multi-select    Del: remove    Right-click: menu", MUTED);

    if (running) {
        std::wstring caption = std::to_wstring(static_cast<int>(overall * 100)) + L"% - " + TITLE;
        SetWindowTextW(window, caption.c_str());
    }
}

void DrawButton(const DRAWITEMSTRUCT& info) {
    bool disabled = (info.itemState & ODS_DISABLED) != 0;
    bool pressed = (info.itemState & ODS_SELECTED) != 0;
    bool primary = info.CtlID == ID_COMPRESS || info.CtlID == ID_DECOMPRESS ||
                   info.CtlID == ID_BENCH || static_cast<int>(info.CtlID) == tab;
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
    Place(ID_TAB_FILES, S(20), S(104), S(110), S(32));
    Place(ID_TAB_THREADS, S(134), S(104), S(110), S(32));
    Place(ID_TAB_BENCH, S(248), S(104), S(110), S(32));
    Place(ID_BENCH, width - S(180), S(104), S(160), S(32));
    Place(ID_ASSOC, S(480), S(60), S(140), S(34));
    Place(ID_TAB_CONTENTS, S(362), S(104), S(110), S(32));
    Place(ID_CSELECT, width - S(380), S(104), S(170), S(32));
    Place(ID_EXTRACT, width - S(200), S(104), S(180), S(32));
    Place(ID_ADD_FILES, S(20), S(60), S(110), S(34));
    Place(ID_ADD_FOLDER, S(140), S(60), S(110), S(34));
    Place(ID_REMOVE, S(260), S(60), S(110), S(34));
    Place(ID_CLEAR, S(380), S(60), S(90), S(34));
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
        CreateButton(L"Remove", ID_REMOVE);
        CreateButton(L"Clear All", ID_CLEAR);
        CreateButton(L"-", ID_FEWER);
        CreateButton(L"+", ID_MORE);
        CreateButton(L"Compress", ID_COMPRESS);
        CreateButton(L"Decompress", ID_DECOMPRESS);
        CreateButton(L"Files", ID_TAB_FILES);
        CreateButton(L"Threads", ID_TAB_THREADS);
        CreateButton(L"Benchmark", ID_TAB_BENCH);
        CreateButton(L"Run Benchmark", ID_BENCH);
        CreateButton(L"Link file types", ID_ASSOC);
        CreateButton(L"Contents", ID_TAB_CONTENTS);
        CreateButton(L"Select all", ID_CSELECT);
        CreateButton(L"Extract selected", ID_EXTRACT);
        DragAcceptFiles(hwnd, TRUE);
        Refresh();
        return 0;
    case WM_SIZE:
        Layout(LOWORD(lParam), HIWORD(lParam));
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO* limits = reinterpret_cast<MINMAXINFO*>(lParam);
        limits->ptMinTrackSize = {S(860), S(660)};
        return 0;
    }
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case ID_ADD_FILES:  PickItems(false); break;
        case ID_ADD_FOLDER: PickItems(true); break;
        case ID_REMOVE:     RemoveSelected(); break;
        case ID_CLEAR:
            if (!running) { batch.clear(); items.clear(); scroll = 0; anchor = hover = -1; message = L"List cleared."; }
            break;
        case ID_FEWER:      if (!running && threadCount > 1) threadCount--; break;
        case ID_MORE:       if (!running && threadCount < MAX_THREADS) threadCount++; break;
        case ID_COMPRESS:   StartBatch(true); break;
        case ID_DECOMPRESS: StartBatch(false); break;
        case ID_BENCH:      StartBench(); break;
        case ID_EXTRACT:    StartExtract(); break;
        case ID_CSELECT: {
            size_t n = 0;
            for (size_t i = 0; i < contentsChosen.size(); i++) n += contentsChosen[i] ? 1 : 0;
            bool value = n < contentsChosen.size();
            for (size_t i = 0; i < contentsChosen.size(); i++) contentsChosen[i] = value;
            break;
        }
        case ID_ASSOC: {
            bool enable = !IsAssociated();
            bool ok = SetAssociation(enable);
            message = !ok ? L"Could not change file types."
                    : enable ? L"Linked. Double-click a .alifz or .alifp file to open it here."
                             : L"File types unlinked.";
            break;
        }
        case ID_TAB_FILES:
        case ID_TAB_THREADS:
        case ID_TAB_BENCH:
        case ID_TAB_CONTENTS:
            tab = LOWORD(wParam);
            for (int id = ID_TAB_FILES; id <= ID_TAB_CONTENTS; id++)
                InvalidateRect(GetDlgItem(hwnd, id), nullptr, FALSE);
            break;
        }
        SetFocus(hwnd);                 // so the keyboard keeps working
        Refresh();
        return 0;
    case WM_DROPFILES: {
        HDROP drop = reinterpret_cast<HDROP>(wParam);
        UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < count; i++) {
            std::vector<wchar_t> path(DragQueryFileW(drop, i, nullptr, 0) + 1);
            DragQueryFileW(drop, i, path.data(), static_cast<UINT>(path.size()));
            AddItem(path.data());
        }
        DragFinish(drop);
        Refresh();
        return 0;
    }
    case WM_LBUTTONDOWN:
        if (tab == ID_TAB_FILES) Click(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        else if (tab == ID_TAB_THREADS) viewed++;
        else if (tab == ID_TAB_CONTENTS) ContentsClick(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        Refresh();
        return 0;
    case WM_LBUTTONDBLCLK: {
        int index = ItemAt(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        RECT r;
        GetClientRect(hwnd, &r);
        int part = ControlAt(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        if (part) {                       // a fast second click on - or +
            ChooseThreads(*items[index], part);
            Refresh();
        } else if (index >= 0 && GET_X_LPARAM(lParam) >= S(62) && GET_X_LPARAM(lParam) < r.right - S(60)) {
            ShowInFolder(items[index]->path);
        }
        return 0;
    }
    case WM_RBUTTONUP:
        ContextMenu(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        Refresh();
        return 0;
    case WM_MOUSEMOVE: {
        int index = ItemAt(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        RECT r;
        GetClientRect(hwnd, &r);
        bool cross = index >= 0 && GET_X_LPARAM(lParam) >= r.right - S(60);
        if (index != hover || cross != overCross) {
            hover = index;
            overCross = cross;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        TRACKMOUSEEVENT track = {sizeof(track), TME_LEAVE, hwnd, 0};
        TrackMouseEvent(&track);
        return 0;
    }
    case WM_MOUSELEAVE:
        hover = -1;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_KEYDOWN:
        KeyDown(wParam);
        Refresh();
        return 0;
    case WM_MOUSEWHEEL:
        if (tab == ID_TAB_CONTENTS) contentScroll += GET_WHEEL_DELTA_WPARAM(wParam) > 0 ? -3 : 3;
        else scroll += GET_WHEEL_DELTA_WPARAM(wParam) > 0 ? -1 : 1;
        hover = -1;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_TIMER:
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_BATCH_DONE:
        FinishBatch();
        return 0;
    case WM_EXTRACT_DONE:
        FinishExtract();
        return 0;
    case WM_BENCH_UPDATE:
        if (wParam == 1) FinishBench();
        InvalidateRect(hwnd, nullptr, FALSE);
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
    type.style = CS_DBLCLKS;
    type.lpfnWndProc = WindowProc;
    type.hInstance = instance;
    type.hCursor = LoadCursor(nullptr, IDC_ARROW);
    type.hbrBackground = backBrush;
    type.lpszClassName = L"AlifCompressor";
    type.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    RegisterClassW(&type);

    HWND created = CreateWindowW(type.lpszClassName, TITLE,
                                 WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                                 CW_USEDEFAULT, CW_USEDEFAULT, S(960), S(760),
                                 nullptr, nullptr, instance, nullptr);
    if (!created) return 1;
    BOOL dark = TRUE;
    DwmSetWindowAttribute(created, 20, &dark, sizeof(dark));   // dark title bar
    ShowWindow(created, show);

    int argc = 0;                                  // files given on the command line
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        for (int i = 1; i < argc; i++) AddItem(argv[i]);
        LocalFree(argv);
        if (argc > 1) Refresh();
    }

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