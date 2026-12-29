#include "pic_cache.h"
#include "preview_jpeg.h"
#include "content_digest.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <unordered_set>
#include <utility>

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

constexpr uint64_t kMaxSmallTomlBytes = 16ull * 1024ull * 1024ull;
constexpr char kIndexHeader[] = "# Dirt Town Fast Load picture cache index v2\n";
constexpr char kIndexTrailer[] = "# checksum = ";

struct ReadHandle {
    HANDLE file;
    explicit ReadHandle(const std::wstring& path) noexcept : file(CreateFileW(
        path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr)) {}
    ~ReadHandle() { if (file != INVALID_HANDLE_VALUE) CloseHandle(file); }
    ReadHandle(const ReadHandle&) = delete;
    ReadHandle& operator=(const ReadHandle&) = delete;

    bool Stat(BY_HANDLE_FILE_INFORMATION& info) const noexcept {
        return file != INVALID_HANDLE_VALUE && GetFileType(file) == FILE_TYPE_DISK &&
               GetFileInformationByHandle(file, &info) &&
               (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == 0;
    }
};

uint64_t FileBytes(const BY_HANDLE_FILE_INFORMATION& info) noexcept {
    return (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
}

inline char AsciiLower(char c) noexcept {
    if (c >= 'A' && c <= 'Z') {
        return static_cast<char>(c - 'A' + 'a');
    }
    return c;
}

inline bool IsHorizSpace(char c) noexcept {
    return c == ' ' || c == '\t';
}

inline bool IsSlash(char c) noexcept {
    return c == '/' || c == '\\';
}

std::string_view TrimHoriz(std::string_view s) noexcept {
    while (!s.empty() && IsHorizSpace(s.front())) {
        s.remove_prefix(1);
    }
    while (!s.empty() && IsHorizSpace(s.back())) {
        s.remove_suffix(1);
    }
    return s;
}

bool HasDotDotSegment(std::string_view p) noexcept {
    size_t i = 0;
    while (i < p.size()) {
        while (i < p.size() && IsSlash(p[i])) {
            ++i;
        }
        size_t start = i;
        while (i < p.size() && !IsSlash(p[i])) {
            ++i;
        }
        if (i - start == 2 && p[start] == '.' && p[start + 1] == '.') {
            return true;
        }
    }
    return false;
}

std::string NormalizeRelPath(std::string_view raw, bool toLower) {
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
            out.push_back(toLower ? AsciiLower(c) : c);
            prevSlash = false;
        }
    }
    return out;
}

std::wstring JoinPathW(const std::wstring& base, const std::wstring& rel) {
    if (base.empty()) {
        return rel;
    }
    std::wstring out = base;
    if (!out.empty() && out.back() != L'\\' && out.back() != L'/') {
        out.push_back(L'\\');
    }
    for (wchar_t ch : rel) {
        out.push_back(ch == L'/' ? L'\\' : ch);
    }
    return out;
}

std::wstring JoinPathAsciiW(const std::wstring& base, std::string_view relUtf8) {
    return JoinPathW(base, Utf8ToWide(relUtf8));
}

bool ValidItemId(std::string_view id) noexcept {
    return !id.empty() && id.size() <= 231 && id != "." && id != ".." &&
           id.find_first_of("/\\:*?\"<>|") == std::string_view::npos &&
           std::none_of(id.begin(), id.end(), [](unsigned char c) { return c < 32; });
}

bool RegularFileExistsW(const std::wstring& path) noexcept {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
        return false;
    }
    return (fad.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == 0;
}

bool ReadFileToString(const std::wstring& path, std::string& out, uint64_t maxBytes) {
    out.clear();
    const ReadHandle input(path);
    BY_HANDLE_FILE_INFORMATION info{};
    if (!input.Stat(info) || FileBytes(info) > maxBytes) return false;
    out.resize(static_cast<size_t>(FileBytes(info)));
    size_t offset = 0;
    while (offset < out.size()) {
        DWORD got = 0;
        const DWORD request = static_cast<DWORD>((std::min)(out.size() - offset, size_t{1} << 20));
        if (!ReadFile(input.file, out.data() + offset, request, &got, nullptr) || got == 0) {
            out.clear();
            return false;
        }
        offset += got;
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

void EnsureDirectoryRecursiveW(const std::wstring& dir) {
    if (dir.empty()) {
        return;
    }
    std::wstring path = dir;
    for (wchar_t& ch : path) {
        if (ch == L'/') {
            ch = L'\\';
        }
    }
    while (path.size() > 3 && path.back() == L'\\') {
        path.pop_back();
    }

    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return;
    }

    size_t startIdx = 0;
    if (path.size() >= 3 && path[1] == L':' && path[2] == L'\\') {
        startIdx = 3;
    } else if (path.size() >= 2 && path[0] == L'\\' && path[1] == L'\\') {
        const size_t shareSep = path.find(L'\\', 2);
        if (shareSep != std::wstring::npos) {
            const size_t nextSep = path.find(L'\\', shareSep + 1);
            startIdx = (nextSep == std::wstring::npos) ? path.size() : (nextSep + 1);
        }
    }

    for (size_t pos = startIdx; pos < path.size(); ++pos) {
        if (path[pos] == L'\\') {
            std::wstring sub = path.substr(0, pos);
            CreateDirectoryW(sub.c_str(), nullptr);
        }
    }
    CreateDirectoryW(path.c_str(), nullptr);
}

int ScanBracketDelta(std::string_view text) noexcept {
    int delta = 0;
    bool inDouble = false;
    bool inSingle = false;
    bool escaped = false;

    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (inDouble) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                inDouble = false;
            }
            continue;
        }
        if (inSingle) {
            if (c == '\'') {
                inSingle = false;
            }
            continue;
        }
        if (c == '#') {
            break;
        }
        if (c == '"') {
            inDouble = true;
        } else if (c == '\'') {
            inSingle = true;
        } else if (c == '[') {
            ++delta;
        } else if (c == ']') {
            --delta;
        }
    }
    return delta;
}

