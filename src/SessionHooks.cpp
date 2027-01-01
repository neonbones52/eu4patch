#include "SessionHooks.h"

#include "Game.h"
#include "Hook.h"
#include "Log.h"

namespace perf::session {
namespace {

constexpr int kMax = 4;
void (*g_initBefore[kMax])() = {};
void (*g_initAfter[kMax])() = {};
int g_nInit = 0;

void (*g_init)(void*) = nullptr;
void hkInit(void* idler) {
    for (int i = 0; i < g_nInit; ++i)
        if (g_initBefore[i]) g_initBefore[i]();
    g_init(idler);
    for (int i = 0; i < g_nInit; ++i)
        if (g_initAfter[i]) g_initAfter[i]();
}

} // namespace

bool onInitGameData(void (*before)(), void (*after)()) {
    if (g_nInit == kMax) {
        logf("session::onInitGameData: too many subscribers");
        return false;
    }
    g_initBefore[g_nInit] = before;
    g_initAfter[g_nInit] = after;
    if (g_nInit++ > 0) return true;
    return hook(game::addr::InGameIdler_InitGameData, &hkInit, &g_init, "CInGameIdler::InitGameData");
}

} // namespace perf::session
