#include "config.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

namespace dtfl {
namespace {

constexpr uint32_t kMinCacheMb = 16u;
constexpr uint32_t kMaxCacheMb = 1024u;
constexpr uint32_t kMinPictureWidth = 640u;
constexpr uint32_t kMaxPictureWidth = 2560u;
constexpr uint32_t kMinSettleTicks = 10u;
constexpr uint32_t kMaxSettleTicks = 120u;
constexpr size_t kMaxConfigBytes = 1024u * 1024u;

char ToLowerAscii(char c) noexcept {
    if (c >= 'A' && c <= 'Z') {
        return static_cast<char>(c + ('a' - 'A'));
    }
    return c;
}

std::string ToLowerCopy(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char c : sv) {
        out.push_back(ToLowerAscii(c));
    }
    return out;
}

std::string_view TrimAscii(std::string_view sv) noexcept {
    size_t start = 0;
    while (start < sv.size() &&
           (sv[start] == ' ' || sv[start] == '\t' || sv[start] == '\r' || sv[start] == '\n')) {
        ++start;
    }
    size_t end = sv.size();
    while (end > start &&
           (sv[end - 1] == ' ' || sv[end - 1] == '\t' || sv[end - 1] == '\r' || sv[end - 1] == '\n')) {
        --end;
    }
    return sv.substr(start, end - start);
}

std::string_view StripInlineComment(std::string_view line) noexcept {
    bool inDoubleQuote = false;
    bool inSingleQuote = false;
    bool escaped = false;

    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (inDoubleQuote) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                inDoubleQuote = false;
            }
        } else if (inSingleQuote) {
            if (c == '\'') {
                inSingleQuote = false;
            }
        } else {
            if (c == '"') {
                inDoubleQuote = true;
            } else if (c == '\'') {
                inSingleQuote = true;
            } else if (c == '#') {
                return line.substr(0, i);
            }
        }
    }
    return line;
}

std::string UnquoteString(std::string_view val) {
    val = TrimAscii(val);
    if (val.size() >= 2 && val.front() == '"' && val.back() == '"') {
        std::string out;
        out.reserve(val.size() - 2);
        bool escaped = false;
        for (size_t i = 1; i + 1 < val.size(); ++i) {
            const char c = val[i];
            if (escaped) {
                out.push_back(c);
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else {
                out.push_back(c);
            }
        }
        return out;
    }
    if (val.size() >= 2 && val.front() == '\'' && val.back() == '\'') {
        return std::string(val.substr(1, val.size() - 2));
    }
    return std::string(val);
}

bool ParseBool(std::string_view val, bool& out) {
    const std::string lower = ToLowerCopy(TrimAscii(val));
    if (lower == "true") {
        out = true;
        return true;
    }
    if (lower == "false") {
        out = false;
        return true;
    }
    return false;
}

bool ParseInt64(std::string_view val, int64_t& out) {
    val = TrimAscii(val);
    if (val.empty()) {
        return false;
    }

    bool negative = false;
    size_t idx = 0;
    if (val[0] == '-') {
        negative = true;
        idx = 1;
    } else if (val[0] == '+') {
        idx = 1;
    }
    if (idx >= val.size()) {
        return false;
    }

    uint64_t acc = 0;
    bool hasDigit = false;
    bool overflow = false;
    for (; idx < val.size(); ++idx) {
        const char c = val[idx];
        if (c == '_') {
            continue;
        }
        if (c < '0' || c > '9') {
            return false;
        }
        hasDigit = true;
        const uint64_t digit = static_cast<uint64_t>(c - '0');
        if (acc > (static_cast<uint64_t>((std::numeric_limits<int64_t>::max)()) - digit) / 10u) {
            overflow = true;
        } else {
            acc = acc * 10u + digit;
        }
    }

    if (!hasDigit) {
        return false;
    }
    if (overflow) {
        out = negative ? (std::numeric_limits<int64_t>::min)() : (std::numeric_limits<int64_t>::max)();
        return true;
    }
    out = negative ? -static_cast<int64_t>(acc) : static_cast<int64_t>(acc);
    return true;
}

uint32_t ClampU32(int64_t v, uint32_t minVal, uint32_t maxVal) noexcept {
    if (v <= static_cast<int64_t>(minVal)) {
        return minVal;
    }
    if (v >= static_cast<int64_t>(maxVal)) {
        return maxVal;
    }
    return static_cast<uint32_t>(v);
}

uint32_t NormalizePictureWidth(int64_t rawWidth) noexcept {
    const uint32_t clamped = ClampU32(rawWidth, kMinPictureWidth, kMaxPictureWidth);
    const uint32_t rounded = ((clamped + 16u) / 32u) * 32u;
    return std::clamp(rounded, kMinPictureWidth, kMaxPictureWidth);
}

ModPicturesMode ParseModPicturesMode(std::string_view val) {
    const std::string lower = ToLowerCopy(UnquoteString(val));
    if (lower == "adaptive") {
        return ModPicturesMode::Adaptive;
    }
    if (lower == "reuse") {
        return ModPicturesMode::Reuse;
    }
    if (lower == "skip") {
        return ModPicturesMode::Skip;
    }
    if (lower == "vanilla") {
        return ModPicturesMode::Vanilla;
    }
    return ModPicturesMode::Fast;
}

std::wstring BuildConfigPath(const std::wstring& gameDir) {
    if (gameDir.empty()) {
        return L"fast_load_config.toml";
    }
    std::wstring path = gameDir;
    const wchar_t last = path.back();
    if (last != L'\\' && last != L'/') {
        path.push_back(L'\\');
    }
    path.append(L"fast_load_config.toml");
    return path;
}

bool WriteAllToFile(const std::wstring& path, const std::string& content) {
    HANDLE file = CreateFileW(
        path.c_str(),
        GENERIC_WRITE,
        FILE_SHARE_READ,
        nullptr,
        CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }

    bool ok = true;
    size_t offset = 0;
    while (offset < content.size()) {
        const size_t remaining = content.size() - offset;
        const DWORD chunk = remaining > static_cast<size_t>(MAXDWORD)
            ? MAXDWORD
            : static_cast<DWORD>(remaining);
        DWORD written = 0;
        if (!WriteFile(file, content.data() + offset, chunk, &written, nullptr) || written == 0) {
            ok = false;
            break;
        }
        offset += static_cast<size_t>(written);
    }

    CloseHandle(file);
    return ok;
}

} // namespace

