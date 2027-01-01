#pragma once
// CInGameIdler::InitGameData, wanted by knowledge_index and monthly_spread (MinHook hooks a function once). The hook goes
// in with its first subscriber.

namespace perf::session {

// After every load and for a new game; `before` runs before the game's function, `after` after it, either may be null.
bool onInitGameData(void (*before)(), void (*after)());

} // namespace perf::session
