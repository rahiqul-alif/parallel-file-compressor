#include <windows.h>
#include <compressapi.h>
#include <cstring>
#include <string>
#include <vector>

#include "archive.h"
#include "compressor.h"
#include "format.h"
#include "image.h"
#include "io.h"
#include "pipeline.h"

namespace {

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
    const ImageInfo* image = nullptr;
    uint64_t         position = 0;
    CompressStage(FileSource& source, HANDLE out, uint64_t total, Stats& stats)
        : source_(source), out_(out), remaining_(total), stats_(stats) {}

    bool Read(Job& job) override {
        DWORD size = BlockSizeFor(remaining_);
        if (!source_.Read(job.input.data(), size)) return false;
        job.header = {};
        job.header.originalSize = size;
        job.position = position;
        position += size;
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
        if (image) FilterBlock(job.input.data(), size, job.position, *image, false);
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
        if (stats_.progress) stats_.progress->done += job.header.originalSize;
        return true;
    }

private:
    FileSource& source_;
    HANDLE      out_;
    uint64_t    remaining_;
    Stats&      stats_;
};

class DecompressStage : public Stage {
public:
    const ImageInfo* image = nullptr;
    uint64_t         position = 0;
    DecompressStage(HANDLE in, FileSink& sink, uint64_t total, Stats& stats)
        : in_(in), sink_(sink), remaining_(total), stats_(stats) {}

    bool Read(Job& job) override {
        BlockHeader& h = job.header;
        if (!ReadExact(in_, &h, sizeof(h))) return false;
        bool sane = h.originalSize == BlockSizeFor(remaining_) &&
                    h.storedSize > 0 && h.storedSize <= h.originalSize &&
                    (h.type == BLOCK_COMPRESSED ||
                     (h.type == BLOCK_STORED && h.storedSize == h.originalSize));
        if (!sane) return Invalid("Corrupted block header");
        remaining_ -= h.originalSize;
        job.position = position;
        position += h.originalSize;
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
        uint8_t* data = job.useOutput ? job.output.data() : job.input.data();
        if (image) FilterBlock(data, h.originalSize, job.position, *image, true);
        if (Crc32(data, h.originalSize) != h.crc)
            return Invalid("Checksum mismatch: file is corrupted");
        return true;
    }

    bool Write(Job& job) override {
        const uint8_t* data = job.useOutput ? job.output.data() : job.input.data();
        if (!sink_.Write(data, job.header.originalSize)) return false;
        stats_.outputBytes += job.header.originalSize;
        if (stats_.progress) stats_.progress->done += job.header.originalSize;
        return true;
    }

private:
    HANDLE    in_;
    FileSink& sink_;
    uint64_t  remaining_;
    Stats&    stats_;
};

void CountEntries(const std::vector<Entry>& entries, Stats& stats) {
    for (const Entry& entry : entries) {
        if (entry.isFolder) stats.folders++;
        else stats.files++;
    }
}

