#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace dtfl {

// MinGW GCC x64 libstdc++ SSO std::string layout (verified in dirttown.exe 0.2.0 d92831bb5c11, staging5)
struct LibstdcxxString {
    char* _M_p;
    size_t _M_len;
    union {
        char _M_buf[16];
        size_t _M_cap;
    };
};

static_assert(sizeof(LibstdcxxString) == 32, "LibstdcxxString must be 32 bytes");
static_assert(offsetof(LibstdcxxString, _M_p) == 0, "LibstdcxxString::_M_p offset mismatch");
static_assert(offsetof(LibstdcxxString, _M_len) == 8, "LibstdcxxString::_M_len offset mismatch");
static_assert(offsetof(LibstdcxxString, _M_buf) == 16, "LibstdcxxString::_M_buf offset mismatch");
static_assert(offsetof(LibstdcxxString, _M_cap) == 16, "LibstdcxxString::_M_cap offset mismatch");

inline std::string_view ToStringView(const LibstdcxxString* s) noexcept {
    if (!s || !s->_M_p || s->_M_len == 0) {
        return {};
    }
    return std::string_view(s->_M_p, s->_M_len);
}

// Decoded RGBA image buffer returned by decode_image (0x003C8B00)
struct DecodedImage {
    int32_t width;
    int32_t height;
    uint8_t* data;
    size_t size;
    size_t capacity;
};

static_assert(sizeof(DecodedImage) == 32, "DecodedImage must be 32 bytes");
static_assert(offsetof(DecodedImage, width) == 0, "DecodedImage::width offset mismatch");
static_assert(offsetof(DecodedImage, height) == 4, "DecodedImage::height offset mismatch");
static_assert(offsetof(DecodedImage, data) == 8, "DecodedImage::data offset mismatch");
static_assert(offsetof(DecodedImage, size) == 16, "DecodedImage::size offset mismatch");
static_assert(offsetof(DecodedImage, capacity) == 24, "DecodedImage::capacity offset mismatch");

// Entry inside ModRegistryView::mods vector (stride 0xE8)
struct ModEntryView {
    LibstdcxxString mod_id;   // +0x00
    uint8_t pad_20[0x40];     // +0x20
    LibstdcxxString mod_dir;  // +0x60
    uint8_t pad_80[0x28];     // +0x80
    uint64_t mod_hash;        // +0xA8
    uint8_t pad_b0[0x38];     // +0xB0
};

static_assert(sizeof(ModEntryView) == 0xE8, "ModEntryView must be 0xE8 bytes");
static_assert(offsetof(ModEntryView, mod_id) == 0x00, "ModEntryView::mod_id offset mismatch");
static_assert(offsetof(ModEntryView, mod_dir) == 0x60, "ModEntryView::mod_dir offset mismatch");
static_assert(offsetof(ModEntryView, mod_hash) == 0xA8, "ModEntryView::mod_hash offset mismatch");

// Entry inside ModRegistryView::items vector (stride 0x70)
struct ModItemView {
    LibstdcxxString item_id;       // +0x00
    LibstdcxxString owner_mod_id;  // +0x20
    uint8_t pad_40[0x30];          // +0x40
};

static_assert(sizeof(ModItemView) == 0x70, "ModItemView must be 0x70 bytes");
static_assert(offsetof(ModItemView, item_id) == 0x00, "ModItemView::item_id offset mismatch");
static_assert(offsetof(ModItemView, owner_mod_id) == 0x20, "ModItemView::owner_mod_id offset mismatch");

// Mod registry view returned by get_mod_registry (0x004CC690)
struct ModRegistryView {
    const ModEntryView* mods;  // +0x00
    size_t mod_count;          // +0x08
    size_t mod_cap;            // +0x10
    uint8_t pad_18[0x18];      // +0x18
    const ModItemView* items;  // +0x30
    size_t item_count;         // +0x38
    size_t item_cap;           // +0x40
};

static_assert(sizeof(ModRegistryView) == 0x48, "ModRegistryView must be 0x48 bytes");
static_assert(offsetof(ModRegistryView, mods) == 0x00, "ModRegistryView::mods offset mismatch");
static_assert(offsetof(ModRegistryView, mod_count) == 0x08, "ModRegistryView::mod_count offset mismatch");
static_assert(offsetof(ModRegistryView, mod_cap) == 0x10, "ModRegistryView::mod_cap offset mismatch");
static_assert(offsetof(ModRegistryView, items) == 0x30, "ModRegistryView::items offset mismatch");
static_assert(offsetof(ModRegistryView, item_count) == 0x38, "ModRegistryView::item_count offset mismatch");
static_assert(offsetof(ModRegistryView, item_cap) == 0x40, "ModRegistryView::item_cap offset mismatch");

} // namespace dtfl
