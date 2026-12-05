// days_per_frame. At speed 5 the game runs exactly one day per main-loop frame: Idle executes the day queued by the
// previous frame, then the GUI views, the map and the frame (~20 ms), and Tick queues the next day. After an outermost
// Idle that queued a day the frame has been drawn and the state is the start of the next frame, where the game itself
// runs queued days. So the patch runs that day right there and queues the next with Tick, up to days - 1 times; the
// last queued day runs at the start of the next frame as usual.
//
// Two things the game does between Post and execution have to be done by hand: CSession::Post gives the command to
// the server, and the session sees it only after the server sends it on (vtable +0x40, as RenderFrameIfNeeded does).
// Running days in the middle of Idle (right after Tick) crashed the map render that followed: docs/PATCHES.md.
//
// Stops when the game is paused (player, pausing windows), the speed changes, or in multiplayer.
#include <windows.h>

#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "measure/Counters.h"
#include "patches/Patches.h"

namespace perf::patches {
namespace {

namespace addr = game::addr;
using game::field;
using game::rva;

int g_days = 1;
thread_local int t_idleDepth = 0;

void runExtraDays(void* idler) {
    void* gs = game::gameState();
    // Speed 5 only, and only when this frame's Tick queued a day (it zeroes _vTick then).
    if (!gs || field<int>(gs, addr::GS_nGameSpeed) != 4 || field<float>(gs, addr::GS_vTick) != 0.0f) return;
    void* owner = field<void*>(gs, addr::GS_pGraphicsOwner);
    void* speed = field<void*>(idler, addr::Idler_pGameSpeed);
    void* app = owner ? field<void*>(owner, addr::Idler_pApplication) : nullptr;
    void* session = app ? field<void*>(app, addr::App_pSession) : nullptr;
    void* server = session ? field<void*>(session, addr::Session_pServer) : nullptr;
    if (!speed || !server) return;
    using BoolFn = bool (*)(void*);
    if (reinterpret_cast<BoolFn>(rva(addr::EU3Idler_IsMultiplayerWithPlayers))(owner)) return;
    const auto paused = reinterpret_cast<BoolFn>(rva(addr::GameSpeed_IsActuallyPaused));
    const auto update = reinterpret_cast<void (*)(void*)>(rva(addr::EU4Application_Update));
    const auto tick = reinterpret_cast<void (*)(void*, float)>(rva(addr::GameState_Tick));
    const auto send = reinterpret_cast<void (*)(void*, bool)>((*static_cast<void* const* const*>(server))[addr::ServerVt_Send / 8]);

    for (int k = 1; k < g_days; ++k) {
        if (paused(speed)) break;
        const int32_t before = game::currentDate();
        const int64_t t0 = measure::now();
        send(server, true);   // the queued day goes from the server to the session
        update(app);          // and runs
        if (game::currentDate() == before) {
            measure::add(measure::DpfNoAdvance);
            break;
        }
        measure::add(measure::ExtraDays, measure::now() - t0);
        if (paused(speed) || field<int>(gs, addr::GS_nGameSpeed) != 4) break;
        tick(gs, 0.0f);       // queue the next one, as Idle does
        if (field<float>(gs, addr::GS_vTick) != 0.0f) break;
    }
}

void (*g_idle)(void*, bool) = nullptr;
void hkIdle(void* idler, bool run) {
    ++t_idleDepth;
    g_idle(idler, run);
    --t_idleDepth;
    // Frames drawn inside a day nest here with run == false and are left alone.
    if (t_idleDepth == 0 && run) runExtraDays(idler);
}

} // namespace

bool installDaysPerFrame(int days) {
    g_days = days;
    logf("patch days_per_frame: %d at speed 5%s", days, days <= 1 ? " (off, as the game)" : "");
    if (days <= 1) return true;
    return hook(addr::InGameIdler_Idle, &hkIdle, &g_idle, "CInGameIdler::Idle");
}

} // namespace perf::patches