bool ParseTomlSectionHeader(
    std::string_view trimmedLine,
    std::string_view& outName,
    bool& outIsArrayTable) noexcept {
    if (trimmedLine.size() < 3 || trimmedLine.front() != '[') {
        return false;
    }

    if (trimmedLine.size() >= 4 && trimmedLine[1] == '[') {
        const size_t closePos = trimmedLine.find("]]", 2);
        if (closePos == std::string_view::npos) {
            return false;
        }
        const std::string_view trailing = TrimHoriz(trimmedLine.substr(closePos + 2));
        if (!trailing.empty() && trailing.front() != '#') {
            return false;
        }
        outName = TrimHoriz(trimmedLine.substr(2, closePos - 2));
        outIsArrayTable = true;
        return !outName.empty();
    }

    const size_t closePos = trimmedLine.find(']', 1);
    if (closePos == std::string_view::npos) {
        return false;
    }
    const std::string_view trailing = TrimHoriz(trimmedLine.substr(closePos + 1));
    if (!trailing.empty() && trailing.front() != '#') {
        return false;
    }
    outName = TrimHoriz(trimmedLine.substr(1, closePos - 1));
    outIsArrayTable = false;
    return !outName.empty();
}

bool ParseTomlQuotedValue(std::string_view val, std::string& out) {
    out.clear();
    val = TrimHoriz(val);
    if (val.size() < 2) {
        return false;
    }

    if (val.front() == '"') {
        bool escaped = false;
        for (size_t i = 1; i < val.size(); ++i) {
            const char c = val[i];
            if (escaped) {
                switch (c) {
                    case '\\': out.push_back('\\'); break;
                    case '"':  out.push_back('"');  break;
                    case '/':  out.push_back('/');  break;
                    case 'n':  out.push_back('\n'); break;
                    case 'r':  out.push_back('\r'); break;
                    case 't':  out.push_back('\t'); break;
                    default:   out.push_back(c);    break;
                }
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                return true;
            } else {
                out.push_back(c);
            }
        }
        out.clear();
        return false;
    }

    if (val.front() == '\'') {
        const size_t end = val.find('\'', 1);
        if (end == std::string_view::npos) {
            return false;
        }
        out.assign(val.data() + 1, end - 1);
        return true;
    }

    return false;
}

bool ParseTomlKeyValue(
    std::string_view trimmedLine,
    std::string_view& outKey,
    std::string_view& outVal) noexcept {
    if (trimmedLine.empty() || trimmedLine.front() == '#' || trimmedLine.front() == '[') {
        return false;
    }
    const size_t eq = trimmedLine.find('=');
    if (eq == std::string_view::npos) {
        return false;
    }
    outKey = TrimHoriz(trimmedLine.substr(0, eq));
    outVal = TrimHoriz(trimmedLine.substr(eq + 1));
    return !outKey.empty();
}

std::string EscapeTomlString(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (char c : s) {
        switch (c) {
            case '\\': out.append("\\\\"); break;
            case '"':  out.append("\\\""); break;
            case '\n': out.append("\\n");  break;
            case '\r': out.append("\\r");  break;
            case '\t': out.append("\\t");  break;
            default:   out.push_back(c);   break;
        }
    }
    return out;
}

