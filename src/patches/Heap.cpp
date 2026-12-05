// heap: the game's heap on mimalloc, optionally on large (2 MB) pages. The game ~2.8 GB on 4 KB pages misses the TLB
// a lot: the main thread spends ~17% of its cycles in page walks (VTune). Large pages keep the
// whole heap in the STLB and the page tables out of L3. The game computes exactly what it did: only where its memory
// comes from changes.
//
// How. eu4.exe's static CRT allocates through four KERNEL32 imports, each called by one CRT function (A): HeapAlloc
// (_malloc_base, _calloc_base), HeapFree (_free_base), HeapReAlloc (_realloc_base, flags 0), HeapSize (_msize_base),
// always on the process heap (__acrt_heap = GetProcessHeap()). The HeapAlloc slot of eu4.exe's import table goes to
// mimalloc. Free / realloc / size are hooked in ntdll (RtlFreeHeap, RtlReAllocateHeap, RtlSizeHeap), for the whole
// process: a block the game allocated may be freed by another DLL with its own CRT, and must then still go back to
// mimalloc. Blocks that are not mimalloc's go on to the real heap.
//
// When. Before eu4.exe's CRT starts, so from DllMain (version.dll is an import of eu4.exe: its DllMain runs before the
// exe's entry point). mimalloc reads its options in its own TLS callback, before any CRT initializer of this DLL; the
// heap mode is therefore read in an earlier TLS callback (.CRT$XLAM sorts before mimalloc's .CRT$XLB) and large pages
// requested through MIMALLOC_ALLOW_LARGE_OS_PAGES there. Large pages need the "Lock pages in memory" right
// (tools/grant_lock_pages.ps1); without it mimalloc uses normal pages, which heapReport() logs.
//
// EU4Perf.ini [patches] heap = game (off) | mimalloc | mimalloc_large.
#include <windows.h>

#include <psapi.h>

#include <mimalloc.h>

#include <cstring>
#include <string>

#include "Hook.h"
#include "Log.h"
#include "patches/Patches.h"

