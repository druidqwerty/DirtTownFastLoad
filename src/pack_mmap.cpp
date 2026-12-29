#include "pack_mmap.h"

#include <cstring>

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

std::string NormalizePackPath(std::string_view raw) {
    size_t pos = 0;
    while (pos + 1 < raw.size() && raw[pos] == '.' && IsSlash(raw[pos + 1])) {
        pos += 2;
        while (pos < raw.size() && IsSlash(raw[pos])) {
            ++pos;
        }
    }

    std::string out;
    out.reserve(raw.size() - pos);
    bool prevSlash = false;
    for (size_t i = pos; i < raw.size(); ++i) {
        char c = raw[i];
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

bool NormalizedEquals(std::string_view raw, std::string_view targetNormalized) noexcept {
    size_t pos = 0;
    while (pos + 1 < raw.size() && raw[pos] == '.' && IsSlash(raw[pos + 1])) {
        pos += 2;
        while (pos < raw.size() && IsSlash(raw[pos])) {
            ++pos;
        }
    }

    size_t ti = 0;
    bool prevSlash = false;
    for (size_t i = pos; i < raw.size(); ++i) {
        char c = raw[i];
        char norm = 0;
        if (IsSlash(c)) {
            if (prevSlash) {
                continue;
            }
            norm = '/';
            prevSlash = true;
        } else {
            norm = AsciiLower(c);
            prevSlash = false;
        }

        if (ti >= targetNormalized.size() || targetNormalized[ti] != norm) {
            return false;
        }
        ++ti;
    }
    return ti == targetNormalized.size();
}

std::string WidePathToUtf8Fallback(const std::wstring& wide) {
    if (wide.empty()) {
        return {};
    }
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

} // namespace

void XorDecodeRange(uint8_t* dst, const uint8_t* src, uint64_t fileOffset, size_t len) noexcept {
    if (len == 0 || !dst || !src) {
        return;
    }

    const size_t startPhase = static_cast<size_t>((fileOffset - 4ull) & 31ull);

    if (len < 8) {
        for (size_t i = 0; i < len; ++i) {
            dst[i] = static_cast<uint8_t>(src[i] ^ kPackXorKey[(startPhase + i) & 31u]);
        }
        return;
    }

    uint8_t rotated[32];
    for (size_t k = 0; k < 32; ++k) {
        rotated[k] = kPackXorKey[(startPhase + k) & 31u];
    }

    uint64_t keyWords[4];
    std::memcpy(keyWords, rotated, sizeof(keyWords));

    size_t i = 0;
    size_t wordIdx = 0;
    const size_t alignedEnd = len & ~static_cast<size_t>(7);
    for (; i < alignedEnd; i += 8) {
        uint64_t chunk = 0;
        std::memcpy(&chunk, src + i, sizeof(chunk));
        chunk ^= keyWords[wordIdx];
        std::memcpy(dst + i, &chunk, sizeof(chunk));
        wordIdx = (wordIdx + 1u) & 3u;
    }

    for (; i < len; ++i) {
        dst[i] = static_cast<uint8_t>(src[i] ^ rotated[i & 31u]);
    }
}

PackMmap::~PackMmap() {
    Close();
}

bool PackMmap::Open(const std::wstring& packPathUtf16, std::string_view packPathUtf8) {
    Close();

    if (packPathUtf16.empty()) {
        return false;
    }

    HANDLE hFile = CreateFileW(
        packPathUtf16.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }

    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(hFile, &fileSize) || fileSize.QuadPart < 4) {
        CloseHandle(hFile);
        return false;
    }

    HANDLE hMap = CreateFileMappingW(hFile, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!hMap) {
        CloseHandle(hFile);
        return false;
    }

    void* view = MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, 0);
    if (!view) {
        CloseHandle(hMap);
        CloseHandle(hFile);
        return false;
    }

    fileHandle_ = hFile;
    mappingHandle_ = hMap;
    viewBase_ = static_cast<const uint8_t*>(view);
    fileSize_ = static_cast<uint64_t>(fileSize.QuadPart);

    if (!packPathUtf8.empty()) {
        normalizedPath_ = NormalizePackPath(packPathUtf8);
    } else {
        normalizedPath_ = NormalizePackPath(WidePathToUtf8Fallback(packPathUtf16));
    }

    return true;
}

void PackMmap::Close() noexcept {
    if (viewBase_) {
        UnmapViewOfFile(viewBase_);
        viewBase_ = nullptr;
    }
    if (mappingHandle_) {
        CloseHandle(mappingHandle_);
        mappingHandle_ = nullptr;
    }
    if (fileHandle_ != INVALID_HANDLE_VALUE) {
        CloseHandle(fileHandle_);
        fileHandle_ = INVALID_HANDLE_VALUE;
    }
    fileSize_ = 0;
    normalizedPath_.clear();
}

bool PackMmap::IsOpen() const noexcept {
    return viewBase_ != nullptr && fileSize_ >= 4;
}

bool PackMmap::MatchesPath(std::string_view requestedPath) const noexcept {
    if (!IsOpen() || requestedPath.empty()) {
        return false;
    }
    if (!normalizedPath_.empty() && NormalizedEquals(requestedPath, normalizedPath_)) {
        return true;
    }
    if (!NormalizedEquals(requestedPath, "data.pack")) return false;

    // A launcher can set the working directory to a different installation.
    // Resolve only the relative fallback; the game's normal absolute path
    // remains allocation-free and doesn't need a filesystem query.
    wchar_t full[2048]{};
    const DWORD n = GetFullPathNameW(L"data.pack", ARRAYSIZE(full), full, nullptr);
    if (!n || n >= ARRAYSIZE(full)) return false;
    char utf8[8192]{};
    const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, full, static_cast<int>(n),
                                          utf8, sizeof(utf8), nullptr, nullptr);
    return bytes > 0 && NormalizedEquals({utf8, static_cast<size_t>(bytes)}, normalizedPath_);
}

bool PackMmap::ReadDecrypted(uint64_t offset, void* dst, size_t len) const noexcept {
    if (!IsOpen() || offset < 4 || offset > fileSize_ || len > (fileSize_ - offset)) {
        return false;
    }
    if (len == 0) {
        return true;
    }
    if (!dst) {
        return false;
    }

    XorDecodeRange(
        static_cast<uint8_t*>(dst),
        viewBase_ + static_cast<size_t>(offset),
        offset,
        len);
    return true;
}

uint64_t PackMmap::FileSize() const noexcept {
    return fileSize_;
}

const uint8_t* PackMmap::BasePtr() const noexcept {
    return viewBase_;
}

} // namespace dtfl
