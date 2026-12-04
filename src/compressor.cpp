#include <windows.h>
#include <compressapi.h>
#include <cstdio>
#include <cstring>

#include "compressor.h"
#include "format.h"
#include "pipeline.h"

namespace {

bool Fail(const char* what) {
    fprintf(stderr, "ERROR: %s (Windows code %lu)\n", what, GetLastError());
    return false;
}

bool Invalid(const char* what) {
    fprintf(stderr, "ERROR: %s\n", what);
    return false;
}

struct CrcTable {
    uint32_t value[256];
    CrcTable() {
        for (uint32_t n = 0; n < 256; n++) {
            uint32_t c = n;
            for (int bit = 0; bit < 8; bit++)
                c = (c & 1u) ? (c >> 1) ^ 0xEDB88320u : c >> 1;
            value[n] = c;
        }
    }
};
const CrcTable crcTable;

uint32_t Crc32(const uint8_t* data, size_t size) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; i++)
        crc = (crc >> 8) ^ crcTable.value[(crc ^ data[i]) & 0xFFu];
    return ~crc;
}

bool ReadExact(HANDLE file, void* buffer, DWORD size) {
    uint8_t* p = static_cast<uint8_t*>(buffer);
    while (size > 0) {
        DWORD done = 0;
        if (!ReadFile(file, p, size, &done, nullptr)) return Fail("ReadFile failed");
        if (done == 0) return Invalid("Unexpected end of file");
        p += done;
        size -= done;
    }
    return true;
}

bool WriteExact(HANDLE file, const void* buffer, DWORD size) {
    const uint8_t* p = static_cast<const uint8_t*>(buffer);
    while (size > 0) {
        DWORD done = 0;
        if (!WriteFile(file, p, size, &done, nullptr) || done == 0)
            return Fail("WriteFile failed");
        p += done;
        size -= done;
    }
    return true;
}

double Now() {
    LARGE_INTEGER count, frequency;
    QueryPerformanceCounter(&count);
    QueryPerformanceFrequency(&frequency);
    return static_cast<double>(count.QuadPart) / static_cast<double>(frequency.QuadPart);
}

DWORD BlockSizeFor(uint64_t remaining) {
    return remaining < ALIFZ_BLOCK_SIZE ? static_cast<DWORD>(remaining) : ALIFZ_BLOCK_SIZE;
}

uint64_t BlockCount(uint64_t bytes) {
    return bytes / ALIFZ_BLOCK_SIZE + (bytes % ALIFZ_BLOCK_SIZE ? 1 : 0);
}

class CompressStage : public Stage {
public:
    CompressStage(HANDLE in, HANDLE out, uint64_t total, Stats& stats)
        : in_(in), out_(out), remaining_(total), stats_(stats) {}

    bool Read(Job& job) override {
        DWORD size = BlockSizeFor(remaining_);
        if (!ReadExact(in_, job.input.data(), size)) return false;
        job.header = {};
        job.header.originalSize = size;
        remaining_ -= size;
        return true;
    }

    void* OpenCodec() override {
        COMPRESSOR_HANDLE codec = nullptr;
        if (!CreateCompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &codec)) {
            Fail("CreateCompressor failed");
            return nullptr;
        }
        return codec;
    }

    void CloseCodec(void* codec) override {
        CloseCompressor(static_cast<COMPRESSOR_HANDLE>(codec));
    }

    bool Process(Job& job, void* codec) override {
        DWORD size = job.header.originalSize;
        job.header.crc = Crc32(job.input.data(), size);
        job.header.storedSize = size;
        job.header.type = BLOCK_STORED;
        job.useOutput = false;

        SIZE_T packed = 0;
        if (Compress(static_cast<COMPRESSOR_HANDLE>(codec), job.input.data(), size,
                     job.output.data(), size, &packed)) {
            if (packed < size) {
                job.header.storedSize = static_cast<uint32_t>(packed);
                job.header.type = BLOCK_COMPRESSED;
                job.useOutput = true;
            }
        } else if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
            return Fail("Compress failed");
        }
        return true;
    }

    bool Write(Job& job) override {
        const uint8_t* data = job.useOutput ? job.output.data() : job.input.data();
        if (!WriteExact(out_, &job.header, sizeof(job.header))) return false;
        if (!WriteExact(out_, data, job.header.storedSize)) return false;
        stats_.outputBytes += sizeof(job.header) + job.header.storedSize;
        return true;
    }

private:
    HANDLE   in_;
    HANDLE   out_;
    uint64_t remaining_;
    Stats&   stats_;
};

class DecompressStage : public Stage {
public:
    DecompressStage(HANDLE in, HANDLE out, uint64_t total, Stats& stats)
        : in_(in), out_(out), remaining_(total), stats_(stats) {}

