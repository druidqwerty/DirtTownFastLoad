#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

namespace dtfl {

inline constexpr uint8_t kPackXorKey[32] = {
    0xdf, 0x02, 0x2f, 0x76, 0xca, 0xc1, 0x0a, 0x0a,
    0x53, 0xbe, 0xc4, 0x44, 0xb6, 0xd5, 0x16, 0x5d,
    0x27, 0xbf, 0xf9, 0x68, 0x5e, 0xe5, 0x5d, 0x3f,
    0xec, 0xd6, 0xf7, 0x5a, 0x13, 0xd2, 0x7a, 0x8a
};

void XorDecodeRange(uint8_t* dst, const uint8_t* src, uint64_t fileOffset, size_t len) noexcept;

class PackMmap {
public:
    PackMmap() noexcept = default;
    ~PackMmap();

    PackMmap(const PackMmap&) = delete;
    PackMmap& operator=(const PackMmap&) = delete;

    bool Open(const std::wstring& packPathUtf16, std::string_view packPathUtf8);
    void Close() noexcept;

    bool IsOpen() const noexcept;
    bool MatchesPath(std::string_view requestedPath) const noexcept;
    bool ReadDecrypted(uint64_t offset, void* dst, size_t len) const noexcept;

    uint64_t FileSize() const noexcept;
    const uint8_t* BasePtr() const noexcept;

private:
    HANDLE fileHandle_ = INVALID_HANDLE_VALUE;
    HANDLE mappingHandle_ = nullptr;
    const uint8_t* viewBase_ = nullptr;
    uint64_t fileSize_ = 0;
    std::string normalizedPath_;
};

} // namespace dtfl
