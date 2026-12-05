#pragma once
#include <cstdint>
#include <string>

#pragma pack(push, 1)
struct ImageInfo {
    uint32_t offset;     // where the pixels start
    uint32_t stride;     // bytes in one row
    uint32_t bpp;        // bytes per pixel
    uint32_t height;     // rows
};
#pragma pack(pop)

bool IsImageOutput(const std::wstring& path);
bool LoadBmpInfo(const std::wstring& path, uint64_t fileSize, ImageInfo& info);
bool ValidImage(const ImageInfo& info, uint64_t fileSize);
void FilterBlock(uint8_t* data, uint32_t size, uint64_t position,
                 const ImageInfo& info, bool restore);