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
CalcBeforeFn g_calcBefore[kMax] = {};
CalcAfterFn g_calcAfter[kMax] = {};
RefreshBeforeFn g_refreshBefore[kMax] = {};
RefreshAfterFn g_refreshAfter[kMax] = {};
int g_nDaily = 0, g_nMonthly = 0, g_nCalc = 0, g_nRefresh = 0;
bool g_dailyIn = false, g_monthlyIn = false;
thread_local int t_daily = 0, t_monthly = 0;

void (*g_dailyOrig)(void*) = nullptr;
void hkDaily(void* country) {
    void* ret = _ReturnAddress();
    for (int i = 0; i < g_nDaily; ++i) g_daily[i](country, ret);
    ++t_daily;
    g_dailyOrig(country);
    --t_daily;
}

void (*g_monthlyOrig)(void*, bool, bool) = nullptr;
void hkMonthly(void* country, bool a, bool b) {
    void* ret = _ReturnAddress();
    bool skip = false;
    for (int i = 0; i < g_nMonthly; ++i) skip |= g_monthly[i](country, ret);
    if (skip) return;
    ++t_monthly;
    g_monthlyOrig(country, a, b);
    --t_monthly;
}

void (*g_calcOrig)(void*, const char*, bool) = nullptr;
void hkCalc(void* country, const char* fileline, bool b) {
    for (int i = 0; i < g_nCalc; ++i) g_calcBefore[i](country, fileline);
    g_calcOrig(country, fileline, b);
    for (int i = g_nCalc - 1; i >= 0; --i)
        if (g_calcAfter[i]) g_calcAfter[i](country);
}

void (*g_refreshOrig)(void*, const char*) = nullptr;
void hkRefresh(void* country, const char* fileline) {
    for (int i = 0; i < g_nRefresh; ++i) g_refreshBefore[i](country, fileline);
    g_refreshOrig(country, fileline);
    for (int i = g_nRefresh - 1; i >= 0; --i)
        if (g_refreshAfter[i]) g_refreshAfter[i](country);
}

} // namespace

// Subscribers are added from the init thread before the game ticks; the hooks read the lists without a lock.
bool onDaily(DailyFn f) {
    if (g_nDaily == kMax) {
        logf("country::onDaily: too many subscribers");
        return false;
    }
    g_daily[g_nDaily++] = f;
    if (g_dailyIn) return true;
    g_dailyIn = hook(game::addr::Country_DailyUpdateSerial, &hkDaily, &g_dailyOrig, "CCountry::DailyUpdateSerial");
    return g_dailyIn;
}

bool onMonthly(MonthlyFn f) {
    if (g_nMonthly == kMax) {
        logf("country::onMonthly: too many subscribers");
        return false;
    }
    g_monthly[g_nMonthly++] = f;
    if (g_monthlyIn) return true;
    g_monthlyIn =
        hook(game::addr::Country_MonthlyUpdateSerial, &hkMonthly, &g_monthlyOrig, "CCountry::MonthlyUpdateSerial");
    return g_monthlyIn;
}

bool onCalculateModifier(CalcBeforeFn before, CalcAfterFn after) {
    if (g_nCalc == kMax) {
        logf("country::onCalculateModifier: too many subscribers");
        return false;
    }
    g_calcBefore[g_nCalc] = before;
    g_calcAfter[g_nCalc] = after;
    if (g_nCalc++ > 0) return true;
    return hook(game::addr::Country_CalculateModifier, &hkCalc, &g_calcOrig, "CCountry::CalculateModifier");
}

bool onRefreshKnowledge(RefreshBeforeFn before, RefreshAfterFn after) {
    if (g_nRefresh == kMax) {
        logf("country::onRefreshKnowledge: too many subscribers");
        return false;
    }
    g_refreshBefore[g_nRefresh] = before;
    g_refreshAfter[g_nRefresh] = after;
    if (g_nRefresh++ > 0) return true;
    return hook(game::addr::Country_RefreshKnowledge, &hkRefresh, &g_refreshOrig, "CCountry::RefreshKnowledge");
}

void monthlyAgain(void* country, bool a, bool b) {
    ++t_monthly;
    g_monthlyOrig(country, a, b);
    --t_monthly;
}

int dailyDepth() { return t_daily; }
int monthlyDepth() { return t_monthly; }
bool dailyHooked() { return g_dailyIn; }
bool monthlyHooked() { return g_monthlyIn; }

} // namespace perf::country
