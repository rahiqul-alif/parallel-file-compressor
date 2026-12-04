#include <cstdio>
#include <cwchar>

#include "compressor.h"

int wmain(int argc, wchar_t* argv[]) {
    if (argc != 4 || (wcscmp(argv[1], L"c") != 0 && wcscmp(argv[1], L"d") != 0)) {
        printf("Usage:\n");
        printf("  alifz c <input file> <output.alifz>   compress\n");
        printf("  alifz d <input.alifz> <output file>   decompress\n");
        return 2;
    }

    bool compress = wcscmp(argv[1], L"c") == 0;
    Stats stats;
    bool ok = compress ? CompressFile(argv[2], argv[3], stats)
                       : DecompressFile(argv[2], argv[3], stats);
    if (!ok) return 1;

    printf("%s OK\n", compress ? "COMPRESS" : "DECOMPRESS");
    printf("Input  : %llu bytes\n", static_cast<unsigned long long>(stats.inputBytes));
    printf("Output : %llu bytes\n", static_cast<unsigned long long>(stats.outputBytes));
    printf("Time   : %.3f seconds\n", stats.seconds);
    return 0;
}