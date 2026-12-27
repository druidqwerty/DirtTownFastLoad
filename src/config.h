#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace dtfl {

enum class ModPicturesMode { Fast, Skip, Vanilla };

struct Config {
    bool enabled = true;
    bool enable_pack_mmap = true;
    bool enable_asset_cache = true;
    uint32_t asset_cache_mb = 192;
    bool enable_image_cache = true;
    uint32_t image_cache_mb = 128;
    bool enable_data_stamp_cache = true;
    bool enable_skip_gpu_diagnostics = true;
    ModPicturesMode mod_pictures_mode = ModPicturesMode::Fast;
    bool enable_pic_per_item_cache = true;
    uint32_t picture_render_width = 1280;
    uint32_t picture_settle_ticks = 25;
    bool skip_picture_avatar = true;
    bool verbose_log = false;
};

Config DefaultConfig();
Config ParseConfigToml(std::string_view text);
std::string SerializeDefaultConfigToml();
Config LoadOrCreateConfig(const std::wstring& gameDir, bool* createdOut = nullptr);
const char* ModPicturesModeToString(ModPicturesMode mode);

} // namespace dtfl
