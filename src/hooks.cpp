#include "hooks.h"

#include "aob.h"
#include "config.h"
#include "game_abi.h"
#include "logger.h"
#include "lru_cache.h"
#include "pack_mmap.h"
#include "pic_cache.h"
#include "stamp_cache.h"

#include <MinHook.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <new>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace dtfl::hooks {
namespace {

// Exact verified Win64 x64 function signatures (dirttown.exe 0.2.0 d92831bb5c11, staging5)
using FnGameOperatorNew    = void*(__fastcall*)(size_t size);
using FnStdStringDtor      = void(__fastcall*)(void* str);
using FnGameOperatorDelete = void(__fastcall*)(void* ptr);
using FnGetDataRoot        = const LibstdcxxString*(__fastcall*)();
using FnGetPackPtr         = void*(__fastcall*)();
using FnGetModRegistry     = const ModRegistryView*(__fastcall*)();
using FnGetUserDir         = const LibstdcxxString*(__fastcall*)();
using FnPackReadRaw        = bool(__fastcall*)(const LibstdcxxString* packPath, uint64_t offset, void* dst, size_t len);
using FnReadAsset          = bool(__fastcall*)(const LibstdcxxString* path, LibstdcxxString* outBytes);
using FnDecodeImage        = DecodedImage*(__fastcall*)(DecodedImage* outSret, const LibstdcxxString* path);
using FnDataStampCompute   = uint64_t(__fastcall*)(const LibstdcxxString* dataRoot);
using FnGroundProbe        = void(__fastcall*)(void* site, const char* tag, bool dumpMode);
using FnGroundScan         = void(__fastcall*)(void* renderer, const char* tag);
using FnEnsureModPictures  = bool(__fastcall*)(void* a1, void* a2, void* a3, void* a4);
using FnTakeModPicture     = bool(__fastcall*)(void* a1, void* a2, void* a3, void* a4, void* a5, int32_t outWidth, float a7);
using FnBackdropBuild      = void*(__fastcall*)(void* a1, void* a2, void* a3, void* a4, void* a5, int32_t width, int32_t height, void* a8, void* a9, uint64_t a10);
using FnLoadSkinMesh       = bool(__fastcall*)(const LibstdcxxString* path, void* outMesh);

// Initialization & lifecycle state
std::atomic<HMODULE> g_selfModule{nullptr};
std::atomic<bool> g_isTargetGame{false};
std::atomic<bool> g_initDone{false};
std::atomic<bool> g_minhookInitialized{false};
INIT_ONCE g_initOnce = INIT_ONCE_STATIC_INIT;

std::wstring g_gameDir;
Config g_config = DefaultConfig();
ResolvedTargets g_targets{};

// Helper function pointers (non-hooked)
FnGameOperatorNew g_gameOpNew = nullptr;
FnStdStringDtor g_stdStringDtor = nullptr;
FnGameOperatorDelete g_gameOpDelete = nullptr;
FnGetDataRoot g_getDataRoot = nullptr;
FnGetPackPtr g_getPackPtr = nullptr;
FnGetModRegistry g_getModRegistry = nullptr;
FnGetUserDir g_getUserDir = nullptr;

// Original trampolines (MinHook)
FnPackReadRaw g_origPackReadRaw = nullptr;
FnReadAsset g_origReadAsset = nullptr;
FnDecodeImage g_origDecodeImage = nullptr;
FnDataStampCompute g_origDataStampCompute = nullptr;
FnGroundProbe g_origGroundProbe = nullptr;
FnGroundScan g_origGroundScan = nullptr;
FnEnsureModPictures g_origEnsureModPictures = nullptr;
FnTakeModPicture g_origTakeModPicture = nullptr;
FnBackdropBuild g_origBackdropBuild = nullptr;
FnLoadSkinMesh g_origLoadSkinMesh = nullptr;

// Core acceleration subsystems
PackMmap g_packMmap;
AssetLruCache g_assetCache;
ImageLruCache g_imageCache;

// Lazy normalized data_root cache (write-once under SRWLOCK, lock-free read after release)
SRWLOCK g_dataRootLock = SRWLOCK_INIT;
std::atomic<bool> g_dataRootResolved{false};
std::string g_dataRootNorm;

// Atomic telemetry counters
std::atomic<uint64_t> g_packMmapHits{0};
std::atomic<uint64_t> g_packMmapBytes{0};
std::atomic<uint64_t> g_gpuDiagSkipped{0};
std::atomic<uint64_t> g_avatarSkipped{0};
std::atomic<uint64_t> g_backdropResScaled{0};
std::atomic<uint64_t> g_pictureTicksPatched{0};
std::atomic<uint64_t> g_avatarTomlStripped{0};
std::atomic<bool> g_loggedSkipModPictures{false};

// Thread-local re-entrancy & scope guards
struct PicturePass {
    PictureSettings settings;
    size_t attempts = 0;
    size_t succeeded = 0;
};

thread_local PicturePass* tl_picturePass = nullptr;
struct ScopedPicturePass {
    PicturePass* previous = tl_picturePass;
    explicit ScopedPicturePass(PicturePass& pass) noexcept { tl_picturePass = &pass; }
    ~ScopedPicturePass() noexcept { tl_picturePass = previous; }
    ScopedPicturePass(const ScopedPicturePass&) = delete;
    ScopedPicturePass& operator=(const ScopedPicturePass&) = delete;
};
thread_local int tl_inTakeModPicture = 0;
thread_local int tl_inReadAsset = 0;
thread_local int tl_inDecodeImage = 0;

struct ScopedCounter {
    int& counter;
    explicit ScopedCounter(int& c) noexcept : counter(c) { ++counter; }
    ~ScopedCounter() noexcept { --counter; }
    ScopedCounter(const ScopedCounter&) = delete;
    ScopedCounter& operator=(const ScopedCounter&) = delete;
};

double NowMs() noexcept {
    static const double kInvFreqMs = []() noexcept {
        LARGE_INTEGER freq{};
        QueryPerformanceFrequency(&freq);
        return freq.QuadPart > 0 ? (1000.0 / static_cast<double>(freq.QuadPart)) : 0.0;
    }();
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return static_cast<double>(now.QuadPart) * kInvFreqMs;
}

std::wstring GetModuleDirectoryW(HMODULE mod) {
    wchar_t buf[2048]{};
    const DWORD len = GetModuleFileNameW(mod, buf, static_cast<DWORD>(sizeof(buf) / sizeof(buf[0])));
    if (len == 0 || len >= static_cast<DWORD>(sizeof(buf) / sizeof(buf[0]))) {
        return {};
    }
    std::wstring path(buf, len);
    const size_t sep = path.find_last_of(L"\\/");
    if (sep == std::wstring::npos) {
        return {};
    }
    return path.substr(0, sep);
}

bool EndsWith(std::string_view sv, std::string_view suffix) noexcept {
    return sv.size() >= suffix.size() &&
           sv.compare(sv.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::wstring TrimTrailingSlashesW(std::wstring path) {
    while (!path.empty() && (path.back() == L'\\' || path.back() == L'/')) {
        path.pop_back();
    }
    return path;
}

bool SafeReadGameString(const LibstdcxxString* s, std::string& out, size_t maxLen = 4096) {
    out.clear();
    if (!s || !s->_M_p || s->_M_len > maxLen) {
        return false;
    }
    if (s->_M_len > 0) {
        out.assign(s->_M_p, s->_M_len);
    }
    return true;
}

// Safely replaces the contents of a game-owned libstdc++ std::string.
// Allocates new MinGW heap buffer BEFORE freeing old buffer (OOM-safe).
bool AssignGameString(LibstdcxxString* dst, std::string_view data) {
    if (!dst || !g_gameOpNew || !g_stdStringDtor) {
        return false;
    }

    if (data.size() <= 15) {
        if (dst->_M_p && dst->_M_p != dst->_M_buf) {
            g_stdStringDtor(dst);
        }
        if (!data.empty()) {
            std::memcpy(dst->_M_buf, data.data(), data.size());
        }
        dst->_M_buf[data.size()] = '\0';
        dst->_M_p = dst->_M_buf;
        dst->_M_len = data.size();
        return true;
    }

    void* mem = g_gameOpNew(data.size() + 1);
    if (!mem) {
        return false;
    }
    auto* buf = static_cast<char*>(mem);
    std::memcpy(buf, data.data(), data.size());
    buf[data.size()] = '\0';

    if (dst->_M_p && dst->_M_p != dst->_M_buf) {
        g_stdStringDtor(dst);
    }
    dst->_M_p = buf;
    dst->_M_len = data.size();
    dst->_M_cap = data.size();
    return true;
}

std::string_view GetNormalizedDataRoot() {
    if (g_dataRootResolved.load(std::memory_order_acquire)) {
        return g_dataRootNorm;
    }
    if (!g_getDataRoot) {
        return {};
    }

    const LibstdcxxString* rootPtr = g_getDataRoot();
    const std::string_view rootView = ToStringView(rootPtr);
    if (rootView.empty() || rootView.size() > 4096) {
        return {};
    }

    auto normalized = NormalizeAssetKey(rootView);
    while (!normalized.empty() && normalized.back() == '/') normalized.pop_back();
    AcquireSRWLockExclusive(&g_dataRootLock);
    if (!g_dataRootResolved.load(std::memory_order_relaxed)) {
        g_dataRootNorm.swap(normalized);
        g_dataRootResolved.store(true, std::memory_order_release);
    }
    ReleaseSRWLockExclusive(&g_dataRootLock);
    log::Debug("Resolved data_root: %s", g_dataRootNorm.c_str());
    return g_dataRootNorm;
}

bool HasActivePack() noexcept {
    return g_getPackPtr != nullptr && g_getPackPtr() != nullptr;
}

// Cache insertion is optional even when a valid asset has already been loaded.
// Never unwind an allocation failure into the game's non-MSVC call stack.
template<typename Cache, typename... Args>
void TryCache(Cache& cache, const Args&... args) {
    try {
        cache.Put(args...);
    } catch (const std::bad_alloc&) {
        // The engine owns the original result; discard only this cache insert.
    }
}

// ============================================================================
// Detour Hooks
// ============================================================================

bool __fastcall Hook_pack_read_raw(
    const LibstdcxxString* packPath,
    uint64_t offset,
    void* dst,
    size_t len
) {
    if (g_packMmap.IsOpen() && packPath != nullptr) {
        const std::string_view reqPath = ToStringView(packPath);
        if (g_packMmap.MatchesPath(reqPath) && g_packMmap.ReadDecrypted(offset, dst, len)) {
            g_packMmapHits.fetch_add(1, std::memory_order_relaxed);
            g_packMmapBytes.fetch_add(static_cast<uint64_t>(len), std::memory_order_relaxed);
            return true;
        }
    }
    return g_origPackReadRaw(packPath, offset, dst, len);
}

bool __fastcall Hook_read_asset(const LibstdcxxString* path, LibstdcxxString* outBytes) {
    if (tl_inReadAsset > 0 || !path || !outBytes) {
        return g_origReadAsset(path, outBytes);
    }
    ScopedCounter guard(tl_inReadAsset);

    const std::string_view rawPath = ToStringView(path);
    if (rawPath.empty()) {
        return g_origReadAsset(path, outBytes);
    }

    const bool pictureOverride = tl_picturePass != nullptr;
    const bool useCache = g_config.enable_asset_cache && HasActivePack();
    if (!useCache && !pictureOverride) {
        return g_origReadAsset(path, outBytes);
    }
    const std::string normKey = NormalizeAssetKey(rawPath);
    const std::string_view dataRootNorm = GetNormalizedDataRoot();
    const bool packPath = IsImmutableAssetPath(normKey, dataRootNorm, true);
    const bool immutable = useCache && packPath;

    auto fetchOriginalBytes = [&](std::string& origOut, bool& outBytesPopulated) -> bool {
        outBytesPopulated = false;
        if (immutable) {
            if (g_assetCache.Get(normKey, origOut)) {
                return true;
            }
        }
        if (!g_origReadAsset(path, outBytes)) {
            return false;
        }
        outBytesPopulated = true;
        const std::string_view fetched = ToStringView(outBytes);
        origOut.assign(fetched);
        if (immutable) {
            TryCache(g_assetCache, normKey, fetched);
        }
        return true;
    };

    // Picture-mode virtual overrides (strictly scoped to ensure_mod_pictures in Fast mode;
    // NEVER stored in g_assetCache so normal gameplay reads remain untouched).
    if (pictureOverride && (normKey == "avatar.toml" || packPath)) {
        const bool isPictureToml =
            normKey == "ui/picture.toml" || EndsWith(normKey, "/ui/picture.toml");
        if (isPictureToml && tl_picturePass->settings.ticks < 120) {
            std::string orig;
            bool populated = false;
            if (!fetchOriginalBytes(orig, populated)) {
                return false;
            }
            std::string patched;
            if (PatchPictureTomlTicks(orig, tl_picturePass->settings.ticks, patched) &&
                AssignGameString(outBytes, patched)) {
                g_pictureTicksPatched.fetch_add(1, std::memory_order_relaxed);
                return true;
            }
            if (!populated) {
                if (!AssignGameString(outBytes, orig)) {
                    return g_origReadAsset(path, outBytes);
                }
            }
            return true;
        }

        auto matchesDataRootFile = [&](std::string_view relFile) noexcept -> bool {
            if (dataRootNorm.empty()) {
                return false;
            }
            return normKey.size() == dataRootNorm.size() + 1 + relFile.size() &&
                   normKey.compare(0, dataRootNorm.size(), dataRootNorm) == 0 &&
                   normKey[dataRootNorm.size()] == '/' &&
                   normKey.compare(dataRootNorm.size() + 1, relFile.size(), relFile) == 0;
        };

        const bool isAvatarToml =
            (normKey == "avatar.toml") ||
            (normKey == "data/avatar.toml") ||
            EndsWith(normKey, "/data/avatar.toml") ||
            matchesDataRootFile("avatar.toml");
        if (isAvatarToml && tl_inTakeModPicture > 0 && g_config.skip_picture_avatar) {
            std::string orig;
            bool populated = false;
            if (!fetchOriginalBytes(orig, populated)) {
                return false;
            }
            std::string stripped;
            if (StripAvatarTomlForPicture(orig, stripped) &&
                AssignGameString(outBytes, stripped)) {
                g_avatarTomlStripped.fetch_add(1, std::memory_order_relaxed);
                return true;
            }
            if (!populated) {
                if (!AssignGameString(outBytes, orig)) {
                    return g_origReadAsset(path, outBytes);
                }
            }
            return true;
        }
    }

    // Normal immutable RAM LRU cache
    if (immutable) {
        const auto cached = g_assetCache.GetShared(normKey);
        if (cached && AssignGameString(outBytes, *cached)) {
            return true;
        }

        const bool ok = g_origReadAsset(path, outBytes);
        if (ok) {
            TryCache(g_assetCache, normKey, ToStringView(outBytes));
        }
        return ok;
    }

    return g_origReadAsset(path, outBytes);
}

DecodedImage* __fastcall Hook_decode_image(DecodedImage* outSret, const LibstdcxxString* path) {
    if (tl_inDecodeImage > 0 || !outSret || !path ||
        !g_config.enable_image_cache || !g_gameOpNew || !g_gameOpDelete) {
        return g_origDecodeImage(outSret, path);
    }
    ScopedCounter guard(tl_inDecodeImage);

    const std::string_view rawPath = ToStringView(path);
    if (rawPath.empty() || !HasActivePack()) {
        return g_origDecodeImage(outSret, path);
    }
    const std::string cacheKey = NormalizeAssetKey(rawPath);
    // Workshop replacements can preserve both size and timestamp. Let the
    // game and other mods resolve mutable or virtual images on every request.
    if (!IsImmutableAssetPath(cacheKey, GetNormalizedDataRoot(), true)) {
        return g_origDecodeImage(outSret, path);
    }

    int32_t w = 0, h = 0;
    uint8_t* pixels = nullptr;
    size_t bytes = 0;
    if (g_imageCache.GetIntoBuffer(cacheKey, w, h, pixels, bytes, g_gameOpNew)) {
        *outSret = DecodedImage{w, h, pixels, bytes, bytes};
        return outSret;
    }

    DecodedImage* res = g_origDecodeImage(outSret, path);
    if (res != nullptr && res->data != nullptr && res->size > 0 &&
        res->width > 0 && res->height > 0) {
        TryCache(g_imageCache, cacheKey, res->width, res->height, res->data, res->size);
    }
    return res;
}

uint64_t __fastcall Hook_data_stamp_compute(const LibstdcxxString* dataRoot) {
    const double t0 = NowMs();

    StampFingerprint fp{};
    bool fpValid = false;
    std::wstring cachePath;

    if (g_config.enable_data_stamp_cache && HasActivePack() && !g_gameDir.empty()) {
        cachePath = g_gameDir + L"\\fast_load_data_stamp.cache";
        fpValid = ComputeStampFingerprint(g_gameDir, fp, g_config.full_stamp_validation);
        if (fpValid) {
            uint64_t cachedStamp = 0;
            if (LoadCachedDataStamp(cachePath, fp, cachedStamp)) {
                log::Info(
                    "data_stamp HIT: 0x%016llx (%.2f ms)",
                    static_cast<unsigned long long>(cachedStamp),
                    NowMs() - t0
                );
                return cachedStamp;
            }
        }
    }

    const uint64_t stamp = g_origDataStampCompute(dataRoot);
    bool saved = false;
    StampFingerprint after{};
    if (fpValid && !cachePath.empty() &&
        ComputeStampFingerprint(g_gameDir, after, g_config.full_stamp_validation) && after == fp) {
        saved = SaveCachedDataStamp(cachePath, fp, stamp);
    }
    log::Info(
        "data_stamp MISS -> computed 0x%016llx in %.1f ms (cached=%s)",
        static_cast<unsigned long long>(stamp),
        NowMs() - t0,
        saved ? "yes" : "no"
    );
    return stamp;
}

void __fastcall Hook_ground_probe(void* site, const char* tag, bool dumpMode) {
    if (g_config.enable_skip_gpu_diagnostics && !dumpMode) {
        g_gpuDiagSkipped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    g_origGroundProbe(site, tag, dumpMode);
}

void __fastcall Hook_ground_scan(void* renderer, const char* tag) {
    if (g_config.enable_skip_gpu_diagnostics) {
        g_gpuDiagSkipped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    g_origGroundScan(renderer, tag);
}

std::vector<PicModItemInput> CollectModPictureItems() {
    std::vector<PicModItemInput> out;
    if (!g_getModRegistry) {
        return out;
    }

    const ModRegistryView* reg = g_getModRegistry();
    if (!reg) {
        return out;
    }
    if (reg->mod_count > 4096 || reg->item_count > 16384) {
        log::Warn(
            "ModRegistryView bounds rejected (mods=%zu, items=%zu)",
            reg->mod_count, reg->item_count
        );
        return out;
    }
    if ((reg->mod_count > 0 && !reg->mods) || (reg->item_count > 0 && !reg->items)) {
        return out;
    }

    struct ModInfo {
        std::string mod_dir;
        uint64_t mod_hash = 0;
    };
    std::unordered_map<std::string, ModInfo> modsById;
    modsById.reserve(reg->mod_count);

    for (size_t i = 0; i < reg->mod_count; ++i) {
        const ModEntryView& m = reg->mods[i];
        std::string modId;
        std::string modDir;
        if (!SafeReadGameString(&m.mod_id, modId, 4096) || modId.empty()) {
            continue;
        }
        if (!SafeReadGameString(&m.mod_dir, modDir, 4096) || modDir.empty()) {
            continue;
        }
        modsById.emplace(std::move(modId), ModInfo{ std::move(modDir), m.mod_hash });
    }

    out.reserve(reg->item_count);
    for (size_t i = 0; i < reg->item_count; ++i) {
        const ModItemView& it = reg->items[i];
        std::string itemId;
        std::string ownerModId;
        if (!SafeReadGameString(&it.item_id, itemId, 4096) || itemId.empty()) {
            continue;
        }
        if (!SafeReadGameString(&it.owner_mod_id, ownerModId, 4096) || ownerModId.empty()) {
            continue;
        }
        auto found = modsById.find(ownerModId);
        if (found == modsById.end()) {
            continue;
        }
        PicModItemInput entry{};
        entry.mod_id = std::move(ownerModId);
        entry.mod_dir = found->second.mod_dir;
        entry.mod_hash = found->second.mod_hash;
        entry.item_id = std::move(itemId);
        out.push_back(std::move(entry));
    }

    return out;
}

bool __fastcall Hook_ensure_mod_pictures(void* a1, void* a2, void* a3, void* a4) {
    if (g_config.mod_pictures_mode == ModPicturesMode::Skip) {
        if (!g_loggedSkipModPictures.exchange(true, std::memory_order_relaxed)) {
            log::Info("ensure_mod_pictures skipped (mod_pictures_mode = skip)");
        }
        return false;
    }
    if (g_config.mod_pictures_mode == ModPicturesMode::Vanilla) {
        return g_origEnsureModPictures(a1, a2, a3, a4);
    }

    const bool reuseOnly = g_config.mod_pictures_mode == ModPicturesMode::Reuse;
    const double t0 = NowMs();

    std::vector<PicModItemInput> items;
    std::wstring modPicturesDir;
    std::wstring indexPath;
    PicIndex picIndex;
    PicturePlan plan;
    PicPrepassResult prepass{};
    bool usedPerItemCache = false;

    // Never let a cache allocation failure change the number of calls to the engine.
    try {
        if (g_config.enable_pic_per_item_cache && g_getModRegistry && g_getUserDir) {
            std::string userDir;
            if (SafeReadGameString(g_getUserDir(), userDir, 4096) && !userDir.empty()) {
                const auto root = TrimTrailingSlashesW(Utf8ToWide(userDir));
                if (!root.empty()) {
                    modPicturesDir = root + L"\\mod-pictures";
                    indexPath = modPicturesDir + L"\\fast_load_pic_index.toml";
                    items = CollectModPictureItems();
                    if (!items.empty()) {
                        picIndex.Load(indexPath);
                        prepass = PrepassModPictures(modPicturesDir, items, picIndex, &plan, reuseOnly);
                        usedPerItemCache = true;
                    }
                }
            }
        }
    } catch (const std::bad_alloc&) {
        log::Warn("Preview index unavailable: not enough memory; skipping cache maintenance.");
    }

    const double t1 = NowMs();
    PicturePass pass{SelectPictureSettings(g_config, prepass.need_render)};
    bool ret = false;
    if (!reuseOnly) {
        ScopedPicturePass scope(pass);
        ret = g_origEnsureModPictures(a1, a2, a3, a4);
    }
    const double t2 = NowMs();
    PicScanStats post{};
    size_t indexed = 0;
    if (usedPerItemCache) {
        try {
            indexed = UpdatePicIndexAfterRender(modPicturesDir, items, picIndex, &plan, &post);
            if (indexed && !picIndex.SaveAtomic(indexPath)) {
                log::Warn("Preview index write failed; existing game pictures left in place.");
            }
        } catch (const std::bad_alloc&) {
            log::Warn("Preview index update skipped: not enough memory.");
        }
    }

    const double t3 = NowMs();
    const auto& scan = prepass.scan;
    const CacheStats assetStats = g_assetCache.GetStats();
    const CacheStats imgStats = g_imageCache.GetStats();
    // need_render is only an estimate: e.g. the game honors its own .try markers.
    log::Info(
        "Previews %s %.1f ms (scan=%.1f game=%.1f index=%.1f): items=%zu present=%zu reused=%zu "
        "pendingBeforeRender=%zu attempts=%zu succeeded=%zu indexed=%zu blocked=%zu rejected=%zu "
        "scanErrors=%zu width=%u ticks=%u",
        ModPicturesModeToString(g_config.mod_pictures_mode), t3 - t0, t1 - t0, t2 - t1, t3 - t2,
        prepass.total_items, prepass.already_present, prepass.linked_from_cache, prepass.need_render,
        pass.attempts, pass.succeeded, indexed, prepass.blocked_targets, prepass.rejected_sources,
        prepass.errors, reuseOnly ? 0u : pass.settings.width, reuseOnly ? 0u : pass.settings.ticks);
    log::Info(
        "Preview I/O: manifests=%zu files=%zu sharedHits=%zu hashedBytes=%llu savedBytes=%llu | "
        "packMmap=%llu assetHits=%llu/%llu imgHits=%llu/%llu gpuDiagSkipped=%llu avatarSkipped=%llu",
        scan.manifests + post.manifests, scan.files_hashed + post.files_hashed,
        scan.shared_hits + post.shared_hits, scan.bytes_hashed + post.bytes_hashed,
        scan.bytes_saved + post.bytes_saved, g_packMmapHits.load(std::memory_order_relaxed),
        assetStats.hits, assetStats.hits + assetStats.misses, imgStats.hits, imgStats.hits + imgStats.misses,
        g_gpuDiagSkipped.load(std::memory_order_relaxed), g_avatarSkipped.load(std::memory_order_relaxed));

    return ret;
}

bool __fastcall Hook_take_mod_picture(
    void* a1,
    void* a2,
    void* a3,
    void* a4,
    void* a5,
    int32_t outWidth,
    float a7
) {
    ScopedCounter guard(tl_inTakeModPicture);
    const bool ok = g_origTakeModPicture(a1, a2, a3, a4, a5, outWidth, a7);
    if (tl_picturePass) {
        ++tl_picturePass->attempts;
        if (ok) ++tl_picturePass->succeeded;
    }
    return ok;
}

void* __fastcall Hook_backdrop_build(
    void* a1,
    void* a2,
    void* a3,
    void* a4,
    void* a5,
    int32_t width,
    int32_t height,
    void* a8,
    void* a9,
    uint64_t a10
) {
    if (tl_picturePass && tl_inTakeModPicture > 0 &&
        width == 2560 &&
        height == 1440 &&
        tl_picturePass->settings.width < 2560) {
        width = static_cast<int32_t>(tl_picturePass->settings.width);
        height = (width * 9) / 16;
        g_backdropResScaled.fetch_add(1, std::memory_order_relaxed);
    }
    return g_origBackdropBuild(a1, a2, a3, a4, a5, width, height, a8, a9, a10);
}

bool __fastcall Hook_load_skin_mesh(const LibstdcxxString* path, void* outMesh) {
    if (tl_picturePass && tl_inTakeModPicture > 0 &&
        g_config.skip_picture_avatar) {
        g_avatarSkipped.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    return g_origLoadSkinMesh(path, outMesh);
}

// ============================================================================
// One-Time Initialization (outside DllMain Loader Lock)
// ============================================================================

BOOL CALLBACK InitOnceCallback(PINIT_ONCE /*initOnce*/, PVOID /*param*/, PVOID* /*context*/) {
    const double t0 = NowMs();

    HMODULE self = g_selfModule.load(std::memory_order_acquire);
    g_gameDir = GetModuleDirectoryW(self);
    if (g_gameDir.empty()) {
        g_gameDir = GetModuleDirectoryW(GetModuleHandleW(nullptr));
    }

    bool createdConfig = false;
    g_config = LoadOrCreateConfig(g_gameDir, &createdConfig);
    log::Init(g_gameDir + L"\\dirttown_fast_load.log", g_config.verbose_log);

    log::Info(
        "Dirt Town: Fast Load v" DTFL_VERSION " starting (configCreated=%s, enabled=%s, packMmap=%s, "
        "assetCache=%s/%uMB, imageCache=%s/%uMB, dataStamp=%s, skipGpuDiag=%s, "
        "modPictures=%s, picPerItem=%s, picWidth=%u, picTicks=%u, skipPicAvatar=%s, verbose=%s)",
        createdConfig ? "yes" : "no",
        g_config.enabled ? "true" : "false",
        g_config.enable_pack_mmap ? "true" : "false",
        g_config.enable_asset_cache ? "true" : "false",
        static_cast<unsigned int>(g_config.asset_cache_mb),
        g_config.enable_image_cache ? "true" : "false",
        static_cast<unsigned int>(g_config.image_cache_mb),
        !g_config.enable_data_stamp_cache ? "off" : (g_config.full_stamp_validation ? "full" : "quick"),
        g_config.enable_skip_gpu_diagnostics ? "true" : "false",
        ModPicturesModeToString(g_config.mod_pictures_mode),
        g_config.enable_pic_per_item_cache ? "true" : "false",
        static_cast<unsigned int>(g_config.picture_render_width),
        static_cast<unsigned int>(g_config.picture_settle_ticks),
        g_config.skip_picture_avatar ? "true" : "false",
        g_config.verbose_log ? "true" : "false"
    );

    if (!g_config.enabled) {
        log::Info("Mod disabled via fast_load_config.toml (enabled = false); leaving game untouched.");
        return TRUE;
    }

    const uintptr_t exeBase = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    std::string diag;
    const bool anyReady = ResolveTargetsFromModule(exeBase, g_targets, &diag);
    if (!diag.empty()) {
        log::Info("AOB scan: %s", diag.c_str());
    }
    if (g_targets.read_asset_already_hooked) {
        log::Info("Coexistence: read_asset already hooked (likely dxgi.dll); chaining safely.");
    }
    if (!anyReady) {
        log::Warn("No AOB feature groups matched current executable; zero hooks installed.");
        return TRUE;
    }

    // Store helper pointers
    g_gameOpNew = reinterpret_cast<FnGameOperatorNew>(g_targets.game_operator_new);
    g_stdStringDtor = reinterpret_cast<FnStdStringDtor>(g_targets.std_string_dtor);
    g_gameOpDelete = reinterpret_cast<FnGameOperatorDelete>(g_targets.game_operator_delete);
    g_getDataRoot = reinterpret_cast<FnGetDataRoot>(g_targets.get_data_root);
    g_getPackPtr = reinterpret_cast<FnGetPackPtr>(g_targets.get_pack_ptr);
    g_getModRegistry = reinterpret_cast<FnGetModRegistry>(g_targets.get_mod_registry);
    g_getUserDir = reinterpret_cast<FnGetUserDir>(g_targets.get_user_dir);

    // Open memory-mapped data.pack
    if (g_config.enable_pack_mmap && g_targets.has_pack_mmap && !g_gameDir.empty()) {
        const std::wstring packPathW = g_gameDir + L"\\data.pack";
        const std::string packPathU8 = WideToUtf8(packPathW);
        if (g_packMmap.Open(packPathW, packPathU8)) {
            log::Info(
                "PackMmap mapped data.pack (%llu bytes)",
                static_cast<unsigned long long>(g_packMmap.FileSize())
            );
        } else {
            log::Warn("PackMmap could not open data.pack (missing or loose-data mode); pack_read_raw hook disabled.");
        }
    }

    // Configure bounded RAM LRU caches
    g_assetCache.SetMaxBytes(static_cast<size_t>(g_config.asset_cache_mb) * 1024ull * 1024ull);
    g_imageCache.SetMaxBytes(static_cast<size_t>(g_config.image_cache_mb) * 1024ull * 1024ull);

    // Coordinate with dxgi.dll (e.g. Character Skins) BEFORE initializing/enabling MinHook:
    // SDL3 loads WinPixEventRuntime.dll right before CreateDXGIFactory1(), where dxgi.dll
    // lazily scans read_asset from byte 0 without 0xE9 tolerance. Because InitWorkerThread
    // runs off the main thread, waiting here never blocks CreateDXGIFactory1().
    if (!g_gameDir.empty() && g_targets.read_asset != 0 && !g_targets.read_asset_already_hooked) {
        const auto fileExistsW = [](const std::wstring& path) noexcept -> bool {
            const DWORD attrs = GetFileAttributesW(path.c_str());
            return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
        };

        const std::wstring dxgiPath = g_gameDir + L"\\dxgi.dll";
        if (fileExistsW(dxgiPath)) {
            const bool hasSkinsToml = fileExistsW(g_gameDir + L"\\character_skins\\skins.toml");
            const double timeoutMs = hasSkinsToml ? 1500.0 : 300.0;
            const double waitStartMs = NowMs();
            const auto* readAssetEntry =
                reinterpret_cast<const volatile uint8_t*>(g_targets.read_asset);

            bool observedJmp = false;
            for (;;) {
                if (*readAssetEntry == 0xE9u) {
                    observedJmp = true;
                    break;
                }
                if ((NowMs() - waitStartMs) >= timeoutMs) {
                    break;
                }
                Sleep(5);
            }

            const double waitedMs = NowMs() - waitStartMs;
            if (observedJmp) {
                // Allow dxgi.dll to finish MH_EnableHook for its remaining hooks and exit Freeze().
                Sleep(25);
                g_targets.read_asset_already_hooked = true;
                log::Info(
                    "Coexistence: observed dxgi.dll hook on read_asset after %.1f ms (+25 ms settle); chaining safely.",
                    waitedMs
                );
            } else {
                log::Info(
                    "Coexistence: dxgi.dll present (skins.toml=%s) but read_asset remained unhooked after %.1f ms; proceeding.",
                    hasSkinsToml ? "yes" : "no",
                    waitedMs
                );
            }
        }
    }

    const MH_STATUS mhInit = MH_Initialize();
    if (mhInit != MH_OK && mhInit != MH_ERROR_ALREADY_INITIALIZED) {
        log::Error("MH_Initialize failed: %s", MH_StatusToString(mhInit));
        return TRUE;
    }
    g_minhookInitialized.store(true, std::memory_order_release);

    std::string hookNames;
    int hooksInstalled = 0;

    auto installHook = [&](const char* name, uintptr_t targetAddr, void* detour, void** origOut) {
        if (targetAddr == 0) {
            return;
        }
        const MH_STATUS st = MH_CreateHook(
            reinterpret_cast<LPVOID>(targetAddr),
            detour,
            origOut
        );
        if (st != MH_OK) {
            log::Error("MH_CreateHook(%s) failed: %s", name, MH_StatusToString(st));
            return;
        }
        if (!hookNames.empty()) {
            hookNames.append(", ");
        }
        hookNames.append(name);
        ++hooksInstalled;
    };

    if (g_config.enable_pack_mmap && g_targets.has_pack_mmap && g_packMmap.IsOpen()) {
        installHook(
            "pack_read_raw",
            g_targets.pack_read_raw,
            reinterpret_cast<void*>(&Hook_pack_read_raw),
            reinterpret_cast<void**>(&g_origPackReadRaw)
        );
    }

    // Hook read_asset whenever asset_cache is enabled OR mod_pictures Fast mode needs TOML overrides
    const bool needReadAssetHook =
        g_targets.has_asset_cache &&
        (g_config.enable_asset_cache || RendersFastPictures(g_config.mod_pictures_mode));
    if (needReadAssetHook) {
        installHook(
            "read_asset",
            g_targets.read_asset,
            reinterpret_cast<void*>(&Hook_read_asset),
            reinterpret_cast<void**>(&g_origReadAsset)
        );
    }

    if (g_config.enable_image_cache && g_targets.has_image_cache) {
        installHook(
            "decode_image",
            g_targets.decode_image,
            reinterpret_cast<void*>(&Hook_decode_image),
            reinterpret_cast<void**>(&g_origDecodeImage)
        );
    }

    if (g_config.enable_data_stamp_cache && g_targets.has_data_stamp_cache) {
        installHook(
            "data_stamp_compute",
            g_targets.data_stamp_compute,
            reinterpret_cast<void*>(&Hook_data_stamp_compute),
            reinterpret_cast<void**>(&g_origDataStampCompute)
        );
    }

    if (g_config.enable_skip_gpu_diagnostics && g_targets.has_gpu_diag_skip) {
        installHook(
            "ground_probe",
            g_targets.ground_probe,
            reinterpret_cast<void*>(&Hook_ground_probe),
            reinterpret_cast<void**>(&g_origGroundProbe)
        );
        installHook(
            "ground_scan",
            g_targets.ground_scan,
            reinterpret_cast<void*>(&Hook_ground_scan),
            reinterpret_cast<void**>(&g_origGroundScan)
        );
    }

    if (g_config.mod_pictures_mode != ModPicturesMode::Vanilla && g_targets.has_mod_pictures) {
        installHook(
            "ensure_mod_pictures",
            g_targets.ensure_mod_pictures,
            reinterpret_cast<void*>(&Hook_ensure_mod_pictures),
            reinterpret_cast<void**>(&g_origEnsureModPictures)
        );
        if (RendersFastPictures(g_config.mod_pictures_mode)) {
            if (g_targets.take_mod_picture != 0) {
                installHook(
                    "take_mod_picture",
                    g_targets.take_mod_picture,
                    reinterpret_cast<void*>(&Hook_take_mod_picture),
                    reinterpret_cast<void**>(&g_origTakeModPicture)
                );
            }
            if (g_targets.backdrop_build != 0) {
                installHook(
                    "backdrop_build",
                    g_targets.backdrop_build,
                    reinterpret_cast<void*>(&Hook_backdrop_build),
                    reinterpret_cast<void**>(&g_origBackdropBuild)
                );
            }
            if (g_targets.load_skin_mesh != 0) {
                installHook(
                    "load_skin_mesh",
                    g_targets.load_skin_mesh,
                    reinterpret_cast<void*>(&Hook_load_skin_mesh),
                    reinterpret_cast<void**>(&g_origLoadSkinMesh)
                );
            }
        }
    }

    if (hooksInstalled > 0) {
        const MH_STATUS mhEn = MH_EnableHook(MH_ALL_HOOKS);
        if (mhEn != MH_OK) {
            log::Error("MH_EnableHook failed: %s; activation could be partial.", MH_StatusToString(mhEn));
            return TRUE;
        }
    }

    log::Info(
        "Initialized %d hook(s) in %.2f ms: [%s]",
        hooksInstalled,
        NowMs() - t0,
        hookNames.empty() ? "none" : hookNames.c_str()
    );
    return TRUE;
}

DWORD WINAPI InitWorkerThread(LPVOID /*param*/) {
    EnsureInitialized();
    return 0;
}

} // namespace

void OnProcessAttach(HMODULE selfModule) {
    g_selfModule.store(selfModule, std::memory_order_release);
    g_isTargetGame.store(true, std::memory_order_release);

    HANDLE hThread = CreateThread(nullptr, 0, InitWorkerThread, nullptr, 0, nullptr);
    if (hThread != nullptr) {
        CloseHandle(hThread);
    }
}

void EnsureInitialized() {
    if (!g_isTargetGame.load(std::memory_order_acquire)) {
        return;
    }
    InitOnceExecuteOnce(&g_initOnce, InitOnceCallback, nullptr, nullptr);
    g_initDone.store(true, std::memory_order_release);
}

bool IsInitDone() noexcept {
    return g_initDone.load(std::memory_order_acquire);
}

void OnProcessDetach(bool processTerminating) {
    if (processTerminating) {
        // Never take locks or uninitialize MinHook during OS process teardown.
        return;
    }

    if (g_minhookInitialized.exchange(false, std::memory_order_acq_rel)) {
        MH_DisableHook(MH_ALL_HOOKS);
        MH_Uninitialize();
    }

    g_packMmap.Close();

    if (g_initDone.load(std::memory_order_acquire)) {
        const CacheStats assetStats = g_assetCache.GetStats();
        const CacheStats imgStats = g_imageCache.GetStats();
        log::Info(
            "Shutting down: packMmap=%llu (%llu bytes) | assetHits=%llu/%llu (%llu evict) | "
            "imgHits=%llu/%llu (%llu evict) | gpuDiagSkipped=%llu | avatarSkipped=%llu | "
            "backdropScaled=%llu | picTicksPatched=%llu | avatarTomlStripped=%llu",
            static_cast<unsigned long long>(g_packMmapHits.load(std::memory_order_relaxed)),
            static_cast<unsigned long long>(g_packMmapBytes.load(std::memory_order_relaxed)),
            static_cast<unsigned long long>(assetStats.hits),
            static_cast<unsigned long long>(assetStats.hits + assetStats.misses),
            static_cast<unsigned long long>(assetStats.evictions),
            static_cast<unsigned long long>(imgStats.hits),
            static_cast<unsigned long long>(imgStats.hits + imgStats.misses),
            static_cast<unsigned long long>(imgStats.evictions),
            static_cast<unsigned long long>(g_gpuDiagSkipped.load(std::memory_order_relaxed)),
            static_cast<unsigned long long>(g_avatarSkipped.load(std::memory_order_relaxed)),
            static_cast<unsigned long long>(g_backdropResScaled.load(std::memory_order_relaxed)),
            static_cast<unsigned long long>(g_pictureTicksPatched.load(std::memory_order_relaxed)),
            static_cast<unsigned long long>(g_avatarTomlStripped.load(std::memory_order_relaxed))
        );
        log::Shutdown();
    }
}

} // namespace dtfl::hooks
