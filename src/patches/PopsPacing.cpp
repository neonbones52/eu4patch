// pops_pacing (a small departure from the game: docs/tick.md «pops_pacing»). Idea: Bellows' pops_pacing (MIT), its
// rule; the code is ours.
//
// The main thread pumps Paradox's online services (pops_api.dll: account, friends and chat, news feed, telemetry) twice a
// frame through eu4.exe's import of POPS_RunCallbacks: from CPopsWrapper::Update and CApplication::SubsystemUpdate
// (A, GOG 0x1414A762D / 0x1414BF64B, two contexts). The pump runs the waiting callbacks and then curl's multi wait with
// a 1 ms timeout: select() on its sockets, or Sleep(1) when it has none (A, pops_api.dll 0x1BF9F0, Sleep at 0x1BFF8A).
// At speed 5 a frame follows every game day, so the main thread waits ~1-2 ms a day for nothing that the day needs.
//
// The patch replaces the import (no address of the game or of pops_api.dll is needed, any build) and leaves a call out
// when all of this holds: single player in a running game (game::keepVanilla is false), speed 5, the game date changed
// less than 1 s ago (not paused), and the same context was pumped less than 500 ms ago. Every other call goes to the
// library as it came: the menus, a paused game, the slower speeds and multiplayer keep the game's rate. What changes:
// at speed 5 in single player the online callbacks come up to ~0.5 s later. Nothing in the simulation waits for them.
//
// Report (measure=1): a line per game month: calls, calls left out, time in the calls that went
// to the library. tick_verify=1: nothing is left out, the calls the patch would leave out are timed instead (the exact
// wait the patch removes).
#include <windows.h>

#include <atomic>
#include <cstdint>

#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "Tick.h"
#include "measure/Counters.h"
#include "patches/Patches.h"

