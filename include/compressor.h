#pragma once
#include <atomic>
#include <cstdint>
#include <string>

const unsigned MAX_THREADS = 32;

// Updated by the writer thread, read by the GUI
struct Progress {
    std::atomic<uint64_t> done{0};
    std::atomic<uint64_t> total{0};
};

struct Stats {
    uint64_t  inputBytes  = 0;
    uint64_t  outputBytes = 0;
    uint64_t  files       = 0;
    uint64_t  folders     = 0;
    double    seconds     = 0.0;
    Progress* progress    = nullptr;     // optional
};

unsigned DefaultThreads();   // number of logical processors

// Text of the most recent error
std::string RecentError();

// input can be a file or a folder
bool PackPath(const wchar_t* inputPath, const wchar_t* outputPath,
              unsigned threads, Stats& stats);
bool UnpackPath(const wchar_t* inputPath, const wchar_t* outputPath,
                unsigned threads, Stats& stats);