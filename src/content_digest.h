#pragma once

#include <cstddef>
#include <cstdint>

// xxHash v0.8.4, BSD-2-Clause. For local cache invalidation only; this never
// substitutes for Dirt Town's own data_stamp, or for release verification.
#define XXH_INLINE_ALL
#include "../third_party/xxhash/xxhash.h"

namespace dtfl {
class ContentDigest {
public:
    ContentDigest() noexcept { XXH3_64bits_reset(&state_); }
    ContentDigest(const ContentDigest&) = delete;
    ContentDigest& operator=(const ContentDigest&) = delete;

    void Update(const void* data, size_t bytes) noexcept {
        XXH3_64bits_update(&state_, data, bytes);
    }
    uint64_t Finish() const noexcept { return XXH3_64bits_digest(&state_); }

private:
    XXH3_state_t state_{};
};
} // namespace dtfl
