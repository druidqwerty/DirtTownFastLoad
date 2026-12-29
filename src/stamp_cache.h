#pragma once

#include <cstdint>
#include <string>

namespace dtfl {

struct StampFingerprint {
    uint32_t format_version = 1;

    uint64_t exe_size = 0;
    uint64_t exe_mtime = 0;
    uint32_t exe_timestamp = 0;
    uint32_t exe_checksum = 0;

    uint64_t pack_size = 0;
    uint64_t pack_mtime = 0;
    uint64_t pack_edge_hash = 0;

    bool dxgi_present = false;
    uint64_t dxgi_size = 0;
    uint64_t dxgi_mtime = 0;

    bool skins_toml_present = false;
    uint64_t skins_toml_size = 0;
    uint64_t skins_toml_mtime = 0;
    uint64_t skins_toml_hash = 0;

    bool version_dll_present = false;
    uint64_t version_dll_size = 0;
    uint64_t version_dll_mtime = 0;

    // Version 2 only. The pack is streamed once instead of sampling its edges.
    uint64_t exe_hash = 0;
    uint64_t pack_hash = 0;
    uint64_t dxgi_hash = 0;
    uint64_t version_dll_hash = 0;

    bool operator==(const StampFingerprint& o) const noexcept;
    bool operator!=(const StampFingerprint& o) const noexcept { return !(*this == o); }
};

bool ComputeStampFingerprint(const std::wstring& gameDir, StampFingerprint& out, bool full = false);

bool LoadCachedDataStamp(
    const std::wstring& cachePath,
    const StampFingerprint& expected,
    uint64_t& outStamp);

bool SaveCachedDataStamp(
    const std::wstring& cachePath,
    const StampFingerprint& fp,
    uint64_t stamp);

} // namespace dtfl
