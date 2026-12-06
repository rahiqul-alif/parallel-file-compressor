#include <windows.h>
#include <cstdio>
#include <cwchar>
#include <string>
#include <vector>

#include "compressor.h"
#include "extract.h"

static int Usage() {
    printf("Usage:\n");
    printf("  alifz c <file or folder> <output.alifz> [-t N]   compress\n");
    printf("  alifz d <input.alifz> <new file or folder> [-t N]   decompress\n");
    printf("  alifz l <archive>   list what is inside\n");
    printf("  alifz x <archive> <new folder> [-t N] <path>...   extract chosen files or folders\n");
    printf("  N = worker threads, 1 to %u\n", MAX_THREADS);
    return 2;
}

static bool ParseThreads(const wchar_t* text, unsigned& threads) {
    wchar_t* end = nullptr;
    unsigned long value = wcstoul(text, &end, 10);
    if (*text == L'\0' || *end != L'\0' || value < 1 || value > MAX_THREADS) return false;
    threads = static_cast<unsigned>(value);
    return true;
}

static std::string Utf8(const std::wstring& text) {
    int length = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (length <= 1) return "";
    std::string out(static_cast<size_t>(length) - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, &out[0], length, nullptr, nullptr);
    return out;
}

static int List(const wchar_t* archive) {
    std::vector<Entry> entries;
    uint32_t kind = 0;
    if (!ListArchive(archive, entries, kind)) return 1;
    for (const Entry& entry : entries)
        printf("%c\t%llu\t%s\n", entry.isFolder ? 'D' : 'F',
               static_cast<unsigned long long>(entry.size), Utf8(entry.path).c_str());
    return 0;
}

static int ExtractCommand(int argc, wchar_t* argv[]) {
    if (argc < 5) return Usage();
    unsigned threads = DefaultThreads();
    int first = 4;
    if (wcscmp(argv[4], L"-t") == 0) {
        if (argc < 7 || !ParseThreads(argv[5], threads)) return Usage();
        first = 6;
    }
    std::vector<std::wstring> paths(argv + first, argv + argc);

    std::vector<Entry> entries;
    uint32_t kind = 0;
    if (!ListArchive(argv[2], entries, kind)) return 1;
    std::vector<bool> chosen;
    if (!SelectPaths(entries, paths, chosen)) return 1;

    Stats stats;
    if (!ExtractEntries(argv[2], argv[3], chosen, threads, stats)) return 1;
    printf("EXTRACT OK\n");
    printf("Threads: %u\n", threads);
    printf("Files  : %llu\n", static_cast<unsigned long long>(stats.files));
    printf("Folders: %llu\n", static_cast<unsigned long long>(stats.folders));
    printf("Output : %llu bytes\n", static_cast<unsigned long long>(stats.outputBytes));
    printf("Time   : %.3f seconds\n", stats.seconds);
    return 0;
}

int wmain(int argc, wchar_t* argv[]) {
    if (argc >= 2 && wcscmp(argv[1], L"l") == 0) return argc == 3 ? List(argv[2]) : Usage();
    if (argc >= 2 && wcscmp(argv[1], L"x") == 0) return ExtractCommand(argc, argv);

    if (argc != 4 && argc != 6) return Usage();
    if (wcscmp(argv[1], L"c") != 0 && wcscmp(argv[1], L"d") != 0) return Usage();

    unsigned threads = DefaultThreads();
    if (argc == 6) {
        if (wcscmp(argv[4], L"-t") != 0 || !ParseThreads(argv[5], threads)) return Usage();
    }

    bool compress = wcscmp(argv[1], L"c") == 0;
    Stats stats;
    bool ok = compress ? PackPath(argv[2], argv[3], threads, stats)
                       : UnpackPath(argv[2], argv[3], threads, stats);
    if (!ok) return 1;

    printf("%s OK\n", compress ? "COMPRESS" : "DECOMPRESS");
    printf("Threads: %u\n", threads);
    printf("Files  : %llu\n", static_cast<unsigned long long>(stats.files));
    printf("Folders: %llu\n", static_cast<unsigned long long>(stats.folders));
    printf("Input  : %llu bytes\n", static_cast<unsigned long long>(stats.inputBytes));
    printf("Output : %llu bytes\n", static_cast<unsigned long long>(stats.outputBytes));
    printf("Time   : %.3f seconds\n", stats.seconds);
    return 0;
}