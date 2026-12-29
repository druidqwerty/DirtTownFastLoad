#include "aob.h"
#include "config.h"
#include "game_abi.h"
#include "logger.h"
#include "lru_cache.h"
#include "pack_mmap.h"
#include "pic_cache.h"
#include "preview_fixture.h"
#include "stamp_cache.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <thread>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {

int g_failures = 0;

#define EXPECT_TRUE(cond, msg)                                                     \
    do {                                                                           \
        if (!(cond)) {                                                             \
            std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
            ++g_failures;                                                          \
            return false;                                                          \
        }                                                                          \
    } while (0)

#define EXPECT_EQ_U64(actual, expected, label)                                     \
    do {                                                                           \
        const uint64_t _a = static_cast<uint64_t>(actual);                         \
        const uint64_t _e = static_cast<uint64_t>(expected);                       \
        if (_a != _e) {                                                            \
            std::fprintf(stderr, "FAIL [%s:%d]: %s = 0x%llx (expected 0x%llx)\n",  \
                         __FILE__, __LINE__, (label),                              \
                         static_cast<unsigned long long>(_a),                      \
                         static_cast<unsigned long long>(_e));                     \
            ++g_failures;                                                          \
            return false;                                                          \
        }                                                                          \
    } while (0)

std::string AsciiLower(std::string_view sv) {
    std::string out(sv.begin(), sv.end());
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return out;
}

bool FileExistsW(const std::wstring& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool ReadWholeFile(const std::wstring& path, std::vector<uint8_t>& out) {
    out.clear();
    HANDLE h = CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }

    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0) {
        CloseHandle(h);
        return false;
    }

    out.resize(static_cast<size_t>(sz.QuadPart));
    size_t offset = 0;
    while (offset < out.size()) {
        const size_t rem = out.size() - offset;
        const DWORD chunk = rem > 4u * 1024u * 1024u
            ? 4u * 1024u * 1024u
            : static_cast<DWORD>(rem);
        DWORD got = 0;
        if (!ReadFile(h, out.data() + offset, chunk, &got, nullptr) || got == 0) {
            CloseHandle(h);
            out.clear();
            return false;
        }
        offset += static_cast<size_t>(got);
    }

    CloseHandle(h);
    return true;
}

bool WriteWholeFile(const std::wstring& path, const void* data, size_t len) {
    HANDLE h = CreateFileW(
        path.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }

    const auto* bytes = static_cast<const uint8_t*>(data);
    size_t offset = 0;
    while (offset < len) {
        const size_t rem = len - offset;
        const DWORD chunk = rem > 4u * 1024u * 1024u
            ? 4u * 1024u * 1024u
            : static_cast<DWORD>(rem);
        DWORD written = 0;
        if (!WriteFile(h, bytes + offset, chunk, &written, nullptr) || written != chunk) {
            CloseHandle(h);
            return false;
        }
        offset += static_cast<size_t>(written);
    }

    CloseHandle(h);
    return true;
}

bool WriteTextFile(const std::wstring& path, std::string_view text) {
    return WriteWholeFile(path, text.data(), text.size());
}

void DeleteDirectoryRecursive(const std::wstring& dir) {
    if (dir.empty()) {
        return;
    }
    WIN32_FIND_DATAW fd{};
    const std::wstring pattern = dir + L"\\*";
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind != INVALID_HANDLE_VALUE) {
        do {
            if (std::wcscmp(fd.cFileName, L".") == 0 || std::wcscmp(fd.cFileName, L"..") == 0) {
                continue;
            }
            const std::wstring child = dir + L"\\" + fd.cFileName;
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                DeleteDirectoryRecursive(child);
            } else {
                SetFileAttributesW(child.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(child.c_str());
            }
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);
    }
    RemoveDirectoryW(dir.c_str());
}

struct ScopedTempDir {
    std::wstring path;

    bool Create(const wchar_t* prefix) {
        wchar_t tempBase[MAX_PATH]{};
        const DWORD n = GetTempPathW(MAX_PATH, tempBase);
        if (n == 0 || n >= MAX_PATH) {
            return false;
        }
        static uint32_t s_counter = 0;
        ++s_counter;
        wchar_t dirBuf[MAX_PATH]{};
        _snwprintf_s(
            dirBuf, _TRUNCATE, L"%s%s_%lu_%u",
            tempBase, prefix,
            static_cast<unsigned long>(GetCurrentProcessId()),
            static_cast<unsigned int>(s_counter)
        );
        if (!CreateDirectoryW(dirBuf, nullptr)) return false;
        path = dirBuf;
        return true;
    }

    ~ScopedTempDir() {
        if (!path.empty()) DeleteDirectoryRecursive(path);
    }
};

bool RvaToFileOffset(
    const IMAGE_NT_HEADERS64* nt,
    const IMAGE_SECTION_HEADER* sections,
    DWORD rva,
    size_t fileSize,
    size_t& outOffset
) {
    const WORD n = nt->FileHeader.NumberOfSections;
    const uint64_t rva64 = static_cast<uint64_t>(rva);
    for (WORD i = 0; i < n; ++i) {
        const uint64_t secStart = static_cast<uint64_t>(sections[i].VirtualAddress);
        const uint64_t secSpan = static_cast<uint64_t>(
            (std::max)(sections[i].Misc.VirtualSize, sections[i].SizeOfRawData)
        );
        if (rva64 >= secStart && rva64 < secStart + secSpan) {
            const uint64_t delta = rva64 - secStart;
            if (delta >= static_cast<uint64_t>(sections[i].SizeOfRawData)) {
                return false;
            }
            const uint64_t off = static_cast<uint64_t>(sections[i].PointerToRawData) + delta;
            if (off >= static_cast<uint64_t>(fileSize)) {
                return false;
            }
            outOffset = static_cast<size_t>(off);
            return true;
        }
    }
    return false;
}

bool ReadCStringAtRva(
    const std::vector<uint8_t>& img,
    const IMAGE_NT_HEADERS64* nt,
    const IMAGE_SECTION_HEADER* sections,
    DWORD rva,
    std::string& out
) {
    size_t off = 0;
    if (!RvaToFileOffset(nt, sections, rva, img.size(), off)) {
        return false;
    }
    size_t end = off;
    while (end < img.size() && img[end] != 0) {
        ++end;
    }
    if (end >= img.size()) {
        return false;
    }
    out.assign(reinterpret_cast<const char*>(img.data() + off), end - off);
    return true;
}

std::vector<uint8_t> BuildMinimalPe64(uint32_t timeDateStamp, uint32_t checkSum) {
    std::vector<uint8_t> buf(512, 0);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(buf.data());
    dos->e_magic = IMAGE_DOS_SIGNATURE;
    dos->e_lfanew = 0x80;

    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(buf.data() + dos->e_lfanew);
    nt->Signature = IMAGE_NT_SIGNATURE;
    nt->FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
    nt->FileHeader.NumberOfSections = 0;
    nt->FileHeader.TimeDateStamp = timeDateStamp;
    nt->FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER64);
    nt->FileHeader.Characteristics = IMAGE_FILE_EXECUTABLE_IMAGE | IMAGE_FILE_LARGE_ADDRESS_AWARE;
    nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    nt->OptionalHeader.CheckSum = checkSum;
    return buf;
}

bool IsCiEnvironment(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--ci") == 0 ||
            std::strcmp(argv[i], "--skip-game-exe") == 0) {
            return true;
        }
    }
    wchar_t ciBuf[32]{};
    const DWORD len = GetEnvironmentVariableW(L"CI", ciBuf, 32);
    return len > 0;
}

