#pragma once
#include <cstdint>

// Layout of a .alifz file:
// [FileHeader] [BlockHeader][data] [BlockHeader][data] ...

const char     ALIFZ_MAGIC[4]   = {'A', 'L', 'F', 'Z'};
const uint32_t ALIFZ_VERSION    = 1;
const uint32_t ALIFZ_BLOCK_SIZE = 1024 * 1024;   // 1 MB

const uint32_t BLOCK_COMPRESSED = 0;
const uint32_t BLOCK_STORED     = 1;             // kept as it is

#pragma pack(push, 1)
struct FileHeader {
    char     magic[4];
    uint32_t version;
    uint32_t blockSize;
    uint32_t reserved;
    uint64_t originalSize;
};

struct BlockHeader {
    uint32_t originalSize;
    uint32_t storedSize;
    uint32_t type;
    uint32_t crc;            // checksum of the original block
};
#pragma pack(pop)