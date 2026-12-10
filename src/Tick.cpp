#include "Tick.h"

#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "measure/Counters.h"

namespace perf::tick {
namespace {

// Re-entry guard: a day renders frames (RenderFrameIfNeeded), and a nested frame must not close the day.
thread_local int t_depth = 0;
constexpr int kMax = 32;   // ~11 with measure=1 and tick_verify=1
void (*g_dayEnd[kMax])(int64_t) = {};
int g_nDayEnd = 0;

void (*g_orig)(void*) = nullptr;
void hk(void* gs) {
    const int64_t t0 = g_nDayEnd ? measure::now() : 0;
    ++t_depth;
    g_orig(gs);
    --t_depth;
    if (t_depth != 0 || !g_nDayEnd) return;
    const int64_t ticks = measure::now() - t0;
    for (int i = 0; i < g_nDayEnd; ++i) g_dayEnd[i](ticks);
}

} // namespace

bool install() { return hook(game::addr::GameState_HandleDailyTick, &hk, &g_orig, "CGameState::HandleDailyTick"); }
bool inDay() { return t_depth > 0; }
void onDayEnd(void (*f)(int64_t)) {
    if (g_nDayEnd < kMax) g_dayEnd[g_nDayEnd++] = f;
    else logf("tick: more than %d day-end callbacks, one left out (FAILED)", kMax);
}

} // namespace perf::tick
