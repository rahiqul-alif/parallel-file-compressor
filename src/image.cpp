#include <windows.h>
#include <cstdlib>
#include <cstring>
#include <cwchar>

#include "image.h"
#include "io.h"

namespace {

// Guesses a byte from its left, upper and upper-left neighbours
uint8_t Predict(const uint8_t* p, size_t i, const ImageInfo& info) {
    size_t stride = info.stride, bpp = info.bpp;
    int a = i >= bpp ? p[i - bpp] : 0;
    int b = i >= stride ? p[i - stride] : 0;
    int c = i >= stride + bpp ? p[i - stride - bpp] : 0;
    int guess = a + b - c;
    int da = abs(guess - a), db = abs(guess - b), dc = abs(guess - c);
    if (da <= db && da <= dc) return static_cast<uint8_t>(a);
    return static_cast<uint8_t>(db <= dc ? b : c);
}

}  // namespace

bool IsImageOutput(const std::wstring& path) {
    return path.size() > 6 && _wcsicmp(path.c_str() + path.size() - 6, L".alifp") == 0;
}

bool ValidImage(const ImageInfo& info, uint64_t fileSize) {
    return (info.bpp == 3 || info.bpp == 4) && info.stride >= info.bpp && info.height > 0 &&
           info.offset >= 54 && info.offset <= fileSize &&
           static_cast<uint64_t>(info.stride) * info.height <= fileSize - info.offset;
}

bool LoadBmpInfo(const std::wstring& path, uint64_t fileSize, ImageInfo& info) {
    if (fileSize < 54) return false;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    uint8_t h[54];
    bool ok = ReadExact(file, h, sizeof(h));
    CloseHandle(file);
    if (!ok || h[0] != 'B' || h[1] != 'M') return false;

    uint32_t offset, headerSize, compression;
    int32_t width, height;
    uint16_t bits;
    memcpy(&offset, h + 10, 4);
    memcpy(&headerSize, h + 14, 4);
    memcpy(&width, h + 18, 4);
    memcpy(&height, h + 22, 4);
    memcpy(&bits, h + 28, 2);
    memcpy(&compression, h + 30, 4);
    bool plain = compression == 0 || (compression == 3 && bits == 32);
    if (headerSize < 40 || !plain || (bits != 24 && bits != 32) ||
        width <= 0 || width > 1000000 || height == 0 || height == INT32_MIN)
        return false;

    info.offset = offset;
    info.stride = static_cast<uint32_t>((static_cast<uint64_t>(width) * bits + 31) / 32 * 4);
    info.bpp = bits / 8u;
    info.height = static_cast<uint32_t>(height < 0 ? -height : height);
    return ValidImage(info, fileSize);
}

void FilterBlock(uint8_t* data, uint32_t size, uint64_t position,
                 const ImageInfo& info, bool restore) {
    uint64_t end = info.offset + static_cast<uint64_t>(info.stride) * info.height;
    uint64_t from = position > info.offset ? position : info.offset;
    uint64_t to = position + size < end ? position + size : end;
    if (from >= to) return;
    uint8_t* p = data + (from - position);
    size_t n = static_cast<size_t>(to - from);
    uint64_t start = from - info.offset;
    auto colors = [&](int sign) {          // blue and red as differences from green
        for (size_t i = 0; i + 2 < n; i++) {
            uint64_t column = (start + i) % info.stride;
            if (column % info.bpp != 0 || column + 2 >= info.stride) continue;
            p[i]     = static_cast<uint8_t>(p[i] + sign * p[i + 1]);
            p[i + 2] = static_cast<uint8_t>(p[i + 2] + sign * p[i + 1]);
        }
    };
    if (restore) {
        colors(1);
        for (size_t i = 0; i < n; i++) p[i] = static_cast<uint8_t>(p[i] + Predict(p, i, info));
    } else {                               // backwards, so neighbours are still original
        for (size_t i = n; i-- > 0;) p[i] = static_cast<uint8_t>(p[i] - Predict(p, i, info));
        colors(-1);
    }
}