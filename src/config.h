#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace dtfl {

enum class ModPicturesMode { Fast, Adaptive, Reuse, Skip, Vanilla };

constexpr bool RendersFastPictures(ModPicturesMode mode) noexcept {
    return mode == ModPicturesMode::Fast || mode == ModPicturesMode::Adaptive;
}

struct Config {
    bool enabled = true;
    bool enable_pack_mmap = true;
    bool enable_asset_cache = true;
    uint32_t asset_cache_mb = 192;
    bool enable_image_cache = true;
    uint32_t image_cache_mb = 128;
    bool enable_data_stamp_cache = true;
    bool full_stamp_validation = false;
    bool enable_skip_gpu_diagnostics = true;
    ModPicturesMode mod_pictures_mode = ModPicturesMode::Fast;
    bool enable_pic_per_item_cache = true;
    uint32_t picture_render_width = 1280;
    uint32_t picture_settle_ticks = 25;
    bool skip_picture_avatar = true;
    bool verbose_log = false;
};

struct PictureSettings {
    uint32_t width;
    uint32_t ticks;
};

// A large *remaining* batch gets a cheaper pass; ready pictures never count.
// Never override a player's lower limits or change the saved configuration.
constexpr PictureSettings SelectPictureSettings(const Config& cfg, size_t pending) noexcept {
    const bool burst = cfg.mod_pictures_mode == ModPicturesMode::Adaptive && pending >= 12;
    return {
        burst && cfg.picture_render_width > 960 ? 960u : cfg.picture_render_width,
        burst && cfg.picture_settle_ticks > 20 ? 20u : cfg.picture_settle_ticks
    };
}

Config DefaultConfig();
Config ParseConfigToml(std::string_view text);
std::string SerializeDefaultConfigToml();
Config LoadOrCreateConfig(const std::wstring& gameDir, bool* createdOut = nullptr);
const char* ModPicturesModeToString(ModPicturesMode mode);

} // namespace dtfl
