#pragma once
// The game day boundary: CGameState::HandleDailyTick. Always hooked: the tradition patch must know whether a change
// happens inside a day, and the measurement closes its day there.
#include <cstdint>

namespace perf::tick {

bool install();
bool inDay();                                 // this thread is inside HandleDailyTick
void onDayEnd(void (*f)(int64_t dayQpcTicks)); // after each outermost HandleDailyTick; times the day only when set

} // namespace perf::tick
