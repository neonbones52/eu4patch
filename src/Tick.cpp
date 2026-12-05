#include "Tick.h"

#include "Game.h"
#include "Hook.h"
#include "measure/Counters.h"

namespace perf::tick {
namespace {

// Re-entry guard: a day renders frames (RenderFrameIfNeeded), and a nested frame must not close the day.
thread_local int t_depth = 0;
void (*g_dayEnd)(int64_t) = nullptr;

void (*g_orig)(void*) = nullptr;
void hk(void* gs) {
    const int64_t t0 = g_dayEnd ? measure::now() : 0;
    ++t_depth;
    g_orig(gs);
    --t_depth;
    if (t_depth == 0 && g_dayEnd) g_dayEnd(measure::now() - t0);
}

} // namespace

bool install() { return hook(game::addr::GameState_HandleDailyTick, &hk, &g_orig, "CGameState::HandleDailyTick"); }
bool inDay() { return t_depth > 0; }
void onDayEnd(void (*f)(int64_t)) { g_dayEnd = f; }

} // namespace perf::tick
