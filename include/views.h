#pragma once
#include <windows.h>
#include <string>
#include <vector>

#include "compressor.h"

struct ThreadViewItem {
    std::wstring    name;
    const Progress* progress;
};

// "Threads" tab: block map and one row per worker thread
void DrawThreadView(HDC dc, const RECT& area, int dpi,
                    const std::vector<ThreadViewItem>& items, unsigned index);

// "Benchmark" tab. The window gets `message` after each result;
// wParam is 1 when the whole benchmark has finished.
bool StartBenchmark(HWND window, const std::wstring& input, UINT message);
void DrawBenchmarkView(HDC dc, const RECT& area, int dpi);