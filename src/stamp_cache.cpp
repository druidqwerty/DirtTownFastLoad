#include "stamp_cache.h"

#include "pic_cache.h"
#include "content_digest.h"

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include "cache_temp.h"

namespace dtfl {

namespace {

constexpr uint64_t kPackEdgeChunkBytes = 65536ull;
constexpr size_t kMaxCacheFileBytes = 65536u;

std::wstring JoinPathW(const std::wstring& base, const wchar_t* rel) {
    if (base.empty()) {
        return rel ? std::wstring(rel) : std::wstring();
    }
    std::wstring out = base;
    if (out.back() != L'\\' && out.back() != L'/') {
        out.push_back(L'\\');
    }
    if (rel) {
        out.append(rel);
    }
    return out;
}

bool StatRegularFile(const std::wstring& path, uint64_t& outSize, uint64_t& outMtime,
                     bool* present = nullptr) noexcept {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
        const DWORD error = GetLastError();
        if (present && (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)) {
            *present = false;
            return true;
        }
        return false;
    }
    if (present) *present = true;
    if ((fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return false;
    }
    outSize = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) |
              static_cast<uint64_t>(fad.nFileSizeLow);
    outMtime = (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
               static_cast<uint64_t>(fad.ftLastWriteTime.dwLowDateTime);
    return true;
}

bool ReadExactBytes(HANDLE hFile, void* dst, size_t len) noexcept {
    auto* ptr = static_cast<uint8_t*>(dst);
    size_t remaining = len;
    while (remaining > 0) {
        const DWORD toRead = remaining > (16u * 1024u * 1024u)
            ? static_cast<DWORD>(16u * 1024u * 1024u)
            : static_cast<DWORD>(remaining);
        DWORD got = 0;
        if (!ReadFile(hFile, ptr, toRead, &got, nullptr) || got == 0) {
            return false;
        }
        ptr += got;
        remaining -= static_cast<size_t>(got);
    }
    return true;
}

bool WriteAllBytes(HANDLE hFile, const void* src, size_t len) noexcept {
    const auto* ptr = static_cast<const uint8_t*>(src);
    size_t remaining = len;
    while (remaining > 0) {
        const DWORD toWrite = remaining > (16u * 1024u * 1024u)
            ? static_cast<DWORD>(16u * 1024u * 1024u)
            : static_cast<DWORD>(remaining);
        DWORD written = 0;
        if (!WriteFile(hFile, ptr, toWrite, &written, nullptr) || written == 0) {
            return false;
        }
        ptr += written;
        remaining -= static_cast<size_t>(written);
    }
    return true;
}

void TryReadPeHeaderInfo(
    HANDLE hFile,
    uint32_t& outTimestamp,
    uint32_t& outChecksum) noexcept {
    outTimestamp = 0;
    outChecksum = 0;

    IMAGE_DOS_HEADER dos{};
    if (!ReadExactBytes(hFile, &dos, sizeof(dos)) ||
        dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew < 0) {
        return;
    }

    LARGE_INTEGER seekPos{};
    seekPos.QuadPart = static_cast<LONGLONG>(dos.e_lfanew);
    if (!SetFilePointerEx(hFile, seekPos, nullptr, FILE_BEGIN)) {
        return;
    }

    DWORD peSig = 0;
    IMAGE_FILE_HEADER fileHdr{};
    if (!ReadExactBytes(hFile, &peSig, sizeof(peSig)) ||
        peSig != IMAGE_NT_SIGNATURE ||
        !ReadExactBytes(hFile, &fileHdr, sizeof(fileHdr))) {
        return;
    }

    outTimestamp = fileHdr.TimeDateStamp;

    if (fileHdr.SizeOfOptionalHeader >= sizeof(WORD)) {
        const size_t optReadSize = fileHdr.SizeOfOptionalHeader < sizeof(IMAGE_OPTIONAL_HEADER64)
            ? static_cast<size_t>(fileHdr.SizeOfOptionalHeader)
            : sizeof(IMAGE_OPTIONAL_HEADER64);
        uint8_t optBuf[sizeof(IMAGE_OPTIONAL_HEADER64)]{};
        if (ReadExactBytes(hFile, optBuf, optReadSize)) {
            WORD magic = 0;
            std::memcpy(&magic, optBuf, sizeof(magic));
            if (magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC &&
                optReadSize >= offsetof(IMAGE_OPTIONAL_HEADER64, CheckSum) + sizeof(DWORD)) {
                IMAGE_OPTIONAL_HEADER64 opt64{};
                std::memcpy(&opt64, optBuf, sizeof(opt64));
                outChecksum = opt64.CheckSum;
            } else if (magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC &&
                       optReadSize >= offsetof(IMAGE_OPTIONAL_HEADER32, CheckSum) + sizeof(DWORD)) {
                IMAGE_OPTIONAL_HEADER32 opt32{};
                std::memcpy(&opt32, optBuf, sizeof(opt32));
                outChecksum = opt32.CheckSum;
            }
        }
    }
}

bool HashPackEdges(const std::wstring& packPath, uint64_t packSize, uint64_t& outHash) {
    HANDLE hFile = CreateFileW(
        packPath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }

    uint64_t hash = 14695981039346656037ull;
    std::vector<uint8_t> buf(static_cast<size_t>(kPackEdgeChunkBytes));

    if (packSize <= kPackEdgeChunkBytes * 2ull) {
        uint64_t remaining = packSize;
        while (remaining > 0) {
            const size_t chunk = remaining > buf.size()
                ? buf.size()
                : static_cast<size_t>(remaining);
            if (!ReadExactBytes(hFile, buf.data(), chunk)) {
                CloseHandle(hFile);
                return false;
            }
            hash = ComputeFnv1a64(buf.data(), chunk, hash);
            remaining -= static_cast<uint64_t>(chunk);
        }
    } else {
        if (!ReadExactBytes(hFile, buf.data(), buf.size())) {
            CloseHandle(hFile);
            return false;
        }
        hash = ComputeFnv1a64(buf.data(), buf.size(), hash);

        LARGE_INTEGER tailPos{};
        tailPos.QuadPart = static_cast<LONGLONG>(packSize - kPackEdgeChunkBytes);
        if (!SetFilePointerEx(hFile, tailPos, nullptr, FILE_BEGIN) ||
            !ReadExactBytes(hFile, buf.data(), buf.size())) {
            CloseHandle(hFile);
            return false;
        }
        hash = ComputeFnv1a64(buf.data(), buf.size(), hash);
    }

    CloseHandle(hFile);
    outHash = hash;
    return true;
}

bool HashEntireFile(const std::wstring& filePath, uint64_t size, uint64_t mtime, uint64_t& outHash,
                    bool legacyFnv = false) {
    std::vector<uint8_t> buf(size < 65536 ? static_cast<size_t>(size) : 256u * 1024u);
    HANDLE hFile = CreateFileW(
        filePath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }

    // Check the opened file against the earlier stat; deny writes while streaming.
    LARGE_INTEGER actualSize{};
    FILETIME actualTime{};
    if (!GetFileSizeEx(hFile, &actualSize) || static_cast<uint64_t>(actualSize.QuadPart) != size ||
        !GetFileTime(hFile, nullptr, nullptr, &actualTime) ||
        ((static_cast<uint64_t>(actualTime.dwHighDateTime) << 32) | actualTime.dwLowDateTime) != mtime) {
        CloseHandle(hFile);
        return false;
    }
    ContentDigest digest;
    uint64_t hash = 14695981039346656037ull;
    while (size > 0) {
        const size_t chunk = size > buf.size() ? buf.size() : static_cast<size_t>(size);
        if (!ReadExactBytes(hFile, buf.data(), chunk)) {
            CloseHandle(hFile);
            return false;
        }
        if (legacyFnv) hash = ComputeFnv1a64(buf.data(), chunk, hash);
        else digest.Update(buf.data(), chunk);
        size -= chunk;
    }

    CloseHandle(hFile);
    outHash = legacyFnv ? hash : digest.Finish();
    return true;
}

bool ParseHexU64(std::string_view text, uint64_t& out) noexcept {
    if (text.empty()) {
        return false;
    }
    if (text.size() >= 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
        text.remove_prefix(2);
    }
    if (text.empty() || text.size() > 16) {
        return false;
    }
    uint64_t v = 0;
    for (char c : text) {
        uint64_t digit = 0;
        if (c >= '0' && c <= '9') {
            digit = static_cast<uint64_t>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            digit = static_cast<uint64_t>(10 + (c - 'a'));
        } else if (c >= 'A' && c <= 'F') {
            digit = static_cast<uint64_t>(10 + (c - 'A'));
        } else {
            return false;
        }
        v = (v << 4) | digit;
    }
    out = v;
    return true;
}

bool ParseHexU32(std::string_view text, uint32_t& out) noexcept {
    uint64_t v = 0;
    if (!ParseHexU64(text, v) || v > 0xFFFFFFFFull) {
        return false;
    }
    out = static_cast<uint32_t>(v);
    return true;
}

bool ParseBool01(std::string_view text, bool& out) noexcept {
    if (text == "0") {
        out = false;
        return true;
    }
    if (text == "1") {
        out = true;
        return true;
    }
    return false;
}

std::string SerializeStampBody(const StampFingerprint& fp, uint64_t stamp) {
    char buf[1024];
    const int n = std::snprintf(
        buf,
        sizeof(buf),
        "magic=DTFL_STAMP_V1\n"
        "format_version=%x\n"
        "exe_size=%llx\n"
        "exe_mtime=%llx\n"
        "exe_timestamp=%x\n"
        "exe_checksum=%x\n"
        "pack_size=%llx\n"
        "pack_mtime=%llx\n"
        "pack_edge_hash=%llx\n"
        "dxgi_present=%d\n"
        "dxgi_size=%llx\n"
        "dxgi_mtime=%llx\n"
        "skins_toml_present=%d\n"
        "skins_toml_size=%llx\n"
        "skins_toml_mtime=%llx\n"
        "skins_toml_hash=%llx\n"
        "version_dll_present=%d\n"
        "version_dll_size=%llx\n"
        "version_dll_mtime=%llx\n"
        "stamp=%llx\n",
        fp.format_version,
        static_cast<unsigned long long>(fp.exe_size),
        static_cast<unsigned long long>(fp.exe_mtime),
        fp.exe_timestamp,
        fp.exe_checksum,
        static_cast<unsigned long long>(fp.pack_size),
        static_cast<unsigned long long>(fp.pack_mtime),
        static_cast<unsigned long long>(fp.pack_edge_hash),
        fp.dxgi_present ? 1 : 0,
        static_cast<unsigned long long>(fp.dxgi_size),
        static_cast<unsigned long long>(fp.dxgi_mtime),
        fp.skins_toml_present ? 1 : 0,
        static_cast<unsigned long long>(fp.skins_toml_size),
        static_cast<unsigned long long>(fp.skins_toml_mtime),
        static_cast<unsigned long long>(fp.skins_toml_hash),
        fp.version_dll_present ? 1 : 0,
        static_cast<unsigned long long>(fp.version_dll_size),
        static_cast<unsigned long long>(fp.version_dll_mtime),
        static_cast<unsigned long long>(stamp));
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(buf)) {
        return {};
    }
    std::string body(buf, static_cast<size_t>(n));
    if (fp.format_version == 2) {
        const int extra = std::snprintf(buf, sizeof(buf),
            "exe_hash=%llx\npack_hash=%llx\ndxgi_hash=%llx\nversion_dll_hash=%llx\n",
            static_cast<unsigned long long>(fp.exe_hash), static_cast<unsigned long long>(fp.pack_hash),
            static_cast<unsigned long long>(fp.dxgi_hash), static_cast<unsigned long long>(fp.version_dll_hash));
        if (extra <= 0 || static_cast<size_t>(extra) >= sizeof(buf)) return {};
        body.append(buf, static_cast<size_t>(extra));
    } else if (fp.format_version != 1) {
        return {};
    }
    return body;
}

} // namespace

