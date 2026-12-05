#include <windows.h>
#include <string>

#include "compressor.h"
#include "image.h"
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
    HBITMAP bitmap = static_cast<HBITMAP>(LoadImageW(nullptr, file.c_str(), IMAGE_BITMAP, 0, 0,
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