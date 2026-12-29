#pragma once
#include <cstdint>
#include <vector>

// Original solid-gray 640x360 JPEG. Each 8x8 block encodes DC=0 and EOB
// with a one-bit code each. No game image, external codec or fixture needed.
inline std::vector<uint8_t> MakePreviewJpeg() {
    std::vector<uint8_t> jpg{0xff, 0xd8, 0xff, 0xdb, 0, 67, 0};
    jpg.insert(jpg.end(), 64, 1);
    jpg.insert(jpg.end(), {0xff, 0xc0, 0, 17, 8, 1, 104, 2, 128, 3,
                           1, 0x11, 0, 2, 0x11, 0, 3, 0x11, 0});
    for (uint8_t table : {uint8_t{0}, uint8_t{0x10}}) {
        jpg.insert(jpg.end(), {0xff, 0xc4, 0, 20, table, 1});
        jpg.insert(jpg.end(), 16, 0);
    }
    jpg.insert(jpg.end(), {0xff, 0xda, 0, 12, 3, 1, 0, 2, 0, 3, 0, 0, 63, 0});
    jpg.insert(jpg.end(), 80 * 45 * 3 * 2 / 8, 0);
    jpg.insert(jpg.end(), {0xff, 0xd9});
    return jpg;
}