namespace perf::patches {
namespace {

enum Mode { kGame, kMimalloc, kMimallocLarge };
const char* const kModeNames[] = {"game", "mimalloc", "mimalloc_large"};
const char kLargePagesEnv[] = "MIMALLOC_ALLOW_LARGE_OS_PAGES";

Mode g_mode = kGame;
HANDLE g_processHeap = nullptr;
bool g_installed = false;
std::string g_installNote;   // DllMain runs before the log is open: heapReport() writes this out

// --- Early: TLS callback, before any CRT initializer (no CRT, KERNEL32 only) ----------------------------------------

bool exeIsEu4() {
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    const wchar_t* name = path;
    for (const wchar_t* p = path; *p; ++p)
        if (*p == L'\\' || *p == L'/') name = p + 1;
    return lstrcmpiW(name, L"eu4.exe") == 0;
}

Mode readMode() {
    char ini[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameA(nullptr, ini, MAX_PATH);
    DWORD cut = n;
    while (cut > 0 && ini[cut - 1] != '\\' && ini[cut - 1] != '/') --cut;
    lstrcpynA(ini + cut, "EU4Perf.ini", MAX_PATH - static_cast<int>(cut));
    char v[32] = {};
    GetPrivateProfileStringA("patches", "heap", "", v, sizeof v, ini);
    if (!v[0]) {
        WritePrivateProfileStringA("patches", "heap", kModeNames[kGame], ini);
        return kGame;
    }
    for (int m = kGame; m <= kMimallocLarge; ++m)
        if (lstrcmpiA(v, kModeNames[m]) == 0) return static_cast<Mode>(m);
    return kGame;
}

void NTAPI earlyTls(PVOID, DWORD reason, PVOID) {
    if (reason != DLL_PROCESS_ATTACH || !exeIsEu4()) return;
    g_mode = readMode();
    if (g_mode == kMimallocLarge) SetEnvironmentVariableA(kLargePagesEnv, "1");
}

// --- The hooks -------------------------------------------------------------------------------------------------------

using AllocFn = LPVOID(WINAPI*)(HANDLE, DWORD, SIZE_T);
AllocFn g_alloc = nullptr;
LPVOID WINAPI hkAlloc(HANDLE heap, DWORD flags, SIZE_T size) {
    if (heap != g_processHeap || (flags & ~(HEAP_ZERO_MEMORY | HEAP_NO_SERIALIZE))) return g_alloc(heap, flags, size);
    return (flags & HEAP_ZERO_MEMORY) ? mi_zalloc(size) : mi_malloc(size);
}

using RtlFreeFn = BOOLEAN(NTAPI*)(PVOID, ULONG, PVOID);
RtlFreeFn g_free = nullptr;
BOOLEAN NTAPI hkFree(PVOID heap, ULONG flags, PVOID p) {
    if (p && mi_is_in_heap_region(p)) {
        mi_free(p);
        return TRUE;
    }
    return g_free(heap, flags, p);
}

using RtlReAllocFn = PVOID(NTAPI*)(PVOID, ULONG, PVOID, SIZE_T);
RtlReAllocFn g_realloc = nullptr;
PVOID NTAPI hkReAlloc(PVOID heap, ULONG flags, PVOID p, SIZE_T size) {
    if (!p || !mi_is_in_heap_region(p)) return g_realloc(heap, flags, p, size);
    if (flags & HEAP_REALLOC_IN_PLACE_ONLY) return mi_expand(p, size);
    const size_t old = mi_usable_size(p);
    void* q = mi_realloc(p, size ? size : 1);
    // HeapReAlloc zeroes from the old requested size, mimalloc only knows the usable one; the game's CRT never asks.
    if (q && (flags & HEAP_ZERO_MEMORY) && size > old) std::memset(static_cast<char*>(q) + old, 0, size - old);
    return q;
}

using RtlSizeFn = SIZE_T(NTAPI*)(PVOID, ULONG, const void*);
RtlSizeFn g_size = nullptr;
SIZE_T NTAPI hkSize(PVOID heap, ULONG flags, const void* p) {
    if (p && mi_is_in_heap_region(p)) return mi_usable_size(p);
    return g_size(heap, flags, p);
}

// eu4.exe's import slot for KERNEL32!name, or null.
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

// SeLockMemoryPrivilege in this process's token: absent, present but disabled, or enabled (mimalloc enables it when
// large pages are asked for).
const char* lockMemoryPrivilegeState() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return "unknown";
    LUID luid{};
    const char* state = "not held (tools/grant_lock_pages.ps1)";
    DWORD size = 0;
    GetTokenInformation(token, TokenPrivileges, nullptr, 0, &size);
    std::string buf(size, '\0');
    if (size && LookupPrivilegeValueW(nullptr, L"SeLockMemoryPrivilege", &luid) &&
        GetTokenInformation(token, TokenPrivileges, buf.data(), size, &size)) {
        const auto* tp = reinterpret_cast<const TOKEN_PRIVILEGES*>(buf.data());
        for (DWORD i = 0; i < tp->PrivilegeCount; ++i) {
            const LUID& l = tp->Privileges[i].Luid;
            if (l.LowPart == luid.LowPart && l.HighPart == luid.HighPart)
                state = (tp->Privileges[i].Attributes & SE_PRIVILEGE_ENABLED) ? "enabled" : "held, not enabled";
        }
    }
    CloseHandle(token);
    return state;
}

// Whether mimalloc hands out memory on large pages: one fresh 1 MB block, touched, asked of the working set.
const char* largePageProbe() {
    void* p = mi_malloc(1 << 20);
    if (!p) return "probe allocation failed";
    static_cast<volatile char*>(p)[0] = 1;
    PSAPI_WORKING_SET_EX_INFORMATION info{};
    info.VirtualAddress = p;
    const char* r = "unknown";
    if (QueryWorkingSetEx(GetCurrentProcess(), &info, sizeof info))
        r = info.VirtualAttributes.Valid ? (info.VirtualAttributes.LargePage ? "LARGE (2 MB) pages" : "normal 4 KB pages")
                                         : "page not resident";
    mi_free(p);
    return r;
}

} // namespace

// .CRT$XLAM: after the CRT's __xl_a (.CRT$XLA), before mimalloc's TLS callback (.CRT$XLB).
extern "C" {
#pragma comment(linker, "/INCLUDE:_tls_used")
#pragma comment(linker, "/INCLUDE:eu4perf_tls_heap")
#pragma const_seg(".CRT$XLAM")
extern const PIMAGE_TLS_CALLBACK eu4perf_tls_heap;
const PIMAGE_TLS_CALLBACK eu4perf_tls_heap = &earlyTls;
#pragma const_seg()
}

bool installHeap() {
    SetEnvironmentVariableA(kLargePagesEnv, nullptr);   // read by mimalloc already; not for child processes
    if (g_mode == kGame) return true;
    g_processHeap = GetProcessHeap();
    if (!hookInit()) {
        g_installNote = "MH_Initialize failed";
        return false;
    }
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    void** slot = importSlot("KERNEL32.dll", "HeapAlloc");
    if (!ntdll || !slot) {
        g_installNote = slot ? "ntdll not found" : "HeapAlloc import of eu4.exe not found";
        return false;
    }
    // The release side first: once eu4.exe allocates from mimalloc, every free in the process must recognise it.
    bool ok = hookAt(GetProcAddress(ntdll, "RtlFreeHeap"), &hkFree, &g_free, "ntdll!RtlFreeHeap");
    ok &= hookAt(GetProcAddress(ntdll, "RtlReAllocateHeap"), &hkReAlloc, &g_realloc, "ntdll!RtlReAllocateHeap");
    ok &= hookAt(GetProcAddress(ntdll, "RtlSizeHeap"), &hkSize, &g_size, "ntdll!RtlSizeHeap");
    if (!ok) {
        g_installNote = "an ntdll hook failed, heap left to the game";
        return false;   // hooks that went in only pass foreign blocks on: harmless
    }
    DWORD old = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) {
        g_installNote = "VirtualProtect on the import table failed";
        return false;
    }
    g_alloc = reinterpret_cast<AllocFn>(*slot);
    *slot = reinterpret_cast<void*>(&hkAlloc);
    VirtualProtect(slot, sizeof(void*), old, &old);
    g_installed = true;
    return true;
}

bool heapActive() { return g_installed; }

void heapReport() {
    if (g_mode == kGame) {
        logf("patch heap: game (off)");
        return;
    }
    logf("patch heap: %s, %s%s%s", kModeNames[g_mode], g_installed ? "installed before the game's CRT" : "NOT installed",
         g_installNote.empty() ? "" : ": ", g_installNote.c_str());
    if (!g_installed) return;
    logf("  mimalloc %d, SeLockMemoryPrivilege %s, large page minimum %zu KB, probe block on %s", mi_version(),
         lockMemoryPrivilegeState(), GetLargePageMinimum() / 1024, largePageProbe());
}

} // namespace perf::patches
