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
// (tools/grant_lock_pages.ps1); without it (or with no free large page) the option is not set at all and
// mimalloc_large runs as mimalloc (largePagesAvailable(); heapReport() logs why). If mimalloc runs out of memory, the
// block comes from the game's heap instead: the game does not survive a null.
//
// EU4Perf.ini [patches] heap = game (off) | mimalloc | mimalloc_large.
#include <windows.h>

#include <psapi.h>

#include <mimalloc.h>

#include <atomic>
#include <cstring>
#include <string>

#include "Hook.h"
#include "Log.h"
#include "patches/Patches.h"

namespace perf::patches {
namespace {

// mimalloc_fixed: as mimalloc_large, but blocks of 1 MiB and more stay in the game's heap (kBigBlock).
enum Mode { kGame, kMimalloc, kMimallocLarge, kMimallocFixed };
const char* const kModeNames[] = {"game", "mimalloc", "mimalloc_large", "mimalloc_fixed"};
const char kLargePagesEnv[] = "MIMALLOC_ALLOW_LARGE_OS_PAGES";

Mode g_mode = kGame;
constexpr SIZE_T kBigBlock = SIZE_T{1} << 20;   // mimalloc_fixed (see hkAlloc)
SIZE_T g_bigBlock = ~SIZE_T{0};                 // kBigBlock with mimalloc_fixed, else no limit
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
    if (!v[0]) {   // the default since 1.0.5: without the large-page right it runs as mimalloc (largePagesAvailable)
        WritePrivateProfileStringA("patches", "heap", kModeNames[kMimallocLarge], ini);
        return kMimallocLarge;
    }
    for (int m = kGame; m <= kMimallocFixed; ++m)
        if (lstrcmpiA(v, kModeNames[m]) == 0) return static_cast<Mode>(m);
    return kGame;
}

// Why mimalloc_large runs on normal pages, or null. mimalloc itself, when large pages are asked for and the right is
// missing, only warns and keeps the option on: arenas are then committed whole up front (arena_eager_commit=2 with
// allow_large_os_pages; ~1 GB at start, ~+0.9 GB at the peak, measured 2026-12-06) and every OS allocation retries
// MEM_LARGE_PAGES. So the option is set only after one large page was really obtained; otherwise mimalloc_large is
// mimalloc.
const char* g_largeNote = nullptr;

bool largePagesAvailable() {
    const SIZE_T large = GetLargePageMinimum();
    if (!large) {
        g_largeNote = "no large page support";
        return false;
    }
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
        g_largeNote = "OpenProcessToken failed";
        return false;
    }
    TOKEN_PRIVILEGES tp{};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    // AdjustTokenPrivileges succeeds without the right, with ERROR_NOT_ALL_ASSIGNED.
    const bool enabled = LookupPrivilegeValueW(nullptr, L"SeLockMemoryPrivilege", &tp.Privileges[0].Luid) &&
                         AdjustTokenPrivileges(token, FALSE, &tp, 0, nullptr, nullptr) &&
                         GetLastError() == ERROR_SUCCESS;
    CloseHandle(token);
    if (!enabled) {
        g_largeNote = "SeLockMemoryPrivilege not held (tools/grant_lock_pages.ps1)";
        return false;
    }
    void* p = VirtualAlloc(nullptr, large, MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES, PAGE_READWRITE);
    if (!p) {
        g_largeNote = "no free large page (physical memory fragmented)";
        return false;
    }
    VirtualFree(p, 0, MEM_RELEASE);
    return true;
}

void NTAPI earlyTls(PVOID, DWORD reason, PVOID) {
    if (reason != DLL_PROCESS_ATTACH || !exeIsEu4()) return;
    g_mode = readMode();
    if (g_mode == kMimallocFixed) g_bigBlock = kBigBlock;
    if ((g_mode == kMimallocLarge || g_mode == kMimallocFixed) && largePagesAvailable())
        SetEnvironmentVariableA(kLargePagesEnv, "1");
}

// --- The hooks -------------------------------------------------------------------------------------------------------

// After mimalloc fails, new blocks come from the game's heap for a second: a failing mimalloc allocation is slow (it
// searches its arenas and retries the OS), and asking it again for every block made a load 5x slower (mimalloc limited
// to 1 GB with MIMALLOC_RESERVE_OS_MEMORY + MIMALLOC_DISALLOW_OS_ALLOC, 2026-12-06). Zero in normal play: one relaxed load.
std::atomic<ULONGLONG> g_miPausedUntil{0};

bool miPaused() {
    const ULONGLONG until = g_miPausedUntil.load(std::memory_order_relaxed);
    return until && GetTickCount64() < until;
}

void miFailed() { g_miPausedUntil.store(GetTickCount64() + 1000, std::memory_order_relaxed); }

// heap=mimalloc_fixed: blocks of 1 MiB and more stay in the game's heap. The game reads some big arrays without a bounds check (Bellows found
// the province array, 0x2E10 bytes a province, read past its end by a mod's province id beyond the map): in the Windows
// heap such a read lands in other memory and goes unnoticed, as in vanilla, while a big mimalloc block ends at reserved
// but uncommitted memory of its arena, so the same read crashes every time (a crash on loading a second save with
// heap=mimalloc / mimalloc_large and not with heap=game, GitHub report 2026-12-09, a setup with many mods and DLC).
// The small objects, where the heap's speed is, stay in mimalloc. An opt-in mode: the big arrays (the provinces, ~57 MB)
// then lose the large pages, so the default modes keep every block in mimalloc.

using AllocFn = LPVOID(WINAPI*)(HANDLE, DWORD, SIZE_T);
AllocFn g_alloc = nullptr;
LPVOID WINAPI hkAlloc(HANDLE heap, DWORD flags, SIZE_T size) {
    if (heap != g_processHeap || (flags & ~(HEAP_ZERO_MEMORY | HEAP_NO_SERIALIZE))) return g_alloc(heap, flags, size);
    if (size >= g_bigBlock || miPaused()) return g_alloc(heap, flags, size);
    void* p = (flags & HEAP_ZERO_MEMORY) ? mi_zalloc(size) : mi_malloc(size);
    if (p) return p;
    // mimalloc out of memory: the game's heap may still have room, and the game does not survive a null.
    // Frees tell the two apart (mi_is_in_heap_region).
    miFailed();
    return g_alloc(heap, flags, size);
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
    void* q = nullptr;
    if (size < g_bigBlock && !miPaused()) {
        q = mi_realloc(p, size ? size : 1);
        if (!q) miFailed();
    }
    if (!q) {   // a big block, or mimalloc out of memory (p is still valid): move the block to the game's heap
        q = g_alloc(g_processHeap, 0, size ? size : 1);
        if (!q) return nullptr;
        std::memcpy(q, p, old < size ? old : size);
        mi_free(p);
    }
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
    if (g_largeNote) logf("  large pages not asked for: %s; running as mimalloc on normal pages", g_largeNote);
    logf("  mimalloc %d, SeLockMemoryPrivilege %s, large page minimum %zu KB, probe block on %s", mi_version(),
         lockMemoryPrivilegeState(), GetLargePageMinimum() / 1024, largePageProbe());
    if (g_mode == kMimallocFixed) logf("  blocks of %zu KB and more stay in the game's heap", kBigBlock / 1024);
}

} // namespace perf::patches
