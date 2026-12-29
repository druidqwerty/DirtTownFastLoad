#include "lru_cache.h"

#include <cstring>
#include <utility>

namespace dtfl {

namespace {

inline char AsciiLower(char c) noexcept {
    if (c >= 'A' && c <= 'Z') {
        return static_cast<char>(c - 'A' + 'a');
    }
    return c;
}

inline bool IsSlash(char c) noexcept {
    return c == '/' || c == '\\';
}

inline bool StartsWith(std::string_view s, std::string_view prefix) noexcept {
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

inline bool EndsWith(std::string_view s, std::string_view suffix) noexcept {
    return s.size() >= suffix.size() &&
           s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

inline bool Contains(std::string_view s, std::string_view needle) noexcept {
    return s.find(needle) != std::string_view::npos;
}

struct ExclusiveLockGuard {
    SRWLOCK& lock;
    explicit ExclusiveLockGuard(SRWLOCK& l) noexcept : lock(l) {
        AcquireSRWLockExclusive(&lock);
    }
    ~ExclusiveLockGuard() {
        ReleaseSRWLockExclusive(&lock);
    }
    ExclusiveLockGuard(const ExclusiveLockGuard&) = delete;
    ExclusiveLockGuard& operator=(const ExclusiveLockGuard&) = delete;
};

struct SharedLockGuard {
    SRWLOCK& lock;
    explicit SharedLockGuard(SRWLOCK& l) noexcept : lock(l) {
        AcquireSRWLockShared(&lock);
    }
    ~SharedLockGuard() {
        ReleaseSRWLockShared(&lock);
    }
    SharedLockGuard(const SharedLockGuard&) = delete;
    SharedLockGuard& operator=(const SharedLockGuard&) = delete;
};

// Called under the exclusive lock after a miss. Publish both indices or neither.
template<class List, class Map>
void InsertLocked(List& lru, Map& index, typename List::value_type entry) {
    lru.push_front(std::move(entry));
    try {
        index.emplace(lru.front().key, lru.begin());
    } catch (...) {
        lru.pop_front();
        throw;
    }
}

} // namespace

std::string NormalizeAssetKey(std::string_view path) {
    size_t pos = 0;
    while (pos + 1 < path.size() && path[pos] == '.' && IsSlash(path[pos + 1])) {
        pos += 2;
        while (pos < path.size() && IsSlash(path[pos])) {
            ++pos;
        }
    }

    std::string out;
    out.reserve(path.size() - pos);
    bool prevSlash = false;
    for (size_t i = pos; i < path.size(); ++i) {
        char c = path[i];
        if (IsSlash(c)) {
            if (!prevSlash) {
                out.push_back('/');
                prevSlash = true;
            }
        } else {
            out.push_back(AsciiLower(c));
            prevSlash = false;
        }
    }
    return out;
}

bool IsImmutableAssetPath(
    std::string_view normalizedPath,
    std::string_view dataRootNormalized,
    bool hasPack) noexcept {
    if (normalizedPath.empty()) {
        return false;
    }

    // 1. Always reject ".." traversal segments.
    if (normalizedPath == ".." ||
        StartsWith(normalizedPath, "../") ||
        EndsWith(normalizedPath, "/..") ||
        Contains(normalizedPath, "/../")) {
        return false;
    }

    // 2. Virtual skins belong to dxgi.dll, not the immutable base pack.
    if (StartsWith(normalizedPath, "avatar/dtskins/") ||
        Contains(normalizedPath, "/avatar/dtskins/") ||
        Contains(normalizedPath, "/workshop/")) {
        return false;
    }

    // 3. Always reject mutable user/mod/cache locations.
    static constexpr std::string_view kMutableContains[] = {
        "/appdata/",
        "/saves/",
        "/mod-pictures/",
        "/mods/",
        "/workshop-mods/",
        "/character_skins/",
        "/fast_load_"
    };
    for (std::string_view pat : kMutableContains) {
        if (Contains(normalizedPath, pat)) {
            return false;
        }
    }

    static constexpr std::string_view kMutablePrefixes[] = {
        "appdata/",
        "saves/",
        "mods/",
        "workshop-mods/",
        "mod-pictures/",
        "character_skins/",
        "fast_load_"
    };
    for (std::string_view pat : kMutablePrefixes) {
        if (StartsWith(normalizedPath, pat)) {
            return false;
        }
    }

    // 4. Without data.pack (loose-data modder mode), files on disk may be edited live.
    if (!hasPack) {
        return false;
    }

    // 5. With data.pack, allow paths rooted under dataRootNormalized or known relative pack prefixes.
    std::string_view root = dataRootNormalized;
    while (!root.empty() && root.back() == '/') {
        root.remove_suffix(1);
    }
    if (!root.empty() &&
        normalizedPath.size() > root.size() &&
        normalizedPath.compare(0, root.size(), root) == 0 &&
        normalizedPath[root.size()] == '/') {
        return true;
    }

    if (normalizedPath.find(':') == std::string_view::npos && normalizedPath.front() != '/') {
        static constexpr std::string_view kPackRelativePrefixes[] = {
            "data/",
            "ui/",
            "avatar/",
            "sites/",
            "machines/",
            "textures/",
            "materials/",
            "meshes/",
            "audio/",
            "sounds/",
            "fonts/",
            "shaders/",
            "world/",
            "props/",
            "terrain/",
            "vehicles/"
        };
        for (std::string_view prefix : kPackRelativePrefixes) {
            if (StartsWith(normalizedPath, prefix)) {
                return true;
            }
        }
    }

    return false;
}

// ============================================================================
// AssetLruCache
// ============================================================================

AssetLruCache::AssetLruCache(size_t maxBytes)
    : maxBytes_(maxBytes) {}

void AssetLruCache::SetMaxBytes(size_t maxBytes) {
    ExclusiveLockGuard guard(lock_);
    maxBytes_ = maxBytes;
    EvictIfNeededLocked();
}

std::shared_ptr<const std::string> AssetLruCache::GetShared(const std::string& key) {
    ExclusiveLockGuard guard(lock_);
    auto it = map_.find(key);
    if (it == map_.end()) {
        ++stats_.misses;
        return {};
    }

    lru_.splice(lru_.begin(), lru_, it->second);
    ++stats_.hits;
    return it->second->data;
}

bool AssetLruCache::Get(const std::string& key, std::string& outBytes) {
    auto data = GetShared(key);
    if (!data) return false;
    outBytes = *data;
    return true;
}

void AssetLruCache::Put(const std::string& key, std::string_view bytes) {
    ExclusiveLockGuard guard(lock_);
    auto it = map_.find(key);
    if (bytes.empty() || bytes.size() > maxBytes_ / 4) {
        if (it != map_.end()) {
            stats_.currentBytes -= it->second->data->size();
            lru_.erase(it->second);
            map_.erase(it);
            stats_.entryCount = lru_.size();
            ++stats_.evictions;
        }
        return;
    }

    auto data = std::make_shared<const std::string>(bytes);
    if (it != map_.end()) {
        stats_.currentBytes -= it->second->data->size();
        it->second->data.swap(data);
        lru_.splice(lru_.begin(), lru_, it->second);
    } else {
        InsertLocked(lru_, map_, Entry{key, std::move(data)});
    }
    stats_.currentBytes += bytes.size();
    ++stats_.inserts;
    EvictIfNeededLocked();
}

void AssetLruCache::Clear() {
    ExclusiveLockGuard guard(lock_);
    map_.clear();
    lru_.clear();
    stats_.currentBytes = 0;
    stats_.entryCount = 0;
}

CacheStats AssetLruCache::GetStats() const {
    SharedLockGuard guard(lock_);
    return stats_;
}

void AssetLruCache::EvictIfNeededLocked() {
    while (stats_.currentBytes > maxBytes_ && !lru_.empty()) {
        const auto& victim = lru_.back();
        stats_.currentBytes -= victim.data->size();
        map_.erase(victim.key);
        lru_.pop_back();
        ++stats_.evictions;
    }
    if (maxBytes_ == 0 && !lru_.empty()) {
        stats_.evictions += static_cast<uint64_t>(lru_.size());
        map_.clear();
        lru_.clear();
        stats_.currentBytes = 0;
    }
    stats_.entryCount = static_cast<uint64_t>(lru_.size());
}

// ============================================================================
// ImageLruCache
// ============================================================================

ImageLruCache::ImageLruCache(size_t maxBytes)
    : maxBytes_(maxBytes) {}

void ImageLruCache::SetMaxBytes(size_t maxBytes) {
    ExclusiveLockGuard guard(lock_);
    maxBytes_ = maxBytes;
    EvictIfNeededLocked();
}

std::shared_ptr<const ImageLruCache::Image> ImageLruCache::GetShared(const std::string& key) {
    ExclusiveLockGuard guard(lock_);
    auto it = map_.find(key);
    if (it == map_.end()) {
        ++stats_.misses;
        return {};
    }

    lru_.splice(lru_.begin(), lru_, it->second);
    ++stats_.hits;
    return it->second->data;
}

bool ImageLruCache::GetCopy(
    const std::string& key,
    int32_t& outW,
    int32_t& outH,
    std::vector<uint8_t>& outRgba) {
    auto image = GetShared(key);
    if (!image) return false;
    outRgba = image->rgba;
    outW = image->width;
    outH = image->height;
    return true;
}

bool ImageLruCache::GetIntoBuffer(
    const std::string& key,
    int32_t& outW,
    int32_t& outH,
    uint8_t*& outPtr,
    size_t& outSize,
    void* (*allocFn)(size_t)) {
    if (!allocFn) {
        return false;
    }

    // The allocator may re-enter the cache and even clear it.
    auto image = GetShared(key);
    if (!image) return false;

    const auto& pixels = image->rgba;
    void* mem = allocFn(pixels.size());
    if (!mem) {
        return false;
    }

    std::memcpy(mem, pixels.data(), pixels.size());
    outW = image->width;
    outH = image->height;
    outPtr = static_cast<uint8_t*>(mem);
    outSize = pixels.size();
    return true;
}

void ImageLruCache::Put(
    const std::string& key,
    int32_t w,
    int32_t h,
    const uint8_t* rgba,
    size_t byteSize) {
    ExclusiveLockGuard guard(lock_);
    auto it = map_.find(key);
    if (w <= 0 || h <= 0 || !rgba || byteSize > maxBytes_ / 4 ||
        static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * 4 != byteSize) {
        if (it != map_.end()) {
            stats_.currentBytes -= it->second->data->rgba.size();
            lru_.erase(it->second);
            map_.erase(it);
            stats_.entryCount = lru_.size();
            ++stats_.evictions;
        }
        return;
    }

    auto image = std::make_shared<const Image>(w, h, rgba, byteSize);
    if (it != map_.end()) {
        stats_.currentBytes -= it->second->data->rgba.size();
        it->second->data.swap(image);
        lru_.splice(lru_.begin(), lru_, it->second);
    } else {
        InsertLocked(lru_, map_, Entry{key, std::move(image)});
    }
    stats_.currentBytes += byteSize;
    ++stats_.inserts;
    EvictIfNeededLocked();
}

void ImageLruCache::Clear() {
    ExclusiveLockGuard guard(lock_);
    map_.clear();
    lru_.clear();
    stats_.currentBytes = 0;
    stats_.entryCount = 0;
}

CacheStats ImageLruCache::GetStats() const {
    SharedLockGuard guard(lock_);
    return stats_;
}

void ImageLruCache::EvictIfNeededLocked() {
    while (stats_.currentBytes > maxBytes_ && !lru_.empty()) {
        const auto& victim = lru_.back();
        stats_.currentBytes -= victim.data->rgba.size();
        map_.erase(victim.key);
        lru_.pop_back();
        ++stats_.evictions;
    }
    if (maxBytes_ == 0 && !lru_.empty()) {
        stats_.evictions += static_cast<uint64_t>(lru_.size());
        map_.clear();
        lru_.clear();
        stats_.currentBytes = 0;
    }
    stats_.entryCount = static_cast<uint64_t>(lru_.size());
}

} // namespace dtfl
