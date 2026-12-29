#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace dtfl {

uint64_t ComputeFnv1a64(
    const void* data,
    size_t len,
    uint64_t seed = 14695981039346656037ull) noexcept;

std::wstring Utf8ToWide(std::string_view utf8);
std::string WideToUtf8(std::wstring_view wide);

bool PatchPictureTomlTicks(std::string_view inputToml, uint32_t newTicks, std::string& outToml);
bool StripAvatarTomlForPicture(std::string_view inputToml, std::string& outToml);

struct PicModItemInput {
    std::string mod_id;
    std::string mod_dir;
    uint64_t mod_hash = 0;
    std::string item_id;
};

bool ResolveModItemFileFromModToml(
    const std::wstring& modDir,
    std::string_view itemId,
    std::string& outRelFile);

bool ComputeItemVisualHash(
    const std::wstring& modDir,
    std::string_view itemId,
    uint64_t& outVisualHash,
    std::string* diagOut = nullptr);

// A bounded structural check for Dirt Town's 640x360 baseline previews, not a decoder.
bool IsValidJpegFile(const std::wstring& path, uint64_t* digest = nullptr);

std::string FormatModPictureFilename(std::string_view itemId, uint64_t modHash);

struct PicIndexEntry {
    std::string item_id;
    uint64_t visual_hash = 0;
    std::string cached_filename;
    uint64_t jpeg_hash = 0;
};

class PicIndex {
public:
    bool Load(const std::wstring& indexPath);
    bool SaveAtomic(const std::wstring& indexPath) const;

    const PicIndexEntry* Find(std::string_view itemId, uint64_t visualHash) const;
    bool HasFilename(std::string_view itemId, std::string_view cachedFilename) const;
    bool HasItem(const std::string& itemId) const;
    bool Upsert(std::string_view itemId, uint64_t visualHash, std::string_view cachedFilename, uint64_t jpegHash);
    size_t Size() const noexcept;

private:
    static std::string MakeLookupKey(std::string_view itemId, uint64_t visualHash);
    static std::string MakeItemFileKey(std::string_view itemId, std::string_view cachedFilename);

    std::vector<PicIndexEntry> entries_;
    std::unordered_map<std::string, size_t> lookup_;
    std::unordered_map<std::string, size_t> fileRefs_;
    std::unordered_set<std::string> knownItems_;
};

struct PicScanStats {
    size_t manifests = 0;
    size_t files_hashed = 0;
    size_t shared_hits = 0;
    uint64_t bytes_hashed = 0;
    uint64_t bytes_saved = 0;
};

struct PicPrepassResult {
    size_t total_items = 0;
    size_t already_present = 0;
    size_t linked_from_cache = 0;
    size_t need_render = 0;
    size_t errors = 0;
    size_t rejected_sources = 0;
    size_t blocked_targets = 0;
    PicScanStats scan{};
};

struct PictureWork {
    enum class State { Blocked, Pending, Reused } state = State::Blocked;
    uint64_t visual_hash = 0;
    uint64_t jpeg_hash = 0;
};
using PicturePlan = std::unordered_map<std::string, PictureWork>;

PicPrepassResult PrepassModPictures(
    const std::wstring& modPicturesDir,
    const std::vector<PicModItemInput>& items,
    const PicIndex& index,
    PicturePlan* plan = nullptr,
    bool reuseOnly = false);

size_t UpdatePicIndexAfterRender(
    const std::wstring& modPicturesDir,
    const std::vector<PicModItemInput>& items,
    PicIndex& index,
    const PicturePlan* plan = nullptr,
    PicScanStats* stats = nullptr);

} // namespace dtfl
