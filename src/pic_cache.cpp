#include "pic_cache.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <unordered_set>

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
    return (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool ReadFileToString(const std::wstring& path, std::string& out, uint64_t maxBytes) {
    out.clear();
    HANDLE hFile = CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }

    LARGE_INTEGER li{};
    if (!GetFileSizeEx(hFile, &li) ||
        li.QuadPart < 0 ||
        static_cast<uint64_t>(li.QuadPart) > maxBytes) {
        CloseHandle(hFile);
        return false;
    }

    const size_t total = static_cast<size_t>(li.QuadPart);
    out.resize(total);
    size_t offset = 0;
    while (offset < total) {
        const size_t rem = total - offset;
        const DWORD toRead = rem > (16u * 1024u * 1024u)
            ? static_cast<DWORD>(16u * 1024u * 1024u)
            : static_cast<DWORD>(rem);
        DWORD got = 0;
        if (!ReadFile(hFile, out.data() + offset, toRead, &got, nullptr) || got == 0) {
            CloseHandle(hFile);
            out.clear();
            return false;
        }
        offset += static_cast<size_t>(got);
    }

    CloseHandle(hFile);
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

bool StreamHashFile(const std::wstring& path, uint64_t& hash, uint64_t& outSize) {
    HANDLE hFile = CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }

    LARGE_INTEGER li{};
    if (!GetFileSizeEx(hFile, &li) || li.QuadPart < 0) {
        CloseHandle(hFile);
        return false;
    }
    outSize = static_cast<uint64_t>(li.QuadPart);
    hash = ComputeFnv1a64(&outSize, sizeof(outSize), hash);

    std::vector<uint8_t> buf(65536u);
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(hFile, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr)) {
            CloseHandle(hFile);
            return false;
        }
        if (got == 0) {
            break;
        }
        hash = ComputeFnv1a64(buf.data(), static_cast<size_t>(got), hash);
    }

    CloseHandle(hFile);
    return true;
}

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

bool ResolveModItemFileFromModToml(
    const std::wstring& modDir,
    std::string_view itemId,
    std::string& outRelFile) {
    outRelFile.clear();
    if (modDir.empty() || itemId.empty()) {
        return false;
    }

    std::string tomlText;
    if (!ReadFileToString(JoinPathAsciiW(modDir, "mod.toml"), tomlText, kMaxSmallTomlBytes)) {
        return false;
    }

    bool inItemSection = false;
    std::string curId;
    std::string curFile;

    auto flushCurrentItem = [&]() -> bool {
        if (inItemSection && curId == itemId && !curFile.empty()) {
            outRelFile = curFile;
            return true;
        }
        return false;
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
            if (flushCurrentItem()) {
                return true;
            }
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
            if (flushCurrentItem()) {
                return true;
            }
        }
    }

    return flushCurrentItem();
}

bool ComputeItemVisualHash(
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
    if (!ResolveModItemFileFromModToml(modDir, itemId, relFileRaw)) {
        if (diagOut) {
            *diagOut = "item not found in mod.toml";
        }
        return false;
    }

    if (relFileRaw.empty() ||
        relFileRaw.find(':') != std::string::npos ||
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

    std::unordered_map<std::string, std::wstring> discoveredDeps;
    std::unordered_set<std::string> scannedTomls;
    std::vector<PendingToml> queue;

    scannedTomls.insert(normRootRel);
    queue.push_back(PendingToml{exactRootRel, rootTomlBytes});
    size_t tomlBytes = rootTomlBytes.size();

    for (size_t qi = 0; qi < queue.size(); ++qi) {
        const std::string curParent = ParentDirOfNormalizedRel(queue[qi].relPath);

        std::vector<std::string> literals;
        ExtractTomlStringLiterals(queue[qi].contents, literals);

        for (const std::string& rawLit : literals) {
            if (rawLit.empty() ||
                rawLit.find(':') != std::string::npos ||
                IsSlash(rawLit.front()) ||
                HasDotDotSegment(rawLit) ||
                !HasVisualExtension(rawLit)) {
                continue;
            }

            const std::string cleanLit = NormalizeRelPath(rawLit, false);
            if (cleanLit.empty() || HasDotDotSegment(cleanLit)) {
                continue;
            }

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
                continue;
            }

            const std::string normChosen = NormalizeRelPath(chosenRel, true);
            if (normChosen != normRootRel && discoveredDeps.find(normChosen) == discoveredDeps.end()) {
                discoveredDeps.emplace(normChosen, chosenFull);
            }

            // A partial graph cannot prove reuse. Bound the whole traversal,
            // not its depth: a mesh can sit behind several material tables.
            if (discoveredDeps.size() > 4096) return false;
            if (EndsWithTomlCaseInsensitive(normChosen) && scannedTomls.insert(normChosen).second) {
                std::string nestedBytes;
                if (queue.size() >= 256 ||
                    !ReadFileToString(chosenFull, nestedBytes, kMaxSmallTomlBytes - tomlBytes)) {
                    return false;
                }
                tomlBytes += nestedBytes.size();
                queue.push_back(PendingToml{chosenRel, std::move(nestedBytes)});
            }
        }
    }

    uint64_t hash = 14695981039346656037ull;
    HashTaggedField(hash, "DTFL_ITEM_VISUAL_V1");
    HashTaggedField(hash, itemId);
    HashTaggedField(hash, normRootRel);
    HashTaggedField(hash, rootTomlBytes);

    std::vector<std::string> sortedKeys;
    sortedKeys.reserve(discoveredDeps.size());
    for (const auto& kv : discoveredDeps) {
        sortedKeys.push_back(kv.first);
    }
    std::sort(sortedKeys.begin(), sortedKeys.end());

    for (const std::string& depKey : sortedKeys) {
        const std::wstring& depPath = discoveredDeps[depKey];
        HashTaggedField(hash, depKey);
        uint64_t depSize = 0;
        if (!StreamHashFile(depPath, hash, depSize)) {
            if (diagOut) {
                *diagOut = "failed to read visual dependency: " + depKey;
            }
            return false;
        }
    }

    outVisualHash = hash;
    return true;
}

