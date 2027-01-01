// work_spread, war_days_spread (a departure from the game; docs/PATCHES.md). When a big war starts or many provinces
// change hands, hundreds of countries get _bNeedsRefresh on one day, and each one's DailyUpdateSerial refreshes what it
// knows, its modifiers, its casus belli cache and its opinions of all ~1380 tags: a day of 150-320 ms. About half of
// that is the last two, and nearly all of it finds nothing new: what the event itself changed is updated at once by the
// event (SetWar, SetOwner... update their own pairs).
//
// The patch lets kPerDay countries a day do these two at once, as the game does; the other AI countries' wait and are
// done on the next days, a part of the queue a day, at most kMaxWait days later. Days without a rush stay the game's.
// Never put off: the human players' countries, a row the AI's strategy or the calendar asks for, an empty row.
//
// The game's own flags carry the wait, so a save made meanwhile loses nothing with or without the patch:
// _bCasusBellisNeedRefresh stays set (the country's monthly update clears it, having just done the same work) and
// _bUpdateOpinionCache is raised, which also makes DailyUpdateSerial come back to the opinions every day (A:
// 0x1402F07C1, 0x1402F0859, 0x1402F0889).
//
// report: a line per game month.
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <unordered_map>

#include "CountryHooks.h"
#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "SessionHooks.h"
#include "Tick.h"
#include "measure/Counters.h"
#include "patches/Patches.h"

