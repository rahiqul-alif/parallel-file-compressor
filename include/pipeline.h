#pragma once
#include <cstdint>
#include <vector>

#include "compressor.h"
#include "format.h"

// One block of work moving through the pipeline
struct Job {
    BlockHeader          header = {};
    uint64_t             position = 0;        // where the block starts in the data
    std::vector<uint8_t> input;
    std::vector<uint8_t> output;
    bool                 useOutput = false;   // which buffer holds the result
};

// Compression and decompression each provide these steps
class Stage {
public:
    virtual ~Stage() = default;
    virtual bool  Read(Job& job) = 0;                   // reader thread
    virtual void* OpenCodec() = 0;                      // once per worker
    virtual void  CloseCodec(void* codec) = 0;
    virtual bool  Process(Job& job, void* codec) = 0;   // worker threads
    virtual bool  Write(Job& job) = 0;                  // writer thread
};

bool RunPipeline(Stage& stage, uint64_t blockCount, unsigned workers,
                 Progress* trace = nullptr);