bool ParseHexU64Strict(std::string_view text, uint64_t& out) noexcept {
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

bool HasVisualExtension(std::string_view s) noexcept {
    const size_t dot = s.rfind('.');
    if (dot == std::string_view::npos || dot + 1 >= s.size()) {
        return false;
    }
    const size_t extLen = s.size() - dot;
    if (extLen > 12) {
        return false;
    }
    char lowerExt[16]{};
    for (size_t i = 0; i < extLen; ++i) {
        lowerExt[i] = AsciiLower(s[dot + i]);
    }
    const std::string_view ext(lowerExt, extLen);
    return ext == ".mesh" ||
           ext == ".coarse" ||
           ext == ".toml" ||
           ext == ".png" ||
           ext == ".jpg" ||
           ext == ".jpeg" ||
           ext == ".skin" ||
           ext == ".dds";
}

bool EndsWithTomlCaseInsensitive(std::string_view s) noexcept {
    if (s.size() < 5) {
        return false;
    }
    const size_t off = s.size() - 5;
    return s[off] == '.' &&
           AsciiLower(s[off + 1]) == 't' &&
           AsciiLower(s[off + 2]) == 'o' &&
           AsciiLower(s[off + 3]) == 'm' &&
           AsciiLower(s[off + 4]) == 'l';
}

void ExtractTomlStringLiterals(std::string_view tomlText, std::vector<std::string>& outStrings) {
    size_t pos = 0;
    while (pos < tomlText.size()) {
        size_t lineEnd = tomlText.find('\n', pos);
        if (lineEnd == std::string_view::npos) {
            lineEnd = tomlText.size();
        }
        const std::string_view line = tomlText.substr(pos, lineEnd - pos);
        pos = (lineEnd < tomlText.size()) ? (lineEnd + 1) : tomlText.size();

        for (size_t i = 0; i < line.size(); ) {
            const char c = line[i];
            if (c == '#') {
                break;
            }
            if (c == '"') {
                std::string lit;
                bool escaped = false;
                bool closed = false;
                ++i;
                while (i < line.size()) {
                    const char ch = line[i++];
                    if (escaped) {
                        switch (ch) {
                            case '\\': lit.push_back('\\'); break;
                            case '"':  lit.push_back('"');  break;
                            case '/':  lit.push_back('/');  break;
                            case 'n':  lit.push_back('\n'); break;
                            case 'r':  lit.push_back('\r'); break;
                            case 't':  lit.push_back('\t'); break;
                            default:   lit.push_back(ch);   break;
                        }
                        escaped = false;
                    } else if (ch == '\\') {
                        escaped = true;
                    } else if (ch == '"') {
                        closed = true;
                        break;
                    } else {
                        lit.push_back(ch);
                    }
                }
                if (closed && !lit.empty()) {
                    outStrings.push_back(std::move(lit));
                }
            } else if (c == '\'') {
                const size_t close = line.find('\'', i + 1);
                if (close == std::string_view::npos) {
                    break;
                }
                if (close > i + 1) {
                    outStrings.emplace_back(line.substr(i + 1, close - (i + 1)));
                }
                i = close + 1;
            } else {
                ++i;
            }
        }
    }
}

std::string ParentDirOfNormalizedRel(std::string_view relPath) {
    const size_t slash = relPath.rfind('/');
    if (slash == std::string_view::npos) {
        return {};
    }
    return std::string(relPath.substr(0, slash));
}

struct FileDigest {
    uint64_t bytes = 0;
    uint64_t hash = 0;
    uint64_t fileId = 0;
    DWORD volume = 0;
    LONGLONG changeTime = 0;
};

using Manifest = std::unordered_map<std::string, std::string>;

// Per-pass only: never share a path cache across launches or mod refreshes.
// Store digests, not meshes. Reopen and compare the identity and change time;
// a timestamp restored by a pack updater is not proof that a file is unchanged.
struct VisualScan {
    PicScanStats stats{};
    std::unordered_map<std::wstring, FileDigest> files;
    std::vector<uint8_t> scratch;
    std::wstring manifestDir;
    Manifest manifest;

    bool Resolve(const std::wstring& modDir, std::string_view itemId, std::string& outRelFile);
    bool Compute(const std::wstring& modDir, std::string_view itemId, uint64_t& hash,
                 std::string* diagOut = nullptr);

    bool Digest(const std::wstring& path, FileDigest& result) {
        const ReadHandle file(path);
        BY_HANDLE_FILE_INFORMATION info{};
        if (!file.Stat(info)) return false;
        result.bytes = FileBytes(info);
        result.volume = info.dwVolumeSerialNumber;
        result.fileId = (static_cast<uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
        FILE_BASIC_INFO basic{};
        const bool canReuse = result.fileId && GetFileInformationByHandleEx(
            file.file, FileBasicInfo, &basic, sizeof(basic)) && basic.ChangeTime.QuadPart != 0;
        if (canReuse) {
            result.changeTime = basic.ChangeTime.QuadPart;
            const auto it = files.find(path);
            if (it != files.end()) {
                const auto& old = it->second;
                if (old.volume == result.volume && old.fileId == result.fileId &&
                    old.changeTime == result.changeTime && old.bytes == result.bytes) {
                    result.hash = old.hash;
                    ++stats.shared_hits;
                    stats.bytes_saved += result.bytes;
                    return true;
                }
            }
        }
        if (scratch.empty()) scratch.resize(256 * 1024);
        uint64_t remaining = result.bytes;
        ContentDigest digest;
        while (remaining) {
            DWORD got = 0;
            const auto chunk = static_cast<DWORD>((std::min)(remaining, static_cast<uint64_t>(scratch.size())));
            if (!ReadFile(file.file, scratch.data(), chunk, &got, nullptr) || !got) return false;
            digest.Update(scratch.data(), got);
            remaining -= got;
        }
        result.hash = digest.Finish();
        ++stats.files_hashed;
        stats.bytes_hashed += result.bytes;
        if (canReuse && files.size() < 16384 && path.size() <= 1024) files[path] = result;
        return true;
    }
};

void HashTaggedField(uint64_t& hash, std::string_view value) noexcept {
    const uint64_t len = static_cast<uint64_t>(value.size());
    hash = ComputeFnv1a64(&len, sizeof(len), hash);
    if (!value.empty()) {
        hash = ComputeFnv1a64(value.data(), value.size(), hash);
    }
    const uint8_t sep = 0xFFu;
    hash = ComputeFnv1a64(&sep, 1, hash);
}

} // namespace

uint64_t ComputeFnv1a64(const void* data, size_t len, uint64_t seed) noexcept {
    uint64_t h = seed;
    if (!data || len == 0) {
        return h;
    }
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len; ++i) {
        h ^= static_cast<uint64_t>(p[i]);
        h *= 1099511628211ull;
    }
    return h;
}

