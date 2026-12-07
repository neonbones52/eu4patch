#pragma once
// MinHook wrapper: one detour per game function, logged by name.
#include <cstdint>

namespace perf {

bool hookInit();
bool hook(uint64_t absolute, void* detour, void** original, const char* name);
bool hookAt(void* target, void* detour, void** original, const char* name);   // any function, e.g. an ntdll export
// eu4.exe's import slot for dll!name (imported by name), or null. Needs no address of the game: any build has one.
void** importSlot(const char* dll, const char* name);
// Points eu4.exe's import slot at detour; *original gets what it held. The game's calls through that import (call
// [slot]) go to detour from their next call on; other modules calling the function are not touched.
bool replaceImport(const char* dll, const char* name, void* detour, void** original);

template <class Fn>
bool hook(uint64_t absolute, Fn* detour, Fn** original, const char* name) {
    return hook(absolute, reinterpret_cast<void*>(detour), reinterpret_cast<void**>(original), name);
}

template <class Fn>
bool hookAt(void* target, Fn* detour, Fn** original, const char* name) {
    return hookAt(target, reinterpret_cast<void*>(detour), reinterpret_cast<void**>(original), name);
}

} // namespace perf