namespace perf::patches {
namespace {

namespace addr = game::addr;
using game::field;

constexpr int kPerDay = 8;      // about 2 ms
constexpr int kPart = 8;        // of a longer queue: an eighth a day
constexpr int kMaxWait = 20, kForget = 40;   // days; forget: the country is gone
constexpr int32_t kDateDay = 24;
constexpr uint32_t kOpinionCache = 0x2380;         // CCountry::_OpinionCache, CArray<short>: first, last (A)
constexpr uint32_t kUpdateOpinionCache = 0x2889;   // CCountry::_bUpdateOpinionCache (A)
constexpr uint32_t kCasusBellis = 0x23C8;          // CCountry::_CasusBellis: CCountryCasusBellis* (A)
constexpr uint32_t kCbParent = 0x10, kCbNeedRefresh = 0x18;   // CCountryCasusBellis: CCountry*, bool (A)

std::unordered_map<void*, int32_t> g_waiting;   // country -> the date it was put off
int32_t g_date = -1;
int g_used = 0, g_limit = kPerDay;
void* g_refreshed = nullptr;   // the country DailyUpdateSerial is refreshing now
bool g_putOff = false;         // and whether its two updates wait

bool g_report = false;
struct Month {
    int64_t atOnce = 0, putOff = 0, later = 0, waitDays = 0, ticks = 0;
    int longestWait = 0, longestQueue = 0, days = 0;
};
Month g_m;

void newDay(int32_t date) {
    if (date == g_date) return;
    g_date = date;
    std::erase_if(g_waiting, [&](const auto& w) { return date < w.second || date - w.second > kForget * kDateDay; });
    g_used = 0;
    g_limit = std::max(kPerDay, static_cast<int>(g_waiting.size()) / kPart);
    g_m.longestQueue = std::max(g_m.longestQueue, static_cast<int>(g_waiting.size()));
}
bool emptyRow(void* country) {
    auto* const* row = &field<int16_t*>(country, kOpinionCache);
    return row[0] == row[1];
}

// Called by DailyUpdateSerial only, right after a country's refresh.
bool (*g_ifNeeded)(void*, const char*) = nullptr;
bool hkIfNeeded(void* cbs, const char* line) {
    void* country = field<void*>(cbs, kCbParent);
    g_refreshed = country;
    g_putOff = false;
    if (!tick::inDay() || game::keepVanilla() || !game::isAI(field<uint64_t>(country, addr::C_Tag)) || emptyRow(country))
        return g_ifNeeded(cbs, line);
    const int32_t date = game::currentDate();
    newDay(date);
    const auto it = g_waiting.find(country);
    const bool waiting = it != g_waiting.end();
    const bool asked = field<uint8_t>(country, kUpdateOpinionCache) != 0 && !waiting;   // by the AI's strategy
    // While others wait, the newcomers leave them half of the day.
    const int limit = g_waiting.empty() ? g_limit : g_limit / 2;
    if (!asked && g_used >= limit && !(waiting && date - it->second >= kMaxWait * kDateDay)) {
        g_putOff = true;
        return false;
    }
    return g_ifNeeded(cbs, line);
}

void (*g_opinions)(void*, bool) = nullptr;
void hkOpinions(void* country, bool b) {
    if (!tick::inDay() || country::dailyDepth() == 0) return g_opinions(country, b);
    const bool refreshed = g_refreshed == country, putOff = refreshed && g_putOff;
    g_refreshed = nullptr;
    const int32_t date = game::currentDate();
    newDay(date);
    if (putOff) {
        field<uint8_t>(country, kUpdateOpinionCache) = 1;
        g_m.putOff += g_waiting.try_emplace(country, date).second;
        return;
    }
    const auto it = g_waiting.find(country);
    if (it != g_waiting.end()) {
        const int waited = (date - it->second) / kDateDay;
        if (!refreshed) {
            if (g_used >= g_limit && waited < kMaxWait && !game::keepVanilla()) return;   // the flag stays up
            void* cbs = field<void*>(country, kCasusBellis);
            if (cbs && field<uint8_t>(cbs, kCbNeedRefresh)) {
                const int64_t t0 = g_report ? measure::now() : 0;
                g_ifNeeded(cbs, nullptr);
                if (g_report) g_m.ticks += measure::now() - t0;
            }
        }
        g_waiting.erase(it);
        ++g_m.later;
        g_m.waitDays += waited;
        g_m.longestWait = std::max(g_m.longestWait, waited);
        ++g_used;
    } else if (refreshed) {
        ++g_m.atOnce;
        ++g_used;
    }
    const int64_t t0 = g_report ? measure::now() : 0;
    g_opinions(country, b);
    if (g_report) g_m.ticks += measure::now() - t0;
}

int32_t g_lastMonth = -1;
void onDayEnd(int64_t) {
    ++g_m.days;
    const game::Ymd y = game::toYmd(game::currentDate());
    const int32_t m = y.year * 12 + y.month;
    if (m == g_lastMonth) return;
    if (g_lastMonth >= 0)
        logf("war_days_spread %04d-%02d: refreshed countries done at once %lld, put off %lld, done later %lld after %.1f days "
             "on average, at most %d | the longest queue %d, waiting now %zu | opinions and put-off casus belli %.2f ms a day",
             y.year, y.month, static_cast<long long>(g_m.atOnce), static_cast<long long>(g_m.putOff),
             static_cast<long long>(g_m.later), g_m.later ? static_cast<double>(g_m.waitDays) / g_m.later : 0.0,
             g_m.longestWait, g_m.longestQueue, g_waiting.size(), g_m.ticks * measure::msPerTick() / g_m.days);
    g_lastMonth = m;
    g_m = Month{};
}

void forget() {
    g_waiting.clear();
    g_date = -1;
    g_refreshed = nullptr;
}

} // namespace

bool installWarDaysSpread(bool report) {
    g_report = report;
    // The opinions' hook first: without it nothing is put off.
    const bool ok = session::onInitGameData(&forget, nullptr) && country::onDaily([](void*, void*) {}) &&   // for dailyDepth()
                    hook(addr::Country_UpdateOpinionCacheAll, &hkOpinions, &g_opinions, "CCountry::UpdateOpinionCache(bool)") &&
                    hook(addr::CB_UpdateIfNeeded, &hkIfNeeded, &g_ifNeeded, "UpdateCasusBellisIfNeeded");
    if (ok && report) tick::onDayEnd(&onDayEnd);
    return ok;
}

} // namespace perf::patches