const char* ModPicturesModeToString(ModPicturesMode mode) {
    switch (mode) {
        case ModPicturesMode::Fast:
            return "fast";
        case ModPicturesMode::Adaptive:
            return "adaptive";
        case ModPicturesMode::Reuse:
            return "reuse";
        case ModPicturesMode::Skip:
            return "skip";
        case ModPicturesMode::Vanilla:
            return "vanilla";
    }
    return "fast";
}

Config DefaultConfig() {
    return Config{};
}

Config ParseConfigToml(std::string_view text) {
    Config cfg = DefaultConfig();

    // Strip UTF-8 BOM if present
    if (text.size() >= 3 &&
        static_cast<unsigned char>(text[0]) == 0xEFu &&
        static_cast<unsigned char>(text[1]) == 0xBBu &&
        static_cast<unsigned char>(text[2]) == 0xBFu) {
        text.remove_prefix(3);
    }

    size_t pos = 0;
    while (pos < text.size()) {
        size_t lineEnd = text.find('\n', pos);
        if (lineEnd == std::string_view::npos) {
            lineEnd = text.size();
        }
        std::string_view line = text.substr(pos, lineEnd - pos);
        pos = (lineEnd < text.size()) ? (lineEnd + 1) : text.size();

        line = TrimAscii(StripInlineComment(line));
        if (line.empty() || line.front() == '[') {
            continue;
        }

        const size_t eq = line.find('=');
        if (eq == std::string_view::npos) {
            continue;
        }

        const std::string key = ToLowerCopy(TrimAscii(line.substr(0, eq)));
        const std::string_view rawVal = TrimAscii(line.substr(eq + 1));
        if (key.empty() || rawVal.empty()) {
            continue;
        }

        bool bVal = false;
        int64_t iVal = 0;

        if (key == "enabled") {
            if (ParseBool(rawVal, bVal)) {
                cfg.enabled = bVal;
            }
        } else if (key == "enable_pack_mmap") {
            if (ParseBool(rawVal, bVal)) {
                cfg.enable_pack_mmap = bVal;
            }
        } else if (key == "enable_asset_cache") {
            if (ParseBool(rawVal, bVal)) {
                cfg.enable_asset_cache = bVal;
            }
        } else if (key == "asset_cache_mb") {
            if (ParseInt64(rawVal, iVal)) {
                cfg.asset_cache_mb = ClampU32(iVal, kMinCacheMb, kMaxCacheMb);
            }
        } else if (key == "enable_image_cache") {
            if (ParseBool(rawVal, bVal)) {
                cfg.enable_image_cache = bVal;
            }
        } else if (key == "image_cache_mb") {
            if (ParseInt64(rawVal, iVal)) {
                cfg.image_cache_mb = ClampU32(iVal, kMinCacheMb, kMaxCacheMb);
            }
        } else if (key == "enable_data_stamp_cache") {
            if (ParseBool(rawVal, bVal)) {
                cfg.enable_data_stamp_cache = bVal;
            }
        } else if (key == "full_stamp_validation") {
            if (ParseBool(rawVal, bVal)) {
                cfg.full_stamp_validation = bVal;
            }
        } else if (key == "enable_skip_gpu_diagnostics") {
            if (ParseBool(rawVal, bVal)) {
                cfg.enable_skip_gpu_diagnostics = bVal;
            }
        } else if (key == "mod_pictures_mode") {
            cfg.mod_pictures_mode = ParseModPicturesMode(rawVal);
        } else if (key == "enable_pic_per_item_cache") {
            if (ParseBool(rawVal, bVal)) {
                cfg.enable_pic_per_item_cache = bVal;
            }
        } else if (key == "picture_render_width") {
            if (ParseInt64(rawVal, iVal)) {
                cfg.picture_render_width = NormalizePictureWidth(iVal);
            }
        } else if (key == "picture_settle_ticks") {
            if (ParseInt64(rawVal, iVal)) {
                cfg.picture_settle_ticks = ClampU32(iVal, kMinSettleTicks, kMaxSettleTicks);
            }
        } else if (key == "skip_picture_avatar") {
            if (ParseBool(rawVal, bVal)) {
                cfg.skip_picture_avatar = bVal;
            }
        } else if (key == "verbose_log") {
            if (ParseBool(rawVal, bVal)) {
                cfg.verbose_log = bVal;
            }
        }
    }

    return cfg;
}

