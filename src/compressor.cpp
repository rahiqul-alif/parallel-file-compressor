#include <windows.h>
#include <compressapi.h>
#include <cstdio>
#include <cstring>
#include <vector>

#include "compressor.h"
#include "format.h"

namespace {

bool Fail(const char* what) {
    fprintf(stderr, "ERROR: %s (Windows code %lu)\n", what, GetLastError());
    return false;
}

bool Invalid(const char* what) {
    fprintf(stderr, "ERROR: %s\n", what);
    return false;
}

uint32_t Crc32(const uint8_t* data, size_t size) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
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

bool CompressStream(HANDLE in, HANDLE out, uint64_t total, Stats& stats) {
    COMPRESSOR_HANDLE compressor = nullptr;
    if (!CreateCompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &compressor))
        return Fail("CreateCompressor failed");

    FileHeader header = {};
    memcpy(header.magic, ALIFZ_MAGIC, 4);
    header.version      = ALIFZ_VERSION;
    header.blockSize    = ALIFZ_BLOCK_SIZE;
    header.originalSize = total;

    bool ok = WriteExact(out, &header, sizeof(header));
    stats.outputBytes = sizeof(header);

    std::vector<uint8_t> input(ALIFZ_BLOCK_SIZE), packed(ALIFZ_BLOCK_SIZE);
    uint64_t remaining = total;

    while (ok && remaining > 0) {
        DWORD size = remaining < ALIFZ_BLOCK_SIZE ? static_cast<DWORD>(remaining) : ALIFZ_BLOCK_SIZE;
        if (!ReadExact(in, input.data(), size)) { ok = false; break; }

        SIZE_T packedSize = 0;
        BlockHeader block = {};
        block.originalSize = size;
        block.crc = Crc32(input.data(), size);

        const uint8_t* data = input.data();
        block.storedSize = size;
        block.type = BLOCK_STORED;

        if (Compress(compressor, input.data(), size, packed.data(), size, &packedSize)) {
            if (packedSize < size) {
                data = packed.data();
                block.storedSize = static_cast<uint32_t>(packedSize);
                block.type = BLOCK_COMPRESSED;
            }
        } else if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
            ok = Fail("Compress failed");
            break;
        }

        ok = WriteExact(out, &block, sizeof(block)) && WriteExact(out, data, block.storedSize);
        stats.outputBytes += sizeof(block) + block.storedSize;
        remaining -= size;
    }

    CloseCompressor(compressor);
    return ok;
}

bool DecompressStream(HANDLE in, HANDLE out, uint64_t archiveSize, Stats& stats) {
    FileHeader header = {};
    if (archiveSize < sizeof(header) || !ReadExact(in, &header, sizeof(header)))
        return Invalid("Not a .alifz file");
    if (memcmp(header.magic, ALIFZ_MAGIC, 4) != 0) return Invalid("Not a .alifz file");
    if (header.version != ALIFZ_VERSION) return Invalid("Unsupported .alifz version");
    if (header.blockSize != ALIFZ_BLOCK_SIZE) return Invalid("Corrupted header");

    DECOMPRESSOR_HANDLE decompressor = nullptr;
    if (!CreateDecompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &decompressor))
        return Fail("CreateDecompressor failed");

    std::vector<uint8_t> packed(ALIFZ_BLOCK_SIZE), output(ALIFZ_BLOCK_SIZE);
    uint64_t remaining = header.originalSize;
    bool ok = true;

    while (ok && remaining > 0) {
        BlockHeader block = {};
        if (!ReadExact(in, &block, sizeof(block))) { ok = false; break; }

        bool sane = block.originalSize > 0 && block.originalSize <= ALIFZ_BLOCK_SIZE &&
                    block.originalSize <= remaining && block.storedSize > 0 &&
                    block.storedSize <= block.originalSize &&
                    (block.type == BLOCK_COMPRESSED ||
                     (block.type == BLOCK_STORED && block.storedSize == block.originalSize));
        if (!sane) { ok = Invalid("Corrupted block header"); break; }
        if (!ReadExact(in, packed.data(), block.storedSize)) { ok = false; break; }

        const uint8_t* data = packed.data();
        if (block.type == BLOCK_COMPRESSED) {
            SIZE_T size = 0;
            if (!Decompress(decompressor, packed.data(), block.storedSize,
                            output.data(), block.originalSize, &size)) {
                ok = Fail("Decompress failed");
                break;
            }
            if (size != block.originalSize) { ok = Invalid("Wrong block size"); break; }
            data = output.data();
        }

        if (Crc32(data, block.originalSize) != block.crc) {
            ok = Invalid("Checksum mismatch: file is corrupted");
            break;
        }
        ok = WriteExact(out, data, block.originalSize);
        stats.outputBytes += block.originalSize;
        remaining -= block.originalSize;
    }

    CloseDecompressor(decompressor);
    return ok;
}

bool Run(const wchar_t* inputPath, const wchar_t* outputPath, Stats& stats, bool compress) {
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

    bool ok = compress ? CompressStream(in, out, stats.inputBytes, stats)
                       : DecompressStream(in, out, stats.inputBytes, stats);

    CloseHandle(in);
    CloseHandle(out);
    if (!ok) DeleteFileW(outputPath);   // do not leave a broken file

    stats.seconds = Now() - start;
    return ok;
}

}  // namespace

bool CompressFile(const wchar_t* inputPath, const wchar_t* outputPath, Stats& stats) {
    return Run(inputPath, outputPath, stats, true);
}

bool DecompressFile(const wchar_t* inputPath, const wchar_t* outputPath, Stats& stats) {
    return Run(inputPath, outputPath, stats, false);
}