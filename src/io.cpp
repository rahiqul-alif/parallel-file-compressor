#include <cstdio>
#include <vector>

#include "compressor.h"
#include "io.h"

namespace {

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

}  // namespace

namespace {

SRWLOCK     errorLock = SRWLOCK_INIT;
std::string errorText;

bool Report(const std::string& text) {
    AcquireSRWLockExclusive(&errorLock);
    errorText = text;
    ReleaseSRWLockExclusive(&errorLock);
    fprintf(stderr, "ERROR: %s\n", text.c_str());
    return false;
}

}  // namespace

std::string RecentError() {
    AcquireSRWLockShared(&errorLock);
    std::string copy = errorText;
    ReleaseSRWLockShared(&errorLock);
    return copy;
}

bool Fail(const char* what) {
    DWORD code = GetLastError();
    return Report(std::string(what) + " (Windows code " + std::to_string(code) + ")");
}

bool FailPath(const char* what, const std::wstring& path) {
    DWORD code = GetLastError();
    char text[2048] = {};
    WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, text, sizeof(text) - 1, nullptr, nullptr);
    return Report(std::string(what) + ": " + text + " (Windows code " + std::to_string(code) + ")");
}

bool Invalid(const char* what) {
    return Report(what);
}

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

std::wstring LongPath(const wchar_t* path) {
    DWORD needed = GetFullPathNameW(path, 0, nullptr, nullptr);
    if (needed == 0) return path;
    std::vector<wchar_t> buffer(needed);
    if (GetFullPathNameW(path, needed, buffer.data(), nullptr) == 0) return path;
    std::wstring full = buffer.data();
    while (!full.empty() && full.back() == L'\\') full.pop_back();

    // The \\?\ prefix allows paths longer than 260 characters
    if (full.rfind(L"\\\\?\\", 0) == 0 || full.rfind(L"\\\\.\\", 0) == 0) return full;
    if (full.rfind(L"\\\\", 0) == 0) return L"\\\\?\\UNC\\" + full.substr(2);
    return L"\\\\?\\" + full;
}