std::string SerializeDefaultConfigToml() {
    return
        "# Dirt Town: Fast Load configuration / Настройки Dirt Town: Fast Load\n"
        "# Edit this file and restart the game to apply changes.\n"
        "# Измените параметры и перезапустите игру для применения.\n"
        "\n"
        "# Master switch for all accelerations / Главный переключатель мода\n"
        "enabled = true\n"
        "\n"
        "# Memory-map data.pack for zero-seek raw reads / Отображение data.pack в память\n"
        "enable_pack_mmap = true\n"
        "\n"
        "# In-memory LRU cache for raw pack assets (16..1024 MB) / LRU-кэш ассетов из data.pack\n"
        "enable_asset_cache = true\n"
        "asset_cache_mb = 192\n"
        "\n"
        "# In-memory LRU cache for decoded PNG/JPG textures (16..1024 MB) / LRU-кэш декодированных текстур\n"
        "enable_image_cache = true\n"
        "image_cache_mb = 128\n"
        "\n"
        "# Cache data/ directory stamp between launches / Кэш хэша папки data между запусками\n"
        "enable_data_stamp_cache = true\n"
        "\n"
        "# Optional: read the entire pack and tracked files on stamp checks (slower).\n"
        "# Полная сверка архива и отслеживаемых файлов при проверке кэша (медленнее).\n"
        "full_stamp_validation = false\n"
        "\n"
        "# Skip expensive non-dump GPU ground diagnostics on site load / Пропуск диагностических проходов GPU\n"
        "enable_skip_gpu_diagnostics = true\n"
        "\n"
        "# Previews: fast (default), adaptive (12+ pending: cap at 960 px / 20 ticks),\n"
        "# reuse (cached only), skip (no work), vanilla (unmodified).\n"
        "# Превью: fast — ускорение; adaptive — при 12+ новых до 960 пикс. и 20 тиков;\n"
        "# reuse — только из кэша; skip — пропустить; vanilla — как в игре.\n"
        "mod_pictures_mode = \"fast\"\n"
        "\n"
        "# Reuse unchanged per-item mod preview images via hardlinks / Переиспользование неизменённых превью модов\n"
        "enable_pic_per_item_cache = true\n"
        "\n"
        "# Fast / adaptive render width (640..2560, rounded to a multiple of 32; 16:9 height)\n"
        "# Ширина рендера в fast / adaptive (640..2560, кратно 32; высота 16:9)\n"
        "picture_render_width = 1280\n"
        "\n"
        "# Physics settle ticks per preview in fast / adaptive (10..120) / Тики стабилизации физики для превью\n"
        "picture_settle_ticks = 25\n"
        "\n"
        "# Skip loading avatar skin mesh while rendering mod previews / Пропуск загрузки скина аватара в превью\n"
        "skip_picture_avatar = true\n"
        "\n"
        "# Detailed debug logging to dirttown_fast_load.log / Подробное отладочное логирование\n"
        "verbose_log = false\n";
}

Config LoadOrCreateConfig(const std::wstring& gameDir, bool* createdOut) {
    if (createdOut) {
        *createdOut = false;
    }

    const std::wstring cfgPath = BuildConfigPath(gameDir);
    HANDLE file = CreateFileW(
        cfgPath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );

    if (file == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND) {
            const std::string defaultToml = SerializeDefaultConfigToml();
            if (WriteAllToFile(cfgPath, defaultToml) && createdOut) {
                *createdOut = true;
            }
        }
        return DefaultConfig();
    }

    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(file, &fileSize) || fileSize.QuadPart <= 0) {
        CloseHandle(file);
        return DefaultConfig();
    }

    const size_t bytesToRead = static_cast<size_t>(
        (std::min)(static_cast<uint64_t>(fileSize.QuadPart), static_cast<uint64_t>(kMaxConfigBytes))
    );
    std::string content(bytesToRead, '\0');

    size_t totalRead = 0;
    while (totalRead < bytesToRead) {
        const DWORD chunk = static_cast<DWORD>(bytesToRead - totalRead);
        DWORD got = 0;
        if (!ReadFile(file, content.data() + totalRead, chunk, &got, nullptr) || got == 0) {
            break;
        }
        totalRead += static_cast<size_t>(got);
    }
    CloseHandle(file);

    content.resize(totalRead);
    return ParseConfigToml(content);
}

} // namespace dtfl
