#pragma once
#include <atomic>
#include <cstdint>
#include <string>

const unsigned MAX_THREADS = 32;
const unsigned MAP_BLOCKS  = 4096;       // blocks remembered for the block map

// What one worker thread has done
struct WorkerStat {
    std::atomic<uint32_t> id;            // Windows thread ID
    std::atomic<uint64_t> blocks;
    std::atomic<uint64_t> bytes;
    std::atomic<uint64_t> micros;        // time spent working
    std::atomic<uint64_t> current;       // block number + 1, or 0 if idle
};

// Updated by the engine threads, read by the GUI
struct Progress {
    std::atomic<uint64_t> done;
    std::atomic<uint64_t> total;
    std::atomic<unsigned> workerCount;
    WorkerStat            workers[MAX_THREADS];
    std::atomic<uint8_t>  owner[MAP_BLOCKS];    // worker + 1, or 0 if pending

    Progress() { Reset(); }
    void Reset() {
        done = 0;
        total = 0;
        workerCount = 0;
        for (WorkerStat& w : workers) {
            w.id = 0;
            w.blocks = 0;
            w.bytes = 0;
            w.micros = 0;
            w.current = 0;
        }
        for (auto& block : owner) block = static_cast<uint8_t>(0);
    }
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