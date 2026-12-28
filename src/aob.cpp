#include "aob.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>

namespace dtfl {
namespace {

void AppendDiagFmt(std::string* diagOut, const char* fmt, ...) {
    if (!diagOut || !fmt) {
        return;
    }
    char buf[512]{};
    va_list args;
    va_start(args, fmt);
    _vsnprintf_s(buf, sizeof(buf), _TRUNCATE, fmt, args);
    va_end(args);

    if (!diagOut->empty()) {
        diagOut->append("; ");
    }
    diagOut->append(buf);
}

bool MatchBytes(
    const uint8_t* buf,
    size_t bufSize,
    size_t offset,
    const uint8_t* expected,
    size_t len
) noexcept {
    if (!buf || !expected || offset > bufSize || len > bufSize - offset) {
        return false;
    }
    return std::memcmp(buf + offset, expected, len) == 0;
}

template <size_t N>
bool FindUniqueExact(
    const uint8_t* buf,
    size_t bufSize,
    const uint8_t (&pat)[N],
    const char* name,
    size_t& outOffset,
    std::string* diagOut
) {
    if (!buf || bufSize < N) {
        AppendDiagFmt(diagOut, "%s: buffer too small (0x%zx < %zu)", name, bufSize, N);
        return false;
    }

    const size_t lastStart = bufSize - N;
    const uint8_t leadByte = pat[0];
    size_t matchCount = 0;
    size_t firstOff = 0;
    size_t secondOff = 0;

    size_t pos = 0;
    while (pos <= lastStart) {
        const size_t avail = (lastStart - pos) + 1;
        const void* hit = std::memchr(buf + pos, leadByte, avail);
        if (!hit) {
            break;
        }
        const size_t idx = static_cast<size_t>(static_cast<const uint8_t*>(hit) - buf);
        if (std::memcmp(buf + idx, pat, N) == 0) {
            ++matchCount;
            if (matchCount == 1) {
                firstOff = idx;
            } else if (matchCount == 2) {
                secondOff = idx;
            }
        }
        pos = idx + 1;
    }

    if (matchCount == 0) {
        AppendDiagFmt(diagOut, "%s: pattern not found", name);
        return false;
    }
    if (matchCount > 1) {
        AppendDiagFmt(diagOut, "%s: ambiguous (%zu matches; first=+0x%zx, second=+0x%zx)",
                      name, matchCount, firstOff, secondOff);
        return false;
    }

    outOffset = firstOff;
    return true;
}

template <size_t AnchorLen, size_t PrologueLen>
bool ResolveAnchoredTarget(
    const uint8_t* textBytes,
    size_t textSize,
    uintptr_t textVA,
    const uint8_t (&anchorPat)[AnchorLen],
    size_t anchorOffset,
    const uint8_t (&expectedPrologue)[PrologueLen],
    const char* name,
    uintptr_t& outVA,
    bool* alreadyHookedOut,
    std::string* diagOut
) {
    static_assert(PrologueLen >= 5, "Prologue validation requires at least 5 bytes for JMP check");
    outVA = 0;
    if (alreadyHookedOut) {
        *alreadyHookedOut = false;
    }

    size_t matchOff = 0;
    if (!FindUniqueExact(textBytes, textSize, anchorPat, name, matchOff, diagOut)) {
        return false;
    }

    if (matchOff < anchorOffset) {
        AppendDiagFmt(diagOut, "%s: anchor at +0x%zx too close to .text start (need >= 0x%zx)",
                      name, matchOff, anchorOffset);
        return false;
    }

    const size_t entryOff = matchOff - anchorOffset;
    const bool exactPrologue = MatchBytes(textBytes, textSize, entryOff, expectedPrologue, PrologueLen);
    bool hookedPrologue = false;
    if (!exactPrologue && entryOff + PrologueLen <= textSize && textBytes[entryOff] == 0xE9u) {
        if constexpr (PrologueLen == 5) {
            hookedPrologue = true;
        } else {
            hookedPrologue = MatchBytes(
                textBytes,
                textSize,
                entryOff + 5,
                expectedPrologue + 5,
                PrologueLen - 5
            );
        }
    }

    if (!exactPrologue && !hookedPrologue) {
        AppendDiagFmt(diagOut, "%s: prologue mismatch at +0x%zx", name, entryOff);
        return false;
    }

    if (alreadyHookedOut) {
        *alreadyHookedOut = hookedPrologue;
    }
    outVA = textVA + entryOff;
    return true;
}

struct TextSectionView {
    const uint8_t* bytes = nullptr;
    size_t size = 0;
    uintptr_t va = 0;
};

bool LocateTextSection(uintptr_t moduleBase, TextSectionView& out, std::string* diagOut) {
    out = TextSectionView{};
    if (moduleBase == 0) {
        AppendDiagFmt(diagOut, "moduleBase is null");
        return false;
    }

    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(moduleBase);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE ||
        dos->e_lfanew < static_cast<LONG>(sizeof(IMAGE_DOS_HEADER)) ||
        dos->e_lfanew > 0x10000) {
        AppendDiagFmt(diagOut, "invalid DOS header");
        return false;
    }

