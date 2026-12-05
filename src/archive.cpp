#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <set>

#include "archive.h"
#include "io.h"

namespace {

std::wstring FullName(const std::wstring& base, uint32_t kind, const Entry& entry) {
    return kind == ARCHIVE_FOLDER ? base + L"\\" + entry.path : base;
}

bool ScanFolder(const std::wstring& root, const std::wstring& relative,
                std::vector<Entry>& entries, uint64_t& totalBytes) {
    std::wstring folder = relative.empty() ? root : root + L"\\" + relative;
    WIN32_FIND_DATAW data;
    HANDLE find = FindFirstFileW((folder + L"\\*").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return FailPath("Cannot open folder", folder);

    std::vector<WIN32_FIND_DATAW> items;
    do {
        if (wcscmp(data.cFileName, L".") != 0 && wcscmp(data.cFileName, L"..") != 0)
            items.push_back(data);
    } while (FindNextFileW(find, &data));
    DWORD code = GetLastError();
    FindClose(find);
    if (code != ERROR_NO_MORE_FILES) return FailPath("Cannot list folder", folder);

    std::sort(items.begin(), items.end(),
              [](const WIN32_FIND_DATAW& a, const WIN32_FIND_DATAW& b) {
                  return wcscmp(a.cFileName, b.cFileName) < 0;
              });

    for (const WIN32_FIND_DATAW& item : items) {
        // Links and junctions are skipped, so the scan can never loop
        if ((item.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
            (item.dwReserved0 == IO_REPARSE_TAG_SYMLINK ||
             item.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT)) {
            printf("Skipped a link or junction\n");
            continue;
        }
        Entry entry;
        entry.path = relative.empty() ? item.cFileName : relative + L"\\" + item.cFileName;
        entry.isFolder = (item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (!entry.isFolder)
            entry.size = (static_cast<uint64_t>(item.nFileSizeHigh) << 32) | item.nFileSizeLow;
        totalBytes += entry.size;
        entries.push_back(entry);
        if (entry.isFolder && !ScanFolder(root, entry.path, entries, totalBytes)) return false;
    }
    return true;
}

// A single file or folder name that is safe to create
bool SafeName(const std::wstring& name) {
    if (name.empty() || name == L"." || name == L"..") return false;
    if (name.back() == L'.' || name.back() == L' ') return false;
    for (wchar_t c : name)
        if (c < 32 || wcschr(L"<>:\"/|?*", c)) return false;

    std::wstring stem = name.substr(0, name.find(L'.'));
    while (!stem.empty() && stem.back() == L' ') stem.pop_back();
    for (wchar_t& c : stem) c = static_cast<wchar_t>(towupper(c));
    if (stem == L"CON" || stem == L"PRN" || stem == L"AUX" || stem == L"NUL") return false;
    if (stem.size() == 4 && (stem.compare(0, 3, L"COM") == 0 || stem.compare(0, 3, L"LPT") == 0) &&
        iswdigit(stem[3]))
        return false;
    return true;
}

// Stops a damaged or malicious archive from writing outside the output folder
bool SafePath(const std::wstring& path) {
    size_t start = 0;
    for (;;) {
        size_t end = path.find(L'\\', start);
        size_t length = end == std::wstring::npos ? std::wstring::npos : end - start;
        if (!SafeName(path.substr(start, length))) return false;
        if (end == std::wstring::npos) return true;
        start = end + 1;
    }
}

}  // namespace

bool ScanInput(const std::wstring& input, uint32_t& kind,
               std::vector<Entry>& entries, uint64_t& totalBytes) {
    WIN32_FILE_ATTRIBUTE_DATA info;
    if (!GetFileAttributesExW(input.c_str(), GetFileExInfoStandard, &info))
        return FailPath("Cannot find input", input);

    totalBytes = 0;
    if (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        kind = ARCHIVE_FOLDER;
        return ScanFolder(input, L"", entries, totalBytes);
    }
    kind = ARCHIVE_FILE;
    Entry entry;
    entry.path = input.substr(input.find_last_of(L'\\') + 1);
    entry.size = (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
    totalBytes = entry.size;
    entries.push_back(entry);
    return true;
}

bool WriteTable(HANDLE out, const std::vector<Entry>& entries, uint64_t& written) {
    std::vector<uint8_t> table;
    for (const Entry& entry : entries) {
        if (entry.path.size() > 32767) return Invalid("A path is too long");
        EntryHeader head = {};
        head.type = entry.isFolder ? ENTRY_FOLDER : ENTRY_FILE;
        head.nameLength = static_cast<uint16_t>(entry.path.size());
        head.size = entry.size;
        const uint8_t* h = reinterpret_cast<const uint8_t*>(&head);
        const uint8_t* n = reinterpret_cast<const uint8_t*>(entry.path.data());
        table.insert(table.end(), h, h + sizeof(head));
        table.insert(table.end(), n, n + entry.path.size() * sizeof(wchar_t));
        if (table.size() > ALIFZ_MAX_TABLE) return Invalid("Too many files");
    }
    TableHeader header = {};
    header.entryCount = static_cast<uint32_t>(entries.size());
    header.tableBytes = static_cast<uint32_t>(table.size());
    header.crc = Crc32(table.data(), table.size());
    written = sizeof(header) + table.size();
    return WriteExact(out, &header, sizeof(header)) &&
           WriteExact(out, table.data(), header.tableBytes);
}

bool ReadTable(HANDLE in, const FileHeader& file, std::vector<Entry>& entries) {
    TableHeader header = {};
    if (!ReadExact(in, &header, sizeof(header))) return false;
    if (header.tableBytes > ALIFZ_MAX_TABLE) return Invalid("Corrupted file table");
    std::vector<uint8_t> table(header.tableBytes);
    if (!ReadExact(in, table.data(), header.tableBytes)) return false;
    if (Crc32(table.data(), table.size()) != header.crc) return Invalid("Corrupted file table");

    size_t position = 0;
    uint64_t total = 0;
    std::set<std::wstring> folders;
    for (uint32_t i = 0; i < header.entryCount; i++) {
        EntryHeader head;
        if (table.size() - position < sizeof(head)) return Invalid("Corrupted file table");
        memcpy(&head, table.data() + position, sizeof(head));
        position += sizeof(head);
        size_t bytes = head.nameLength * sizeof(wchar_t);
        if (table.size() - position < bytes) return Invalid("Corrupted file table");

        Entry entry;
        entry.path.resize(head.nameLength);
        if (bytes) memcpy(&entry.path[0], table.data() + position, bytes);
        position += bytes;
        entry.size = head.size;
        entry.isFolder = head.type == ENTRY_FOLDER;

        if (head.type > ENTRY_FOLDER || (entry.isFolder && entry.size != 0) ||
            entry.size > file.originalSize - total)
            return Invalid("Corrupted file table");
        if (!SafePath(entry.path)) return Invalid("Unsafe file name in archive");
        size_t slash = entry.path.find_last_of(L'\\');
        if (slash != std::wstring::npos && !folders.count(entry.path.substr(0, slash)))
            return Invalid("Corrupted folder structure");
        if (entry.isFolder) folders.insert(entry.path);

        total += entry.size;
        entries.push_back(entry);
    }
    if (position != table.size() || total != file.originalSize)
        return Invalid("Corrupted file table");
    if (file.kind != ARCHIVE_FOLDER && (entries.size() != 1 || entries[0].isFolder))
        return Invalid("Corrupted file table");
    return true;
}

FileSource::FileSource(const std::wstring& base, uint32_t kind, const std::vector<Entry>& entries)
    : base_(base), kind_(kind), entries_(entries) {}

FileSource::~FileSource() {
    if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_);
}

bool FileSource::OpenNext() {
    while (next_ < entries_.size()) {
        const Entry& entry = entries_[next_++];
        if (entry.isFolder || entry.size == 0) continue;
        std::wstring path = FullName(base_, kind_, entry);
        file_ = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                            OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (file_ == INVALID_HANDLE_VALUE) return FailPath("Cannot open file", path);
        LARGE_INTEGER size;
        if (!GetFileSizeEx(file_, &size) || static_cast<uint64_t>(size.QuadPart) != entry.size)
            return FailPath("File changed while compressing", path);
        left_ = entry.size;
        return true;
    }
    return Invalid("Ran out of input data");
}

bool FileSource::Read(uint8_t* buffer, DWORD size) {
    while (size > 0) {
        if (file_ == INVALID_HANDLE_VALUE && !OpenNext()) return false;
        DWORD part = left_ < size ? static_cast<DWORD>(left_) : size;
        if (!ReadExact(file_, buffer, part)) return false;
        buffer += part;
        size -= part;
        left_ -= part;
        if (left_ == 0) {
            CloseHandle(file_);
            file_ = INVALID_HANDLE_VALUE;
        }
    }
    return true;
}

FileSink::FileSink(const std::wstring& base, uint32_t kind, const std::vector<Entry>& entries)
    : base_(base), kind_(kind), entries_(entries) {}

FileSink::~FileSink() {
    Close();
}

void FileSink::Close() {
    if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_);
    file_ = INVALID_HANDLE_VALUE;
}

bool FileSink::Begin() {
    if (kind_ == ARCHIVE_FOLDER) {
        if (!CreateDirectoryW(base_.c_str(), nullptr))
            return FailPath("Cannot create output folder (does it already exist?)", base_);
        created_.push_back({base_, true});
    }
    return Advance();
}

// Creates folders and empty files until a file is waiting for data
bool FileSink::Advance() {
    while (file_ == INVALID_HANDLE_VALUE && next_ < entries_.size()) {
        const Entry& entry = entries_[next_++];
        std::wstring path = FullName(base_, kind_, entry);
        if (entry.isFolder) {
            if (!CreateDirectoryW(path.c_str(), nullptr))
                return FailPath("Cannot create folder", path);
            created_.push_back({path, true});
            continue;
        }
        // CREATE_NEW never overwrites an existing file
        file_ = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                            CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file_ == INVALID_HANDLE_VALUE)
            return FailPath("Cannot create file (does it already exist?)", path);
        created_.push_back({path, false});
        left_ = entry.size;
        if (left_ == 0) Close();
    }
    return true;
}

bool FileSink::Write(const uint8_t* data, DWORD size) {
    while (size > 0) {
        if (!Advance()) return false;
        if (file_ == INVALID_HANDLE_VALUE) return Invalid("More data than expected");
        DWORD part = left_ < size ? static_cast<DWORD>(left_) : size;
        if (!WriteExact(file_, data, part)) return false;
        data += part;
        size -= part;
        left_ -= part;
        if (left_ == 0) Close();
    }
    return true;
}

bool FileSink::Finish() {
    if (!Advance()) return false;
    if (file_ != INVALID_HANDLE_VALUE || next_ != entries_.size())
        return Invalid("Archive is incomplete");
    return true;
}

void FileSink::Discard() {
    Close();
    for (size_t i = created_.size(); i > 0; i--) {
        const Created& item = created_[i - 1];
        if (item.isFolder) RemoveDirectoryW(item.path.c_str());
        else DeleteFileW(item.path.c_str());
    }
    created_.clear();
}