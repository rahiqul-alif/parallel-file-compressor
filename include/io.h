#pragma once
#include <windows.h>
#include <cstddef>
#include <cstdint>
#include <string>

bool     Fail(const char* what);                               // Windows error
bool     FailPath(const char* what, const std::wstring& path);
bool     Invalid(const char* what);                            // bad data
uint32_t Crc32(const uint8_t* data, size_t size);
bool     ReadExact(HANDLE file, void* buffer, DWORD size);
bool     WriteExact(HANDLE file, const void* buffer, DWORD size);
std::wstring LongPath(const wchar_t* path);                    // full path