namespace perf::patches {
namespace {

namespace addr = game::addr;
using game::field;

constexpr int32_t kFastest = 4;   // CGameState::_nGameSpeed at speed 5
constexpr double kIntervalMs = 500.0;
constexpr double kRunningMs = 1000.0;
constexpr int kContexts = 4;      // the game has two; any other goes to the library

using PumpFn = void (*)(void*);
PumpFn g_pump = nullptr;
bool g_verify = false;
std::atomic<DWORD> g_mainThread{0};   // the thread of the first call: the main loop (A: both call sites)

// main thread only
const void* g_context[kContexts] = {};
int64_t g_lastPump[kContexts] = {};
int32_t g_lastDate = 0;
int64_t g_dateSeen = 0;   // QPC when g_lastDate was first seen
int64_t g_interval = 0, g_running = 0;

// calls; left out (verify: would be); pumped at speed 5; ticks in pumped calls at speed 5; ticks in the would-be
// left-out calls (verify); calls of other threads or contexts
struct Stats {
    std::atomic<uint64_t> calls{0}, left{0}, pumped5{0}, ticks5{0}, ticksLeft{0}, other{0}, ticksAll{0};
} g;

bool mayWait(const void* context, int64_t now, int& slot) {
    slot = -1;
    for (int i = 0; i < kContexts; ++i) {
        if (g_context[i] == context) { slot = i; break; }
        if (!g_context[i]) {
            g_context[i] = context;
            g_lastPump[i] = now - g_interval;
            slot = i;
            break;
        }
    }
    if (slot < 0 || game::keepVanilla()) return false;
    void* gs = game::gameState();
    const int32_t date = field<int32_t>(gs, addr::GS_CurrentDate);
    if (date != g_lastDate) g_lastDate = date, g_dateSeen = now;
    if (field<int32_t>(gs, addr::GS_nGameSpeed) != kFastest) return false;
    return now - g_dateSeen < g_running && now - g_lastPump[slot] < g_interval;
}

void hkPump(void* context) {
    g.calls.fetch_add(1, std::memory_order_relaxed);
    const DWORD me = GetCurrentThreadId();
    DWORD main = g_mainThread.load(std::memory_order_relaxed);
    if (!main && g_mainThread.compare_exchange_strong(main, me)) main = me;
    if (me != main) {   // not seen in the game; the context table is the main thread's
        g.other.fetch_add(1, std::memory_order_relaxed);
        g_pump(context);
        return;
    }
    const int64_t t0 = measure::now();
    int slot = -1;
    const bool wait = mayWait(context, t0, slot);
    if (wait) {
        g.left.fetch_add(1, std::memory_order_relaxed);
        if (!g_verify) return;
    } else if (slot >= 0) {
        g_lastPump[slot] = t0;
    }
    if (slot < 0) g.other.fetch_add(1, std::memory_order_relaxed);
    g_pump(context);
    const int64_t dt = measure::now() - t0;
    g.ticksAll.fetch_add(static_cast<uint64_t>(dt), std::memory_order_relaxed);
    if (wait) {
        g.ticksLeft.fetch_add(static_cast<uint64_t>(dt), std::memory_order_relaxed);
    } else if (slot >= 0 && !game::keepVanilla() &&
               field<int32_t>(game::gameState(), addr::GS_nGameSpeed) == kFastest) {
        g.pumped5.fetch_add(1, std::memory_order_relaxed);
        g.ticks5.fetch_add(static_cast<uint64_t>(dt), std::memory_order_relaxed);
    }
}

constexpr int kN = 7;
void take(uint64_t v[kN], uint64_t prev[kN]) {
    const uint64_t now[kN] = {g.calls.load(), g.left.load(), g.pumped5.load(), g.ticks5.load(),
                              g.ticksLeft.load(), g.other.load(), g.ticksAll.load()};
    for (int i = 0; i < kN; ++i) v[i] = now[i] - prev[i], prev[i] = now[i];
}

int32_t g_lastMonth = -1;
uint64_t g_prev[kN] = {};
int64_t g_days = 0;
void onDayEnd(int64_t) {
    ++g_days;
    const game::Ymd y = game::toYmd(game::currentDate());
    const int32_t m = y.year * 12 + y.month;
    if (m == g_lastMonth) return;
    const bool first = g_lastMonth < 0;
    g_lastMonth = m;
    uint64_t v[kN];
    take(v, g_prev);
    const int64_t days = g_days;
    g_days = 0;
    if (first || !days) return;
    const double ms = measure::msPerTick();
    const double perPumped = v[2] ? v[3] * ms / v[2] : 0.0;
    logf("pops_pacing %04d-%02d: %lld days, POPS_RunCallbacks %llu calls (%.1f a day), %s %llu, pumped at speed 5 %llu "
         "(%.3f ms each), %.1f ms in the library in all, other %llu",
         y.year, y.month, static_cast<long long>(days), v[0], double(v[0]) / days,
         g_verify ? "would leave out" : "left out", v[1], v[2], perPumped, v[6] * ms, v[5]);
    if (g_verify)
        logf("pops_pacing verify %04d-%02d: the calls it would leave out took %.1f ms (%.3f ms a game day, %.3f ms each)",
             y.year, y.month, v[4] * ms, v[4] * ms / days, v[1] ? v[4] * ms / v[1] : 0.0);
    else
        logf("pops_pacing %04d-%02d: estimated wait taken out %.1f ms (%.3f ms a game day; left-out calls x the time "
             "of a pumped one)", y.year, y.month, v[1] * perPumped, v[1] * perPumped / days);
}

} // namespace

bool installPopsPacing(bool verify, bool report) {
    g_verify = verify;
    g_interval = static_cast<int64_t>(kIntervalMs / measure::msPerTick());
    g_running = static_cast<int64_t>(kRunningMs / measure::msPerTick());
    void* orig = nullptr;
    if (!replaceImport("pops_api.dll", "POPS_RunCallbacks", reinterpret_cast<void*>(&hkPump), &orig)) return false;
    g_pump = reinterpret_cast<PumpFn>(orig);
    if (report || verify) tick::onDayEnd(&onDayEnd);
    return true;
}

} // namespace perf::patches
