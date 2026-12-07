// saves, save_wake (GOG only; the game's work unchanged: docs/saves.md «save_wake»). Idea: Bellows' save_wake (MIT);
// the code is ours.
//
// While the main thread saves (RunSaveGameTask), loads (RunLoadGameTask), rebuilds its cached data
// (RecalculateCachedData) or makes a random New World (GenerateRNW), a tbb_thread keeps the loading screen alive by
// calling UpdateFunc(functor) (A: 0x1405C3EF0) until a stop byte is set: slot 0x40 of [[functor] + 0x58] with 0, then
// Sleep(50). When its work is done the main thread sets the stop byte and joins the thread through eu4.exe's import of
// tbb_thread_v3::join (A: RunSaveGameTask 0x1405CE001..0x1405CE00C and the others), so it waits for the rest of that
// sleep: 0 to 50 ms, ~25 ms on average, at the end of every save, load and rebuild.
//
// The patch hooks UpdateFunc: the same call with the same object, slot and argument, then a wait of at most 50 ms on a
// generation counter instead of the sleep. The join import is replaced: it bumps the counter (which wakes the helper;
// its loop then sees the stop byte and ends) and calls the real join. Race: a join that bumps before the helper read the
// counter would leave the helper waiting the whole 50 ms, so while a join runs the helper waits at most 1 ms. Joins of
// other threads (Stop, ThreadDestroyThread, ShutDown) only shorten a helper's wait to 1 ms while they run. Nothing of
// the game's state is read or written.
//
// save_timing=1 (or measure=1): a log line per join while a helper runs: how long the main thread waited in it.
#include <windows.h>

#include <atomic>
#include <cstdint>

#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "measure/Counters.h"
#include "patches/Patches.h"

#pragma comment(lib, "Synchronization.lib")

namespace perf::patches {
namespace {

namespace addr = game::addr;

constexpr DWORD kSleepMs = 50;       // the game's Sleep(50)
constexpr DWORD kDuringJoinMs = 1;   // while a join runs
constexpr uint32_t kTargetOffset = 0x58, kUpdateSlot = 0x40;

volatile LONG g_generation = 0;
volatile LONG g_joining = 0;
std::atomic<LONG> g_helpers{0};   // UpdateFunc calls running (a helper between update and wake)
std::atomic<uint64_t> g_updates{0}, g_woken{0}, g_timedOut{0};
bool g_timing = false;

using UpdateFn = bool (*)(void* functor);
UpdateFn g_update = nullptr;   // the game's (not called: the patch makes its call itself)
using UpdateCall = void (*)(void* target, int arg);

// Waits until the generation differs from `seen` or `ms` passed. True when woken.
bool waitFor(LONG seen, DWORD ms) {
    const int64_t start = measure::now();
    const double msPerTick = measure::msPerTick();
    for (;;) {
        if (g_generation != seen) return true;
        const double spent = (measure::now() - start) * msPerTick;
        if (spent >= ms) return false;
        LONG expected = seen;
        WaitOnAddress(const_cast<LONG*>(&g_generation), &expected, sizeof expected,
                      static_cast<DWORD>(ms - spent) + 1);
    }
}

bool hkUpdate(void* functor) {
    g_helpers.fetch_add(1);
    g_updates.fetch_add(1, std::memory_order_relaxed);
    const LONG seen = g_generation;
    // The game's call (A): rcx = [[functor] + 0x58], edx = 0, call [vtable + 0x40].
    void* owner = *static_cast<void**>(functor);
    void* target = game::field<void*>(owner, kTargetOffset);
    reinterpret_cast<UpdateCall>((*static_cast<void***>(target))[kUpdateSlot / sizeof(void*)])(target, 0);
    const bool woken = waitFor(seen, g_joining ? kDuringJoinMs : kSleepMs);
    (woken ? g_woken : g_timedOut).fetch_add(1, std::memory_order_relaxed);
    g_helpers.fetch_sub(1);
    return true;
}

using JoinFn = void (*)(void* thread);
JoinFn g_join = nullptr;
void hkJoin(void* thread) {
    InterlockedIncrement(&g_joining);
    InterlockedIncrement(&g_generation);
    WakeByAddressAll(const_cast<LONG*>(&g_generation));
    const bool helper = g_timing && g_helpers.load() > 0;
    const int64_t t0 = helper ? measure::now() : 0;
    g_join(thread);
    InterlockedDecrement(&g_joining);
    if (helper)
        logf("save_wake: a join waited %.2f ms for the loading-screen thread (updates so far %llu, woken %llu, full "
             "50 ms waits %llu)", (measure::now() - t0) * measure::msPerTick(), g_updates.load(), g_woken.load(),
             g_timedOut.load());
}

} // namespace

bool installSaveWake(bool timing) {
    if (!addr::LoadingScreen_UpdateFunc) {
        logf("save_wake: this build has not got its address (GOG only), the game's sleep stays");
        return true;
    }
    g_timing = timing;
    void* orig = nullptr;
    // The join first: until UpdateFunc is hooked, it only adds a wake nobody waits for.
    if (!replaceImport("tbb.dll", "?join@tbb_thread_v3@internal@tbb@@QEAAXXZ", reinterpret_cast<void*>(&hkJoin), &orig))
        return false;
    g_join = reinterpret_cast<JoinFn>(orig);
    return hook(addr::LoadingScreen_UpdateFunc, &hkUpdate, &g_update, "UpdateFunc (loading-screen helper)");
}

} // namespace perf::patches
