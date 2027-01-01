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

constexpr int kMaxDaily = 4;
void (*g_dailyDone[kMaxDaily])() = {};
int g_nDailyDone = 0;
bool g_dailyIn = false;
void (*g_daily)(void*) = nullptr;
void hkDaily(void* gs) {
    const int64_t t0 = measure::now();
    g_daily(gs);
    measure::add(measure::Daily, measure::now() - t0);
    if (t_depth == 0) return;   // InitializeNewGame
    for (int i = 0; i < g_nDailyDone; ++i) g_dailyDone[i]();
}

} // namespace

bool install() { return hook(game::addr::GameState_HandleDailyTick, &hk, &g_orig, "CGameState::HandleDailyTick"); }
bool inDay() { return t_depth > 0; }
bool onDailyUpdateDone(void (*f)()) {
    if (f) {
        if (g_nDailyDone == kMaxDaily) {
            logf("tick::onDailyUpdateDone: too many subscribers");
            return false;
        }
        g_dailyDone[g_nDailyDone++] = f;
    }
    if (!g_dailyIn) g_dailyIn = hook(game::addr::GameState_DailyUpdate, &hkDaily, &g_daily, "CGameState::DailyUpdate");
    return g_dailyIn;
}
void onDayEnd(void (*f)(int64_t)) {
    if (g_nDayEnd < kMax) g_dayEnd[g_nDayEnd++] = f;
    else logf("tick: more than %d day-end callbacks, one left out (FAILED)", kMax);
}

} // namespace perf::tick
