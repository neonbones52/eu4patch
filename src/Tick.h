#pragma once
// The game day boundary: CGameState::HandleDailyTick. Always hooked: the tradition patch must know whether a change
// happens inside a day, and the measurement closes its day there.
#include <cstdint>

namespace perf::tick {

bool install();
bool inDay();                                 // this thread is inside HandleDailyTick
// After each outermost HandleDailyTick (up to 4 subscribers, from the init thread); the day is timed only when one is set.
void onDayEnd(void (*f)(int64_t dayQpcTicks));

} // namespace perf::tick
