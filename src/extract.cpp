#include <windows.h>
#include <compressapi.h>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#include "archive.h"
#include "compressor.h"
#include "extract.h"
#include "format.h"
#include "io.h"
#include "pipeline.h"

namespace {

double Now() {
    LARGE_INTEGER count, frequency;
    QueryPerformanceCounter(&count);
    QueryPerformanceFrequency(&frequency);
    return static_cast<double>(count.QuadPart) / static_cast<double>(frequency.QuadPart);
}

uint64_t BlockCount(uint64_t bytes) {
    return bytes / ALIFZ_BLOCK_SIZE + (bytes % ALIFZ_BLOCK_SIZE ? 1 : 0);
}

uint32_t BlockSizeAt(uint64_t index, uint64_t total) {
    uint64_t left = total - index * ALIFZ_BLOCK_SIZE;
    return static_cast<uint32_t>(left < ALIFZ_BLOCK_SIZE ? left : ALIFZ_BLOCK_SIZE);
}

bool SaneBlock(const BlockHeader& h, uint64_t index, uint64_t total) {
    return h.originalSize == BlockSizeAt(index, total) &&
           h.storedSize > 0 && h.storedSize <= h.originalSize &&
           (h.type == BLOCK_COMPRESSED ||
            (h.type == BLOCK_STORED && h.storedSize == h.originalSize));
}

bool Seek(HANDLE file, uint64_t position) {
    LARGE_INTEGER to;
    to.QuadPart = static_cast<LONGLONG>(position);
    return SetFilePointerEx(file, to, nullptr, FILE_BEGIN) != 0 || Fail("SetFilePointerEx failed");
}

struct Opened {
    HANDLE             file = INVALID_HANDLE_VALUE;
    uint64_t           size = 0;
    FileHeader         header = {};
    std::vector<Entry> entries;
    ~Opened() {
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    }
};

bool OpenArchive(const std::wstring& path, Opened& a) {
    a.file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (a.file == INVALID_HANDLE_VALUE) return FailPath("Cannot open archive", path);
    LARGE_INTEGER size;
    if (!GetFileSizeEx(a.file, &size)) return Fail("GetFileSizeEx failed");
    a.size = static_cast<uint64_t>(size.QuadPart);

    FileHeader& h = a.header;
    if (a.size < sizeof(h) || !ReadExact(a.file, &h, sizeof(h))) return Invalid("Not a .alifz file");
    if (memcmp(h.magic, ALIFZ_MAGIC, 4) != 0) return Invalid("Not a .alifz file");
    if (h.version != ALIFZ_VERSION) return Invalid("Unsupported .alifz version");
    if (h.blockSize != ALIFZ_BLOCK_SIZE || h.kind > ARCHIVE_IMAGE) return Invalid("Corrupted header");
    return ReadTable(a.file, h, a.entries);
}

// Walks the block headers only, jumping over the data, and remembers where each block starts
bool ScanBlocks(HANDLE file, uint64_t fileSize, uint64_t total, uint64_t blocks,
                std::vector<uint64_t>& offsets) {
    LARGE_INTEGER zero = {}, now = {};
    if (!SetFilePointerEx(file, zero, &now, FILE_CURRENT)) return Fail("SetFilePointerEx failed");
    uint64_t position = static_cast<uint64_t>(now.QuadPart);
    if (position > fileSize || blocks > (fileSize - position) / (sizeof(BlockHeader) + 1))
        return Invalid("Archive is incomplete");
    offsets.reserve(static_cast<size_t>(blocks));
    for (uint64_t i = 0; i < blocks; i++) {
        BlockHeader h;
        if (!Seek(file, position) || !ReadExact(file, &h, sizeof(h))) return false;
        if (!SaneBlock(h, i, total)) return Invalid("Corrupted block header");
        if (fileSize - position - sizeof(h) < h.storedSize) return Invalid("Archive is incomplete");
        offsets.push_back(position);
        position += sizeof(h) + h.storedSize;
    }
    return true;
}

struct Target {                       // a chosen file that has data in the blocks
    std::wstring path;
    uint64_t     start;               // position inside the joined stream
    uint64_t     end;
    HANDLE       handle = INVALID_HANDLE_VALUE;
};

struct Created {
    std::wstring path;
    bool         isFolder;
};

// Removes everything this run created, unless the run succeeded
struct Cleaner {
    Cleaner(std::vector<Created>& c, std::vector<Target>& t) : created(c), targets(t) {}
    ~Cleaner() {
        if (keep) return;
        for (Target& t : targets)
            if (t.handle != INVALID_HANDLE_VALUE) {
                CloseHandle(t.handle);
                t.handle = INVALID_HANDLE_VALUE;
            }
        for (size_t i = created.size(); i > 0; i--) {
            if (created[i - 1].isFolder) RemoveDirectoryW(created[i - 1].path.c_str());
            else DeleteFileW(created[i - 1].path.c_str());
        }
    }
    std::vector<Created>& created;
    std::vector<Target>&  targets;
    bool                  keep = false;
};

// Creates the folders of a relative path below root, each one only once
bool EnsureDirs(const std::wstring& root, const std::wstring& path, bool includeLast,
                std::set<std::wstring>& made, std::vector<Created>& created) {
    size_t start = 0;
    for (;;) {
        size_t end = path.find(L'\\', start);
        if (end == std::wstring::npos) {
            if (!includeLast) return true;
            end = path.size();
        }
        std::wstring dir = root + L"\\" + path.substr(0, end);
        if (made.insert(dir).second) {
            if (!CreateDirectoryW(dir.c_str(), nullptr)) return FailPath("Cannot create folder", dir);
            created.push_back({dir, true});
        }
        if (end >= path.size()) return true;
        start = end + 1;
    }
}

class ExtractStage : public Stage {
public:
    ExtractStage(HANDLE in, const std::vector<uint64_t>& offsets, const std::vector<uint64_t>& wanted,
                 uint64_t total, std::vector<Target>& targets, std::vector<Created>& created,
                 Stats& stats)
        : in_(in), offsets_(offsets), wanted_(wanted), total_(total),
          targets_(targets), created_(created), stats_(stats) {}

