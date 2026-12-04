#pragma once
#include <cstdint>

struct Stats {
    uint64_t inputBytes  = 0;
    uint64_t outputBytes = 0;
    double   seconds     = 0.0;
};

bool CompressFile(const wchar_t* inputPath, const wchar_t* outputPath, Stats& stats);
bool DecompressFile(const wchar_t* inputPath, const wchar_t* outputPath, Stats& stats);