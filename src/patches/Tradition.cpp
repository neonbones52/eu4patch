// tradition_refresh. SetArmyTradition / SetNavyTradition raise _bNeedsRefresh on any change, so every monthly decay
// rebuilds the whole country (RefreshKnowledge, modifiers, casus belli, power projection, opinion cache) on its next
// CCountry::DailyUpdateSerial. Of all that only the modifiers read the tradition (CalcArmyTraditionModifiers /
// CalcNavyTraditionModifiers inside CalculateModifier). A refresh raised only by a tradition setter inside a day is
// taken back and the country marked pending; the mark goes when the game itself next runs CalculateModifier for it
// (MonthlyUpdateSerial does right after the decay), otherwise the patch calls CalculateModifier at the start of the
// country's next DailyUpdateSerial, where the game's refresh would have run. Changes between days (player commands,
// events) keep the game's path.
#include <windows.h>

#include <atomic>
#include <mutex>
#include <unordered_set>

#include "CountryHooks.h"
#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "Tick.h"
#include "measure/Counters.h"
#include "patches/Patches.h"

namespace perf::patches {
namespace {

namespace addr = game::addr;
using game::field;
using game::rva;

std::mutex g_mutex;
std::unordered_set<void*> g_pending;
std::atomic<int> g_pendingCount{0};   // lets the daily path skip the lock when nothing is pending
thread_local bool t_ownRecalc = false;
const char kOwnFileline[] = "EU4Perf: tradition patch";

bool takePending(void* country) {
    if (g_pendingCount.load(std::memory_order_relaxed) == 0) return false;
    std::lock_guard lock(g_mutex);
    if (!g_pending.erase(country)) return false;
    g_pendingCount.fetch_sub(1, std::memory_order_relaxed);
    return true;
}

template <const uint64_t* FilelineAbs>   // resolved at startup, so passed by address
struct Setter {
    static inline void (*orig)(void*, void*) = nullptr;
    static void hk(void* country, void* value) {
        bool& needs = field<bool>(country, addr::C_bNeedsRefresh);
        const char*& line = field<const char*>(country, addr::C_pNeedsRefreshFileline);
        const bool wasNeeded = needs;
        const char* wasLine = line;
        orig(country, value);
        if (!tick::inDay() || wasNeeded || !needs || line != rva(*FilelineAbs)) return;
        needs = false;
        line = wasLine;
        {
            std::lock_guard lock(g_mutex);
            if (g_pending.insert(country).second) g_pendingCount.fetch_add(1, std::memory_order_relaxed);
        }
        measure::add(measure::TradSuppressed);
    }
};

void beforeCountryDaily(void* country, void*) {
    // A pending country that got a real refresh flag meanwhile is recalculated by the game's own refresh.
    if (takePending(country) && !field<bool>(country, addr::C_bNeedsRefresh)) {
        const int64_t t0 = measure::now();
        t_ownRecalc = true;
        reinterpret_cast<void (*)(void*, const char*, bool)>(rva(addr::Country_CalculateModifier))(country, kOwnFileline,
                                                                                                  false);
        t_ownRecalc = false;
        measure::add(measure::TradOwnRecalc, measure::now() - t0);
    }
}

void (*g_calcModifier)(void*, const char*, bool) = nullptr;
void hkCalcModifier(void* country, const char* fileline, bool b) {
    if (!t_ownRecalc && takePending(country)) measure::add(measure::TradGameRecalc);
    g_calcModifier(country, fileline, b);
}

} // namespace

bool installTradition() {
    bool ok = country::onDaily(&beforeCountryDaily);
    ok &= hook(addr::Country_CalculateModifier, &hkCalcModifier, &g_calcModifier, "CCountry::CalculateModifier");
    using Army = Setter<&addr::Str_SetArmyTraditionFileline>;
    using Navy = Setter<&addr::Str_SetNavyTraditionFileline>;
    ok &= hook(addr::Country_SetArmyTradition, &Army::hk, &Army::orig, "CCountry::SetArmyTradition");
    ok &= hook(addr::Country_SetNavyTradition, &Navy::hk, &Navy::orig, "CCountry::SetNavyTradition");
    return ok;
}

} // namespace perf::patches
