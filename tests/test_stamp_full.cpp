#include "stamp_cache.h"
#include "pic_cache.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

namespace {
namespace fs = std::filesystem;
using namespace dtfl;

#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(#expr); } while (false)

struct Fixture {
    fs::path dir = fs::temp_directory_path() / (L"dtfl_stamp_full_" +
        std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount64()));
    fs::path cache = dir / L"stamp.cache";
    Fixture() { CHECK(fs::create_directory(dir)); }
    ~Fixture() { std::error_code ec; fs::remove_all(dir, ec); }
};

void Write(const fs::path& path, const std::string& bytes) {
    std::ofstream file(path, std::ios::binary);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    file.close();
    CHECK(file.good());
}

void Mutation(const wchar_t* name, bool fastDetects, size_t offset) {
    Fixture f;
    Write(f.dir / L"dirttown.exe", std::string(4096, 'E'));
    Write(f.dir / L"data.pack", std::string(3 * 65536 + 17, 'P'));
    Write(f.dir / L"dxgi.dll", "dxgi");
    Write(f.dir / L"VERSION.dll", "version");
    CHECK(fs::create_directory(f.dir / L"character_skins"));
    Write(f.dir / L"character_skins/skins.toml", "id=1");
    const auto dir = f.dir.wstring();
    StampFingerprint quick, full;
    CHECK(ComputeStampFingerprint(dir, quick));
    CHECK(ComputeStampFingerprint(dir, full, true));
    CHECK(quick.format_version == 1 && full.format_version == 2 && quick != full);
    CHECK(quick.skins_toml_hash == ComputeFnv1a64("id=1", 4));
    const auto fastCache = (f.dir / L"fast.cache").wstring();
    CHECK(SaveCachedDataStamp(fastCache, quick, 42));
    CHECK(SaveCachedDataStamp(f.cache.wstring(), full, 43));
    uint64_t stamp = 0;
    CHECK(LoadCachedDataStamp(fastCache, quick, stamp) && stamp == 42);
    CHECK(!LoadCachedDataStamp(fastCache, full, stamp));
    CHECK(LoadCachedDataStamp(f.cache.wstring(), full, stamp) && stamp == 43);
    CHECK(!LoadCachedDataStamp(f.cache.wstring(), quick, stamp));

    const auto path = f.dir / name;
    const auto time = fs::last_write_time(path);
    const auto size = fs::file_size(path);
    CHECK(offset < size);
    std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
    file.seekp(static_cast<std::streamoff>(offset)).put('!');
    file.close();
    CHECK(file.good());
    fs::last_write_time(path, time);
    CHECK(fs::file_size(path) == size && fs::last_write_time(path) == time);
    StampFingerprint after;
    CHECK(ComputeStampFingerprint(dir, after, false));
    CHECK((after != quick) == fastDetects);
    CHECK(LoadCachedDataStamp(fastCache, after, stamp) == !fastDetects);
    CHECK(ComputeStampFingerprint(dir, after, true) && after != full);
    CHECK(!LoadCachedDataStamp(f.cache.wstring(), after, stamp));

    HANDLE locked = CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(locked != INVALID_HANDLE_VALUE);
    const bool ok = ComputeStampFingerprint(dir, after, true);
    CloseHandle(locked);
    CHECK(!ok && !LoadCachedDataStamp(f.cache.wstring(), after, stamp));
}

void LegacyRecord() {
    Fixture f;
    const std::string body =
        "magic=DTFL_STAMP_V1\nformat_version=1\nexe_size=4\nexe_mtime=0\nexe_timestamp=0\nexe_checksum=0\n"
        "pack_size=8\npack_mtime=0\npack_edge_hash=ab\ndxgi_present=0\ndxgi_size=0\ndxgi_mtime=0\n"
        "skins_toml_present=0\nskins_toml_size=0\nskins_toml_mtime=0\nskins_toml_hash=0\n"
        "version_dll_present=0\nversion_dll_size=0\nversion_dll_mtime=0\nstamp=ff\n";
    char tail[64];
    std::snprintf(tail, sizeof(tail), "record_hash=%016llx\n",
                  static_cast<unsigned long long>(ComputeFnv1a64(body.data(), body.size())));
    Write(f.cache, body + tail);
    StampFingerprint expected;
    expected.exe_size = 4;
    expected.pack_size = 8;
    expected.pack_edge_hash = 0xab;
    uint64_t stamp = 0;
    CHECK(LoadCachedDataStamp(f.cache.wstring(), expected, stamp) && stamp == 255);
    expected.format_version = 2;
    CHECK(!LoadCachedDataStamp(f.cache.wstring(), expected, stamp));
}

void MissingAndCorrupt() {
    Fixture f;
    Write(f.dir / L"dirttown.exe", "stub");
    Write(f.dir / L"data.pack", "tiny");
    StampFingerprint full, quick;
    CHECK(ComputeStampFingerprint(f.dir.wstring(), full, true));
    CHECK(ComputeStampFingerprint(f.dir.wstring(), quick));
    CHECK(full != quick && full.pack_hash != 0 && quick.pack_edge_hash == ComputeFnv1a64("tiny", 4));
    const auto cache = f.cache.wstring();
    CHECK(SaveCachedDataStamp(cache, full, 123));
    uint64_t stamp = 0;
    CHECK(LoadCachedDataStamp(cache, full, stamp) && stamp == 123);
    CHECK(!LoadCachedDataStamp(cache, quick, stamp));
    std::ifstream input(f.cache, std::ios::binary);
    const std::string raw((std::istreambuf_iterator<char>(input)), {});
    input.close();
    Write(f.cache, raw.substr(0, raw.size() - 3));
    CHECK(!LoadCachedDataStamp(cache, full, stamp));
    Write(f.cache, raw + "#extra\n");
    CHECK(!LoadCachedDataStamp(cache, full, stamp));
    // Missing zero-valued field, even with a freshly calculated record checksum.
    std::string body = raw.substr(0, raw.find("record_hash="));
    body.erase(body.find("dxgi_hash=0\n"), sizeof("dxgi_hash=0\n") - 1);
    char tail[64];
    std::snprintf(tail, sizeof(tail), "record_hash=%016llx\n",
                  static_cast<unsigned long long>(ComputeFnv1a64(body.data(), body.size())));
    Write(f.cache, body + tail);
    CHECK(!LoadCachedDataStamp(cache, full, stamp));
    CHECK(fs::create_directory(f.dir / L"dxgi.dll"));
    CHECK(!ComputeStampFingerprint(f.dir.wstring(), full, true));
}
} // namespace

int main() {
    try {
        Mutation(L"data.pack", false, 98304);
        Mutation(L"data.pack", true, 3 * 65536 + 16);
        Mutation(L"dirttown.exe", false, 2048);
        Mutation(L"dxgi.dll", false, 1);
        Mutation(L"VERSION.dll", false, 2);
        Mutation(L"character_skins/skins.toml", true, 3);
        LegacyRecord();
        MissingAndCorrupt();
        std::puts("PASS: full stamp, fast compatibility, read errors and corrupt records");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL: %s\n", e.what());
        return 1;
    }
}
