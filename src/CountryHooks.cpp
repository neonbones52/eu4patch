#include "CountryHooks.h"

#include <intrin.h>

#include "Game.h"
#include "Hook.h"
#include "Log.h"

namespace perf::country {
namespace {

constexpr int kMax = 4;
DailyFn g_daily[kMax] = {};
MonthlyFn g_monthly[kMax] = {};
int g_nDaily = 0, g_nMonthly = 0;

void (*g_dailyOrig)(void*) = nullptr;
void hkDaily(void* country) {
    void* ret = _ReturnAddress();
    for (int i = 0; i < g_nDaily; ++i) g_daily[i](country, ret);
    g_dailyOrig(country);
}

void (*g_monthlyOrig)(void*, bool, bool) = nullptr;
void hkMonthly(void* country, bool a, bool b) {
    void* ret = _ReturnAddress();
    bool skip = false;
    for (int i = 0; i < g_nMonthly; ++i) skip |= g_monthly[i](country, ret);
    if (!skip) g_monthlyOrig(country, a, b);
}

} // namespace

// Subscribers are added from the init thread before the game ticks; the hooks read the lists without a lock.
bool onDaily(DailyFn f) {
    if (g_nDaily == kMax) {
        logf("country::onDaily: too many subscribers");
        return false;
    }
    g_daily[g_nDaily++] = f;
    if (g_nDaily > 1) return true;
    return hook(game::addr::Country_DailyUpdateSerial, &hkDaily, &g_dailyOrig, "CCountry::DailyUpdateSerial");
}

bool onMonthly(MonthlyFn f) {
    if (g_nMonthly == kMax) {
        logf("country::onMonthly: too many subscribers");
        return false;
    }
    g_monthly[g_nMonthly++] = f;
    if (g_nMonthly > 1) return true;
    return hook(game::addr::Country_MonthlyUpdateSerial, &hkMonthly, &g_monthlyOrig, "CCountry::MonthlyUpdateSerial");
}

} // namespace perf::country
