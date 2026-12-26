#include "ps2/disc/lzss.h"

#include <array>

namespace sly::disc {

std::vector<uint8_t> unpackLzss(std::span<const uint8_t> src) {
    constexpr uint32_t kMask = 0x1FFF;
    std::array<uint8_t, 0x2000> ring{};
    std::vector<uint8_t> out;
    out.reserve(src.size() * 2);

    size_t i = 0;
    const size_t n = src.size();
    uint32_t flags = 0;
    auto put = [&](uint8_t b) {
        ring[out.size() & kMask] = b;
        out.push_back(b);
    };
    while (i < n) {
        flags >>= 1;
        if (!(flags & 0x100)) {
            flags = src[i++] | 0xFF00u;
            if (i >= n) break;
        }
        const uint8_t low = src[i++];
        if (flags & 1) {
            put(low);
        } else {
            if (i >= n) break;
            const uint32_t copy = low | uint32_t(src[i++]) << 8;
            uint32_t s = copy & kMask;
            for (uint32_t len = (copy >> 13) + 3; len; --len) put(ring[s++ & kMask]);
        }
    }
    return out;
}

}  // namespace sly::disc
