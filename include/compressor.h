#pragma once
#include <cstdint>

const unsigned MAX_THREADS = 32;

struct Stats {
    uint64_t inputBytes  = 0;
    uint64_t outputBytes = 0;
    uint64_t files       = 0;
    uint64_t folders     = 0;
    double   seconds     = 0.0;
};

unsigned DefaultThreads();   // number of logical processors

// input can be a file or a folder
bool PackPath(const wchar_t* inputPath, const wchar_t* outputPath,
              unsigned threads, Stats& stats);
bool UnpackPath(const wchar_t* inputPath, const wchar_t* outputPath,
                unsigned threads, Stats& stats);