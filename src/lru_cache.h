#pragma once

#include <cstddef>
#include <cstdint>
#include <list>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

namespace dtfl {

std::string NormalizeAssetKey(std::string_view path);

bool IsImmutableAssetPath(
    std::string_view normalizedPath,
    std::string_view dataRootNormalized,
    bool hasPack) noexcept;

struct CacheStats {
    uint64_t hits = 0;
    uint64_t misses = 0;
    uint64_t inserts = 0;
    uint64_t evictions = 0;
    uint64_t currentBytes = 0;
    uint64_t entryCount = 0;
};

class AssetLruCache {
public:
    explicit AssetLruCache(size_t maxBytes = 192ull * 1024 * 1024);

    AssetLruCache(const AssetLruCache&) = delete;
    AssetLruCache& operator=(const AssetLruCache&) = delete;

    void SetMaxBytes(size_t maxBytes);
    bool Get(const std::string& key, std::string& outBytes);
    void Put(const std::string& key, std::string_view bytes);
    void Clear();
    CacheStats GetStats() const;

private:
    struct Entry {
        std::string key;
        std::string data;
    };

    void EvictIfNeededLocked();

    mutable SRWLOCK lock_ = SRWLOCK_INIT;
    size_t maxBytes_;
    std::list<Entry> lru_;
    std::unordered_map<std::string, std::list<Entry>::iterator> map_;
    CacheStats stats_{};
};

class ImageLruCache {
public:
    explicit ImageLruCache(size_t maxBytes = 128ull * 1024 * 1024);

    ImageLruCache(const ImageLruCache&) = delete;
    ImageLruCache& operator=(const ImageLruCache&) = delete;

    void SetMaxBytes(size_t maxBytes);
    bool GetCopy(
        const std::string& key,
        int32_t& outW,
        int32_t& outH,
        std::vector<uint8_t>& outRgba);
    bool GetIntoBuffer(
        const std::string& key,
        int32_t& outW,
        int32_t& outH,
        uint8_t*& outPtr,
        size_t& outSize,
        void* (*allocFn)(size_t));
    void Put(
        const std::string& key,
        int32_t w,
        int32_t h,
        const uint8_t* rgba,
        size_t byteSize);
    void Clear();
    CacheStats GetStats() const;

private:
    struct Entry {
        std::string key;
        int32_t width = 0;
        int32_t height = 0;
        std::vector<uint8_t> rgba;
    };

    void EvictIfNeededLocked();

    mutable SRWLOCK lock_ = SRWLOCK_INIT;
    size_t maxBytes_;
    std::list<Entry> lru_;
    std::unordered_map<std::string, std::list<Entry>::iterator> map_;
    CacheStats stats_{};
};

} // namespace dtfl
