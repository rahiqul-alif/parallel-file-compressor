#pragma once
#include <windows.h>
#include <string>

// Opens a window showing a .bmp or .alifp image
bool ShowPreview(HWND owner, const std::wstring& path);