bool IsValidJpegFile(const std::wstring& path) {
    if (path.empty()) {
        return false;
    }
    HANDLE hFile = CreateFileW(
        path.c_str(),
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
    if (!GetFileSizeEx(hFile, &li) || li.QuadPart <= 1024) {
        CloseHandle(hFile);
        return false;
    }

    uint8_t hdr[3]{}, end[2]{};
    LARGE_INTEGER tail{};
    tail.QuadPart = -2;
    DWORD got = 0;
    const bool ok = (ReadFile(hFile, hdr, 3, &got, nullptr) != FALSE) &&
                    got == 3 &&
                    hdr[0] == 0xFFu &&
                    hdr[1] == 0xD8u &&
                    hdr[2] == 0xFFu &&
                    SetFilePointerEx(hFile, tail, nullptr, FILE_END) &&
                    ReadFile(hFile, end, 2, &got, nullptr) && got == 2 &&
                    end[0] == 0xFFu && end[1] == 0xD9u;
    CloseHandle(hFile);
    return ok;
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
    byItemFile_.clear();

    std::string content;
    if (!ReadFileToString(indexPath, content, kMaxSmallTomlBytes)) {
        return false;
    }

    bool inPic = false;
    std::string curItem;
    uint64_t curHash = 0;
    bool hasHash = false;
    std::string curFile;

    auto commitEntry = [&]() {
        if (inPic && !curItem.empty() && hasHash && !curFile.empty()) {
            Upsert(curItem, curHash, curFile);
        }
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

    std::string payload = "# Dirt Town Fast Load picture cache index v1\n";
    payload.reserve(64 + entries_.size() * 128);

    char hexBuf[24];
    for (const PicIndexEntry& e : entries_) {
        std::snprintf(hexBuf, sizeof(hexBuf), "%016llx", static_cast<unsigned long long>(e.visual_hash));
        payload.append("\n[[pic]]\n");
        payload.append("item = \"");
        payload.append(EscapeTomlString(e.item_id));
        payload.append("\"\nhash = \"");
        payload.append(hexBuf, 16);
        payload.append("\"\nfile = \"");
        payload.append(EscapeTomlString(e.cached_filename));
        payload.append("\"\n");
    }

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
    return byItemFile_.find(MakeItemFileKey(itemId, cachedFilename)) != byItemFile_.end();
}

bool PicIndex::Upsert(
    std::string_view itemId,
    uint64_t visualHash,
    std::string_view cachedFilename) {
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
            return false;
        }
        const std::string oldFileKey = MakeItemFileKey(itemId, entry.cached_filename);
        entry.cached_filename.assign(cachedFilename.data(), cachedFilename.size());
        bool stillReferenced = false;
        for (const PicIndexEntry& e : entries_) {
            if (e.item_id == itemId &&
                MakeItemFileKey(e.item_id, e.cached_filename) == oldFileKey) {
                stillReferenced = true;
                break;
            }
        }
        if (!stillReferenced) {
            byItemFile_.erase(oldFileKey);
        }
        byItemFile_.insert(MakeItemFileKey(itemId, cachedFilename));
        return true;
    }
    const size_t idx = entries_.size();
    entries_.push_back(PicIndexEntry{
        std::string(itemId.data(), itemId.size()),
        visualHash,
        std::string(cachedFilename.data(), cachedFilename.size())});
    lookup_.emplace(std::move(key), idx);
    byItemFile_.insert(MakeItemFileKey(itemId, cachedFilename));
    return true;
}