// ============================================================================
// Test 1: Built DLL PE Audit + Live Load Test
// ============================================================================
bool Test1_DllPeAuditAndLiveLoad(const std::wstring& dllPath) {
    std::vector<uint8_t> img;
    EXPECT_TRUE(ReadWholeFile(dllPath, img), "Failed to read built WinPixEventRuntime.dll");
    EXPECT_TRUE(img.size() >= sizeof(IMAGE_DOS_HEADER), "DLL smaller than DOS header");

    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(img.data());
    EXPECT_TRUE(dos->e_magic == IMAGE_DOS_SIGNATURE, "Invalid MZ signature");
    EXPECT_TRUE(
        dos->e_lfanew > 0 &&
        static_cast<size_t>(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS64) <= img.size(),
        "Invalid e_lfanew"
    );

    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(img.data() + dos->e_lfanew);
    EXPECT_TRUE(nt->Signature == IMAGE_NT_SIGNATURE, "Invalid PE signature");
    EXPECT_TRUE(nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC, "Expected PE64");

    const auto* sections = IMAGE_FIRST_SECTION(nt);
    const size_t secTableEnd =
        static_cast<size_t>(reinterpret_cast<const uint8_t*>(sections) - img.data()) +
        static_cast<size_t>(nt->FileHeader.NumberOfSections) * sizeof(IMAGE_SECTION_HEADER);
    EXPECT_TRUE(secTableEnd <= img.size(), "Section table out of bounds");

    // 1a. Verify strictly KERNEL32.dll-only imports
    const IMAGE_DATA_DIRECTORY& impDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    EXPECT_TRUE(impDir.VirtualAddress != 0 && impDir.Size >= sizeof(IMAGE_IMPORT_DESCRIPTOR), "Missing import directory");
    size_t impOff = 0;
    EXPECT_TRUE(RvaToFileOffset(nt, sections, impDir.VirtualAddress, img.size(), impOff), "Cannot map import dir RVA");

    std::vector<std::string> importedDlls;
    for (size_t pos = impOff; pos + sizeof(IMAGE_IMPORT_DESCRIPTOR) <= img.size(); pos += sizeof(IMAGE_IMPORT_DESCRIPTOR)) {
        const auto* desc = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(img.data() + pos);
        if (desc->Name == 0 && desc->FirstThunk == 0 && desc->OriginalFirstThunk == 0) {
            break;
        }
        std::string name;
        EXPECT_TRUE(ReadCStringAtRva(img, nt, sections, desc->Name, name), "Failed to read imported DLL name");
        importedDlls.push_back(AsciiLower(name));
    }

    EXPECT_EQ_U64(importedDlls.size(), 1, "imported DLL count (must be KERNEL32.dll only)");
    EXPECT_TRUE(importedDlls[0] == "kernel32.dll", "Only imported DLL must be kernel32.dll");

    const IMAGE_DATA_DIRECTORY& delayDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];
    EXPECT_TRUE(delayDir.VirtualAddress == 0 || delayDir.Size == 0, "Delay imports must be empty");

    // 1b. Verify exact 3 PIX exports
    const IMAGE_DATA_DIRECTORY& expDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    EXPECT_TRUE(expDir.VirtualAddress != 0 && expDir.Size >= sizeof(IMAGE_EXPORT_DIRECTORY), "Missing export directory");
    size_t expOff = 0;
    EXPECT_TRUE(RvaToFileOffset(nt, sections, expDir.VirtualAddress, img.size(), expOff), "Cannot map export dir RVA");
    EXPECT_TRUE(expOff + sizeof(IMAGE_EXPORT_DIRECTORY) <= img.size(), "Export directory out of bounds");

    const auto* exp = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(img.data() + expOff);
    EXPECT_EQ_U64(exp->NumberOfFunctions, 3, "export NumberOfFunctions");
    EXPECT_EQ_U64(exp->NumberOfNames, 3, "export NumberOfNames");

    size_t namesOff = 0;
    EXPECT_TRUE(RvaToFileOffset(nt, sections, exp->AddressOfNames, img.size(), namesOff), "Cannot map AddressOfNames");
    EXPECT_TRUE(namesOff + 3 * sizeof(DWORD) <= img.size(), "AddressOfNames out of bounds");

    std::vector<std::string> exportNames;
    for (DWORD i = 0; i < exp->NumberOfNames; ++i) {
        const DWORD nameRva = reinterpret_cast<const DWORD*>(img.data() + namesOff)[i];
        std::string fnName;
        EXPECT_TRUE(ReadCStringAtRva(img, nt, sections, nameRva, fnName), "Failed to read export name");
        exportNames.push_back(fnName);
    }
    std::sort(exportNames.begin(), exportNames.end());
    EXPECT_TRUE(exportNames[0] == "PIXBeginEventOnCommandList", "Export 0 mismatch");
    EXPECT_TRUE(exportNames[1] == "PIXEndEventOnCommandList", "Export 1 mismatch");
    EXPECT_TRUE(exportNames[2] == "PIXSetMarkerOnCommandList", "Export 2 mismatch");

    // 1c. Live LoadLibraryW + invoke all 3 PIX exports + FreeLibrary
    HMODULE hMod = LoadLibraryW(dllPath.c_str());
    EXPECT_TRUE(hMod != nullptr, "LoadLibraryW failed on WinPixEventRuntime.dll");

    using FnPixBegin = void(WINAPI*)(void*, uint64_t, const char*, ...);
    using FnPixEnd = void(WINAPI*)(void*);
    using FnPixMarker = void(WINAPI*)(void*, uint64_t, const char*, ...);

    auto fnBegin = reinterpret_cast<FnPixBegin>(GetProcAddress(hMod, "PIXBeginEventOnCommandList"));
    auto fnEnd = reinterpret_cast<FnPixEnd>(GetProcAddress(hMod, "PIXEndEventOnCommandList"));
    auto fnMarker = reinterpret_cast<FnPixMarker>(GetProcAddress(hMod, "PIXSetMarkerOnCommandList"));

    EXPECT_TRUE(fnBegin != nullptr, "GetProcAddress(PIXBeginEventOnCommandList) failed");
    EXPECT_TRUE(fnEnd != nullptr, "GetProcAddress(PIXEndEventOnCommandList) failed");
    EXPECT_TRUE(fnMarker != nullptr, "GetProcAddress(PIXSetMarkerOnCommandList) failed");

    fnBegin(nullptr, 0xFF00FF00ull, "test_event_%d", 42);
    fnMarker(nullptr, 0xFF112233ull, "test_marker");
    fnEnd(nullptr);

    const BOOL freed = FreeLibrary(hMod);
    EXPECT_TRUE(freed != FALSE, "FreeLibrary failed (DLL should not pin inside non-game process)");

    std::printf("PASS: Test 1 (PE64 KERNEL32.dll-only + 3 PIX exports + live load/call/unload)\n");
    return true;
}

