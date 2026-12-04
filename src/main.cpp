#include <cstdio>
#include <cwchar>

#include "compressor.h"

static int Usage() {
    printf("Usage:\n");
    printf("  alifz c <file or folder> <output.alifz> [-t N]   compress\n");
    printf("  alifz d <input.alifz> <new file or folder> [-t N]   decompress\n");
    printf("  N = worker threads, 1 to %u\n", MAX_THREADS);
    return 2;
}

int wmain(int argc, wchar_t* argv[]) {
    if (argc != 4 && argc != 6) return Usage();
    if (wcscmp(argv[1], L"c") != 0 && wcscmp(argv[1], L"d") != 0) return Usage();

    unsigned threads = DefaultThreads();
    if (argc == 6) {
        wchar_t* end = nullptr;
        unsigned long value = wcstoul(argv[5], &end, 10);
        if (wcscmp(argv[4], L"-t") != 0 || *end != L'\0' || value < 1 || value > MAX_THREADS)
            return Usage();
        threads = static_cast<unsigned>(value);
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