bool StampFingerprint::operator==(const StampFingerprint& o) const noexcept {
    return format_version == o.format_version &&
           exe_size == o.exe_size &&
           exe_mtime == o.exe_mtime &&
           exe_timestamp == o.exe_timestamp &&
           exe_checksum == o.exe_checksum &&
           pack_size == o.pack_size &&
           pack_mtime == o.pack_mtime &&
           pack_edge_hash == o.pack_edge_hash &&
           dxgi_present == o.dxgi_present &&
           dxgi_size == o.dxgi_size &&
           dxgi_mtime == o.dxgi_mtime &&
           skins_toml_present == o.skins_toml_present &&
           skins_toml_size == o.skins_toml_size &&
           skins_toml_mtime == o.skins_toml_mtime &&
           skins_toml_hash == o.skins_toml_hash &&
           version_dll_present == o.version_dll_present &&
           version_dll_size == o.version_dll_size &&
           version_dll_mtime == o.version_dll_mtime &&
           exe_hash == o.exe_hash && pack_hash == o.pack_hash &&
           dxgi_hash == o.dxgi_hash && version_dll_hash == o.version_dll_hash;
}

bool ComputeStampFingerprint(const std::wstring& gameDir, StampFingerprint& result, bool full) {
    result = StampFingerprint{};
    result.format_version = 0; // Never allow a partially computed fingerprint to hit.
    StampFingerprint out{};
    if (full) out.format_version = 2;
    if (gameDir.empty()) {
        return false;
    }

    const std::wstring exePath = JoinPathW(gameDir, L"dirttown.exe");
    if (!StatRegularFile(exePath, out.exe_size, out.exe_mtime)) {
        return false;
    }
    HANDLE exe = CreateFileW(exePath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (exe == INVALID_HANDLE_VALUE) return false;
    TryReadPeHeaderInfo(exe, out.exe_timestamp, out.exe_checksum);
    CloseHandle(exe);

    const std::wstring packPath = JoinPathW(gameDir, L"data.pack");
    if (!StatRegularFile(packPath, out.pack_size, out.pack_mtime) || out.pack_size < 4) {
        return false;
    }
    if (full) {
        if (!HashEntireFile(exePath, out.exe_size, out.exe_mtime, out.exe_hash) ||
            !HashEntireFile(packPath, out.pack_size, out.pack_mtime, out.pack_hash)) return false;
    } else if (!HashPackEdges(packPath, out.pack_size, out.pack_edge_hash)) {
        return false;
    }

    const auto optionalFile = [&](const wchar_t* name, bool& present, uint64_t& size,
                                  uint64_t& mtime, uint64_t* hash) {
        const std::wstring path = JoinPathW(gameDir, name);
        return StatRegularFile(path, size, mtime, &present) &&
               (!present || !hash || HashEntireFile(path, size, mtime, *hash, !full));
    };
    if (!optionalFile(L"dxgi.dll", out.dxgi_present, out.dxgi_size, out.dxgi_mtime,
                      full ? &out.dxgi_hash : nullptr) ||
        !optionalFile(L"character_skins\\skins.toml", out.skins_toml_present, out.skins_toml_size,
                      out.skins_toml_mtime, &out.skins_toml_hash) ||
        !optionalFile(L"VERSION.dll", out.version_dll_present, out.version_dll_size,
                      out.version_dll_mtime, full ? &out.version_dll_hash : nullptr)) return false;

    result = out;
    return true;
}

bool LoadCachedDataStamp(
    const std::wstring& cachePath,
    const StampFingerprint& expected,
    uint64_t& outStamp) {
    HANDLE hFile = CreateFileW(
        cachePath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }

    LARGE_INTEGER li{};
    if (!GetFileSizeEx(hFile, &li) ||
        li.QuadPart <= 0 ||
        static_cast<uint64_t>(li.QuadPart) > kMaxCacheFileBytes) {
        CloseHandle(hFile);
        return false;
    }

    std::string content(static_cast<size_t>(li.QuadPart), '\0');
    const bool readOk = ReadExactBytes(hFile, content.data(), content.size());
    CloseHandle(hFile);
    if (!readOk) {
        return false;
    }

    StampFingerprint parsed{};
    uint64_t parsedStamp = 0;
    uint64_t parsedRecordHash = 0;
    bool hasMagic = false;
    bool hasStamp = false;
    bool hasRecordHash = false;
    uint32_t fieldMask = 0;
    size_t recordHashLineStart = std::string::npos;

    size_t pos = 0;
    while (pos < content.size()) {
        const size_t lineStart = pos;
        size_t lineEnd = content.find('\n', pos);
        if (lineEnd == std::string::npos) {
            lineEnd = content.size();
            pos = content.size();
        } else {
            pos = lineEnd + 1;
        }

        std::string_view line(content.data() + lineStart, lineEnd - lineStart);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (line.empty() || line.front() == '#') {
            continue;
        }
        if (hasRecordHash) {
            return false;
        }

        const size_t eq = line.find('=');
        if (eq == std::string_view::npos) {
            return false;
        }
        const std::string_view key = line.substr(0, eq);
        const std::string_view val = line.substr(eq + 1);

        if (key == "magic") {
            if (val != "DTFL_STAMP_V1") {
                return false;
            }
            hasMagic = true;
        } else if (key == "format_version") {
            if (!ParseHexU32(val, parsed.format_version)) return false;
            fieldMask |= (1u << 0);
        } else if (key == "exe_size") {
            if (!ParseHexU64(val, parsed.exe_size)) return false;
            fieldMask |= (1u << 1);
        } else if (key == "exe_mtime") {
            if (!ParseHexU64(val, parsed.exe_mtime)) return false;
            fieldMask |= (1u << 2);
        } else if (key == "exe_timestamp") {
            if (!ParseHexU32(val, parsed.exe_timestamp)) return false;
            fieldMask |= (1u << 3);
        } else if (key == "exe_checksum") {
            if (!ParseHexU32(val, parsed.exe_checksum)) return false;
            fieldMask |= (1u << 4);
        } else if (key == "pack_size") {
            if (!ParseHexU64(val, parsed.pack_size)) return false;
            fieldMask |= (1u << 5);
        } else if (key == "pack_mtime") {
            if (!ParseHexU64(val, parsed.pack_mtime)) return false;
            fieldMask |= (1u << 6);
        } else if (key == "pack_edge_hash") {
            if (!ParseHexU64(val, parsed.pack_edge_hash)) return false;
            fieldMask |= (1u << 7);
        } else if (key == "dxgi_present") {
            if (!ParseBool01(val, parsed.dxgi_present)) return false;
            fieldMask |= (1u << 8);
        } else if (key == "dxgi_size") {
            if (!ParseHexU64(val, parsed.dxgi_size)) return false;
            fieldMask |= (1u << 9);
        } else if (key == "dxgi_mtime") {
            if (!ParseHexU64(val, parsed.dxgi_mtime)) return false;
            fieldMask |= (1u << 10);
        } else if (key == "skins_toml_present") {
            if (!ParseBool01(val, parsed.skins_toml_present)) return false;
            fieldMask |= (1u << 11);
        } else if (key == "skins_toml_size") {
            if (!ParseHexU64(val, parsed.skins_toml_size)) return false;
            fieldMask |= (1u << 12);
        } else if (key == "skins_toml_mtime") {
            if (!ParseHexU64(val, parsed.skins_toml_mtime)) return false;
            fieldMask |= (1u << 13);
        } else if (key == "skins_toml_hash") {
            if (!ParseHexU64(val, parsed.skins_toml_hash)) return false;
            fieldMask |= (1u << 14);
        } else if (key == "version_dll_present") {
            if (!ParseBool01(val, parsed.version_dll_present)) return false;
            fieldMask |= (1u << 15);
        } else if (key == "version_dll_size") {
            if (!ParseHexU64(val, parsed.version_dll_size)) return false;
            fieldMask |= (1u << 16);
        } else if (key == "version_dll_mtime") {
            if (!ParseHexU64(val, parsed.version_dll_mtime)) return false;
            fieldMask |= (1u << 17);
        } else if (key == "exe_hash") {
            if (!ParseHexU64(val, parsed.exe_hash)) return false;
        } else if (key == "pack_hash") {
            if (!ParseHexU64(val, parsed.pack_hash)) return false;
        } else if (key == "dxgi_hash") {
            if (!ParseHexU64(val, parsed.dxgi_hash)) return false;
        } else if (key == "version_dll_hash") {
            if (!ParseHexU64(val, parsed.version_dll_hash)) return false;
        } else if (key == "stamp") {
            if (!ParseHexU64(val, parsedStamp)) return false;
            hasStamp = true;
        } else if (key == "record_hash") {
            if (val.size() != 16 || !ParseHexU64(val, parsedRecordHash)) return false;
            hasRecordHash = true;
            recordHashLineStart = lineStart;
        }
    }

    constexpr uint32_t kAllFieldsMask = (1u << 18) - 1u;
    if (!hasMagic || !hasStamp || !hasRecordHash || fieldMask != kAllFieldsMask ||
        recordHashLineStart == std::string::npos) {
        return false;
    }

    const uint64_t actualBodyHash = ComputeFnv1a64(content.data(), recordHashLineStart);
    if (actualBodyHash != parsedRecordHash) {
        return false;
    }

    // Only accept exactly what our v1/v2 writers emit, including zero-valued hashes.
    // This also rejects duplicate keys and trailing bytes outside the checked body.
    if (parsed != expected || content.size() - recordHashLineStart != sizeof("record_hash=0000000000000000\n") - 1 ||
        content.back() != '\n' || content.compare(0, recordHashLineStart, SerializeStampBody(expected, parsedStamp)) != 0) {
        return false;
    }

    outStamp = parsedStamp;
    return true;
}

bool SaveCachedDataStamp(
    const std::wstring& cachePath,
    const StampFingerprint& fp,
    uint64_t stamp) {
    if (cachePath.empty()) {
        return false;
    }

    std::string payload = SerializeStampBody(fp, stamp);
    if (payload.empty()) {
        return false;
    }

    const uint64_t bodyHash = ComputeFnv1a64(payload.data(), payload.size());
    char tail[64];
    const int n = std::snprintf(
        tail,
        sizeof(tail),
        "record_hash=%016llx\n",
        static_cast<unsigned long long>(bodyHash));
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(tail)) {
        return false;
    }
    payload.append(tail, static_cast<size_t>(n));

    const std::wstring tmpPath = CacheTempPath(cachePath);
    HANDLE hFile = CreateFileW(
        tmpPath.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }

    const bool writeOk = WriteAllBytes(hFile, payload.data(), payload.size());
    const bool flushOk = writeOk && (FlushFileBuffers(hFile) != FALSE);
    CloseHandle(hFile);

    if (!flushOk) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }

    if (!MoveFileExW(
            tmpPath.c_str(),
            cachePath.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }

    return true;
}

} // namespace dtfl