    const size_t ntOffset = static_cast<size_t>(dos->e_lfanew);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(moduleBase + ntOffset);
    if (nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        AppendDiagFmt(diagOut, "invalid PE64 NT headers");
        return false;
    }

    const size_t sizeOfImage = static_cast<size_t>(nt->OptionalHeader.SizeOfImage);
    if (sizeOfImage < sizeof(IMAGE_NT_HEADERS64) ||
        ntOffset > sizeOfImage - sizeof(IMAGE_NT_HEADERS64) ||
        sizeOfImage > (std::numeric_limits<uintptr_t>::max)() - moduleBase) {
        AppendDiagFmt(diagOut, "invalid PE64 SizeOfImage");
        return false;
    }

    const size_t optHdrOff = ntOffset + offsetof(IMAGE_NT_HEADERS64, OptionalHeader);
    const size_t optHdrSize = static_cast<size_t>(nt->FileHeader.SizeOfOptionalHeader);
    if (optHdrSize < sizeof(IMAGE_OPTIONAL_HEADER64) ||
        optHdrOff > sizeOfImage ||
        optHdrSize > sizeOfImage - optHdrOff) {
        AppendDiagFmt(diagOut, "PE64 OptionalHeader out of image bounds");
        return false;
    }

    const size_t secTableOff = optHdrOff + optHdrSize;
    const WORD numSections = nt->FileHeader.NumberOfSections;
    const size_t secTableBytes = static_cast<size_t>(numSections) * sizeof(IMAGE_SECTION_HEADER);
    if (secTableOff > sizeOfImage || secTableBytes > sizeOfImage - secTableOff) {
        AppendDiagFmt(diagOut, "PE64 section table out of image bounds");
        return false;
    }

    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < numSections; ++i) {
        char nameBuf[9]{};
        std::memcpy(nameBuf, sec[i].Name, 8);
        if (std::strcmp(nameBuf, ".text") == 0) {
            const size_t secRva = static_cast<size_t>(sec[i].VirtualAddress);
            const size_t textSize = sec[i].Misc.VirtualSize > 0
                ? static_cast<size_t>(sec[i].Misc.VirtualSize)
                : static_cast<size_t>(sec[i].SizeOfRawData);
            if (secRva > sizeOfImage || textSize > sizeOfImage - secRva) {
                AppendDiagFmt(diagOut, ".text section out of image bounds (rva=0x%zx, size=0x%zx, image=0x%zx)",
                              secRva, textSize, sizeOfImage);
                return false;
            }
            out.va = moduleBase + secRva;
            out.bytes = reinterpret_cast<const uint8_t*>(out.va);
            out.size = textSize;
            return true;
        }
    }

    AppendDiagFmt(diagOut, ".text section not found in module");
    return false;
}

} // namespace