    bool Read(Job& job) override {
        BlockHeader& h = job.header;
        if (!ReadExact(in_, &h, sizeof(h))) return false;
        bool sane = h.originalSize == BlockSizeFor(remaining_) &&
                    h.storedSize > 0 && h.storedSize <= h.originalSize &&
                    (h.type == BLOCK_COMPRESSED ||
                     (h.type == BLOCK_STORED && h.storedSize == h.originalSize));
        if (!sane) return Invalid("Corrupted block header");
        remaining_ -= h.originalSize;
        return ReadExact(in_, job.input.data(), h.storedSize);
    }

    void* OpenCodec() override {
        DECOMPRESSOR_HANDLE codec = nullptr;
        if (!CreateDecompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &codec)) {
            Fail("CreateDecompressor failed");
            return nullptr;
        }
        return codec;
    }

    void CloseCodec(void* codec) override {
        CloseDecompressor(static_cast<DECOMPRESSOR_HANDLE>(codec));
    }

    bool Process(Job& job, void* codec) override {
        const BlockHeader& h = job.header;
        job.useOutput = h.type == BLOCK_COMPRESSED;
        if (job.useOutput) {
            SIZE_T size = 0;
            if (!Decompress(static_cast<DECOMPRESSOR_HANDLE>(codec), job.input.data(),
                            h.storedSize, job.output.data(), h.originalSize, &size))
                return Fail("Decompress failed");
            if (size != h.originalSize) return Invalid("Wrong block size");
        }
        const uint8_t* data = job.useOutput ? job.output.data() : job.input.data();
        if (Crc32(data, h.originalSize) != h.crc)
            return Invalid("Checksum mismatch: file is corrupted");
        return true;
    }

    bool Write(Job& job) override {
        const uint8_t* data = job.useOutput ? job.output.data() : job.input.data();
        if (!WriteExact(out_, data, job.header.originalSize)) return false;
        stats_.outputBytes += job.header.originalSize;
        return true;
    }

private:
    HANDLE   in_;
    HANDLE   out_;
    uint64_t remaining_;
    Stats&   stats_;
};

bool CompressStream(HANDLE in, HANDLE out, unsigned threads, Stats& stats) {
    FileHeader header = {};
    memcpy(header.magic, ALIFZ_MAGIC, 4);
    header.version      = ALIFZ_VERSION;
    header.blockSize    = ALIFZ_BLOCK_SIZE;
    header.originalSize = stats.inputBytes;
    if (!WriteExact(out, &header, sizeof(header))) return false;
    stats.outputBytes = sizeof(header);

    CompressStage stage(in, out, header.originalSize, stats);
    return RunPipeline(stage, BlockCount(header.originalSize), threads);
}

bool DecompressStream(HANDLE in, HANDLE out, unsigned threads, Stats& stats) {
    FileHeader header = {};
    if (stats.inputBytes < sizeof(header) || !ReadExact(in, &header, sizeof(header)))
        return Invalid("Not a .alifz file");
    if (memcmp(header.magic, ALIFZ_MAGIC, 4) != 0) return Invalid("Not a .alifz file");
    if (header.version != ALIFZ_VERSION) return Invalid("Unsupported .alifz version");
    if (header.blockSize != ALIFZ_BLOCK_SIZE) return Invalid("Corrupted header");

    DecompressStage stage(in, out, header.originalSize, stats);
    return RunPipeline(stage, BlockCount(header.originalSize), threads);
}

bool Run(const wchar_t* inputPath, const wchar_t* outputPath, unsigned threads,
         Stats& stats, bool compress) {
    double start = Now();

    HANDLE in = CreateFileW(inputPath, GENERIC_READ, FILE_SHARE_READ, nullptr,
                            OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (in == INVALID_HANDLE_VALUE) return Fail("Cannot open input file");

    LARGE_INTEGER size;
    if (!GetFileSizeEx(in, &size)) {
        Fail("GetFileSizeEx failed");
        CloseHandle(in);
        return false;
    }
    stats.inputBytes = static_cast<uint64_t>(size.QuadPart);

    // CREATE_NEW never overwrites an existing file
    HANDLE out = CreateFileW(outputPath, GENERIC_WRITE, 0, nullptr,
                             CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) {
        Fail("Cannot create output file (does it already exist?)");
        CloseHandle(in);
        return false;
    }

    bool ok = compress ? CompressStream(in, out, threads, stats)
                       : DecompressStream(in, out, threads, stats);

    CloseHandle(in);
    CloseHandle(out);
    if (!ok) DeleteFileW(outputPath);   // do not leave a broken file

    stats.seconds = Now() - start;
    return ok;
}

}  // namespace

unsigned DefaultThreads() {
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    unsigned count = info.dwNumberOfProcessors;
    return count > MAX_THREADS ? MAX_THREADS : count;
}

bool CompressFile(const wchar_t* inputPath, const wchar_t* outputPath,
                  unsigned threads, Stats& stats) {
    return Run(inputPath, outputPath, threads, stats, true);
}

bool DecompressFile(const wchar_t* inputPath, const wchar_t* outputPath,
                    unsigned threads, Stats& stats) {
    return Run(inputPath, outputPath, threads, stats, false);
}