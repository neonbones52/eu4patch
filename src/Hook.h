#pragma once
// MinHook wrapper: one detour per game function, logged by name.
#include <cstdint>

namespace perf {

bool hookInit();
bool hook(uint64_t absolute, void* detour, void** original, const char* name);
bool hookAt(void* target, void* detour, void** original, const char* name);   // any function, e.g. an ntdll export

template <class Fn>
bool hook(uint64_t absolute, Fn* detour, Fn** original, const char* name) {
    return hook(absolute, reinterpret_cast<void*>(detour), reinterpret_cast<void**>(original), name);
}

template <class Fn>
bool hookAt(void* target, Fn* detour, Fn** original, const char* name) {
    return hookAt(target, reinterpret_cast<void*>(detour), reinterpret_cast<void**>(original), name);
}

} // namespace perf