    ~ExtractStage() override {
        for (Target& t : targets_)
            if (t.handle != INVALID_HANDLE_VALUE) {
                CloseHandle(t.handle);
                t.handle = INVALID_HANDLE_VALUE;
            }
    }

    // Reader thread: only the blocks that hold chosen files, in order
    bool Read(Job& job) override {
        uint64_t index = wanted_[next_++];
        BlockHeader& h = job.header;
        if (!Seek(in_, offsets_[index]) || !ReadExact(in_, &h, sizeof(h))) return false;
        if (!SaneBlock(h, index, total_)) return Invalid("Corrupted block header");
        job.position = index * ALIFZ_BLOCK_SIZE;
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

    // Writer thread: cuts each block into the pieces that belong to chosen files
    bool Write(Job& job) override {
        const uint8_t* data = job.useOutput ? job.output.data() : job.input.data();
        uint64_t from = job.position, to = from + job.header.originalSize;
        for (size_t t = first_; t < targets_.size() && targets_[t].start < to; t++) {
            Target& target = targets_[t];
            uint64_t a = from > target.start ? from : target.start;
            uint64_t b = to < target.end ? to : target.end;
            if (a >= b) continue;
            if (target.handle == INVALID_HANDLE_VALUE) {
                target.handle = CreateFileW(target.path.c_str(), GENERIC_WRITE, 0, nullptr,
                                            CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (target.handle == INVALID_HANDLE_VALUE)
                    return FailPath("Cannot create file (does it already exist?)", target.path);
                created_.push_back({target.path, false});
            }
            DWORD part = static_cast<DWORD>(b - a);
            if (!WriteExact(target.handle, data + (a - from), part)) return false;
            stats_.outputBytes += part;
            if (stats_.progress) stats_.progress->done += part;
            if (b == target.end) {
                CloseHandle(target.handle);
                target.handle = INVALID_HANDLE_VALUE;
            }
        }
        while (first_ < targets_.size() && targets_[first_].end <= to) first_++;
        return true;
    }

private:
    HANDLE                       in_;
    const std::vector<uint64_t>& offsets_;
    const std::vector<uint64_t>& wanted_;
    uint64_t                     total_;
    std::vector<Target>&         targets_;
    std::vector<Created>&        created_;
    Stats&                       stats_;
    uint64_t                     next_ = 0;    // reader thread only
    size_t                       first_ = 0;   // writer thread only
};

bool Extract(const std::wstring& archive, const std::wstring& output,
             const std::vector<bool>& chosen, unsigned threads, Stats& stats) {
    if (threads < 1 || threads > MAX_THREADS) return Invalid("Thread count must be 1 to 32");
    Opened a;
    if (!OpenArchive(archive, a)) return false;
    if (a.header.kind == ARCHIVE_IMAGE) return Invalid("Image archives (.alifp) open with Decompress");
    const std::vector<Entry>& entries = a.entries;
    if (chosen.size() != entries.size()) return Invalid("The chosen list does not match the archive");

    std::vector<Created> created;
    std::vector<Target>  targets;
    Cleaner cleaner(created, targets);

    // CreateDirectory fails if the folder exists, so nothing is ever overwritten
    if (!CreateDirectoryW(output.c_str(), nullptr))
        return FailPath("Cannot create output folder (does it already exist?)", output);
    created.push_back({output, true});

    std::set<std::wstring> made;
    uint64_t position = 0, bytes = 0;
    for (size_t i = 0; i < entries.size(); i++) {
        const Entry& entry = entries[i];
        uint64_t start = position;
        position += entry.size;
        if (!chosen[i]) continue;

        std::wstring full = output + L"\\" + entry.path;
        if (!EnsureDirs(output, entry.path, entry.isFolder, made, created)) return false;
        if (entry.isFolder) { stats.folders++; continue; }
        stats.files++;
        bytes += entry.size;
        if (entry.size == 0) {
            HANDLE empty = CreateFileW(full.c_str(), GENERIC_WRITE, 0, nullptr,
                                       CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (empty == INVALID_HANDLE_VALUE)
                return FailPath("Cannot create file (does it already exist?)", full);
            CloseHandle(empty);
            created.push_back({full, false});
            continue;
        }
        targets.push_back({full, start, start + entry.size});
    }

    stats.inputBytes = a.size;
    if (stats.progress) stats.progress->total = bytes;
    if (targets.empty()) { cleaner.keep = true; return true; }

    uint64_t total = a.header.originalSize, blocks = BlockCount(total);
    std::vector<uint64_t> offsets;
    if (!ScanBlocks(a.file, a.size, total, blocks, offsets)) return false;

    std::vector<bool> needed(static_cast<size_t>(blocks), false);
    for (const Target& t : targets)
        for (uint64_t b = t.start / ALIFZ_BLOCK_SIZE; b <= (t.end - 1) / ALIFZ_BLOCK_SIZE; b++)
            needed[static_cast<size_t>(b)] = true;
    std::vector<uint64_t> wanted;
    for (uint64_t b = 0; b < blocks; b++)
        if (needed[static_cast<size_t>(b)]) wanted.push_back(b);

    unsigned workers = threads < wanted.size() ? threads : static_cast<unsigned>(wanted.size());
    bool ok;
    {
        ExtractStage stage(a.file, offsets, wanted, total, targets, created, stats);
        ok = RunPipeline(stage, wanted.size(), workers, stats.progress);
    }
    if (ok) cleaner.keep = true;
    return ok;
}

}  // namespace

bool ListArchive(const wchar_t* archive, std::vector<Entry>& entries, uint32_t& kind) {
    Opened a;
    if (!OpenArchive(LongPath(archive), a)) return false;
    entries = a.entries;
    kind = a.header.kind;
    return true;
}

bool SelectPaths(const std::vector<Entry>& entries, const std::vector<std::wstring>& paths,
                 std::vector<bool>& chosen) {
    chosen.assign(entries.size(), false);
    for (const std::wstring& p : paths) {
        bool found = false;
        for (size_t i = 0; i < entries.size(); i++) {
            const std::wstring& e = entries[i].path;
            if (e == p || (e.size() > p.size() && e.compare(0, p.size(), p) == 0 && e[p.size()] == L'\\')) {
                chosen[i] = true;
                found = true;
            }
        }
        if (!found) return Invalid("A chosen path is not in the archive");
    }
    return true;
}

bool ExtractEntries(const wchar_t* archive, const wchar_t* outputFolder,
                    const std::vector<bool>& chosen, unsigned threads, Stats& stats) {
    double start = Now();
    bool ok = Extract(LongPath(archive), LongPath(outputFolder), chosen, threads, stats);
    stats.seconds = Now() - start;
    return ok;
}