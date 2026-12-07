// trade_range_cache (GOG only, off by default; a small departure from the game: docs/tick.md «trade_range_cache»).
//
// CCountry::IsInTradeRange(country, province, threshold) (A: 0x140351FA0) answers yes at once for a province of the
// capital's area (+0xE8); otherwise it scales the threshold by the country's range and runs GetTradingRangeTo, which
// walks the provinces of the country and of the countries it has a qualifying relation with, measuring the distance of
// each to the province, and only compares the result with the threshold. In a late game this walk is a large part of the
// main thread (Bellows' range_profile: 17-25% in 1720), and the answer for a pair almost never changes (2 changes in 655
// days for 1597 pairs there).
//
// The patch keeps the yes/no per (country, province, threshold) and asks the game again when the country's number of
// provinces has changed, a save was loaded (the date went back) or 30 game days have passed. A change of range without a
// change of provinces (a core finished on an owned province, a range modifier, a new subject) can reach the answer up to
// 30 days late. tick_verify=1: every kept answer is also asked of the game; the differences ("stale") are counted and the
// game's answer is returned. The idea of not walking again comes from Bellows' range_witness (MIT); its exact witness is
// not used here.
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <unordered_map>

#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "Tick.h"
#include "patches/Patches.h"

namespace perf::patches {
namespace {

namespace addr = game::addr;
using game::field;

constexpr int32_t kMaxAgeDays = 30;

struct Key {
    const void* country;
    const void* province;
    int32_t threshold;
    bool operator==(const Key& o) const {
        return country == o.country && province == o.province && threshold == o.threshold;
    }
};
struct KeyHash {
    size_t operator()(const Key& k) const noexcept {
        uint64_t h = reinterpret_cast<uintptr_t>(k.country) * 0x9E3779B97F4A7C15ull;
        h ^= reinterpret_cast<uintptr_t>(k.province) + 0x7F4A7C15ull + (h << 6) + (h >> 2);
        h ^= static_cast<uint32_t>(k.threshold) * 0xBF58476D1CE4E5B9ull;
        return static_cast<size_t>(h ^ (h >> 31));
    }
};
struct Answer {
    int32_t day;
    int32_t owned;
    bool inRange;
};

using IsInTradeRangeFn = bool (*)(void* country, void* province, const int32_t* threshold);
IsInTradeRangeFn g_orig = nullptr;
SRWLOCK g_lock = SRWLOCK_INIT;
std::unordered_map<Key, Answer, KeyHash>* g_map = nullptr;
int32_t g_lastDay = INT32_MIN;
bool g_verify = false, g_report = false;
std::atomic<uint64_t> g_kept{0}, g_asked{0}, g_vanilla{0}, g_checked{0}, g_stale{0};

int32_t today() { return game::currentDate() / 24; }

bool hk(void* country, void* province, const int32_t* threshold) {
    if (!country || !province || !threshold || game::keepVanilla()) {
        g_vanilla.fetch_add(1, std::memory_order_relaxed);
        return g_orig(country, province, threshold);
    }
    const int32_t day = today();
    const int32_t owned = field<int32_t>(country, addr::C_nOwnedProvinces);
    const Key key{country, province, *threshold};
    bool have = false, kept = false;
    AcquireSRWLockShared(&g_lock);
    if (day >= g_lastDay) {
        const auto it = g_map->find(key);
        if (it != g_map->end() && it->second.owned == owned && day - it->second.day < kMaxAgeDays && day >= it->second.day) {
            have = true;
            kept = it->second.inRange;
        }
    }
    ReleaseSRWLockShared(&g_lock);
    if (have) {
        g_kept.fetch_add(1, std::memory_order_relaxed);
        if (g_verify) {
            const bool game = g_orig(country, province, threshold);
            g_checked.fetch_add(1, std::memory_order_relaxed);
            if (game != kept) g_stale.fetch_add(1, std::memory_order_relaxed);
            return game;
        }
        return kept;
    }
    g_asked.fetch_add(1, std::memory_order_relaxed);
    const bool r = g_orig(country, province, threshold);
    AcquireSRWLockExclusive(&g_lock);
    if (day < g_lastDay || g_map->size() > 500000) g_map->clear();   // a save was loaded, or far too many keys
    g_lastDay = day;
    try {
        (*g_map)[key] = {day, owned, r};
    } catch (...) {
    }
    ReleaseSRWLockExclusive(&g_lock);
    return r;
}

int32_t g_lastMonth = -1;
uint64_t g_prev[5] = {};
void onDayEnd(int64_t) {
    const game::Ymd y = game::toYmd(game::currentDate());
    const int32_t m = y.year * 12 + y.month;
    if (m == g_lastMonth) return;
    const bool first = g_lastMonth < 0;
    g_lastMonth = m;
    const uint64_t now[5] = {g_kept.load(), g_asked.load(), g_vanilla.load(), g_checked.load(), g_stale.load()};
    uint64_t v[5];
    for (int i = 0; i < 5; ++i) v[i] = now[i] - g_prev[i], g_prev[i] = now[i];
    if (first) return;
    logf("trade_range_cache %04d-%02d: IsInTradeRange kept %llu, asked %llu, the game's (loading/multiplayer) %llu%s",
         y.year, y.month, v[0], v[1], v[2], "");
    if (g_verify)
        logf("trade_range_cache verify %04d-%02d: %llu checked, %llu stale (the game answered otherwise), %llu in all",
             y.year, y.month, v[3], v[4], now[4]);
}

} // namespace

bool installTradeRangeCache(bool verify, bool report) {
    if (!addr::Country_IsInTradeRange) {
        logf("trade_range_cache: this build has not got its address (GOG only), the patch stays off");
        return true;
    }
    g_verify = verify;
    g_report = report || verify;
    g_map = new std::unordered_map<Key, Answer, KeyHash>();
    g_map->reserve(1 << 14);
    const bool ok = hook(addr::Country_IsInTradeRange, &hk, &g_orig, "CCountry::IsInTradeRange");
    if (g_report) tick::onDayEnd(&onDayEnd);
    return ok;
}

} // namespace perf::patches