std::wstring Utf8ToWide(std::string_view utf8) {
    if (utf8.empty() || utf8.size() > static_cast<size_t>(std::numeric_limits<int>::max())) {
        return {};
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

std::string WideToUtf8(std::wstring_view wide) {
    if (wide.empty() || wide.size() > static_cast<size_t>(std::numeric_limits<int>::max())) {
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

bool PatchPictureTomlTicks(std::string_view inputToml, uint32_t newTicks, std::string& outToml) {
    outToml.clear();
    outToml.reserve(inputToml.size() + 16);

    bool replaced = false;
    const std::string ticksStr = std::to_string(newTicks);

    size_t pos = 0;
    bool firstLine = true;
    while (pos < inputToml.size()) {
        const size_t lineStart = pos;
        const size_t lf = inputToml.find('\n', pos);
        size_t contentEnd = 0;
        size_t nextPos = 0;
        if (lf == std::string_view::npos) {
            contentEnd = inputToml.size();
            nextPos = inputToml.size();
        } else {
            contentEnd = (lf > lineStart && inputToml[lf - 1] == '\r') ? (lf - 1) : lf;
            nextPos = lf + 1;
        }

        const std::string_view line = inputToml.substr(lineStart, contentEnd - lineStart);
        const std::string_view eol = inputToml.substr(contentEnd, nextPos - contentEnd);
        pos = nextPos;

        size_t scan = 0;
        if (firstLine && line.size() >= 3 &&
            static_cast<unsigned char>(line[0]) == 0xEF &&
            static_cast<unsigned char>(line[1]) == 0xBB &&
            static_cast<unsigned char>(line[2]) == 0xBF) {
            scan = 3;
        }
        firstLine = false;

        while (scan < line.size() && IsHorizSpace(line[scan])) {
            ++scan;
        }

        bool matchedThisLine = false;
        if (scan + 5 <= line.size() && line.compare(scan, 5, "ticks") == 0) {
            size_t p = scan + 5;
            while (p < line.size() && IsHorizSpace(line[p])) {
                ++p;
            }
            if (p < line.size() && line[p] == '=') {
                ++p;
                while (p < line.size() && IsHorizSpace(line[p])) {
                    ++p;
                }
                const size_t digitsStart = p;
                while (p < line.size() && line[p] >= '0' && line[p] <= '9') {
                    ++p;
                }
                const size_t digitsEnd = p;
                if (digitsEnd > digitsStart) {
                    size_t after = digitsEnd;
                    while (after < line.size() && IsHorizSpace(line[after])) {
                        ++after;
                    }
                    if (after == line.size() || line[after] == '#') {
                        outToml.append(line.substr(0, digitsStart));
                        outToml.append(ticksStr);
                        outToml.append(line.substr(digitsEnd));
                        outToml.append(eol);
                        replaced = true;
                        matchedThisLine = true;
                    }
                }
            }
        }

        if (!matchedThisLine) {
            outToml.append(line);
            outToml.append(eol);
        }
    }

    return replaced;
}

bool StripAvatarTomlForPicture(std::string_view inputToml, std::string& outToml) {
    outToml.clear();
    outToml.reserve(inputToml.size());

    std::string currentSection;
    bool skippingOutfitSection = false;
    bool skippingMultilineArray = false;
    int arrayBracketDepth = 0;
    bool strippedAny = false;

    size_t pos = 0;
    bool firstLine = true;
    while (pos < inputToml.size()) {
        const size_t lineStart = pos;
        const size_t lf = inputToml.find('\n', pos);
        size_t contentEnd = 0;
        size_t nextPos = 0;
        if (lf == std::string_view::npos) {
            contentEnd = inputToml.size();
            nextPos = inputToml.size();
        } else {
            contentEnd = (lf > lineStart && inputToml[lf - 1] == '\r') ? (lf - 1) : lf;
            nextPos = lf + 1;
        }

        const std::string_view line = inputToml.substr(lineStart, contentEnd - lineStart);
        const std::string_view eol = inputToml.substr(contentEnd, nextPos - contentEnd);
        pos = nextPos;

        std::string_view workLine = line;
        std::string_view bomPrefix;
        if (firstLine && workLine.size() >= 3 &&
            static_cast<unsigned char>(workLine[0]) == 0xEF &&
            static_cast<unsigned char>(workLine[1]) == 0xBB &&
            static_cast<unsigned char>(workLine[2]) == 0xBF) {
            bomPrefix = workLine.substr(0, 3);
            workLine.remove_prefix(3);
        }
        firstLine = false;

        if (skippingMultilineArray) {
            arrayBracketDepth += ScanBracketDelta(workLine);
            if (arrayBracketDepth <= 0) {
                skippingMultilineArray = false;
                arrayBracketDepth = 0;
            }
            continue;
        }

        const std::string_view trimmed = TrimHoriz(workLine);

        std::string_view sectionName;
        bool isArrayTable = false;
        if (ParseTomlSectionHeader(trimmed, sectionName, isArrayTable)) {
            currentSection.assign(sectionName.data(), sectionName.size());
            if (isArrayTable && sectionName == "figure.outfit") {
                skippingOutfitSection = true;
                strippedAny = true;
                continue;
            }
            skippingOutfitSection = false;
            outToml.append(line);
            outToml.append(eol);
            continue;
        }

        if (skippingOutfitSection) {
            continue;
        }

        if (currentSection == "figure") {
            std::string_view key;
            std::string_view val;
            if (ParseTomlKeyValue(trimmed, key, val) &&
                (key == "garments" || key == "winter_garments")) {
                size_t indentLen = 0;
                while (indentLen < workLine.size() && IsHorizSpace(workLine[indentLen])) {
                    ++indentLen;
                }
                const int depth = ScanBracketDelta(val);
                if (depth > 0) {
                    skippingMultilineArray = true;
                    arrayBracketDepth = depth;
                }
                outToml.append(bomPrefix);
                outToml.append(workLine.substr(0, indentLen));
                outToml.append(key);
                outToml.append(" = []");
                outToml.append(eol);
                strippedAny = true;
                continue;
            }
        }

        outToml.append(line);
        outToml.append(eol);
    }

    return strippedAny;
}

namespace {

bool ReadManifest(const std::wstring& modDir, Manifest& entries) {
    std::string tomlText;
    if (!ReadFileToString(JoinPathAsciiW(modDir, "mod.toml"), tomlText, kMaxSmallTomlBytes)) {
        return false;
    }
    bool inItemSection = false;
    std::string curId, curFile;
    auto flushCurrentItem = [&]() {
        if (!inItemSection || !ValidItemId(curId)) return;
        // No guessing when two items claim the same id.
        const auto inserted = entries.emplace(curId, curFile);
        if (!inserted.second) inserted.first->second.clear();
    };

    size_t pos = 0;
    bool firstLine = true;
    while (pos < tomlText.size()) {
        size_t lf = tomlText.find('\n', pos);
        if (lf == std::string::npos) {
            lf = tomlText.size();
        }
        std::string_view line(tomlText.data() + pos, lf - pos);
        pos = (lf < tomlText.size()) ? (lf + 1) : tomlText.size();

        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (firstLine && line.size() >= 3 &&
            static_cast<unsigned char>(line[0]) == 0xEF &&
            static_cast<unsigned char>(line[1]) == 0xBB &&
            static_cast<unsigned char>(line[2]) == 0xBF) {
            line.remove_prefix(3);
        }
        firstLine = false;

        const std::string_view trimmed = TrimHoriz(line);
        if (trimmed.empty() || trimmed.front() == '#') {
            continue;
        }

        std::string_view sectionName;
        bool isArrayTable = false;
        if (ParseTomlSectionHeader(trimmed, sectionName, isArrayTable)) {
            flushCurrentItem();
            if (entries.size() > 16384) return false;
            inItemSection = (isArrayTable && sectionName == "item");
            curId.clear();
            curFile.clear();
            continue;
        }

        if (!inItemSection) {
            continue;
        }

        std::string_view key;
        std::string_view val;
        if (ParseTomlKeyValue(trimmed, key, val)) {
            if (key == "id") {
                ParseTomlQuotedValue(val, curId);
            } else if (key == "file") {
                ParseTomlQuotedValue(val, curFile);
            }
        }
    }
    flushCurrentItem();
    return entries.size() <= 16384;
}

bool VisualScan::Resolve(const std::wstring& modDir, std::string_view itemId, std::string& outRelFile) {
    outRelFile.clear();
    if (modDir.empty() || !ValidItemId(itemId)) return false;
    if (manifestDir != modDir) {
        manifestDir = modDir;
        manifest.clear();
        ++stats.manifests;
        if (!ReadManifest(modDir, manifest)) manifest.clear();
    }
    const auto it = manifest.find(std::string(itemId));
    if (it == manifest.end() || it->second.empty()) return false;
    outRelFile = it->second;
    return true;
}

bool VisualScan::Compute(
    const std::wstring& modDir,
    std::string_view itemId,
    uint64_t& outVisualHash,
    std::string* diagOut) {
    outVisualHash = 0;
    if (modDir.empty() || itemId.empty()) {
        if (diagOut) {
            *diagOut = "empty modDir or itemId";
        }
        return false;
    }

    std::string relFileRaw;
    if (!Resolve(modDir, itemId, relFileRaw)) {
        if (diagOut) {
            *diagOut = "item not found in mod.toml";
        }
        return false;
    }

    if (relFileRaw.empty() || relFileRaw.size() > 4096 ||
        relFileRaw.find('\0') != std::string::npos || relFileRaw.find(':') != std::string::npos ||
        IsSlash(relFileRaw.front()) ||
        HasDotDotSegment(relFileRaw)) {
        if (diagOut) {
            *diagOut = "invalid relative item file path";
        }
        return false;
    }

    const std::string normRootRel = NormalizeRelPath(relFileRaw, true);
    const std::string exactRootRel = NormalizeRelPath(relFileRaw, false);
    const std::wstring rootFilePath = JoinPathAsciiW(modDir, exactRootRel);

    std::string rootTomlBytes;
    if (!ReadFileToString(rootFilePath, rootTomlBytes, kMaxSmallTomlBytes)) {
        if (diagOut) {
            *diagOut = "failed to read item toml file";
        }
        return false;
    }

    struct PendingToml {
        std::string relPath;
        std::string contents;
    };

    struct Dependency {
        std::wstring path;
        FileDigest digest{};
    };
    std::unordered_map<std::string, Dependency> discoveredDeps;
    std::unordered_set<std::string> scannedTomls;
    std::vector<PendingToml> queue;

    scannedTomls.insert(normRootRel);
    size_t tomlBytes = rootTomlBytes.size();
    queue.push_back(PendingToml{exactRootRel, std::move(rootTomlBytes)});

    for (size_t qi = 0; qi < queue.size(); ++qi) {
        const std::string curParent = ParentDirOfNormalizedRel(queue[qi].relPath);

        std::vector<std::string> literals;
        ExtractTomlStringLiterals(queue[qi].contents, literals);

        for (const std::string& rawLit : literals) {
            if (!HasVisualExtension(rawLit)) continue;
            // Missing/unsafe visual dependencies can't establish equivalence.
            // Do not silently hash a partial graph, even when two revisions
            // refer to the same absent path.
            if (rawLit.size() > 4096 || rawLit.find(':') != std::string::npos ||
                rawLit.find('\0') != std::string::npos || IsSlash(rawLit.front()) ||
                HasDotDotSegment(rawLit)) return false;
            const std::string cleanLit = NormalizeRelPath(rawLit, false);
            if (cleanLit.empty() || HasDotDotSegment(cleanLit)) return false;

            std::string chosenRel;
            std::wstring chosenFull;

            if (!curParent.empty()) {
                const std::string candRel = curParent + "/" + cleanLit;
                const std::wstring candFull = JoinPathAsciiW(modDir, candRel);
                if (RegularFileExistsW(candFull)) {
                    chosenRel = candRel;
                    chosenFull = candFull;
                }
            }
            if (chosenFull.empty()) {
                const std::wstring candFull = JoinPathAsciiW(modDir, cleanLit);
                if (RegularFileExistsW(candFull)) {
                    chosenRel = cleanLit;
                    chosenFull = candFull;
                }
            }

            if (chosenFull.empty()) {
                if (diagOut) *diagOut = "unresolved visual dependency: " + cleanLit;
                return false;
            }

            const std::string normChosen = NormalizeRelPath(chosenRel, true);
            if (normChosen != normRootRel && discoveredDeps.find(normChosen) == discoveredDeps.end()) {
                discoveredDeps.emplace(normChosen, Dependency{std::move(chosenFull)});
            }

            // A partial graph cannot prove reuse. Bound the whole traversal,
            // not its depth: a mesh can sit behind several material tables.
            if (discoveredDeps.size() > 4096) return false;
            if (EndsWithTomlCaseInsensitive(normChosen) && scannedTomls.insert(normChosen).second) {
                std::string nestedBytes;
                if (queue.size() >= 256 ||
                    !ReadFileToString(discoveredDeps.at(normChosen).path, nestedBytes, kMaxSmallTomlBytes - tomlBytes)) {
                    return false;
                }
                // Hash exactly the nested TOML that supplied its own dependencies.
                auto& digest = discoveredDeps.at(normChosen).digest;
                digest.bytes = nestedBytes.size();
                digest.hash = ComputeFnv1a64(nestedBytes.data(), nestedBytes.size());
                tomlBytes += nestedBytes.size();
                queue.push_back(PendingToml{chosenRel, std::move(nestedBytes)});
            }
        }
    }

    uint64_t hash = 14695981039346656037ull;
    HashTaggedField(hash, "DTFL_ITEM_VISUAL_V2");
    HashTaggedField(hash, itemId);
    HashTaggedField(hash, normRootRel);
    HashTaggedField(hash, queue.front().contents);

    std::vector<std::string> sortedKeys;
    sortedKeys.reserve(discoveredDeps.size());
    for (const auto& kv : discoveredDeps) {
        sortedKeys.push_back(kv.first);
    }
    std::sort(sortedKeys.begin(), sortedKeys.end());

    for (const std::string& depKey : sortedKeys) {
        auto& dep = discoveredDeps.at(depKey);
        if (!EndsWithTomlCaseInsensitive(depKey) && !Digest(dep.path, dep.digest)) {
            if (diagOut) *diagOut = "failed to read visual dependency: " + depKey;
            return false;
        }
        HashTaggedField(hash, depKey);
        hash = ComputeFnv1a64(&dep.digest.bytes, sizeof(dep.digest.bytes), hash);
        hash = ComputeFnv1a64(&dep.digest.hash, sizeof(dep.digest.hash), hash);
    }

    outVisualHash = hash;
    return true;
}

} // namespace

bool ResolveModItemFileFromModToml(const std::wstring& modDir, std::string_view itemId,
                                  std::string& outRelFile) {
    return VisualScan{}.Resolve(modDir, itemId, outRelFile);
}

bool ComputeItemVisualHash(const std::wstring& modDir, std::string_view itemId,
                           uint64_t& hash, std::string* diagOut) {
    return VisualScan{}.Compute(modDir, itemId, hash, diagOut);
}

bool IsValidJpegFile(const std::wstring& path, uint64_t* digest) {
    std::string bytes;
    if (path.empty() || !ReadFileToString(path, bytes, 2 * 1024 * 1024) || !HasPreviewJpegStructure(bytes)) {
        return false;
    }
    if (digest) {
        ContentDigest hash;
        hash.Update(bytes.data(), bytes.size());
        *digest = hash.Finish();
    }
    return true;
}

std::string FormatModPictureFilename(std::string_view itemId, uint64_t modHash) {
    char suffix[32];
    std::snprintf(
        suffix,
        sizeof(suffix),
        "-%016llx-p1.jpg",
        static_cast<unsigned long long>(modHash));
    std::string out;
    out.reserve(itemId.size() + 24);
    out.append(itemId.data(), itemId.size());
    out.append(suffix);
    return out;
}

// ============================================================================
// PicIndex
// ============================================================================

std::string PicIndex::MakeLookupKey(std::string_view itemId, uint64_t visualHash) {
    char hexBuf[24];
    std::snprintf(hexBuf, sizeof(hexBuf), "%016llx", static_cast<unsigned long long>(visualHash));
    std::string key;
    key.reserve(itemId.size() + 17);
    key.append(itemId.data(), itemId.size());
    key.push_back('\0');
    key.append(hexBuf, 16);
    return key;
}

std::string PicIndex::MakeItemFileKey(std::string_view itemId, std::string_view cachedFilename) {
    std::string key;
    key.reserve(itemId.size() + 1 + cachedFilename.size());
    key.append(itemId.data(), itemId.size());
    key.push_back('\0');
    for (char c : cachedFilename) {
        key.push_back(AsciiLower(c));
    }
    return key;
}

bool PicIndex::Load(const std::wstring& indexPath) {
    entries_.clear();
    lookup_.clear();
    fileRefs_.clear();
    knownItems_.clear();

    std::string content;
    if (!ReadFileToString(indexPath, content, kMaxSmallTomlBytes)) {
        return false;
    }

    // V1 didn't bind the JPEG or fingerprint dependencies independently. Keep
    // the pictures themselves, but never guess their V2 keys from stale rows.
    constexpr size_t trailerBytes = sizeof(kIndexTrailer) - 1 + 16 + 1;
    if (content.size() < sizeof(kIndexHeader) - 1 + trailerBytes || content.back() != '\n' ||
        content.compare(0, sizeof(kIndexHeader) - 1, kIndexHeader) != 0) return false;
    const size_t bodyBytes = content.size() - trailerBytes;
    uint64_t check = 0;
    if (content.compare(bodyBytes, sizeof(kIndexTrailer) - 1, kIndexTrailer) != 0 ||
        !ParseHexU64Strict(std::string_view(content).substr(content.size() - 17, 16), check) ||
        ComputeFnv1a64(content.data(), bodyBytes) != check) return false;
    content.resize(bodyBytes);

    bool inPic = false;
    std::string curItem;
    uint64_t curHash = 0;
    bool hasHash = false, hasJpegHash = false;
    uint64_t jpegHash = 0;
    std::string curFile;

    auto commitEntry = [&]() {
        if (inPic && !curItem.empty() && hasHash && hasJpegHash && !curFile.empty()) {
            Upsert(curItem, curHash, curFile, jpegHash);
        }
        hasJpegHash = false;
        curItem.clear();
        curHash = 0;
        hasHash = false;
        curFile.clear();
    };

    size_t pos = 0;
    bool firstLine = true;
    while (pos < content.size()) {
        size_t lf = content.find('\n', pos);
        if (lf == std::string::npos) {
            lf = content.size();
        }
        std::string_view line(content.data() + pos, lf - pos);
        pos = (lf < content.size()) ? (lf + 1) : content.size();

        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (firstLine && line.size() >= 3 &&
            static_cast<unsigned char>(line[0]) == 0xEF &&
            static_cast<unsigned char>(line[1]) == 0xBB &&
            static_cast<unsigned char>(line[2]) == 0xBF) {
            line.remove_prefix(3);
        }
        firstLine = false;

        const std::string_view trimmed = TrimHoriz(line);
        if (trimmed.empty() || trimmed.front() == '#') {
            continue;
        }

        std::string_view sectionName;
        bool isArrayTable = false;
        if (ParseTomlSectionHeader(trimmed, sectionName, isArrayTable)) {
            commitEntry();
            inPic = (isArrayTable && sectionName == "pic");
            continue;
        }

        if (!inPic) {
            continue;
        }

        std::string_view key;
        std::string_view val;
        if (ParseTomlKeyValue(trimmed, key, val)) {
            if (key == "item") {
                ParseTomlQuotedValue(val, curItem);
            } else if (key == "hash") {
                std::string hexStr;
                if (ParseTomlQuotedValue(val, hexStr)) {
                    hasHash = ParseHexU64Strict(hexStr, curHash);
                } else {
                    hasHash = ParseHexU64Strict(val, curHash);
                }
            } else if (key == "jpeg") {
                std::string hex;
                hasJpegHash = ParseTomlQuotedValue(val, hex) && hex.size() == 16 && ParseHexU64Strict(hex, jpegHash);
            } else if (key == "file") {
                ParseTomlQuotedValue(val, curFile);
            }
        }
    }

    commitEntry();
    return true;
}

bool PicIndex::SaveAtomic(const std::wstring& indexPath) const {
    if (indexPath.empty()) {
        return false;
    }

    const size_t lastSep = indexPath.find_last_of(L"\\/");
    if (lastSep != std::wstring::npos) {
        EnsureDirectoryRecursiveW(indexPath.substr(0, lastSep));
    }

    std::string payload = kIndexHeader;
    payload.reserve(96 + entries_.size() * 160);

    char hexBuf[24];
    for (const PicIndexEntry& e : entries_) {
        std::snprintf(hexBuf, sizeof(hexBuf), "%016llx", static_cast<unsigned long long>(e.visual_hash));
        payload.append("\n[[pic]]\n");
        payload.append("item = \"");
        payload.append(EscapeTomlString(e.item_id));
        payload.append("\"\nhash = \"");
        payload.append(hexBuf, 16);
        std::snprintf(hexBuf, sizeof(hexBuf), "%016llx", static_cast<unsigned long long>(e.jpeg_hash));
        payload.append("\"\njpeg = \"");
        payload.append(hexBuf, 16);
        payload.append("\"\nfile = \"");
        payload.append(EscapeTomlString(e.cached_filename));
        payload.append("\"\n");
    }

    std::snprintf(hexBuf, sizeof(hexBuf), "%016llx", static_cast<unsigned long long>(
        ComputeFnv1a64(payload.data(), payload.size())));
    payload.append(kIndexTrailer).append(hexBuf, 16).push_back('\n');
    if (payload.size() > kMaxSmallTomlBytes) return false;
    const std::wstring tmpPath = CacheTempPath(indexPath);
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
            indexPath.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }

    return true;
}

const PicIndexEntry* PicIndex::Find(std::string_view itemId, uint64_t visualHash) const {
    const auto it = lookup_.find(MakeLookupKey(itemId, visualHash));
    if (it == lookup_.end()) {
        return nullptr;
    }
    return &entries_[it->second];
}

bool PicIndex::HasFilename(std::string_view itemId, std::string_view cachedFilename) const {
    if (itemId.empty() || cachedFilename.empty()) {
        return false;
    }
    return fileRefs_.count(MakeItemFileKey(itemId, cachedFilename)) != 0;
}

bool PicIndex::HasItem(const std::string& itemId) const {
    return knownItems_.count(itemId) != 0;
}

bool PicIndex::Upsert(
    std::string_view itemId,
    uint64_t visualHash,
    std::string_view cachedFilename,
    uint64_t jpegHash) {
    uint64_t fileHash = 0;
    if (!ValidItemId(itemId) || cachedFilename.size() != itemId.size() + 24 ||
        !ParseHexU64Strict(cachedFilename.substr(itemId.size() + 1, 16), fileHash) ||
        cachedFilename != FormatModPictureFilename(itemId, fileHash)) {
        return false;
    }
    std::string key = MakeLookupKey(itemId, visualHash);
    const auto it = lookup_.find(key);
    if (it != lookup_.end()) {
        PicIndexEntry& entry = entries_[it->second];
        if (entry.cached_filename == cachedFilename) {
            if (entry.jpeg_hash == jpegHash) return false;
            entry.jpeg_hash = jpegHash;
            return true;
        }
        const auto oldFileKey = MakeItemFileKey(itemId, entry.cached_filename);
        ++fileRefs_[MakeItemFileKey(itemId, cachedFilename)];
        auto old = fileRefs_.find(oldFileKey);
        if (--old->second == 0) fileRefs_.erase(old);
        entry.cached_filename.assign(cachedFilename);
        entry.jpeg_hash = jpegHash;
        return true;
    }
    const size_t idx = entries_.size();
    entries_.push_back(PicIndexEntry{
        std::string(itemId.data(), itemId.size()),
        visualHash,
        std::string(cachedFilename.data(), cachedFilename.size()), jpegHash});
    lookup_.emplace(std::move(key), idx);
    ++fileRefs_[MakeItemFileKey(itemId, cachedFilename)];
    knownItems_.insert(entries_.back().item_id);
    return true;
}

size_t PicIndex::Size() const noexcept {
    return entries_.size();
}

// ============================================================================
// Prepass & Post-Render Update
// ============================================================================

namespace {

bool ConfirmedMissing(const std::wstring& path) {
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return false;
    const DWORD code = GetLastError();
    return code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND;
}

bool PublishPicture(const std::wstring& source, const std::wstring& target, uint64_t expected) {
    // Stage even hard links: validate exactly the file to be published, then
    // rename without replacement. A concurrent writer always keeps its target.
    const auto temp = CacheTempPath(target);
    if (!CreateHardLinkW(temp.c_str(), source.c_str(), nullptr)) {
        uint64_t sourceHash = 0;
        if (!IsValidJpegFile(source, &sourceHash) || sourceHash != expected ||
            !CopyFileW(source.c_str(), temp.c_str(), TRUE)) return false;
    }
    struct Cleanup {
        const std::wstring& path;
        bool active = true;
        ~Cleanup() { if (active) DeleteFileW(path.c_str()); }
    } cleanup{temp};
    uint64_t stagedHash = 0;
    if (!IsValidJpegFile(temp, &stagedHash) || stagedHash != expected ||
        !ConfirmedMissing(target + L".try") || !MoveFileW(temp.c_str(), target.c_str())) return false;
    cleanup.active = false;
    return true;
}

} // namespace

PicPrepassResult PrepassModPictures(
    const std::wstring& modPicturesDir,
    const std::vector<PicModItemInput>& items,
    const PicIndex& index,
    PicturePlan* plan,
    bool reuseOnly) {
    PicPrepassResult res{};
    VisualScan scan;
    if (plan) plan->clear();

    for (const auto& item : items) {
        ++res.total_items;
        if (modPicturesDir.empty() || !ValidItemId(item.item_id)) {
            ++res.errors;
            continue;
        }
        const auto filename = FormatModPictureFilename(item.item_id, item.mod_hash);
        const auto target = JoinPathAsciiW(modPicturesDir, filename);
        if (!ConfirmedMissing(target)) {
            if (IsValidJpegFile(target)) {
                ++res.already_present;
            } else {
                ++res.blocked_targets;
                if (plan) plan->try_emplace(filename);
            }
            continue;
        }
        PictureWork scratch{};
        auto& work = plan ? (*plan)[filename] : scratch;
        // Respect both an in-progress render and the game's crash-loop guard.
        if (!ConfirmedMissing(target + L".try")) {
            ++res.blocked_targets;
            continue;
        }
        ++res.need_render;
        // No engine call in reuse-only mode: only scan possible matches.
        if (reuseOnly && !index.HasItem(item.item_id)) continue;
        if (!scan.Compute(Utf8ToWide(item.mod_dir), item.item_id, work.visual_hash)) {
            ++res.errors;
            continue;
        }
        if (!reuseOnly) work.state = PictureWork::State::Pending;
        const auto* cached = index.Find(item.item_id, work.visual_hash);
        if (!cached || cached->cached_filename == filename) continue;
        const auto source = JoinPathAsciiW(modPicturesDir, cached->cached_filename);
        if (PublishPicture(source, target, cached->jpeg_hash)) {
            work.state = PictureWork::State::Reused;
            work.jpeg_hash = cached->jpeg_hash;
            ++res.linked_from_cache;
            --res.need_render;
        } else {
            ++res.rejected_sources;
        }
    }
    res.scan = scan.stats;
    return res;
}

size_t UpdatePicIndexAfterRender(
    const std::wstring& modPicturesDir,
    const std::vector<PicModItemInput>& items,
    PicIndex& index,
    const PicturePlan* plan,
    PicScanStats* stats) {
    size_t updated = 0;
    VisualScan scan;
    for (const auto& item : items) {
        if (modPicturesDir.empty() || !ValidItemId(item.item_id)) continue;
        const auto filename = FormatModPictureFilename(item.item_id, item.mod_hash);
        const PictureWork* work = nullptr;
        if (plan) {
            const auto it = plan->find(filename);
            if (it != plan->end()) work = &it->second;
        }
        if (work && work->state == PictureWork::State::Blocked) continue;
        if (!work && index.HasFilename(item.item_id, filename)) continue;
        const auto target = JoinPathAsciiW(modPicturesDir, filename);
        uint64_t jpegHash = 0, visualHash = 0;
        if (!IsValidJpegFile(target, &jpegHash) || !ConfirmedMissing(target + L".try")) continue;
        if (work && work->state == PictureWork::State::Reused) {
            if (work->jpeg_hash != jpegHash) continue;
            visualHash = work->visual_hash;
        } else {
            // A pack update during capture must not bind the old picture to
            // the new mesh. Use a fresh scan, including on the first render.
            if (!scan.Compute(Utf8ToWide(item.mod_dir), item.item_id, visualHash)) continue;
            if (work && work->visual_hash != visualHash) continue;
        }
        if (index.Upsert(item.item_id, visualHash, filename, jpegHash)) ++updated;
    }
    if (stats) *stats = scan.stats;
    return updated;
}

} // namespace dtfl
