#include "lru_cache.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <thread>

namespace {
// Fail one allocation at a time in this standalone executable only.
thread_local int failAfter = -1;
}

void* operator new(std::size_t size) {
    if (failAfter >= 0 && failAfter-- == 0) throw std::bad_alloc();
    if (void* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

namespace {
#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); std::exit(1); \
} } while (false)

void Assets() {
    dtfl::AssetLruCache cache(16);
    const std::string bytes("a\0bc", 4);
    cache.Put("a", bytes);
    auto original = cache.GetShared("a");
    CHECK(original && *original == bytes && original == cache.GetShared("a"));
    std::thread writer([&] { cache.Put("a", "1234"); });
    writer.join();
    CHECK(*original == bytes && cache.GetStats().entryCount == 1);
    for (auto key : {"b", "c", "d"}) cache.Put(key, "abcd");
    auto current = cache.GetShared("a");
    cache.Put("e", "5678");
    CHECK(!cache.GetShared("b") && current && *current == "1234");
    std::string copy;
    CHECK(cache.Get("a", copy) && copy == *current);
    const auto stats = cache.GetStats();
    CHECK(stats.hits == 4 && stats.misses == 1 && stats.evictions == 1);
    CHECK(stats.currentBytes == 16 && stats.entryCount == 4 && stats.inserts == 6);
    cache.Put("a", "12345");
    CHECK(!cache.GetShared("a") && cache.GetStats().currentBytes == 12);
    cache.SetMaxBytes(0);
    CHECK(cache.GetStats().entryCount == 0 && *current == "1234" && *original == bytes);
}

constexpr uint8_t first[] = {1, 2, 3, 4};
constexpr uint8_t second[] = {5, 6, 7, 8, 9, 10, 11, 12};
dtfl::ImageLruCache* active = nullptr;

void* ReplaceDuringRead(size_t size) {
    std::thread writer([] { active->Put("img", 2, 1, second, sizeof second); });
    writer.join();
    return std::malloc(size);
}

void* ClearDuringRead(size_t size) {
    active->Clear();
    return std::malloc(size);
}

void Images() {
    dtfl::ImageLruCache cache(32);
    active = &cache;
    cache.Put("img", 1, 1, first, sizeof first);
    uint8_t sentinel = 0;
    uint8_t* ptr = &sentinel;
    size_t size = 42;
    int32_t w = -1, h = -2;
    CHECK(!cache.GetIntoBuffer("img", w, h, ptr, size, nullptr));
    CHECK(!cache.GetIntoBuffer("absent", w, h, ptr, size, std::malloc));
    CHECK(!cache.GetIntoBuffer("img", w, h, ptr, size, [](size_t) -> void* { return nullptr; }));
    CHECK(w == -1 && h == -2 && ptr == &sentinel && size == 42);
    CHECK(cache.GetIntoBuffer("img", w, h, ptr, size, ReplaceDuringRead));
    CHECK(w == 1 && h == 1 && size == sizeof first && !std::memcmp(ptr, first, size));
    std::free(ptr);
    CHECK(cache.GetStats().entryCount == 1 && cache.GetStats().currentBytes == sizeof second);
    std::vector<uint8_t> copy;
    CHECK(cache.GetCopy("img", w, h, copy) && w == 2 && h == 1);
    CHECK(copy.size() == sizeof second && !std::memcmp(copy.data(), second, copy.size()));
    copy[0] = 0;
    // No intermediate vector allocation is permitted on a hit.
    const std::string key = "img";
    failAfter = 0;
    CHECK(cache.GetIntoBuffer(key, w, h, ptr, size, ClearDuringRead));
    failAfter = -1;
    CHECK(w == 2 && h == 1 && size == sizeof second && !std::memcmp(ptr, second, size));
    std::free(ptr);
    const auto stats = cache.GetStats();
    CHECK(stats.entryCount == 0 && stats.currentBytes == 0 && stats.hits == 4 && stats.misses == 1);
    active = nullptr;
    for (auto k : {"a", "b", "c", "d", "e"}) cache.Put(k, 2, 1, second, sizeof second);
    CHECK(!cache.GetCopy("a", w, h, copy) && cache.GetStats().evictions == 1);
    cache.Put("e", 1, 1, second, sizeof second);
    CHECK(!cache.GetCopy("e", w, h, copy) && cache.GetStats().currentBytes == 24);
}

template<class Cache, class Put>
void CheckRollback(Put put) {
    const std::string key(64, 'x');
    for (int n = 0; n < 64; ++n) {
        Cache cache(1024);
        failAfter = n;
        try {
            put(cache, key);
            failAfter = -1;
            CHECK(n > 0 && cache.GetStats().entryCount == 1);
            return;
        } catch (const std::bad_alloc&) {
            failAfter = -1;
        }
        // Recompute entryCount from the list to expose unindexed nodes.
        cache.SetMaxBytes(1024);
        const auto stats = cache.GetStats();
        CHECK(stats.entryCount == 0 && stats.currentBytes == 0 && stats.inserts == 0);
        put(cache, key);
        CHECK(cache.GetStats().entryCount == 1 && cache.GetStats().currentBytes == 64);
    }
    CHECK(false);
}
} // namespace

int main() {
    Assets();
    Images();
    CheckRollback<dtfl::AssetLruCache>([](auto& c, const auto& k) { c.Put(k, k); });
    CheckRollback<dtfl::ImageLruCache>([](auto& c, const auto& k) {
        const uint8_t pixels[64]{};
        c.Put(k, 4, 4, pixels, sizeof pixels);
    });
    std::puts("PASS: assets, images, reentry, concurrent replacement, insertion rollback");
}
