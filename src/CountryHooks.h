#pragma once
// CCountry::DailyUpdateSerial and CCountry::MonthlyUpdateSerial are wanted by several modules (tradition, dead tags,
// prefetch), and MinHook hooks a function once: this module owns both hooks and calls the subscribers before the game's
// function, in the order they subscribed. Each hook goes in when its first subscriber does.
#include <cstdint>

namespace perf::country {

// ret: the return address of the game's call, to tell the serial loops (game::addr::Ret_*) from other callers.
using DailyFn = void (*)(void* country, void* ret);
using MonthlyFn = bool (*)(void* country, void* ret);   // true: skip the game's MonthlyUpdateSerial for this call

bool onDaily(DailyFn f);
bool onMonthly(MonthlyFn f);

} // namespace perf::country