bool ResolveTargetsFromText(
    const uint8_t* textBytes,
    size_t textSize,
    uintptr_t textVA,
    ResolvedTargets& out,
    std::string* diagOut
) {
    out = ResolvedTargets{};
    if (diagOut) {
        diagOut->clear();
    }
    if (!textBytes || textSize == 0) {
        AppendDiagFmt(diagOut, "empty .text buffer");
        return false;
    }

    // Verified unique patterns for dirttown.exe 0.2.0 d92831bb5c11 (staging5, build 20263610013, Steam buildid 27700264, ImageBase 0x140000000)

    // 1. game_operator_new (RVA 0x01B24CE0)
    static constexpr uint8_t kPatGameOperatorNew[] = {
        0x53, 0x48, 0x83, 0xEC, 0x20, 0xB8, 0x01, 0x00,
        0x00, 0x00, 0x48, 0x85, 0xC9, 0x48, 0x0F, 0x45
    };

    // 2. std_string_dtor (RVA 0x01AF13B0, 20B)
    static constexpr uint8_t kPatStdStringDtor[] = {
        0x48, 0x8B, 0x01, 0x48, 0x83, 0xC1, 0x10, 0x48,
        0x39, 0xC8, 0x74, 0x0C, 0x48, 0x89, 0xC1, 0xE9,
        0x9C, 0x38, 0x03, 0x00
    };

    // 3. game_operator_delete (RVA 0x01B24C60)
    static constexpr uint8_t kPatGameOperatorDelete[] = {
        0xE9, 0xCB, 0x01, 0xD8, 0xFF, 0x90, 0x90, 0x90,
        0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90
    };

    // 4. pack_read_raw (RVA 0x01273D10, sub rsp, 0x38)
    static constexpr uint8_t kPatPackReadRaw[] = {
        0x55, 0x57, 0x56, 0x53, 0x48, 0x83, 0xEC, 0x38,
        0x48, 0x8B, 0x09, 0x48, 0x89, 0xD6, 0x48, 0x8D
    };

    // 5. read_asset (RVA 0x012768F0, anchorOffset = +5, 48B anchor rejects twin 0x01276AF0 and tolerates dxgi.dll 0xE9 hook)
    static constexpr uint8_t kPatReadAssetAnchor[] = {
        0x53, 0x48, 0x83, 0xC4, 0x80, 0x48, 0x8D, 0x7C,
        0x24, 0x70, 0xC6, 0x44, 0x24, 0x70, 0x00, 0x48,
        0x89, 0xCE, 0x48, 0x89, 0xD3, 0x48, 0x89, 0x7C,
        0x24, 0x60, 0x48, 0xC7, 0x44, 0x24, 0x68, 0x00,
        0x00, 0x00, 0x00, 0xE8, 0xF3, 0x85, 0xFF, 0xFF,
        0x48, 0x85, 0xC0, 0x74, 0x56, 0x48, 0x8B, 0x56
    };
    static constexpr uint8_t kPrologueReadAsset[] = {
        0x41, 0x56, 0x55, 0x57, 0x56
    };

    // 6. get_data_root (RVA 0x0126EEC0)
    static constexpr uint8_t kPatGetDataRoot[] = {
        0x48, 0x83, 0xEC, 0x28, 0x0F, 0xB6, 0x05, 0x15,
        0x57, 0xDE, 0x00, 0x84, 0xC0, 0x74, 0x11, 0x48
    };

    // 7. get_pack_ptr (RVA 0x0126EF10)
    static constexpr uint8_t kPatGetPackPtr[] = {
        0x48, 0x83, 0xEC, 0x28, 0x0F, 0xB6, 0x05, 0xC5,
        0x56, 0xDE, 0x00, 0x84, 0xC0, 0x74, 0x29, 0x31
    };

    // 8. decode_image (RVA 0x003C8B00)
    static constexpr uint8_t kPatDecodeImage[] = {
        0x56, 0x53, 0x48, 0x83, 0xEC, 0x58, 0x48, 0x89,
        0xCB, 0x48, 0x8D, 0x74, 0x24, 0x40, 0x48, 0x89
    };

    // 9. data_stamp_compute (RVA 0x008B1F50, tightened to 24B to avoid false match at 0x0090CB70)
    static constexpr uint8_t kPatDataStampCompute[] = {
        0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
        0x55, 0x57, 0x56, 0x53, 0x48, 0x81, 0xEC, 0x28,
        0x03, 0x00, 0x00, 0x0F, 0x11, 0xB4, 0x24, 0x00
    };

    // 10. ground_probe (RVA 0x0104A830, sub rsp, 0x100)
    static constexpr uint8_t kPatGroundProbe[] = {
        0x41, 0x56, 0x55, 0x57, 0x56, 0x53, 0x48, 0x81,
        0xEC, 0x00, 0x01, 0x00, 0x00, 0xC5, 0xF8, 0x11,
        0xB4, 0x24, 0xF0, 0x00, 0x00, 0x00, 0xC5, 0xE9
    };

    // 11. ground_scan (RVA 0x00C0DCB0, anchorOffset = +0x50, sub rsp, 0x4f8)
    static constexpr uint8_t kPatGroundScanAnchor[] = {
        0x00, 0x00, 0xC5, 0x78, 0x11, 0xAC, 0x24, 0xC0,
        0x04, 0x00, 0x00, 0xC5, 0x78, 0x11, 0xB4, 0x24,
        0xD0, 0x04, 0x00, 0x00, 0xC5, 0x78, 0x11, 0xBC,
        0x24, 0xE0, 0x04, 0x00, 0x00, 0x48, 0x89, 0x94
    };
    static constexpr uint8_t kPrologueGroundScan[] = {
        0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
        0x55, 0x57, 0x56, 0x53, 0x48, 0x81, 0xEC, 0xF8,
        0x04, 0x00, 0x00
    };

    // 12. ensure_mod_pictures (RVA 0x0090FCA0, tightened to 28B to avoid false match at 0x01016480)
    static constexpr uint8_t kPatEnsureModPictures[] = {
        0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
        0x55, 0x57, 0x56, 0x53, 0x48, 0x81, 0xEC, 0xD8,
        0x0D, 0x00, 0x00, 0xC5, 0xF8, 0x11, 0xB4, 0x24,
        0xB0, 0x0D, 0x00, 0x00
    };

    // 13. take_mod_picture (RVA 0x00901660, 0x39d8)
    static constexpr uint8_t kPatTakeModPicture[] = {
        0x41, 0x57, 0xB8, 0xD8, 0x39, 0x00, 0x00, 0x41,
        0x56, 0x41, 0x55, 0x41, 0x54, 0x55, 0x57, 0x56
    };

    // 14. backdrop_build (RVA 0x00900A20, anchorOffset = +0x20, 15B prologue)
    static constexpr uint8_t kPatBackdropBuildAnchor[] = {
        0x00, 0xC5, 0x78, 0x11, 0x84, 0x24, 0x60, 0x01,
        0x00, 0x00, 0xC5, 0xFA, 0x7E, 0x1D, 0x26, 0x54,
        0x2C, 0x01, 0xC4, 0x41, 0x39, 0xEF, 0xC0, 0x4C,
        0x8D, 0xAC, 0x24, 0x98, 0x00, 0x00, 0x00, 0x48
    };
    static constexpr uint8_t kPrologueBackdropBuild[] = {
        0x41, 0x55, 0x41, 0x54, 0x55, 0x57, 0x56, 0x53,
        0x48, 0x81, 0xEC, 0x78, 0x01, 0x00, 0x00
    };

    // 15. load_skin_mesh (RVA 0x005714E0, sub rsp, 0x1a8; 40B for uniqueness)
    static constexpr uint8_t kPatLoadSkinMesh[] = {
        0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
        0x55, 0x57, 0x56, 0x53, 0x48, 0x81, 0xEC, 0xA8,
        0x01, 0x00, 0x00, 0xC5, 0xF8, 0x11, 0xB4, 0x24,
        0x90, 0x01, 0x00, 0x00, 0x48, 0x89, 0x94, 0x24,
        0xF8, 0x01, 0x00, 0x00, 0x48, 0x89, 0xCB, 0x48
    };

    // 16. get_mod_registry (RVA 0x004CC690)
    static constexpr uint8_t kPatGetModRegistry[] = {
        0x48, 0x83, 0xEC, 0x48, 0xE8, 0xD7, 0xB6, 0xFE,
        0xFF, 0x48, 0x83, 0x38, 0x00, 0x75, 0x24, 0xC5
    };

    // 17. get_user_dir (RVA 0x007E5740)
    static constexpr uint8_t kPatGetUserDir[] = {
        0x48, 0x83, 0xEC, 0x48, 0x0F, 0xB6, 0x05, 0x1D,
        0xA4, 0x65, 0x01, 0x84, 0xC0, 0x74, 0x11, 0x48
    };

    auto resolveDirect = [&](const auto& pat, const char* name, uintptr_t& dst) {
        size_t off = 0;
        if (FindUniqueExact(textBytes, textSize, pat, name, off, diagOut)) {
            dst = textVA + off;
        }
    };

    resolveDirect(kPatGameOperatorNew, "game_operator_new", out.game_operator_new);
    resolveDirect(kPatStdStringDtor, "std_string_dtor", out.std_string_dtor);
    resolveDirect(kPatGameOperatorDelete, "game_operator_delete", out.game_operator_delete);
    resolveDirect(kPatPackReadRaw, "pack_read_raw", out.pack_read_raw);

    (void)ResolveAnchoredTarget(
        textBytes,
        textSize,
        textVA,
        kPatReadAssetAnchor,
        5u,
        kPrologueReadAsset,
        "read_asset",
        out.read_asset,
        &out.read_asset_already_hooked,
        diagOut
    );

    resolveDirect(kPatGetDataRoot, "get_data_root", out.get_data_root);
    resolveDirect(kPatGetPackPtr, "get_pack_ptr", out.get_pack_ptr);
    resolveDirect(kPatDecodeImage, "decode_image", out.decode_image);
    resolveDirect(kPatDataStampCompute, "data_stamp_compute", out.data_stamp_compute);
    resolveDirect(kPatGroundProbe, "ground_probe", out.ground_probe);

    (void)ResolveAnchoredTarget(
        textBytes,
        textSize,
        textVA,
        kPatGroundScanAnchor,
        0x50u,
        kPrologueGroundScan,
        "ground_scan",
        out.ground_scan,
        nullptr,
        diagOut
    );

    resolveDirect(kPatEnsureModPictures, "ensure_mod_pictures", out.ensure_mod_pictures);
    resolveDirect(kPatTakeModPicture, "take_mod_picture", out.take_mod_picture);

    (void)ResolveAnchoredTarget(
        textBytes,
        textSize,
        textVA,
        kPatBackdropBuildAnchor,
        0x20u,
        kPrologueBackdropBuild,
        "backdrop_build",
        out.backdrop_build,
        nullptr,
        diagOut
    );

    resolveDirect(kPatLoadSkinMesh, "load_skin_mesh", out.load_skin_mesh);
    resolveDirect(kPatGetModRegistry, "get_mod_registry", out.get_mod_registry);
    resolveDirect(kPatGetUserDir, "get_user_dir", out.get_user_dir);

    out.has_pack_mmap = (out.pack_read_raw != 0);
    out.has_asset_cache = (out.read_asset != 0 &&
                           out.game_operator_new != 0 &&
                           out.std_string_dtor != 0 &&
                           out.get_pack_ptr != 0 &&
                           out.get_data_root != 0);
    out.has_image_cache = (out.decode_image != 0 &&
                           out.game_operator_new != 0 &&
                           out.game_operator_delete != 0 &&
                           out.get_pack_ptr != 0 &&
                           out.get_data_root != 0);
    out.has_data_stamp_cache = (out.data_stamp_compute != 0 && out.get_pack_ptr != 0);
    out.has_gpu_diag_skip = (out.ground_probe != 0 && out.ground_scan != 0);
    out.has_mod_pictures = (out.ensure_mod_pictures != 0);

    return out.has_pack_mmap ||
           out.has_asset_cache ||
           out.has_image_cache ||
           out.has_data_stamp_cache ||
           out.has_gpu_diag_skip ||
           out.has_mod_pictures;
}

bool ResolveTargetsFromModule(
    uintptr_t moduleBase,
    ResolvedTargets& out,
    std::string* diagOut
) {
    out = ResolvedTargets{};
    if (diagOut) {
        diagOut->clear();
    }

    TextSectionView view{};
    if (!LocateTextSection(moduleBase, view, diagOut)) {
        return false;
    }

    return ResolveTargetsFromText(view.bytes, view.size, view.va, out, diagOut);
}

} // namespace dtfl
