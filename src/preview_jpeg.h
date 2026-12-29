#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace dtfl {
namespace jpeg_detail {

struct Tables {
    bool quant[4]{};
    bool codes[2][2]{};

    bool Quantization(const uint8_t* p, size_t n) noexcept {
        if (!n || n % 65 != 0) return false;
        for (size_t i = 0; i < n; i += 65) {
            if (p[i] >= 4) return false; // only 8-bit baseline tables
            for (size_t j = 1; j <= 64; ++j) if (!p[i + j]) return false;
            quant[p[i]] = true;
        }
        return true;
    }

    bool Huffman(const uint8_t* p, size_t n) noexcept {
        if (!n) return false;
        while (n) {
            if (n < 18) return false;
            const unsigned kind = p[0] >> 4, id = p[0] & 15;
            if (kind > 1 || id > 1) return false;
            unsigned slots = 1, symbols = 0;
            for (size_t i = 1; i <= 16; ++i) {
                slots *= 2;
                // Oversubscribed trees and the all-ones code are invalid in JPEG.
                if (p[i] >= slots) return false;
                slots -= p[i];
                symbols += p[i];
            }
            if (!symbols || symbols > 256 || symbols > n - 17) return false;
            for (size_t i = 0; i < symbols; ++i) {
                const unsigned value = p[17 + i];
                if (!kind && value > 11) return false;
                if (kind && ((value & 15) > 10 || (!(value & 15) && value != 0 && value != 0xf0))) return false;
            }
            codes[kind][id] = true;
            p += 17 + symbols;
            n -= 17 + symbols;
        }
        return true;
    }
};

} // namespace jpeg_detail

// Accept staging5's interleaved 640x360 baseline JPEGs only. This is structural
// validation, not a pixel decoder. The index separately binds the full bytes.
inline bool HasPreviewJpegStructure(std::string_view jpeg) noexcept {
    const auto* p = reinterpret_cast<const uint8_t*>(jpeg.data());
    const size_t n = jpeg.size();
    if (n <= 1024 || p[0] != 0xff || p[1] != 0xd8 || p[n - 2] != 0xff || p[n - 1] != 0xd9) return false;
    const auto be16 = [p](size_t i) { return (static_cast<unsigned>(p[i]) << 8) | p[i + 1]; };
    jpeg_detail::Tables tables;
    const uint8_t* components = nullptr;
    size_t pos = 2;
    while (pos < n - 2) {
        if (p[pos] != 0xff) return false;
        while (pos < n && p[pos] == 0xff) ++pos;
        if (n - pos < 3) return false;
        const uint8_t marker = p[pos++];
        const size_t size = be16(pos);
        if (size < 2 || size > n - pos - 2) return false;
        switch (marker) {
            case 0xdb:
                if (!tables.Quantization(p + pos + 2, size - 2)) return false;
                break;
            case 0xc4:
                if (!tables.Huffman(p + pos + 2, size - 2)) return false;
                break;
            case 0xc0: { // SOF0, three components
                if (components || size != 17 || p[pos + 2] != 8 || be16(pos + 3) != 360 ||
                    be16(pos + 5) != 640 || p[pos + 7] != 3) return false;
                components = p + pos + 8;
                unsigned blocks = 0;
                for (size_t i = 0; i < 9; i += 3) {
                    const unsigned x = components[i + 1] >> 4, y = components[i + 1] & 15;
                    if (!x || !y || x > 4 || y > 4 || components[i + 2] > 3) return false;
                    blocks += x * y;
                }
                if (blocks > 10 || components[0] == components[3] || components[0] == components[6] ||
                    components[3] == components[6]) return false;
                break;
            }
            case 0xda: { // SOS
                if (!components || size != 12 || p[pos + 2] != 3 || p[pos + 9] != 0 ||
                    p[pos + 10] != 63 || p[pos + 11] != 0) return false;
                for (size_t i = 0; i < 3; ++i) {
                    const auto selectors = p[pos + 4 + 2 * i];
                    if (p[pos + 3 + 2 * i] != components[3 * i] || !tables.quant[components[3 * i + 2]] ||
                        (selectors & 0xee) || !tables.codes[0][selectors >> 4] || !tables.codes[1][selectors & 15]) {
                        return false;
                    }
                }
                pos += size;
                if (pos >= n - 2) return false;
                for (; pos < n - 2; ++pos) {
                    if (p[pos] != 0xff) continue;
                    if (++pos >= n - 2) return false;
                    if (p[pos] != 0 && (p[pos] < 0xd0 || p[pos] > 0xd7)) return false;
                }
                return true;
            }
            case 0xdd:
                if (size != 4) return false;
                break;
            default: // APPn or COM
                if ((marker < 0xe0 || marker > 0xef) && marker != 0xfe) return false;
                break;
        }
        pos += size;
    }
    return false;
}

} // namespace dtfl