size_t PicIndex::Size() const noexcept {
    return entries_.size();
}

// ============================================================================
// Prepass & Post-Render Update
// ============================================================================

PicPrepassResult PrepassModPictures(
    const std::wstring& modPicturesDir,
    const std::vector<PicModItemInput>& items,
    PicIndex& index,
    std::unordered_map<std::string, uint64_t>* computedHashesOut) {
    PicPrepassResult res{};
    bool ensuredDir = false;
    if (computedHashesOut) computedHashesOut->clear();

    for (const PicModItemInput& item : items) {
        ++res.total_items;
        if (modPicturesDir.empty() || !ValidItemId(item.item_id)) {
            ++res.errors;
            continue;
        }

        const std::string targetFilename = FormatModPictureFilename(item.item_id, item.mod_hash);
        const std::wstring targetPath = JoinPathAsciiW(modPicturesDir, targetFilename);
        if (IsValidJpegFile(targetPath)) {
            ++res.already_present;
            continue;
        }

        uint64_t visualHash = 0;
        if (!ComputeItemVisualHash(Utf8ToWide(item.mod_dir), item.item_id, visualHash)) {
            ++res.errors;
            ++res.need_render;
            continue;
        }

        if (computedHashesOut) {
            (*computedHashesOut)[targetFilename] = visualHash;
        }

        const PicIndexEntry* cached = index.Find(item.item_id, visualHash);
        if (cached &&
            !cached->cached_filename.empty() &&
            cached->cached_filename != targetFilename) {
            const std::wstring cachedPath = JoinPathAsciiW(modPicturesDir, cached->cached_filename);
            if (IsValidJpegFile(cachedPath)) {
                if (!ensuredDir) {
                    EnsureDirectoryRecursiveW(modPicturesDir);
                    ensuredDir = true;
                }
                // Never delete or overwrite a preview the game may be writing.
                BOOL linked = CreateHardLinkW(targetPath.c_str(), cachedPath.c_str(), nullptr);
                if (!linked && GetFileAttributesW(targetPath.c_str()) == INVALID_FILE_ATTRIBUTES &&
                    GetLastError() == ERROR_FILE_NOT_FOUND) {
                    const auto temp = CacheTempPath(targetPath);
                    if (CopyFileW(cachedPath.c_str(), temp.c_str(), TRUE)) {
                        linked = IsValidJpegFile(temp) && MoveFileW(temp.c_str(), targetPath.c_str());
                        if (!linked) DeleteFileW(temp.c_str());
                    }
                }

                if (linked && IsValidJpegFile(targetPath)) {
                    ++res.linked_from_cache;
                    continue;
                }
            }
        }

        ++res.need_render;
    }

    return res;
}

size_t UpdatePicIndexAfterRender(
    const std::wstring& modPicturesDir,
    const std::vector<PicModItemInput>& items,
    PicIndex& index,
    const std::unordered_map<std::string, uint64_t>* precomputedHashes) {
    size_t updated = 0;

    for (const PicModItemInput& item : items) {
        if (modPicturesDir.empty() || !ValidItemId(item.item_id)) {
            continue;
        }

        const std::string targetFilename = FormatModPictureFilename(item.item_id, item.mod_hash);

        uint64_t visualHash = 0;
        bool haveHash = false;
        if (precomputedHashes) {
            const auto it = precomputedHashes->find(targetFilename);
            if (it != precomputedHashes->end()) {
                visualHash = it->second;
                haveHash = true;
            }
        }

        if (!haveHash && index.HasFilename(item.item_id, targetFilename)) {
            continue;
        }

        const std::wstring targetPath = JoinPathAsciiW(modPicturesDir, targetFilename);
        if (!IsValidJpegFile(targetPath)) {
            continue;
        }

        if (!haveHash) {
            if (!ComputeItemVisualHash(Utf8ToWide(item.mod_dir), item.item_id, visualHash)) {
                continue;
            }
        }

        if (index.Upsert(item.item_id, visualHash, targetFilename)) {
            ++updated;
        }
    }

    return updated;
}

} // namespace dtfl