bool Pack(const std::wstring& input, const std::wstring& output, unsigned threads, Stats& stats) {
    // Scan first, so the new archive is never included in itself
    uint32_t kind = ARCHIVE_FILE;
    std::vector<Entry> entries;
    uint64_t total = 0;
    if (!ScanInput(input, kind, entries, total)) return false;
    CountEntries(entries, stats);
    stats.inputBytes = total;
    if (stats.progress) stats.progress->total = total;

    ImageInfo image = {};
    bool isImage = IsImageOutput(output);
    if (isImage && (kind != ARCHIVE_FILE || !LoadBmpInfo(input, total, image)))
        return Invalid("Only uncompressed 24-bit or 32-bit BMP files can be saved as .alifp");

    // CREATE_NEW never overwrites an existing file
    HANDLE out = CreateFileW(output.c_str(), GENERIC_WRITE, 0, nullptr,
                             CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE)
        return FailPath("Cannot create archive (does it already exist?)", output);

    FileHeader header = {};
    memcpy(header.magic, ALIFZ_MAGIC, 4);
    header.version      = ALIFZ_VERSION;
    header.blockSize    = ALIFZ_BLOCK_SIZE;
    header.kind         = isImage ? ARCHIVE_IMAGE : kind;
    header.originalSize = total;

    uint64_t tableSize = 0;
    bool ok = WriteExact(out, &header, sizeof(header)) && WriteTable(out, entries, tableSize);
    if (ok && isImage) {
        ok = WriteExact(out, &image, sizeof(image));
        tableSize += sizeof(image);
    }
    if (ok) {
        stats.outputBytes = sizeof(header) + tableSize;
        FileSource source(input, kind, entries);
        CompressStage stage(source, out, total, stats);
        if (isImage) stage.image = &image;
        ok = RunPipeline(stage, BlockCount(total), threads, stats.progress);
    }
    CloseHandle(out);
    if (!ok) DeleteFileW(output.c_str());   // do not leave a broken archive
    return ok;
}

bool UnpackFrom(HANDLE in, const std::wstring& output, unsigned threads, Stats& stats) {
    FileHeader header = {};
    if (stats.inputBytes < sizeof(header) || !ReadExact(in, &header, sizeof(header)))
        return Invalid("Not a .alifz file");
    if (memcmp(header.magic, ALIFZ_MAGIC, 4) != 0) return Invalid("Not a .alifz file");
    if (header.version != ALIFZ_VERSION) return Invalid("Unsupported .alifz version");
    if (header.blockSize != ALIFZ_BLOCK_SIZE || header.kind > ARCHIVE_IMAGE)
        return Invalid("Corrupted header");

    std::vector<Entry> entries;
    if (!ReadTable(in, header, entries)) return false;
    ImageInfo image = {};
    if (header.kind == ARCHIVE_IMAGE &&
        (!ReadExact(in, &image, sizeof(image)) || !ValidImage(image, header.originalSize)))
        return Invalid("Corrupted image information");
    CountEntries(entries, stats);

    if (stats.progress) stats.progress->total = header.originalSize;
    FileSink sink(output, header.kind, entries);
    DecompressStage stage(in, sink, header.originalSize, stats);
    if (header.kind == ARCHIVE_IMAGE) stage.image = &image;
    bool ok = sink.Begin() &&
              RunPipeline(stage, BlockCount(header.originalSize), threads, stats.progress) &&
              sink.Finish();
    if (!ok) sink.Discard();
    return ok;
}

bool Unpack(const std::wstring& input, const std::wstring& output, unsigned threads, Stats& stats) {
    HANDLE in = CreateFileW(input.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                            OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (in == INVALID_HANDLE_VALUE) return FailPath("Cannot open archive", input);
    LARGE_INTEGER size;
    bool ok = GetFileSizeEx(in, &size) != 0;
    if (!ok) {
        Fail("GetFileSizeEx failed");
    } else {
        stats.inputBytes = static_cast<uint64_t>(size.QuadPart);
        ok = UnpackFrom(in, output, threads, stats);
    }
    CloseHandle(in);
    return ok;
}

}  // namespace

unsigned DefaultThreads() {
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    unsigned count = info.dwNumberOfProcessors;
    return count > MAX_THREADS ? MAX_THREADS : count;
}

bool PackPath(const wchar_t* inputPath, const wchar_t* outputPath,
              unsigned threads, Stats& stats) {
    double start = Now();
    bool ok = Pack(LongPath(inputPath), LongPath(outputPath), threads, stats);
    stats.seconds = Now() - start;
    return ok;
}

bool UnpackPath(const wchar_t* inputPath, const wchar_t* outputPath,
                unsigned threads, Stats& stats) {
    double start = Now();
    bool ok = Unpack(LongPath(inputPath), LongPath(outputPath), threads, stats);
    stats.seconds = Now() - start;
    return ok;
}