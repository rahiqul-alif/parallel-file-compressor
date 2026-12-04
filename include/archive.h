#pragma once
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>

#include "format.h"

struct Entry {
    std::wstring path;            // relative to the folder being packed
    uint64_t     size = 0;
    bool         isFolder = false;
};

// Lists a file, or everything inside a folder
bool ScanInput(const std::wstring& input, uint32_t& kind,
               std::vector<Entry>& entries, uint64_t& totalBytes);

bool WriteTable(HANDLE out, const std::vector<Entry>& entries, uint64_t& written);
bool ReadTable(HANDLE in, const FileHeader& header, std::vector<Entry>& entries);

// Reads many files as one continuous stream
class FileSource {
public:
    FileSource(const std::wstring& base, uint32_t kind, const std::vector<Entry>& entries);
    ~FileSource();
    bool Read(uint8_t* buffer, DWORD size);

private:
    bool OpenNext();
    std::wstring              base_;
    uint32_t                  kind_;
    const std::vector<Entry>& entries_;
    size_t                    next_ = 0;
    HANDLE                    file_ = INVALID_HANDLE_VALUE;
    uint64_t                  left_ = 0;
};

// Splits one continuous stream back into files and folders
class FileSink {
public:
    FileSink(const std::wstring& base, uint32_t kind, const std::vector<Entry>& entries);
    ~FileSink();
    bool Begin();
    bool Write(const uint8_t* data, DWORD size);
    bool Finish();
    void Discard();               // removes only what this run created

private:
    struct Created { std::wstring path; bool isFolder; };
    bool Advance();
    void Close();
    std::wstring              base_;
    uint32_t                  kind_;
    const std::vector<Entry>& entries_;
    std::vector<Created>      created_;
    size_t                    next_ = 0;
    HANDLE                    file_ = INVALID_HANDLE_VALUE;
    uint64_t                  left_ = 0;
};