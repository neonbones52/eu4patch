#include "Hook.h"

#include <MinHook.h>

#include "Game.h"
#include "Log.h"

namespace perf {

bool hookInit() {
    const MH_STATUS s = MH_Initialize();
    if (s != MH_OK && s != MH_ERROR_ALREADY_INITIALIZED) {
        logf("MH_Initialize failed (%d)", static_cast<int>(s));
        return false;
    }
    return true;
}

bool hook(uint64_t absolute, void* detour, void** original, const char* name) {
    return hookAt(game::rva(absolute), detour, original, name);
}

bool hookAt(void* t, void* detour, void** original, const char* name) {
    if (!t || MH_CreateHook(t, detour, original) != MH_OK || MH_EnableHook(t) != MH_OK) {
        logf("hook %s at %p failed", name, t);
        return false;
    }
    logf("hook %s at %p", name, t);
    return true;
}

} // namespace perf