// ============================================================================
// Test 2: AOB Resolution on Real dirttown.exe (+ dxgi.dll 0xE9 jump simulation)
// ============================================================================
bool Test2_AobRealGameBinary(bool ciMode) {
    if (ciMode) {
        std::printf("SKIP: Test 2 (CI or --skip-game-exe)\n");
        return true;
    }

    std::wstring exePath;
    wchar_t envBuf[1024]{};
    const DWORD envLen = GetEnvironmentVariableW(L"DIRTTOWN_EXE", envBuf, 1024);
    if (envLen > 0 && envLen < 1024 && FileExistsW(std::wstring(envBuf, envLen))) {
        exePath.assign(envBuf, envLen);
    } else {
        const wchar_t* const candidates[] = {
            L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Dirt Town\\dirttown.exe",
            L"D:\\Steam\\steamapps\\common\\Dirt Town\\dirttown.exe",
            L"G:\\Steam\\steamapps\\common\\Dirt Town\\dirttown.exe",
        };
        for (const wchar_t* c : candidates) {
            if (FileExistsW(c)) {
                exePath = c;
                break;
            }
        }
    }
    if (exePath.empty()) {
        std::printf("SKIP: Test 2 (dirttown.exe not present)\n");
        return true;
    }

    std::vector<uint8_t> exeBytes;
    EXPECT_TRUE(ReadWholeFile(exePath, exeBytes), "Failed to read dirttown.exe");
    EXPECT_TRUE(exeBytes.size() >= sizeof(IMAGE_DOS_HEADER), "dirttown.exe too small");

    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(exeBytes.data());
    EXPECT_TRUE(dos->e_magic == IMAGE_DOS_SIGNATURE, "dirttown.exe invalid DOS header");
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(exeBytes.data() + dos->e_lfanew);
    EXPECT_TRUE(nt->Signature == IMAGE_NT_SIGNATURE, "dirttown.exe invalid NT header");

    const auto* sections = IMAGE_FIRST_SECTION(nt);
    const IMAGE_SECTION_HEADER* textSec = nullptr;
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        if (std::memcmp(sections[i].Name, ".text", 5) == 0) {
            textSec = &sections[i];
            break;
        }
    }
    EXPECT_TRUE(textSec != nullptr, ".text section not found in dirttown.exe");
    EXPECT_TRUE(
        static_cast<size_t>(textSec->PointerToRawData) + static_cast<size_t>(textSec->SizeOfRawData) <= exeBytes.size(),
        ".text section bounds invalid"
    );

    std::vector<uint8_t> textCopy(
        exeBytes.begin() + textSec->PointerToRawData,
        exeBytes.begin() + textSec->PointerToRawData + textSec->SizeOfRawData
    );

    constexpr uintptr_t kFakeBase = 0x140000000ull;
    const uintptr_t textVA = kFakeBase + static_cast<uintptr_t>(textSec->VirtualAddress);

    dtfl::ResolvedTargets targets{};
    std::string diag;
    const bool ok = dtfl::ResolveTargetsFromText(textCopy.data(), textCopy.size(), textVA, targets, &diag);
    EXPECT_TRUE(ok, "ResolveTargetsFromText failed on real dirttown.exe");

    EXPECT_EQ_U64(targets.game_operator_new - kFakeBase, 0x01B24CE0ull, "game_operator_new RVA");
    EXPECT_EQ_U64(targets.std_string_dtor - kFakeBase, 0x01AF13B0ull, "std_string_dtor RVA");
    EXPECT_EQ_U64(targets.game_operator_delete - kFakeBase, 0x01B24C60ull, "game_operator_delete RVA");
    EXPECT_EQ_U64(targets.pack_read_raw - kFakeBase, 0x01273D10ull, "pack_read_raw RVA");
    EXPECT_EQ_U64(targets.read_asset - kFakeBase, 0x012768F0ull, "read_asset RVA");
    EXPECT_EQ_U64(targets.get_data_root - kFakeBase, 0x0126EEC0ull, "get_data_root RVA");
    EXPECT_EQ_U64(targets.get_pack_ptr - kFakeBase, 0x0126EF10ull, "get_pack_ptr RVA");
    EXPECT_EQ_U64(targets.decode_image - kFakeBase, 0x003C8B00ull, "decode_image RVA");
    EXPECT_EQ_U64(targets.data_stamp_compute - kFakeBase, 0x008B1F50ull, "data_stamp_compute RVA");
    EXPECT_EQ_U64(targets.ground_probe - kFakeBase, 0x0104A830ull, "ground_probe RVA");
    EXPECT_EQ_U64(targets.ground_scan - kFakeBase, 0x00C0DCB0ull, "ground_scan RVA");
    EXPECT_EQ_U64(targets.ensure_mod_pictures - kFakeBase, 0x0090FCA0ull, "ensure_mod_pictures RVA");
    EXPECT_EQ_U64(targets.take_mod_picture - kFakeBase, 0x00901660ull, "take_mod_picture RVA");
    EXPECT_EQ_U64(targets.backdrop_build - kFakeBase, 0x00900A20ull, "backdrop_build RVA");
    EXPECT_EQ_U64(targets.load_skin_mesh - kFakeBase, 0x005714E0ull, "load_skin_mesh RVA");
    EXPECT_EQ_U64(targets.get_mod_registry - kFakeBase, 0x004CC690ull, "get_mod_registry RVA");
    EXPECT_EQ_U64(targets.get_user_dir - kFakeBase, 0x007E5740ull, "get_user_dir RVA");

    EXPECT_TRUE(targets.has_pack_mmap, "has_pack_mmap");
    EXPECT_TRUE(targets.has_asset_cache, "has_asset_cache");
    EXPECT_TRUE(targets.has_image_cache, "has_image_cache");
    EXPECT_TRUE(targets.has_data_stamp_cache, "has_data_stamp_cache");
    EXPECT_TRUE(targets.has_gpu_diag_skip, "has_gpu_diag_skip");
    EXPECT_TRUE(targets.has_mod_pictures, "has_mod_pictures");
    EXPECT_TRUE(!targets.read_asset_already_hooked, "read_asset_already_hooked should be false on clean binary");

    // Simulate dxgi.dll MinHook 5-byte relative JMP at read_asset entry
    const size_t readAssetOff = static_cast<size_t>(0x012768F0ull - textSec->VirtualAddress);
    EXPECT_TRUE(readAssetOff + 5 <= textCopy.size(), "read_asset offset in .text");
    const uint8_t fakeJmp[5] = { 0xE9, 0x11, 0x22, 0x33, 0x44 };
    std::memcpy(textCopy.data() + readAssetOff, fakeJmp, sizeof(fakeJmp));

    dtfl::ResolvedTargets hookedTargets{};
    std::string hookedDiag;
    const bool okHooked = dtfl::ResolveTargetsFromText(
        textCopy.data(), textCopy.size(), textVA, hookedTargets, &hookedDiag
    );
    EXPECT_TRUE(okHooked, "ResolveTargetsFromText failed with simulated dxgi.dll hook");
    EXPECT_EQ_U64(hookedTargets.read_asset - kFakeBase, 0x012768F0ull, "hooked read_asset RVA");
    EXPECT_TRUE(hookedTargets.read_asset_already_hooked, "read_asset_already_hooked must be true");
    EXPECT_TRUE(hookedTargets.has_asset_cache, "has_asset_cache must remain true when dxgi hooked read_asset");

    std::printf("PASS: Test 2 (17/17 AOB targets on real dirttown.exe + dxgi.dll JMP tolerance)\n");
    return true;
}

