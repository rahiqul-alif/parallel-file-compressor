#pragma once
#include <cstdint>

// Layout of a .alifz file (version 2):
// [FileHeader] [TableHeader] [entries] [BlockHeader][data] [BlockHeader][data] ...
// The blocks hold the contents of all files joined together.

const char     ALIFZ_MAGIC[4]   = {'A', 'L', 'F', 'Z'};
const uint32_t ALIFZ_VERSION    = 2;
const uint32_t ALIFZ_BLOCK_SIZE = 1024 * 1024;           // 1 MB
const uint32_t ALIFZ_MAX_TABLE  = 64 * 1024 * 1024;

const uint32_t ARCHIVE_FILE   = 0;
const uint32_t ARCHIVE_FOLDER = 1;
const uint32_t ARCHIVE_IMAGE  = 2;       // one BMP, filtered before compression

const uint8_t  ENTRY_FILE   = 0;
const uint8_t  ENTRY_FOLDER = 1;

const uint32_t BLOCK_COMPRESSED = 0;
const uint32_t BLOCK_STORED     = 1;                     // kept as it is

#pragma pack(push, 1)
struct FileHeader {
    char     magic[4];
    uint32_t version;
    uint32_t blockSize;
    uint32_t kind;           // single file or folder
    uint64_t originalSize;   // total bytes of all files
};

struct TableHeader {
    uint32_t entryCount;
    uint32_t tableBytes;
    uint32_t crc;
};

struct EntryHeader {         // followed by the name (UTF-16)
    uint8_t  type;
    uint16_t nameLength;
    uint64_t size;
};

struct BlockHeader {
    uint32_t originalSize;
    uint32_t storedSize;
    uint32_t type;
    uint32_t crc;            // checksum of the original block
};
#pragma pack(pop)