#pragma once
// CCountry::DailyUpdateSerial, CCountry::MonthlyUpdateSerial, CCountry::CalculateModifier and CCountry::RefreshKnowledge
// are wanted by several modules (tradition, dead tags, prefetch, the tick counters, knowledge_index), and MinHook hooks a function once: this module owns
// these hooks and calls the subscribers around the game's function, in the order they subscribed. Each hook goes in
// when its first subscriber does.
#include <cstdint>

namespace perf::country {

// ret: the return address of the game's call, to tell the serial loops (game::addr::Ret_*) from other callers.
using DailyFn = void (*)(void* country, void* ret);
using MonthlyFn = bool (*)(void* country, void* ret);   // true: skip the game's MonthlyUpdateSerial for this call

bool onDaily(DailyFn f);
bool onMonthly(MonthlyFn f);
// The game's MonthlyUpdateSerial without the subscribers: the second half of an update they have already seen
// (country_modifiers_parallel). The hook must be in.
void monthlyAgain(void* country, bool a, bool b);

// CalculateModifier(country, fileline, bool): `before` runs before the game's function, `after` (may be null) after it.
using CalcBeforeFn = void (*)(void* country, const char* fileline);
using CalcAfterFn = void (*)(void* country);
bool onCalculateModifier(CalcBeforeFn before, CalcAfterFn after);

// RefreshKnowledge(country, fileline): `before` runs before the game's function in the order of subscription, `after`
// (may be null) after it in the reverse order.
using RefreshBeforeFn = void (*)(void* country, const char* fileline);
using RefreshAfterFn = void (*)(void* country);
bool onRefreshKnowledge(RefreshBeforeFn before, RefreshAfterFn after);

// This thread is inside a CCountry::DailyUpdateSerial / MonthlyUpdateSerial hooked here (0 when the hook is not in):
// the depth, for telling where a call comes from without return addresses.
int dailyDepth();
int monthlyDepth();
bool dailyHooked();     // the DailyUpdateSerial hook is in (dailyDepth() means something)
bool monthlyHooked();

} // namespace perf::country
