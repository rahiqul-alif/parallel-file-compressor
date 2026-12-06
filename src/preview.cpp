#include <windows.h>
#include <cstdint>
#include <cstring>
#include <string>

#include "compressor.h"
#include "image.h"
#include "io.h"
#include "preview.h"

namespace {

LRESULT CALLBACK PreviewProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    HBITMAP bitmap = reinterpret_cast<HBITMAP>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT paint;
        HDC dc = BeginPaint(hwnd, &paint);
        RECT r;
        GetClientRect(hwnd, &r);
        FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        BITMAP info;
        if (bitmap && GetObjectW(bitmap, sizeof(info), &info)) {
            double sx = static_cast<double>(r.right) / info.bmWidth;
            double sy = static_cast<double>(r.bottom) / info.bmHeight;
            double scale = sx < sy ? sx : sy;         // keeps the shape
            int w = static_cast<int>(info.bmWidth * scale);
            int h = static_cast<int>(info.bmHeight * scale);
            HDC memory = CreateCompatibleDC(dc);
            HGDIOBJ old = SelectObject(memory, bitmap);
            SetStretchBltMode(dc, HALFTONE);
            SetBrushOrgEx(dc, 0, 0, nullptr);
            StretchBlt(dc, (r.right - w) / 2, (r.bottom - h) / 2, w, h,
                       memory, 0, 0, info.bmWidth, info.bmHeight, SRCCOPY);
            SelectObject(memory, old);
            DeleteDC(memory);
        }
        EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_SIZE:
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_KEYDOWN:
        if (wParam == VK_ESCAPE) DestroyWindow(hwnd);
        return 0;
    case WM_NCDESTROY:
        if (bitmap) DeleteObject(bitmap);
        break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// Reads a plain 24-bit or 32-bit BMP itself, so any header size works
HBITMAP ReadBmp(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) return nullptr;
    HBITMAP bitmap = nullptr;
    LARGE_INTEGER fileSize = {};
    uint8_t h[54];
    if (GetFileSizeEx(file, &fileSize) && ReadExact(file, h, sizeof(h)) && h[0] == 'B' && h[1] == 'M') {
        uint32_t offset, compression;
        int32_t width, height;
        uint16_t bits;
        memcpy(&offset, h + 10, 4);
        memcpy(&width, h + 18, 4);
        memcpy(&height, h + 22, 4);
        memcpy(&bits, h + 28, 2);
        memcpy(&compression, h + 30, 4);
        bool plain = compression == 0 || (compression == 3 && bits == 32);
        if ((bits == 24 || bits == 32) && plain && width > 0 && width < 100000 &&
            height != 0 && height != INT32_MIN) {
            uint64_t rows = static_cast<uint64_t>(height < 0 ? -height : height);
            uint64_t stride = (static_cast<uint64_t>(width) * bits + 31) / 32 * 4;
            uint64_t size = stride * rows;
            if (offset >= 54 && size <= 0x7FFFFFFF &&
                offset + size <= static_cast<uint64_t>(fileSize.QuadPart)) {
                BITMAPINFO info = {};
                info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                info.bmiHeader.biWidth = width;
                info.bmiHeader.biHeight = height;
                info.bmiHeader.biPlanes = 1;
                info.bmiHeader.biBitCount = bits;
                info.bmiHeader.biCompression = BI_RGB;
                void* pixels = nullptr;
                bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
                LARGE_INTEGER to;
                to.QuadPart = offset;
                if (bitmap && (!pixels || !SetFilePointerEx(file, to, nullptr, FILE_BEGIN) ||
                               !ReadExact(file, pixels, static_cast<DWORD>(size)))) {
                    DeleteObject(bitmap);
                    bitmap = nullptr;
                }
            }
        }
    }
    CloseHandle(file);
    return bitmap;
}

}  // namespace

bool ShowPreview(HWND owner, const std::wstring& path) {
    std::wstring file = path;
    bool temporary = IsImageOutput(path);
    if (temporary) {                          // restore .alifp to a temporary BMP
        wchar_t folder[MAX_PATH];
        GetTempPathW(MAX_PATH, folder);
        file = std::wstring(folder) + L"alif-preview-" + std::to_wstring(GetTickCount64()) + L".bmp";
        Stats stats;
        if (!UnpackPath(path.c_str(), file.c_str(), DefaultThreads(), stats)) return false;
    }
    HBITMAP bitmap = ReadBmp(file);
    if (!bitmap)                              // anything it cannot read: let Windows try
        bitmap = static_cast<HBITMAP>(LoadImageW(nullptr, file.c_str(), IMAGE_BITMAP, 0, 0,
                                                 LR_LOADFROMFILE | LR_CREATEDIBSECTION));
    if (temporary) DeleteFileW(file.c_str());
    if (!bitmap) return false;

    static bool registered = false;
    if (!registered) {
        WNDCLASSW type = {};
        type.lpfnWndProc = PreviewProc;
        type.hInstance = GetModuleHandleW(nullptr);
        type.hCursor = LoadCursor(nullptr, IDC_ARROW);
        type.lpszClassName = L"AlifPreview";
        registered = RegisterClassW(&type) != 0;
    }
    HWND window = CreateWindowW(L"AlifPreview", path.c_str(), WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                CW_USEDEFAULT, CW_USEDEFAULT, 900, 650, owner, nullptr,
                                GetModuleHandleW(nullptr), nullptr);
    if (!window) {
        DeleteObject(bitmap);
        return false;
    }
    SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(bitmap));
    InvalidateRect(window, nullptr, TRUE);
    return true;
}