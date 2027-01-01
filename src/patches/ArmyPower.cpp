// work_spread, army_power_weekly (a departure from the game; docs/PATCHES.md). CCountry::DailyUpdateSerial works out
// three numbers for every country every day: CCountryCachedData::_vArmyPower (over its armies), _vMilitaryPower and
// _vMilitaryPowerWithAllies (force limit, tactics, allies). Only the AI's judgement of other countries, a few triggers
// and the diplomacy windows read them. The patch works them out once in kDays for an AI country at peace, on a day of
// its own; every day for a country at war, for the human players' and for one not seen lately (new, just released,
// after a load). The two functions change nothing in the game (A: 0x14093B9C0, 0x14093BCA0), so nothing else is left out.
//
// The site is the first instruction of the block (A: 0x1402EE485); the patch goes on where the game itself goes when the
// game has not started yet (0x1402EE4E4).
//
// report: a line per game month; every 16th value left standing is checked against a fresh one.
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <vector>

#include "Game.h"
#include "Log.h"
#include "MidHook.h"
#include "Tick.h"
#include "measure/Counters.h"
#include "patches/Patches.h"

namespace perf::patches {
namespace {

namespace addr = game::addr;
using game::field;

constexpr int kDays = 7;
constexpr int32_t kDateDay = 24;             // game dates count hours
constexpr uint32_t kCachedData = 0x28C0;     // CCountry::_CachedData (A)
constexpr uint32_t kArmy = 0x6E00, kMilitary = 0x6E08, kWithAllies = 0x6E10;   // in it: fixed_point<int64, 48, 15> (A)
constexpr uint32_t kAtWar = 0x289B;          // CCountry::_AtWar (A)

std::vector<int32_t> g_last;   // by tag index: the date of the last calculation

bool g_report = false;
struct Error {
    int64_t n = 0, by10 = 0, by25 = 0;
    double sum = 0;
    void add(int64_t cached, int64_t fresh) {
        const double base = static_cast<double>(std::max(cached, fresh));
        const double e = base > 0 ? static_cast<double>(std::max(cached, fresh) - std::min(cached, fresh)) / base : 0;
        ++n, by10 += e >= 0.10, by25 += e >= 0.25, sum += e;
    }
};
int64_t g_kept = 0, g_done = 0;
Error g_errArmy, g_errMilitary;

using PowerFn = int64_t* (*)(void* cachedData, int64_t* out, bool withAllies);
int64_t fresh(uint64_t function, void* cachedData, bool withAllies) {
    int64_t v = 0;
    reinterpret_cast<PowerFn>(game::rva(function))(cachedData, &v, withAllies);
    return v;
}

// 0x1402EE485 (lea rdi, [r14+0x28C0]): r14 = the country, rax = the game state.
void atPower(MidContext* ctx) {
    if (!tick::inDay()) return;   // CreateCountry
    void* country = reinterpret_cast<void*>(ctx->r14);
    const auto tag = field<uint64_t>(country, addr::C_Tag);
    const auto i = static_cast<int16_t>(tag >> 32);
    if (i < 0) return;
    if (static_cast<size_t>(i) >= g_last.size()) g_last.resize(i + 1, INT32_MIN / 2);
    const int32_t date = game::currentDate(), since = date - g_last[i];
    const bool itsDay = (date / kDateDay + i) % kDays == 0;
    if (itsDay || since < 0 || since >= kDays * kDateDay || field<uint8_t>(country, kAtWar) != 0 || !game::isAI(tag) ||
        game::keepVanilla()) {
        g_last[i] = date;
        ++g_done;
        return;
    }
    if (g_report && g_kept % 16 == 0 && addr::Country_CalculateArmyPower && addr::Country_CalculateMilitaryPower) {
        void* cached = static_cast<uint8_t*>(country) + kCachedData;
        g_errArmy.add(field<int64_t>(cached, kArmy), fresh(addr::Country_CalculateArmyPower, cached, false));
        g_errMilitary.add(field<int64_t>(cached, kMilitary), fresh(addr::Country_CalculateMilitaryPower, cached, false));
    }
    ++g_kept;
    ctx->rip = reinterpret_cast<uint64_t>(game::rva(addr::DUS_PowerDone));
}

int g_days = 0;
int32_t g_lastMonth = -1;
void onDayEnd(int64_t) {
    ++g_days;
    const game::Ymd y = game::toYmd(game::currentDate());
    const int32_t m = y.year * 12 + y.month;
    if (m == g_lastMonth) return;
    if (g_lastMonth >= 0) {
        auto pc = [](int64_t v, const Error& e) { return e.n ? 100.0 * static_cast<double>(v) / static_cast<double>(e.n) : 0.0; };
        auto mean = [](const Error& e) { return e.n ? 100.0 * e.sum / static_cast<double>(e.n) : 0.0; };
        logf("army_power_weekly %04d-%02d: a day worked out %.0f countries, left standing %.0f | of %lld checked, army "
             "power off by %.2f%% on average, by 10%%+ %.2f%% of them, by 25%%+ %.2f%% | military power %.2f%%, %.2f%%, "
             "%.2f%%",
             y.year, y.month, static_cast<double>(g_done) / g_days, static_cast<double>(g_kept) / g_days,
             static_cast<long long>(g_errArmy.n), mean(g_errArmy), pc(g_errArmy.by10, g_errArmy),
             pc(g_errArmy.by25, g_errArmy), mean(g_errMilitary), pc(g_errMilitary.by10, g_errMilitary),
             pc(g_errMilitary.by25, g_errMilitary));
    }
    g_lastMonth = m;
    g_days = 0;
    g_kept = g_done = 0;
    g_errArmy = g_errMilitary = Error{};
}

} // namespace

bool installArmyPowerWeekly(bool report) {
    if (!addr::DUS_Power || !addr::DUS_PowerDone) {
        logf("army_power_weekly: this build has not got its addresses, the game's daily calculation stays");
        return true;
    }
    g_report = report;
    static const uint8_t kSite[7] = {0x49, 0x8D, 0xBE, 0xC0, 0x28, 0x00, 0x00};
    const bool ok = midHook(addr::DUS_Power, 7, kSite, &atPower, "DailyUpdateSerial: army and military power");
    if (ok && report) tick::onDayEnd(&onDayEnd);
    return ok;
}

} // namespace perf::patches
