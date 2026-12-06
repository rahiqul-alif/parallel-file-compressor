#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "archive.h"
#include "compressor.h"

// What is inside an archive (no data blocks are read)
bool ListArchive(const wchar_t* archive, std::vector<Entry>& entries, uint32_t& kind);

// Marks the named entries; a folder name also marks everything inside it
bool SelectPaths(const std::vector<Entry>& entries, const std::vector<std::wstring>& paths,
                 std::vector<bool>& chosen);

// Extracts the marked entries into a NEW folder, reading only the blocks they need
bool ExtractEntries(const wchar_t* archive, const wchar_t* outputFolder,
                    const std::vector<bool>& chosen, unsigned threads, Stats& stats);