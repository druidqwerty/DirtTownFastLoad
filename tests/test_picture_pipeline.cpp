// Compile the real detours against local stand-ins for engine callbacks. This
// test never installs a hook, starts a game, or exports a test API from the DLL.
#include "../src/hooks.cpp"
#include "preview_fixture.h"
#include "preview_jpeg.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <thread>

namespace fs = std::filesystem;
namespace dtfl::hooks {
namespace {

#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(#expr); } while (false)

struct Temp {
    fs::path root = fs::temp_directory_path() / (L"dtfl_fixture_" + std::to_wstring(GetCurrentProcessId()) +
                    L"_" + std::to_wstring(GetTickCount64()));
    Temp() { CHECK(fs::create_directory(root)); }
    ~Temp() { std::error_code ec; fs::remove_all(root, ec); }
};

void Write(const fs::path& path, std::string_view bytes) {
    std::ofstream out(path, std::ios::binary);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();
    CHECK(out.good());
}

std::string Read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    CHECK(input.good());
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

LibstdcxxString View(std::string& value) {
    LibstdcxxString s{};
    s._M_p = value.data();
    s._M_len = value.size();
    s._M_cap = value.size();
    return s;
}

void Destroy(void* ptr) {
    auto& s = *static_cast<LibstdcxxString*>(ptr);
    if (s._M_p && s._M_p != s._M_buf) std::free(s._M_p);
    s = {};
}

constexpr size_t kItems = 16;
ModEntryView mod{};
ModItemView items[kItems]{};
ModRegistryView registry{};
LibstdcxxString user{};
fs::path pictures;
std::string jpg;
unsigned calls = 0, renders = 0, reads = 0, images = 0, stamps = 0;
int32_t renderedWidth = 0, renderedHeight = 0;
std::string renderedSettings;

fs::path Target(const ModItemView& it, uint64_t revision) {
    return pictures / FormatModPictureFilename(ToStringView(&it.item_id), revision);
}

bool ReadOriginal(const LibstdcxxString*, LibstdcxxString* out) {
    ++reads;
    return AssignGameString(out, "ticks = 120\n# original settings\n");
}

std::string ReadAsset(std::string path) {
    auto in = View(path);
    LibstdcxxString out{};
    CHECK(Hook_read_asset(&in, &out));
    std::string value(ToStringView(&out));
    Destroy(&out);
    return value;
}

void* Backdrop(void*, void*, void*, void*, void*, int32_t width, int32_t height, void*, void*, uint64_t) {
    renderedWidth = width;
    renderedHeight = height;
    return nullptr;
}

bool Take(void*, void*, void*, void*, void*, int32_t width, float) {
    CHECK(width == 640);
    Hook_backdrop_build(nullptr, nullptr, nullptr, nullptr, nullptr, 2560, 1440, nullptr, nullptr, 0);
    renderedSettings = ReadAsset("data/ui/picture.toml");
    CHECK(ReadAsset("mods/example/ui/picture.toml").find("120") != std::string::npos);
    CHECK(Hook_load_skin_mesh(nullptr, nullptr) == (!tl_picturePass || !g_config.skip_picture_avatar));
    return true;
}

bool Ensure(void*, void*, void*, void*) {
    ++calls;
    bool any = false;
    for (const auto& it : items) {
        const auto dst = Target(it, mod.mod_hash);
        if (fs::exists(dst) || fs::exists(dst.wstring() + L".try")) continue;
        CHECK(Hook_take_mod_picture(nullptr, nullptr, nullptr, nullptr, nullptr, 640, 1.0f));
        ++renders;
        Write(dst, jpg);
        any = true;
    }
    return any;
}

bool Run(ModPicturesMode mode) {
    g_config.mod_pictures_mode = mode;
    const bool result = Hook_ensure_mod_pictures(nullptr, nullptr, nullptr, nullptr);
    CHECK(tl_picturePass == nullptr && tl_inTakeModPicture == 0);
    return result;
}

void TestModes(const fs::path& root) {
    const auto dir = root / L"Машины";
    pictures = root / L"mod-pictures";
    CHECK(fs::create_directory(dir));
    CHECK(fs::create_directory(pictures));
    const auto fixture = MakePreviewJpeg();
    jpg.assign(fixture.begin(), fixture.end());
    std::string profile = WideToUtf8(root.wstring());
    std::string path = WideToUtf8(dir.wstring());
    std::string owner = "fleet";
    std::string ids[kItems];
    user = View(profile);
    mod.mod_id = View(owner);
    mod.mod_dir = View(path);
    mod.mod_hash = 1;
    registry.mods = &mod;
    registry.items = items;
    registry.mod_cap = registry.mod_count = 1;
    registry.item_cap = registry.item_count = kItems;
    std::string manifest = "format=2\nid='fleet'\n";
    for (size_t i = 0; i < kItems; ++i) {
        auto& id = ids[i];
        id = "machine_" + std::to_string(i);
        items[i].item_id = View(id);
        items[i].owner_mod_id = View(owner);
        manifest += "[[item]]\nfile='" + id + ".toml'\nid='" + id + "'\n";
        Write(dir / (id + ".toml"), "mesh='shared.mesh'\nmaterial='mat.toml'\n");
    }
    Write(dir / L"mod.toml", manifest);
    Write(dir / L"mat.toml", "texture='shared.png'\n");
    Write(dir / L"shared.mesh", std::string(524291, 'A'));
    Write(dir / L"shared.png", std::string(13579, 'P'));
    const auto indexPath = (pictures / L"fast_load_pic_index.toml").wstring();
    g_getUserDir = []() -> const LibstdcxxString* { return &user; };
    g_getModRegistry = []() -> const ModRegistryView* { return &registry; };
    g_getPackPtr = []() -> void* { return &registry; };
    g_gameOpNew = std::malloc;
    g_gameOpDelete = std::free;
    g_stdStringDtor = Destroy;
    g_origReadAsset = ReadOriginal;
    g_origEnsureModPictures = Ensure;
    g_origTakeModPicture = Take;
    g_origLoadSkinMesh = [](const LibstdcxxString*, void*) { return true; };
    g_origBackdropBuild = Backdrop;
    CHECK(!Run(ModPicturesMode::Reuse) && !calls && fs::is_empty(pictures));
    CHECK(Run(ModPicturesMode::Adaptive));
    CHECK(calls == 1 && renders == kItems && renderedWidth == 960 && renderedHeight == 540);
    CHECK(renderedSettings == "ticks = 20\n# original settings\n");
    CHECK(g_config.picture_render_width == 1280 && g_config.picture_settle_ticks == 25);
    CHECK(ReadAsset("data/ui/picture.toml") == "ticks = 120\n# original settings\n");
    CHECK(reads == 1 + kItems); // The immutable TOML was read once; modded paths were not cached.
    CHECK(Hook_take_mod_picture(nullptr, nullptr, nullptr, nullptr, nullptr, 640, 1.0f));
    CHECK(renderedWidth == 2560 && renderedHeight == 1440 && renderedSettings.find("120") != std::string::npos);
    PicIndex index;
    CHECK(index.Load(indexPath) && index.Size() == kItems);
    auto before = Read(indexPath);
    CHECK(!Run(ModPicturesMode::Fast) && calls == 2 && renders == kItems && Read(indexPath) == before);
    mod.mod_hash = 2;
    Write(dir / L"machine_3.toml", "mesh='shared.mesh'\npaint='blue'\n");
    CHECK(!Run(ModPicturesMode::Skip) && calls == 2 && !fs::exists(Target(items[0], 2)));
    CHECK(!Run(ModPicturesMode::Reuse) && calls == 2 && renders == kItems);
    for (size_t i = 0; i < kItems; ++i) CHECK(fs::exists(Target(items[i], 2)) == (i != 3));
    CHECK(Run(ModPicturesMode::Adaptive) && renders == kItems + 1);
    CHECK(renderedWidth == 1280 && renderedHeight == 720 && renderedSettings.find("25") != std::string::npos);
    CHECK(index.Load(indexPath) && index.Size() == kItems + 1);

    // A .try marker belongs to the engine. A damaged target isn't ours to replace.
    mod.mod_hash = 3;
    const auto marker = Target(items[0], 3).wstring() + L".try";
    Write(marker, "in progress");
    Write(Target(items[1], 3), "unfinished");
    const auto source = Target(items[2], 2);
    std::string changed = jpg;
    changed[9] = 2; // valid structure, wrong bytes
    CHECK(HasPreviewJpegStructure(changed));
    Write(source, changed);
    const auto prep = PrepassModPictures(pictures.wstring(), CollectModPictureItems(), index);
    CHECK(prep.blocked_targets == 2 && prep.rejected_sources == 1 && prep.need_render == 1);
    CHECK(prep.linked_from_cache == kItems - 3 && prep.scan.manifests == 1);
    CHECK(prep.scan.files_hashed == 2 && prep.scan.shared_hits == 25);
    CHECK(prep.scan.bytes_hashed == 524291 + 13579 && prep.scan.bytes_saved == 13 * 524291 + 12 * 13579);
    CHECK(!fs::exists(Target(items[0], 3)) && Read(marker) == "in progress");
    CHECK(Read(Target(items[1], 3)) == "unfinished" && !fs::exists(Target(items[2], 3)));
    for (const auto& f : fs::directory_iterator(pictures)) CHECK(f.path().extension() != ".tmp");

    // Replacing content at the same size and mtime must affect the next pass.
    const auto mesh = dir / L"shared.mesh";
    const auto mtime = fs::last_write_time(mesh);
    Write(mesh, std::string(524291, 'B'));
    fs::last_write_time(mesh, mtime);
    mod.mod_hash = 4;
    CHECK(!Run(ModPicturesMode::Reuse));
    for (const auto& it : items) CHECK(!fs::exists(Target(it, 4)));
    CHECK(Run(ModPicturesMode::Vanilla) && renderedWidth == 2560 && renderedHeight == 1440);
    CHECK(renderedSettings.find("120") != std::string::npos);
    mod.mod_hash = 5;
    g_config.enable_pic_per_item_cache = false;
    CHECK(!Run(ModPicturesMode::Reuse) && !fs::exists(Target(items[0], 5)));
    CHECK(Run(ModPicturesMode::Adaptive) && renderedWidth == 1280);
    g_config.enable_pic_per_item_cache = true;

    // An old or damaged table cannot seed new links. Existing JPEGs survive.
    before[before.size() / 2] ^= 1;
    Write(indexPath, before);
    CHECK(!index.Load(indexPath) && !index.Size());
    Write(indexPath, "# Dirt Town Fast Load picture cache index v1\n[[pic]]\nitem='machine_0'\n");
    CHECK(!index.Load(indexPath) && !index.Size());
    CHECK(!Run(ModPicturesMode::Reuse) && index.Load(indexPath) && index.Size() == kItems);
    CHECK(Read(Target(items[0], 5)) == jpg);
    uint64_t hash = 0;
    // A workshop refresh between scan and capture must not label a stale image
    // as a new one, whether or not the item had a previous cache entry.
    mod.mod_hash = 6;
    PicturePlan plan;
    PicIndex cold;
    auto one = CollectModPictureItems();
    one.resize(1);
    CHECK(PrepassModPictures(pictures.wstring(), one, cold, &plan).need_render == 1);
    Write(Target(items[0], 6), jpg);
    Write(mesh, std::string(524291, 'C'));
    fs::last_write_time(mesh, mtime);
    CHECK(UpdatePicIndexAfterRender(pictures.wstring(), one, cold, &plan) == 0 && !cold.Size());
    mod.mod_hash = 7;
    one = CollectModPictureItems();
    one.resize(1);
    CHECK(PrepassModPictures(pictures.wstring(), one, index, &plan).need_render == 1);
    Write(Target(items[0], 7), jpg);
    Write(mesh, std::string(524291, 'D'));
    CHECK(UpdatePicIndexAfterRender(pictures.wstring(), one, index, &plan) == 0);
    Write(dir / L"machine_3.toml", "mesh='../outside.mesh'\n");
    CHECK(!ComputeItemVisualHash(dir.wstring(), ids[3], hash));
    Write(dir / L"machine_3.toml", "mesh='missing.mesh'\n");
    CHECK(!ComputeItemVisualHash(dir.wstring(), ids[3], hash));
    Write(dir / L"mod.toml", manifest + "[[item]]\nid='machine_1'\nfile='machine_3.toml'\n");
    CHECK(!ComputeItemVisualHash(dir.wstring(), ids[1], hash));
}

void TestImageAndStamp(const fs::path& root) {
    g_origDecodeImage = [](DecodedImage* output, const LibstdcxxString*) {
        auto pixels = static_cast<uint8_t*>(std::malloc(4));
        CHECK(pixels != nullptr);
        std::memset(pixels, static_cast<int>(++images), 4);
        *output = DecodedImage{1, 1, pixels, 4, 4};
        return output;
    };
    auto sample = [](std::string path) {
        auto name = View(path);
        DecodedImage result{};
        CHECK(Hook_decode_image(&result, &name) == &result);
        CHECK(result.size == 4 && result.capacity == 4 && result.width == 1 && result.height == 1);
        const auto value = result.data[0];
        result.data[0] = 0;
        std::free(result.data);
        return value;
    };
    CHECK(sample("data/p.png") == 1 && sample("data/p.png") == 1 && images == 1);
    CHECK(sample("mods/1/p.png") == 2 && sample("mods/1/p.png") == 3);
    g_gameOpNew = [](size_t) -> void* { return nullptr; };
    CHECK(sample("data/p.png") == 4);
    g_gameOpNew = std::malloc;
    g_origDataStampCompute = [](const LibstdcxxString*) -> uint64_t { return 500 + ++stamps; };
    g_gameDir = root.wstring();
    Write(root / L"dirttown.exe", "test placeholder");
    const auto pack = root / L"data.pack";
    Write(pack, std::string(200000, 'P'));
    g_config.full_stamp_validation = true;
    CHECK(Hook_data_stamp_compute(nullptr) == 501 && Hook_data_stamp_compute(nullptr) == 501 && stamps == 1);
    auto time = fs::last_write_time(pack);
    auto bytes = Read(pack);
    bytes[100000] = 'R';
    Write(pack, bytes);
    fs::last_write_time(pack, time);
    CHECK(Hook_data_stamp_compute(nullptr) == 502 && Hook_data_stamp_compute(nullptr) == 502);
    g_config.full_stamp_validation = false;
    CHECK(Hook_data_stamp_compute(nullptr) == 503 && Hook_data_stamp_compute(nullptr) == 503);
    g_getPackPtr = nullptr;
    CHECK(sample("data/p.png") == 5 && Hook_data_stamp_compute(nullptr) == 504);
}

void TestIndexAndJpeg() {
    PicIndex index;
    const auto original = FormatModPictureFilename("same", 1);
    CHECK(index.Upsert("same", 1, original, 1));
    CHECK(index.Upsert("same", 2, original, 1));
    CHECK(index.Upsert("same", 1, FormatModPictureFilename("same", 2), 1));
    CHECK(index.HasFilename("same", original));
    CHECK(index.Upsert("same", 2, FormatModPictureFilename("same", 3), 2));
    CHECK(!index.HasFilename("same", original));
    for (unsigned rev = 0; rev < 2; ++rev) {
        for (unsigned i = 0; i < 10000; ++i) {
            const auto id = "fleet" + std::to_string(i);
            CHECK(index.Upsert(id, i, FormatModPictureFilename(id, rev), 9));
        }
    }
    CHECK(index.Size() == 10002);
    CHECK(HasPreviewJpegStructure(jpg));
    for (size_t n = 0; n < jpg.size(); ++n) CHECK(!HasPreviewJpegStructure(std::string_view(jpg).substr(0, n)));
    auto bad = jpg;
    bad[4] = bad[5] = static_cast<char>(0xff);
    CHECK(!HasPreviewJpegStructure(bad));
    bad = jpg;
    bad[95] = 3; // three one-bit codes are impossible
    CHECK(!HasPreviewJpegStructure(bad));
    bad = jpg;
    bad[9] = 0; // zero quantizer
    CHECK(!HasPreviewJpegStructure(bad));
    bad = jpg;
    bad[78] = 42; // wrong dimensions
    CHECK(!HasPreviewJpegStructure(bad));
    bad = jpg;
    bad[180] = static_cast<char>(0xff);
    bad[181] = static_cast<char>(0xd9);
    CHECK(!HasPreviewJpegStructure(bad));
}

} // namespace
} // namespace dtfl::hooks

int main() {
    using namespace dtfl::hooks;
    try {
        Temp tmp;
        TestModes(tmp.root);
        TestImageAndStamp(tmp.root);
        TestIndexAndJpeg();
        std::puts("PASS: preview modes, scope, real detours with mock callbacks, JPEG and batch safeguards");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL: %s\n", error.what());
        return 1;
    }
}
