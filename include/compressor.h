#pragma once
#include <cstdint>

const unsigned MAX_THREADS = 32;

struct Stats {
    uint64_t inputBytes  = 0;
    uint64_t outputBytes = 0;
    double   seconds     = 0.0;
};

unsigned DefaultThreads();   // number of logical processors

bool CompressFile(const wchar_t* inputPath, const wchar_t* outputPath,
                  unsigned threads, Stats& stats);
bool DecompressFile(const wchar_t* inputPath, const wchar_t* outputPath,
                    unsigned threads, Stats& stats);