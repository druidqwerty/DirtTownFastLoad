#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace dtfl {

struct ResolvedTargets {
    // Allocator / libstdc++ helpers
    uintptr_t game_operator_new = 0;
    uintptr_t std_string_dtor = 0;
    uintptr_t game_operator_delete = 0;

    // Pack / asset I/O
    uintptr_t pack_read_raw = 0;
    uintptr_t read_asset = 0;
    bool read_asset_already_hooked = false;
    uintptr_t get_data_root = 0;
    uintptr_t get_pack_ptr = 0;

    // Image decode
    uintptr_t decode_image = 0;

    // Data stamp
    uintptr_t data_stamp_compute = 0;

    // GPU diagnostics
    uintptr_t ground_probe = 0;
    uintptr_t ground_scan = 0;

    // Mod pictures pipeline
    uintptr_t ensure_mod_pictures = 0;
    uintptr_t take_mod_picture = 0;
    uintptr_t backdrop_build = 0;
    uintptr_t load_skin_mesh = 0;
    uintptr_t get_mod_registry = 0;
    uintptr_t get_user_dir = 0;

    // Per-group readiness flags
    bool has_pack_mmap = false;
    bool has_asset_cache = false;
    bool has_image_cache = false;
    bool has_data_stamp_cache = false;
    bool has_gpu_diag_skip = false;
    bool has_mod_pictures = false;
};

bool ResolveTargetsFromText(
    const uint8_t* textBytes,
    size_t textSize,
    uintptr_t textVA,
    ResolvedTargets& out,
    std::string* diagOut = nullptr
);

bool ResolveTargetsFromModule(
    uintptr_t moduleBase,
    ResolvedTargets& out,
    std::string* diagOut = nullptr
);

} // namespace dtfl
