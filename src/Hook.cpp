#include "Hook.h"

#include <windows.h>

#include <MinHook.h>

#include <cstring>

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

void** importSlot(const char* dll, const char* name) {
    auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    for (auto* d = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); d->Name; ++d) {
        if (lstrcmpiA(reinterpret_cast<const char*>(base + d->Name), dll) != 0) continue;
        auto* names = reinterpret_cast<const IMAGE_THUNK_DATA64*>(base + d->OriginalFirstThunk);
        auto* slots = reinterpret_cast<void**>(base + d->FirstThunk);
        for (size_t i = 0; names[i].u1.AddressOfData; ++i) {
            if (IMAGE_SNAP_BY_ORDINAL64(names[i].u1.Ordinal)) continue;
            const auto* byName = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names[i].u1.AddressOfData);
            if (std::strcmp(reinterpret_cast<const char*>(byName->Name), name) == 0) return &slots[i];
        }
    }
    return nullptr;
}

bool replaceImport(const char* dll, const char* name, void* detour, void** original) {
    void** slot = importSlot(dll, name);
    DWORD old = 0;
    if (!slot || !*slot || !VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) {
        logf("import %s!%s %s", dll, name, slot ? "could not be replaced" : "not found");
        return false;
    }
    *original = *slot;
    // one aligned 8-byte store: a call through the slot on another thread sees the old or the new pointer
    InterlockedExchangePointer(slot, detour);
    VirtualProtect(slot, sizeof(void*), old, &old);
    logf("import %s!%s replaced (slot %p)", dll, name, static_cast<void*>(slot));
    return true;
}

} // namespace perf
