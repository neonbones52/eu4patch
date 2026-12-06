#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace eng::algo {

__forceinline uint64_t RapidMix(uint64_t x) noexcept {
    x ^= x >> 33;
    x *= 0xFF51AFD7ED558CCDULL;
    x ^= x >> 33;
    x *= 0xC4CEB9FE1A85EC53ULL;
    x ^= x >> 33;
    return x;
}

__forceinline uint64_t HashStringView64(const char* s, size_t len) noexcept {
    uint64_t h = 0x9E3779B97F4A7C15ULL ^ (static_cast<uint64_t>(len) * 0xBF58476D1CE4E5B9ULL);
    size_t i = 0;
    for (; i + 8 <= len; i += 8) {
        uint64_t w = 0;
        std::memcpy(&w, s + i, 8);
        h = RapidMix(h ^ w);
    }
    if (i < len) {
        uint64_t tail = 0;
        std::memcpy(&tail, s + i, len - i);
        h = RapidMix(h ^ tail);
    }
    return h ? h : 1ULL;
}

__forceinline uint64_t HashStringView64(std::string_view sv) noexcept {
    return HashStringView64(sv.data(), sv.size());
}

// Branchless 64-bit SWAR ASCII tolower: maps ['A'..'Z'] -> ['a'..'z'] and leaves
// all other bytes in [0x00..0xFF] (including non-ASCII >= 0x80) bit-identically untouched.
constexpr uint64_t SwarLowerAscii8(uint64_t w) noexcept {
    constexpr uint64_t kLo7 = 0x7F7F7F7F7F7F7F7FULL;
    constexpr uint64_t kHi1 = 0x8080808080808080ULL;
    constexpr uint64_t kGeA = 0x3F3F3F3F3F3F3F3FULL; // 0x80 - 'A'
    constexpr uint64_t kGtZ = 0x2525252525252525ULL; // 0x80 - ('Z' + 1)
    const uint64_t lo7   = w & kLo7;
    const uint64_t upper = ((lo7 + kGeA) ^ (lo7 + kGtZ)) & ~w & kHi1;
    return w | (upper >> 2);
}

namespace detail {
constexpr bool VerifySwarLowerAscii8() noexcept {
    for (uint32_t b = 0u; b < 256u; ++b) {
        const uint64_t in = (static_cast<uint64_t>(b) << 8) | 0xFFULL |
                            (static_cast<uint64_t>(b) << 24) | (0xC1ULL << 16);
        const uint64_t out = SwarLowerAscii8(in);
        const uint8_t exp = (b >= 'A' && b <= 'Z') ? static_cast<uint8_t>(b + 32u) : static_cast<uint8_t>(b);
        if (static_cast<uint8_t>(out & 0xFFu) != 0xFFu) return false;
        if (static_cast<uint8_t>((out >> 8) & 0xFFu) != exp) return false;
        if (static_cast<uint8_t>((out >> 16) & 0xFFu) != 0xC1u) return false;
        if (static_cast<uint8_t>((out >> 24) & 0xFFu) != exp) return false;
    }
    return true;
}
static_assert(VerifySwarLowerAscii8(), "SwarLowerAscii8 must be bit-exact over 0x00..0xFF");
} // namespace detail

__forceinline uint64_t HashLowerAscii64(const char* s, size_t len) noexcept {
    uint64_t h = 0x9E3779B97F4A7C15ULL ^ (static_cast<uint64_t>(len) * 0xBF58476D1CE4E5B9ULL);
    size_t i = 0;
    for (; i + 8 <= len; i += 8) {
        uint64_t w = 0;
        std::memcpy(&w, s + i, 8);
        h = RapidMix(h ^ SwarLowerAscii8(w));
    }
    if (i < len) {
        uint64_t tail = 0;
        std::memcpy(&tail, s + i, len - i);
        h = RapidMix(h ^ SwarLowerAscii8(tail));
    }
    return h ? h : 1ULL;
}

__forceinline uint64_t HashLowerAscii64(const char* s, uint32_t len, char* out_lower, bool& out_has_non_ascii) noexcept {
    out_has_non_ascii = false;
    for (uint32_t i = 0; i < len; ++i) {
        uint8_t c = static_cast<uint8_t>(s[i]);
        if (c == 0u || c >= 0x80u) {
            out_has_non_ascii = true;
            return 0;
        }
        if (c >= 'A' && c <= 'Z') c = static_cast<uint8_t>(c + 32);
        out_lower[i] = static_cast<char>(c);
    }
    return HashStringView64(out_lower, len);
}

struct alignas(32) UmbraHashSlot {
    uint32_t    hash32;
    int32_t     value;
    uint32_t    len;
    char        prefix[12];
    const char* full_ptr;

    __forceinline bool Matches(uint32_t h32, const char* key, uint32_t klen) const noexcept {
        if (hash32 != h32 || len != klen) return false;
        const uint32_t plen = (klen < 12u) ? klen : 12u;
        if (plen > 0u && (!key || std::memcmp(prefix, key, plen) != 0)) return false;
        if (klen <= 12u) return true;
        return full_ptr && std::memcmp(full_ptr + 12, key + 12, klen - 12u) == 0;
    }
};
static_assert(sizeof(UmbraHashSlot) == 32, "UmbraHashSlot must be 32 bytes (2 slots per cache line)");

struct AtomicUmbraSlot {
    uint64_t             hash;
    char                 prefix[12];
    uint32_t             str_off;
    uint16_t             len;
    uint16_t             pad_;
    std::atomic<int32_t> tok_id;
};
static_assert(sizeof(AtomicUmbraSlot) == 32, "AtomicUmbraSlot must be 32 bytes");

}