// ============================================================================
// Test 3: PackMmap & 64-bit XorDecodeRange Parity
// ============================================================================
bool Test3_PackMmapAndXorParity() {
    std::vector<uint8_t> src(4200);
    for (size_t i = 0; i < src.size(); ++i) {
        src[i] = static_cast<uint8_t>((i * 131u + 17u) ^ (i >> 3));
    }

    static constexpr size_t kLengths[] = { 0, 1, 7, 8, 9, 31, 32, 33, 100, 4099 };
    std::vector<uint8_t> actual(4200);
    std::vector<uint8_t> expected(4200);

    for (uint64_t fileOffset = 4; fileOffset <= 67; ++fileOffset) {
        for (size_t len : kLengths) {
            for (size_t i = 0; i < len; ++i) {
                expected[i] = static_cast<uint8_t>(
                    src[i] ^ dtfl::kPackXorKey[(fileOffset - 4 + i) & 31u]
                );
            }
            if (len > 0) {
                std::memset(actual.data(), 0xAA, len);
            }
            dtfl::XorDecodeRange(actual.data(), src.data(), fileOffset, len);
            if (len > 0) {
                EXPECT_TRUE(
                    std::memcmp(actual.data(), expected.data(), len) == 0,
                    "XorDecodeRange mismatch against scalar reference"
                );
            }
        }
    }

    ScopedTempDir tmp;
    EXPECT_TRUE(tmp.Create(L"dtfl_pack"), "Failed to create temp dir for PackMmap");
    const std::wstring packW = tmp.path + L"\\data.pack";
    const std::string packU8 = dtfl::WideToUtf8(packW);

    constexpr size_t kPayloadLen = 4096;
    std::vector<uint8_t> plain(kPayloadLen);
    std::vector<uint8_t> rawPack(4 + kPayloadLen);
    rawPack[0] = 'P';
    rawPack[1] = 'A';
    rawPack[2] = 'C';
    rawPack[3] = 'K';
    for (size_t i = 0; i < kPayloadLen; ++i) {
        plain[i] = static_cast<uint8_t>((i * 73u + 9u) & 0xFFu);
        rawPack[4 + i] = static_cast<uint8_t>(plain[i] ^ dtfl::kPackXorKey[i & 31u]);
    }
    EXPECT_TRUE(WriteWholeFile(packW, rawPack.data(), rawPack.size()), "Write temp data.pack");

    dtfl::PackMmap mmap;
    EXPECT_TRUE(mmap.Open(packW, packU8), "PackMmap::Open failed");
    EXPECT_TRUE(mmap.IsOpen(), "PackMmap::IsOpen");
    EXPECT_EQ_U64(mmap.FileSize(), rawPack.size(), "PackMmap::FileSize");
    EXPECT_TRUE(mmap.BasePtr() != nullptr, "PackMmap::BasePtr");

    // Path matching: mixed slashes & case
    std::string mixedPath = packU8;
    for (char& c : mixedPath) {
        if (c == '\\') {
            c = '/';
        } else if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    EXPECT_TRUE(mmap.MatchesPath(packU8), "MatchesPath exact");
    EXPECT_TRUE(mmap.MatchesPath(mixedPath), "MatchesPath mixed case & forward slash");
    wchar_t originalDir[2048]{};
    const DWORD dirSize = GetCurrentDirectoryW(ARRAYSIZE(originalDir), originalDir);
    EXPECT_TRUE(dirSize > 0 && dirSize < ARRAYSIZE(originalDir), "remember test CWD");
    EXPECT_TRUE(!mmap.MatchesPath("data.pack"), "reject data.pack from a different directory");
    EXPECT_TRUE(SetCurrentDirectoryW(tmp.path.c_str()), "switch test CWD");
    const bool sameDir = mmap.MatchesPath("./DATA.pack") && mmap.MatchesPath("data.pack");
    EXPECT_TRUE(SetCurrentDirectoryW(originalDir), "restore test CWD");
    EXPECT_TRUE(sameDir && !mmap.MatchesPath("data.pack"), "only allow relative fallback in the right CWD");
    EXPECT_TRUE(!mmap.MatchesPath("other.pack"), "MatchesPath must reject other.pack");

    // Valid reads across varying alignments
    std::vector<uint8_t> out(513);
    EXPECT_TRUE(mmap.ReadDecrypted(4 + 19, out.data(), out.size()), "ReadDecrypted(23, 513)");
    EXPECT_TRUE(std::memcmp(out.data(), plain.data() + 19, out.size()) == 0, "Decrypted bytes mismatch");
    EXPECT_TRUE(mmap.ReadDecrypted(4, nullptr, 0), "ReadDecrypted len=0 should succeed");

    // Reject invalid / OOB reads
    EXPECT_TRUE(!mmap.ReadDecrypted(0, out.data(), 4), "offset=0 must fail");
    EXPECT_TRUE(!mmap.ReadDecrypted(3, out.data(), 4), "offset=3 must fail");
    EXPECT_TRUE(!mmap.ReadDecrypted(rawPack.size(), out.data(), 1), "offset==size len=1 must fail");
    EXPECT_TRUE(!mmap.ReadDecrypted(rawPack.size() - 8, out.data(), 9), "end overflow must fail");
    EXPECT_TRUE(!mmap.ReadDecrypted(16, out.data(), (std::numeric_limits<size_t>::max)()), "size_t overflow must fail");

    mmap.Close();
    EXPECT_TRUE(!mmap.IsOpen(), "PackMmap should be closed");

    std::printf("PASS: Test 3 (PackMmap + 64-bit XorDecodeRange parity & bounds checks)\n");
    return true;
}

// ============================================================================
// Test 4: AssetLruCache, ImageLruCache & IsImmutableAssetPath Guard
// ============================================================================
bool Test4_LruCachesAndImmutabilityGuard() {
    const std::string dataRoot = dtfl::NormalizeAssetKey("C:\\Games\\Dirt Town\\data");
    EXPECT_TRUE(dataRoot == "c:/games/dirt town/data", "NormalizeAssetKey dataRoot");
    EXPECT_TRUE(dtfl::NormalizeAssetKey("./Data\\\\UI//Start.TOML") == "data/ui/start.toml", "NormalizeAssetKey slashes");

    // Allowed when hasPack == true
    EXPECT_TRUE(
        dtfl::IsImmutableAssetPath(dtfl::NormalizeAssetKey(dataRoot + "/ui/start.toml"), dataRoot, true),
        "dataRoot/ui/start.toml allowed with pack"
    );
    EXPECT_TRUE(dtfl::IsImmutableAssetPath("data/sites/valley/site.toml", dataRoot, true), "data/sites allowed with pack");
    EXPECT_TRUE(!dtfl::IsImmutableAssetPath("mods/foo/avatar/dtskins/foo.skin", dataRoot, true), "mod path takes priority over virtual skin prefix");

    // Allowed/rejected when hasPack == false
    EXPECT_TRUE(!dtfl::IsImmutableAssetPath("data/sites/valley/site.toml", dataRoot, false), "data/ rejected without pack");
    EXPECT_TRUE(
        !dtfl::IsImmutableAssetPath(dtfl::NormalizeAssetKey(dataRoot + "/ui/start.toml"), dataRoot, false),
        "dataRoot/ rejected without pack"
    );
    EXPECT_TRUE(!dtfl::IsImmutableAssetPath("avatar/dtskins/foo.skin", dataRoot, false), "loose skin is mutable");

    // Always rejected mutable / traversal paths
    static constexpr const char* kRejected[] = {
        "",
        "c:/users/x/appdata/roaming/dirt town/saves/s1.toml",
        "mods/foo/mod.toml",
        "avatar/dtskins/foo.skin",
        "data/avatar/dtskins/foo.skin",
        "data/workshop/foo.png",
        "workshop-mods/123/crane.toml",
        "../secret.toml",
        "data/../secret.toml",
        "character_skins/skins.toml",
        "mod-pictures/item-0000-p1.jpg",
        "fast_load_config.toml"
    };
    for (const char* p : kRejected) {
        EXPECT_TRUE(!dtfl::IsImmutableAssetPath(p, dataRoot, true), p);
        EXPECT_TRUE(!dtfl::IsImmutableAssetPath(p, dataRoot, false), p);
    }

    // AssetLruCache eviction + budget + oversized skip
    dtfl::AssetLruCache cache(100);
    cache.Put("huge", std::string(26, 'X')); // > 100 / 4 -> skipped
    std::string val;
    EXPECT_TRUE(!cache.Get("huge", val), "Oversized item (> maxBytes/4) must be skipped");

    cache.Put("k1", std::string(20, '1'));
    cache.Put("k2", std::string(20, '2'));
    cache.Put("k3", std::string(20, '3'));
    cache.Put("k4", std::string(20, '4'));
    cache.Put("k5", std::string(20, '5'));
    EXPECT_EQ_U64(cache.GetStats().currentBytes, 100, "cache full at 100B");

    // Touch k1 so k2 is LRU
    EXPECT_TRUE(cache.Get("k1", val) && val == std::string(20, '1'), "k1 hit");
    cache.Put("k6", std::string(20, '6'));
    EXPECT_TRUE(!cache.Get("k2", val), "k2 should be evicted as LRU");
    EXPECT_TRUE(cache.Get("k1", val), "k1 should remain after touch");
    EXPECT_TRUE(cache.Get("k6", val), "k6 should be present");
    EXPECT_TRUE(cache.GetStats().currentBytes <= 100, "byte budget enforced");
    EXPECT_TRUE(cache.GetStats().evictions >= 1, "eviction counter incremented");

    cache.Put("k1", std::string(26, 'z'));
    EXPECT_TRUE(!cache.Get("k1", val), "oversized replacement must invalidate old value");
    cache.Put("empty", {});
    EXPECT_TRUE(!cache.Get("empty", val), "empty assets must not grow metadata without bound");

    // ImageLruCache roundtrip
    dtfl::ImageLruCache imgCache(512);
    std::vector<uint8_t> rgba(64);
    for (size_t i = 0; i < rgba.size(); ++i) {
        rgba[i] = static_cast<uint8_t>(i * 3u);
    }
    imgCache.Put("ui/icon.png", 4, 4, rgba.data(), rgba.size());

    int32_t outW = 0;
    int32_t outH = 0;
    std::vector<uint8_t> outRgba;
    EXPECT_TRUE(imgCache.GetCopy("ui/icon.png", outW, outH, outRgba), "ImageLruCache hit");
    EXPECT_EQ_U64(static_cast<uint64_t>(outW), 4, "image width");
    EXPECT_EQ_U64(static_cast<uint64_t>(outH), 4, "image height");
    EXPECT_TRUE(outRgba == rgba, "image RGBA bytes match");

    imgCache.Put("ui/icon.png", 4, 4, rgba.data(), rgba.size() - 1);
    EXPECT_TRUE(!imgCache.GetCopy("ui/icon.png", outW, outH, outRgba), "reject incomplete RGBA and drop old entry");
    EXPECT_EQ_U64(imgCache.GetStats().currentBytes, 0, "image accounting after rejection");
    std::vector<uint8_t> oversizedRgba(200, 0x55);
    imgCache.Put("ui/huge.png", 10, 5, oversizedRgba.data(), oversizedRgba.size());
    EXPECT_TRUE(!imgCache.GetCopy("ui/huge.png", outW, outH, outRgba), "Oversized image must be skipped");

    std::printf("PASS: Test 4 (AssetLruCache + ImageLruCache + IsImmutableAssetPath safety guard)\n");
    return true;
}

// ============================================================================
// Test 5: StampFingerprint & data_stamp Cache Invalidation
// ============================================================================
bool Test5_StampFingerprintInvalidation() {
    ScopedTempDir tmp;
    EXPECT_TRUE(tmp.Create(L"dtfl_stamp"), "Failed to create temp dir for StampFingerprint");

    const std::wstring exePath = tmp.path + L"\\dirttown.exe";
    const std::wstring packPath = tmp.path + L"\\data.pack";
    const std::wstring dxgiPath = tmp.path + L"\\dxgi.dll";
    const std::wstring verPath = tmp.path + L"\\VERSION.dll";
    const std::wstring skinsDir = tmp.path + L"\\character_skins";
    const std::wstring skinsTomlPath = skinsDir + L"\\skins.toml";
    const std::wstring cachePath = tmp.path + L"\\fast_load_data_stamp.cache";

    EXPECT_TRUE(CreateDirectoryW(skinsDir.c_str(), nullptr) != FALSE, "Create character_skins dir");

    const std::vector<uint8_t> pe = BuildMinimalPe64(0x67654321u, 0x12345678u);
    std::vector<uint8_t> packData(200u * 1024u, 0x42);
    for (size_t i = 0; i < packData.size(); ++i) {
        packData[i] = static_cast<uint8_t>((i * 29u + 7u) & 0xFFu);
    }
    const std::string skinsV1 = "version = \"1.0.0\"\n[[skin]]\nid = \"a\"\n";
    const std::string dxgiV1(128, 'D');
    const std::string verV1(128, 'V');

    EXPECT_TRUE(WriteWholeFile(exePath, pe.data(), pe.size()), "Write stub dirttown.exe");
    EXPECT_TRUE(WriteWholeFile(packPath, packData.data(), packData.size()), "Write stub data.pack");
    EXPECT_TRUE(WriteTextFile(dxgiPath, dxgiV1), "Write stub dxgi.dll");
    EXPECT_TRUE(WriteTextFile(verPath, verV1), "Write stub VERSION.dll");
    EXPECT_TRUE(WriteTextFile(skinsTomlPath, skinsV1), "Write stub skins.toml");

    dtfl::StampFingerprint fp1{};
    EXPECT_TRUE(dtfl::ComputeStampFingerprint(tmp.path, fp1), "ComputeStampFingerprint initial");
    EXPECT_EQ_U64(fp1.exe_timestamp, 0x67654321u, "exe_timestamp");
    EXPECT_EQ_U64(fp1.exe_checksum, 0x12345678u, "exe_checksum");
    EXPECT_TRUE(fp1.dxgi_present && fp1.skins_toml_present && fp1.version_dll_present, "optional files detected");

    constexpr uint64_t kExpectedStamp = 0xCAFEBABE12345678ull;
    EXPECT_TRUE(WriteTextFile(cachePath + L".tmp", "other"), "stage competing temporary file");
    EXPECT_TRUE(dtfl::SaveCachedDataStamp(cachePath, fp1, kExpectedStamp), "SaveCachedDataStamp");
    EXPECT_TRUE(FileExistsW(cachePath + L".tmp"), "must not consume another writer's temporary file");

    uint64_t loadedStamp = 0;
    EXPECT_TRUE(dtfl::LoadCachedDataStamp(cachePath, fp1, loadedStamp), "LoadCachedDataStamp HIT");
    EXPECT_EQ_U64(loadedStamp, kExpectedStamp, "loaded stamp value");

    // 0) Trailing line appended after record_hash= must be rejected
    {
        std::vector<uint8_t> rawCache;
        EXPECT_TRUE(ReadWholeFile(cachePath, rawCache), "Read saved stamp cache");
        const std::string trailing = "\nstamp=0000000000000000\n";
        rawCache.insert(rawCache.end(), trailing.begin(), trailing.end());
        const std::wstring tamperedPath = tmp.path + L"\\fast_load_data_stamp_tampered.cache";
        EXPECT_TRUE(WriteWholeFile(tamperedPath, rawCache.data(), rawCache.size()), "Write tampered stamp cache");
        uint64_t tamperedStamp = 0;
        EXPECT_TRUE(
            !dtfl::LoadCachedDataStamp(tamperedPath, fp1, tamperedStamp),
            "Trailing line after record_hash= must be rejected"
        );
    }

    // 1) Mutate 1 byte of character_skins/skins.toml -> MISS
    const std::string skinsV2 = "version = \"1.0.0\"\n[[skin]]\nid = \"b\"\n";
    EXPECT_TRUE(WriteTextFile(skinsTomlPath, skinsV2), "Mutate skins.toml");
    dtfl::StampFingerprint fpSkins{};
    EXPECT_TRUE(dtfl::ComputeStampFingerprint(tmp.path, fpSkins), "Recompute after skins.toml mutation");
    EXPECT_TRUE(fpSkins != fp1, "Fingerprint must change on skins.toml mutation");
    EXPECT_TRUE(!dtfl::LoadCachedDataStamp(cachePath, fpSkins, loadedStamp), "Cache must MISS after skins.toml mutation");
    EXPECT_TRUE(WriteTextFile(skinsTomlPath, skinsV1), "Restore skins.toml");

    // 2) Mutate 1 byte in data.pack tail -> MISS
    packData[packData.size() - 17] ^= 0xFFu;
    EXPECT_TRUE(WriteWholeFile(packPath, packData.data(), packData.size()), "Mutate data.pack tail");
    dtfl::StampFingerprint fpPack{};
    EXPECT_TRUE(dtfl::ComputeStampFingerprint(tmp.path, fpPack), "Recompute after data.pack tail mutation");
    EXPECT_TRUE(fpPack != fp1, "Fingerprint must change on data.pack tail mutation");
    EXPECT_TRUE(!dtfl::LoadCachedDataStamp(cachePath, fpPack, loadedStamp), "Cache must MISS after data.pack mutation");
    packData[packData.size() - 17] ^= 0xFFu;
    EXPECT_TRUE(WriteWholeFile(packPath, packData.data(), packData.size()), "Restore data.pack");

    // 3) Mutate dxgi.dll -> MISS
    EXPECT_TRUE(WriteTextFile(dxgiPath, std::string(140, 'D')), "Mutate dxgi.dll");
    dtfl::StampFingerprint fpDxgi{};
    EXPECT_TRUE(dtfl::ComputeStampFingerprint(tmp.path, fpDxgi), "Recompute after dxgi.dll mutation");
    EXPECT_TRUE(fpDxgi != fp1, "Fingerprint must change on dxgi.dll mutation");
    EXPECT_TRUE(!dtfl::LoadCachedDataStamp(cachePath, fpDxgi, loadedStamp), "Cache must MISS after dxgi.dll mutation");
    EXPECT_TRUE(WriteTextFile(dxgiPath, dxgiV1), "Restore dxgi.dll");

    // 4) Mutate VERSION.dll -> MISS
    EXPECT_TRUE(WriteTextFile(verPath, std::string(144, 'V')), "Mutate VERSION.dll");
    dtfl::StampFingerprint fpVer{};
    EXPECT_TRUE(dtfl::ComputeStampFingerprint(tmp.path, fpVer), "Recompute after VERSION.dll mutation");
    EXPECT_TRUE(fpVer != fp1, "Fingerprint must change on VERSION.dll mutation");
    EXPECT_TRUE(!dtfl::LoadCachedDataStamp(cachePath, fpVer, loadedStamp), "Cache must MISS after VERSION.dll mutation");

    std::printf("PASS: Test 5 (StampFingerprint HIT + invalidation on skins.toml / data.pack / dxgi.dll / VERSION.dll)\n");
    return true;
}

// ============================================================================
// Test 6: PicCache, Per-Item Visual Hash, PatchPictureTomlTicks, StripAvatarTomlForPicture
// ============================================================================
bool Test6_PicCacheAndTomlTransforms() {
    // 6a. PatchPictureTomlTicks
    const std::string pictureToml =
        "# Picture studio site\n"
        "[picture]\n"
        "ticks = 120 # settle frames\n"
        "fov = 35.0\n";
    std::string patchedPicture;
    EXPECT_TRUE(dtfl::PatchPictureTomlTicks(pictureToml, 25, patchedPicture), "PatchPictureTomlTicks");
    EXPECT_TRUE(patchedPicture.find("ticks = 25") != std::string::npos, "ticks replaced with 25");
    EXPECT_TRUE(patchedPicture.find("fov = 35.0") != std::string::npos, "other keys preserved");
    EXPECT_TRUE(patchedPicture.find("ticks = 120") == std::string::npos, "old tick count removed");

    // 6b. StripAvatarTomlForPicture
    const std::string avatarToml =
        "[capsule]\n"
        "radius = 0.35\n"
        "\n"
        "[figure]\n"
        "file = \"avatar/bare_body.skin\"\n"
        "garments = [\n"
        "  \"avatar/shirt.skin\",\n"
        "  \"avatar/pants.skin\",\n"
        "]\n"
        "winter_garments = [\n"
        "  \"avatar/coat.skin\",\n"
        "  \"avatar/beanie.skin\",\n"
        "]\n"
        "\n"
        "[[figure.gait]]\n"
        "name = \"walk\"\n"
        "\n"
        "[[figure.outfit]]\n"
        "textures = { \"avatar/shirt.skin\" = \"avatar/shirt_red.png\" }\n"
        "\n"
        "[[figure.outfit]]\n"
        "garments = { \"avatar/shirt.skin\" = \"avatar/hoodie.skin\" }\n"
        "\n"
        "[photo_camera]\n"
        "take_clip = \"Camera_Take\"\n";

    std::string strippedAvatar;
    EXPECT_TRUE(dtfl::StripAvatarTomlForPicture(avatarToml, strippedAvatar), "StripAvatarTomlForPicture");
    EXPECT_TRUE(strippedAvatar.find("garments = []") != std::string::npos, "garments cleared");
    EXPECT_TRUE(strippedAvatar.find("winter_garments = []") != std::string::npos, "winter_garments cleared");
    EXPECT_TRUE(strippedAvatar.find("[[figure.outfit]]") == std::string::npos, "all [[figure.outfit]] removed");
    EXPECT_TRUE(strippedAvatar.find("shirt_red.png") == std::string::npos, "outfit body removed");
    EXPECT_TRUE(strippedAvatar.find("file = \"avatar/bare_body.skin\"") != std::string::npos, "bare_body.skin preserved");
    EXPECT_TRUE(strippedAvatar.find("[capsule]") != std::string::npos, "[capsule] preserved");
    EXPECT_TRUE(strippedAvatar.find("[[figure.gait]]") != std::string::npos, "[[figure.gait]] preserved");
    EXPECT_TRUE(strippedAvatar.find("[photo_camera]") != std::string::npos, "[photo_camera] preserved");

    // 6c. Per-item visual hash & PrepassModPictures hardlink/copy reuse
    ScopedTempDir tmp;
    EXPECT_TRUE(tmp.Create(L"dtfl_pic"), "Failed to create temp dir for PicCache");
    const std::wstring modDir = tmp.path + L"\\mod_pack";
    const std::wstring picsDir = tmp.path + L"\\mod-pictures";
    EXPECT_TRUE(CreateDirectoryW(modDir.c_str(), nullptr) != FALSE, "Create mod_pack dir");
    EXPECT_TRUE(CreateDirectoryW(picsDir.c_str(), nullptr) != FALSE, "Create mod-pictures dir");

    const std::string modToml =
        "id = \"heavy_pack\"\n"
        "\n"
        "[[item]]\n"
        "id = \"crane\"\n"
        "file = \"crane.toml\"\n"
        "\n"
        "[[item]]\n"
        "id = \"ballast\"\n"
        "file = \"ballast.toml\"\n";
    const std::string craneToml =
        "mesh = \"crane.mesh\"\n"
        "sound = \"engine.wav\"\n"
        "script = \"script.luau\"\n";
    const std::string ballastToml =
        "mesh = \"ballast.mesh\"\n";

    EXPECT_TRUE(WriteTextFile(modDir + L"\\mod.toml", modToml), "Write mod.toml");
    EXPECT_TRUE(WriteTextFile(modDir + L"\\crane.toml", craneToml), "Write crane.toml");
    EXPECT_TRUE(WriteTextFile(modDir + L"\\crane.mesh", "MESH_CRANE_V1"), "Write crane.mesh");
    EXPECT_TRUE(WriteTextFile(modDir + L"\\engine.wav", "RIFF_AUDIO_V1"), "Write engine.wav");
    EXPECT_TRUE(WriteTextFile(modDir + L"\\script.luau", "return 1"), "Write script.luau");
    EXPECT_TRUE(WriteTextFile(modDir + L"\\ballast.toml", ballastToml), "Write ballast.toml");
    EXPECT_TRUE(WriteTextFile(modDir + L"\\ballast.mesh", "MESH_BALLAST_V1"), "Write ballast.mesh");

    std::string resolvedFile;
    EXPECT_TRUE(dtfl::ResolveModItemFileFromModToml(modDir, "crane", resolvedFile), "ResolveModItemFile crane");
    EXPECT_TRUE(resolvedFile == "crane.toml", "crane resolved to crane.toml");

    uint64_t hash0 = 0;
    EXPECT_TRUE(dtfl::ComputeItemVisualHash(modDir, "crane", hash0), "ComputeItemVisualHash crane initial");

    // Mutate non-visual files & sibling item -> crane visual hash MUST stay identical
    EXPECT_TRUE(WriteTextFile(modDir + L"\\engine.wav", "RIFF_AUDIO_V2_LONGER"), "Mutate engine.wav");
    EXPECT_TRUE(WriteTextFile(modDir + L"\\script.luau", "return 999"), "Mutate script.luau");
    EXPECT_TRUE(WriteTextFile(modDir + L"\\ballast.mesh", "MESH_BALLAST_V2"), "Mutate ballast.mesh");

    uint64_t hash1 = 0;
    EXPECT_TRUE(dtfl::ComputeItemVisualHash(modDir, "crane", hash1), "ComputeItemVisualHash after non-visual edits");
    EXPECT_EQ_U64(hash1, hash0, "crane visual hash unchanged by wav/luau/sibling edits");

    // Mutate crane.mesh -> crane visual hash MUST change
    EXPECT_TRUE(WriteTextFile(modDir + L"\\crane.mesh", "MESH_CRANE_V2"), "Mutate crane.mesh");
    uint64_t hash2 = 0;
    EXPECT_TRUE(dtfl::ComputeItemVisualHash(modDir, "crane", hash2), "ComputeItemVisualHash after crane.mesh edit");
    EXPECT_TRUE(hash2 != hash0, "crane visual hash must change when crane.mesh changes");

    // Restore crane.mesh and test PrepassModPictures reuse across a new mod_hash
    EXPECT_TRUE(WriteTextFile(modDir + L"\\crane.mesh", "MESH_CRANE_V1"), "Restore crane.mesh");

    const uint64_t oldModHash = 0x1111222233334444ull;
    const uint64_t newModHash = 0x5555666677778888ull;
    const std::string oldFilename = dtfl::FormatModPictureFilename("crane", oldModHash);
    const std::string newFilename = dtfl::FormatModPictureFilename("crane", newModHash);
    EXPECT_TRUE(oldFilename == "crane-1111222233334444-p1.jpg", "FormatModPictureFilename");

    std::vector<uint8_t> fakeJpeg(2048, 0x20);
    fakeJpeg[0] = 0xFFu;
    fakeJpeg[1] = 0xD8u;
    fakeJpeg[2] = 0xFFu;
    fakeJpeg[3] = 0xE0u;
    const std::wstring oldJpgPath = picsDir + L"\\" + dtfl::Utf8ToWide(oldFilename);
    EXPECT_TRUE(WriteWholeFile(oldJpgPath, fakeJpeg.data(), fakeJpeg.size()), "Write truncated JPEG");
    EXPECT_TRUE(!dtfl::IsValidJpegFile(oldJpgPath), "missing JPEG end marker");
    fakeJpeg[2046] = 0xFF;
    fakeJpeg[2047] = 0xD9;
    EXPECT_TRUE(WriteWholeFile(oldJpgPath, fakeJpeg.data(), fakeJpeg.size()), "Write marker-only file");
    EXPECT_TRUE(!dtfl::IsValidJpegFile(oldJpgPath), "Reject junk between JPEG markers");
    const auto jpeg = MakePreviewJpeg();
    uint64_t jpegHash = 0;
    EXPECT_TRUE(WriteWholeFile(oldJpgPath, jpeg.data(), jpeg.size()), "Write baseline JPEG");
    EXPECT_TRUE(dtfl::IsValidJpegFile(oldJpgPath, &jpegHash), "IsValidJpegFile valid");

    const std::wstring idxPath = picsDir + L"\\fast_load_pic_index.toml";
    dtfl::PicIndex idx;
    idx.Upsert("crane", hash0, oldFilename, jpegHash);
    EXPECT_TRUE(idx.SaveAtomic(idxPath), "PicIndex::SaveAtomic");

    dtfl::PicIndex reloaded;
    EXPECT_TRUE(reloaded.Load(idxPath), "PicIndex::Load");
    EXPECT_EQ_U64(reloaded.Size(), 1, "reloaded PicIndex size");

    dtfl::PicModItemInput item{};
    item.mod_id = "heavy_pack";
    item.mod_dir = dtfl::WideToUtf8(modDir);
    item.mod_hash = newModHash;
    item.item_id = "crane";

    dtfl::PicturePlan computedHashes;
    const dtfl::PicPrepassResult pre = dtfl::PrepassModPictures(
        picsDir, { item }, reloaded, &computedHashes
    );
    EXPECT_EQ_U64(pre.total_items, 1, "prepass total_items");
    EXPECT_EQ_U64(pre.linked_from_cache, 1, "prepass linked_from_cache");
    EXPECT_EQ_U64(pre.need_render, 0, "prepass need_render");

    const std::wstring newJpgPath = picsDir + L"\\" + dtfl::Utf8ToWide(newFilename);
    EXPECT_TRUE(dtfl::IsValidJpegFile(newJpgPath), "Linked/copied JPEG under new mod_hash is valid");

    const size_t updatedCount = dtfl::UpdatePicIndexAfterRender(
        picsDir, { item }, reloaded, &computedHashes
    );
    EXPECT_EQ_U64(updatedCount, 1, "UpdatePicIndexAfterRender updated count");
    const dtfl::PicIndexEntry* afterEntry = reloaded.Find("crane", hash0);
    EXPECT_TRUE(afterEntry != nullptr && afterEntry->cached_filename == newFilename, "PicIndex updated to newFilename");

    // Persist, reload, and verify warm-entry no-op (already indexed -> 0 updates, HasFilename == true)
    EXPECT_TRUE(reloaded.SaveAtomic(idxPath), "PicIndex::SaveAtomic after render update");
    dtfl::PicIndex reloadedWarm;
    EXPECT_TRUE(reloadedWarm.Load(idxPath), "PicIndex::Load after render update");
    EXPECT_TRUE(
        reloadedWarm.HasFilename(item.item_id, newFilename),
        "PicIndex::HasFilename must report cached filename"
    );
    const size_t warmUpdatedCount = dtfl::UpdatePicIndexAfterRender(
        picsDir, { item }, reloadedWarm, nullptr
    );
    EXPECT_EQ_U64(warmUpdatedCount, 0, "Warm UpdatePicIndexAfterRender must return 0 updates");
    EXPECT_TRUE(WriteTextFile(idxPath + L".tmp", "pending"), "stage separate writer");
    std::atomic<unsigned> successes{0};
    auto publish = [&](uint64_t revision) {
        dtfl::PicIndex snapshot;
        for (uint64_t i = 0; i < 16; ++i) {
            snapshot.Upsert("crane", i, dtfl::FormatModPictureFilename("crane", revision + i), jpegHash);
        }
        for (int i = 0; i < 4; ++i) {
            if (snapshot.SaveAtomic(idxPath)) ++successes;
        }
    };
    std::thread first(publish, 100ull), second(publish, 200ull);
    first.join();
    second.join();
    dtfl::PicIndex finalIndex;
    EXPECT_TRUE(successes > 0 && finalIndex.Load(idxPath) && finalIndex.Size() == 16, "complete parallel snapshot");
    EXPECT_TRUE(FileExistsW(idxPath + L".tmp"), "parallel saves preserve unrelated file");
    const auto* start = finalIndex.Find("crane", 0);
    EXPECT_TRUE(start, "first row");
    const uint64_t base = start->cached_filename == dtfl::FormatModPictureFilename("crane", 100) ? 100 : 200;
    for (uint64_t i = 0; i < 16; ++i) {
        const auto* row = finalIndex.Find("crane", i);
        EXPECT_TRUE(row && row->cached_filename == dtfl::FormatModPictureFilename("crane", base + i), "no mixed snapshots");
    }
    EXPECT_TRUE(
        reloadedWarm.HasFilename(item.item_id, newFilename),
        "PicIndex::HasFilename remains true after warm pass"
    );

    EXPECT_TRUE(!reloadedWarm.Upsert("crane", hash0, "../other.jpg", jpegHash), "only canonical picture names");
    EXPECT_TRUE(!reloadedWarm.Upsert("crane", hash0, dtfl::FormatModPictureFilename("other", 1), jpegHash), "reject wrong item");
    item.mod_hash++;
    const auto busy = picsDir + L"\\" + dtfl::Utf8ToWide(dtfl::FormatModPictureFilename("crane", item.mod_hash));
    EXPECT_TRUE(WriteTextFile(busy, "busy"), "stage incomplete game write");
    computedHashes["stale"] = {};
    const auto conflict = dtfl::PrepassModPictures(picsDir, {item}, reloadedWarm, &computedHashes);
    EXPECT_EQ_U64(conflict.linked_from_cache, 0, "do not overwrite incomplete target");
    EXPECT_TRUE(computedHashes.count("stale") == 0, "fresh prepass snapshot");
    std::vector<uint8_t> data;
    EXPECT_TRUE(ReadWholeFile(busy, data) && std::string(data.begin(), data.end()) == "busy", "target intact");
    item.item_id = "../crane";
    EXPECT_EQ_U64(dtfl::PrepassModPictures(picsDir, {item}, reloadedWarm).errors, 1, "reject path as item id");

    EXPECT_TRUE(WriteTextFile(modDir + L"\\crane.toml", "file='a.toml'"), "deep root");
    EXPECT_TRUE(WriteTextFile(modDir + L"\\a.toml", "file='b.toml'"), "deep a");
    EXPECT_TRUE(WriteTextFile(modDir + L"\\b.toml", "file='c.toml'"), "deep b");
    EXPECT_TRUE(WriteTextFile(modDir + L"\\c.toml", "mesh='crane.mesh'\nref='a.toml'"), "deep cycle");
    EXPECT_TRUE(dtfl::ComputeItemVisualHash(modDir, "crane", hash0), "scan cyclic graph");
    EXPECT_TRUE(WriteTextFile(modDir + L"\\crane.mesh", "MESH_CRANE_V3"), "deep update");
    EXPECT_TRUE(dtfl::ComputeItemVisualHash(modDir, "crane", hash2) && hash0 != hash2, "deep mesh update invalidates preview");
    std::printf("PASS: Test 6 (PicCache visual hash + PrepassModPictures reuse + TOML transforms)\n");
    return true;
}

// ============================================================================
// Test 7: Config Parsing, Serialization & Clamping
// ============================================================================
bool Test7_ConfigRoundtripAndClamping() {
    const dtfl::Config def = dtfl::DefaultConfig();
    const std::string serialized = dtfl::SerializeDefaultConfigToml();
    const dtfl::Config roundtrip = dtfl::ParseConfigToml(serialized);

    EXPECT_TRUE(roundtrip.enabled == def.enabled, "enabled roundtrip");
    EXPECT_TRUE(roundtrip.enable_pack_mmap == def.enable_pack_mmap, "enable_pack_mmap roundtrip");
    EXPECT_TRUE(roundtrip.enable_asset_cache == def.enable_asset_cache, "enable_asset_cache roundtrip");
    EXPECT_EQ_U64(roundtrip.asset_cache_mb, def.asset_cache_mb, "asset_cache_mb roundtrip");
    EXPECT_TRUE(roundtrip.enable_image_cache == def.enable_image_cache, "enable_image_cache roundtrip");
    EXPECT_EQ_U64(roundtrip.image_cache_mb, def.image_cache_mb, "image_cache_mb roundtrip");
    EXPECT_TRUE(roundtrip.enable_data_stamp_cache == def.enable_data_stamp_cache, "enable_data_stamp_cache roundtrip");
    EXPECT_TRUE(!def.full_stamp_validation && !roundtrip.full_stamp_validation, "legacy-compatible quick check");
    const auto adaptive = dtfl::ParseConfigToml("mod_pictures_mode = 'ADAPTIVE'\nfull_stamp_validation = true\n");
    EXPECT_TRUE(adaptive.full_stamp_validation && adaptive.mod_pictures_mode == dtfl::ModPicturesMode::Adaptive,
                "full validation and adaptive mode");
    EXPECT_TRUE(dtfl::SelectPictureSettings(adaptive, 11).width == 1280 &&
                dtfl::SelectPictureSettings(adaptive, 11).ticks == 25, "small batches retain defaults");
    EXPECT_TRUE(dtfl::SelectPictureSettings(adaptive, 12).width == 960 &&
                dtfl::SelectPictureSettings(adaptive, 12).ticks == 20, "adaptive threshold");
    const auto custom = dtfl::ParseConfigToml(
        "mod_pictures_mode='adaptive'\npicture_render_width=640\npicture_settle_ticks=10\n");
    EXPECT_TRUE(dtfl::SelectPictureSettings(custom, 500).width == 640 &&
                dtfl::SelectPictureSettings(custom, 500).ticks == 10, "never raise user limits");
    EXPECT_TRUE(dtfl::SelectPictureSettings(def, 500).width == 1280 &&
                dtfl::SelectPictureSettings(def, 500).ticks == 25, "fast remains fixed");
    const auto reuse = dtfl::ParseConfigToml("mod_pictures_mode = \"reuse\" # cache only\n");
    EXPECT_TRUE(reuse.mod_pictures_mode == dtfl::ModPicturesMode::Reuse &&
                !dtfl::RendersFastPictures(reuse.mod_pictures_mode), "reuse will not render");
    EXPECT_TRUE(roundtrip.enable_skip_gpu_diagnostics == def.enable_skip_gpu_diagnostics, "enable_skip_gpu_diagnostics roundtrip");
    EXPECT_TRUE(roundtrip.mod_pictures_mode == def.mod_pictures_mode, "mod_pictures_mode roundtrip");
    EXPECT_TRUE(roundtrip.enable_pic_per_item_cache == def.enable_pic_per_item_cache, "enable_pic_per_item_cache roundtrip");
    EXPECT_EQ_U64(roundtrip.picture_render_width, def.picture_render_width, "picture_render_width roundtrip");
    EXPECT_EQ_U64(roundtrip.picture_settle_ticks, def.picture_settle_ticks, "picture_settle_ticks roundtrip");
    EXPECT_TRUE(roundtrip.skip_picture_avatar == def.skip_picture_avatar, "skip_picture_avatar roundtrip");
    EXPECT_TRUE(roundtrip.verbose_log == def.verbose_log, "verbose_log roundtrip");

    // Low bounds & rounding to multiple of 32 + BOM + comments
    const dtfl::Config lowCfg = dtfl::ParseConfigToml(
        "\xEF\xBB\xBF"
        "asset_cache_mb = 2 # too small\n"
        "image_cache_mb = 0\n"
        "picture_render_width = 1000\n"
        "picture_settle_ticks = 1\n"
        "mod_pictures_mode = \"skip\"\n"
    );
    EXPECT_EQ_U64(lowCfg.asset_cache_mb, 16, "asset_cache_mb low clamp");
    EXPECT_EQ_U64(lowCfg.image_cache_mb, 16, "image_cache_mb low clamp");
    EXPECT_EQ_U64(lowCfg.picture_render_width % 32u, 0, "picture_render_width multiple of 32");
    EXPECT_EQ_U64(lowCfg.picture_render_width, 992, "picture_render_width 1000 -> 992");
    EXPECT_EQ_U64(lowCfg.picture_settle_ticks, 10, "picture_settle_ticks low clamp");
    EXPECT_TRUE(lowCfg.mod_pictures_mode == dtfl::ModPicturesMode::Skip, "mode skip");

    // High bounds + VANILLA
    const dtfl::Config highCfg = dtfl::ParseConfigToml(
        "asset_cache_mb = 9999\n"
        "image_cache_mb = 5000\n"
        "picture_render_width = 4000\n"
        "picture_settle_ticks = 999\n"
        "mod_pictures_mode = \"VANILLA\"\n"
    );
    EXPECT_EQ_U64(highCfg.asset_cache_mb, 1024, "asset_cache_mb high clamp");
    EXPECT_EQ_U64(highCfg.image_cache_mb, 1024, "image_cache_mb high clamp");
    EXPECT_EQ_U64(highCfg.picture_render_width, 2560, "picture_render_width high clamp");
    EXPECT_EQ_U64(highCfg.picture_settle_ticks, 120, "picture_settle_ticks high clamp");
    EXPECT_TRUE(highCfg.mod_pictures_mode == dtfl::ModPicturesMode::Vanilla, "mode vanilla");

    // Unknown mode -> Fast, tiny width -> 640
    const dtfl::Config miscCfg = dtfl::ParseConfigToml(
        "picture_render_width = 100\n"
        "mod_pictures_mode = \"unknown_value\"\n"
    );
    EXPECT_EQ_U64(miscCfg.picture_render_width, 640, "picture_render_width min clamp 640");
    EXPECT_TRUE(miscCfg.mod_pictures_mode == dtfl::ModPicturesMode::Fast, "unknown mode defaults to Fast");

    std::printf("PASS: Test 7 (Config TOML roundtrip, BOM/comments, clamping & modes)\n");
    return true;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2 || argv[1] == nullptr || argv[1][0] == '\0') {
        std::fprintf(stderr, "Usage: %s <path_to_WinPixEventRuntime.dll> [--ci|--skip-game-exe]\n", argv[0]);
        return 2;
    }

    const std::wstring dllPath = dtfl::Utf8ToWide(argv[1]);
    const bool ciMode = IsCiEnvironment(argc, argv);

    Test1_DllPeAuditAndLiveLoad(dllPath);
    Test2_AobRealGameBinary(ciMode);
    Test3_PackMmapAndXorParity();
    Test4_LruCachesAndImmutabilityGuard();
    Test5_StampFingerprintInvalidation();
    Test6_PicCacheAndTomlTransforms();
    Test7_ConfigRoundtripAndClamping();

    if (g_failures > 0) {
        std::fprintf(stderr, "\nFAILED: %d failure(s)\n", g_failures);
        return 1;
    }

    std::printf("\nAll executed tests passed (see SKIP lines for excluded tests).\n");
    return 0;
}
