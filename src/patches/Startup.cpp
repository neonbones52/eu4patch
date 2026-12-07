// startup: the game's start-up (double click to main menu) without changing what it loads. docs/startup.md.
//
// 1. The file checksum waits until the databases are loaded. CCreateChecksumTask (a worker thread) runs
//    CVersion::SetupFromManifestFile: it opens, reads and hashes every file of checksum_manifest.txt, in parallel with
//    CEU4Application::LoadDatabases on the loading thread. Every PhysFS open and close takes the VFS's global spin lock
//    (FileMutex), so the two fight over it: ~13% of the loading thread spun in __TBB_LockByte (VTune). Afterwards the
//    checksum runs alone (~2 s on a worker) and is ready long before the main menu asks for it. The checksum itself is
//    the same. Idea and hook points (the task, LoadDatabases) from EU4 Performance Accelerator by nsYW,
//    https://github.com/nsYW/EU4-Perf-Accelerator (src/games/eu4/native/parser_accel.cpp, MIT; THIRD_PARTY_NOTICES.txt).
//
// 2. CProvinceTemplate::CalculateNeighborPaths writes its own call stack to a log at every start: PdxTraceCallStack
//    loads the symbols of every module of the process first (dbghelp; the GOG folder has eu4.pdb, 265 MB), ~0.6 s of the
//    loading thread. The string it fills was made empty by the caller and is used only for that log line; from that one
//    call site the patch returns at once and the line is logged empty.
//
// 3. The modifier picture verifier does not spin. A worker drains the queue of modifiers the loading thread fills and
//    checks that each one's pictures exist; with the queue empty it takes and drops the queue's mutex in a tight loop
//    (a whole core for ~10 s), starving the loading thread that pushes into it, and its CPdxSystem::FileExists calls take
//    the VFS lock too. The patch runs its own loop: take the mutex, empty the queue, and sleep 1 ms while it is empty;
//    the pictures are not checked. That check only writes "The image for '...' does not exist as a picture!" to
//    error.log - none in the vanilla game (2026-12-06); with mods, startup=0 brings it back. Ends as the game's does:
//    when it sees _bCanQuit with an empty queue.
#include <windows.h>

#include <intrin.h>

#include <atomic>
#include <cstdint>

#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "patches/Patches.h"

namespace perf::patches {
namespace {

namespace addr = game::addr;
using game::rva;

// Longest wait for LoadDatabases: if it never comes back (or ran before the hooks went in), the checksum runs anyway.
constexpr DWORD kChecksumWaitMs = 60000;

HANDLE g_databasesLoaded = nullptr;
std::atomic<bool> g_waitLogged{false};

// void CEU4Application::InitEU4(this, double) (B): the loading thread's whole work; when it returns, loading is done.
void (*g_initEU4)(void*, double) = nullptr;
void hkInitEU4(void* app, double d) {
    g_initEU4(app, d);
    onLoadingDone();
}

void (*g_loadDatabases)(void*) = nullptr;
void hkLoadDatabases(void* app) {
    g_loadDatabases(app);
    SetEvent(g_databasesLoaded);
}

// (CVersion*, const CString* manifest); the two register arguments beyond are passed on as they came.
uint64_t (*g_setupFromManifest)(void*, void*, void*, void*) = nullptr;
uint64_t hkSetupFromManifest(void* version, void* manifest, void* a3, void* a4) {
    LARGE_INTEGER f{}, t0{}, t1{}, t2{};
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    const DWORD w = WaitForSingleObject(g_databasesLoaded, kChecksumWaitMs);
    QueryPerformanceCounter(&t1);
    const uint64_t r = g_setupFromManifest(version, manifest, a3, a4);
    QueryPerformanceCounter(&t2);
    if (!g_waitLogged.exchange(true)) {
        const double ms = 1000.0 / static_cast<double>(f.QuadPart);
        logf("startup: file checksum waited %.0f ms for the databases%s, then hashed in %.0f ms",
             (t1.QuadPart - t0.QuadPart) * ms, w == WAIT_TIMEOUT ? " (TIMEOUT)" : "", (t2.QuadPart - t1.QuadPart) * ms);
    }
    return r;
}

void* (*g_trace)(void*, int, int) = nullptr;
void* hkTrace(void* out, int skip, int depth) {
    if (_ReturnAddress() == rva(addr::Ret_CalculateNeighborPaths_TraceCallStack)) return out;
    return g_trace(out, skip, depth);
}

using MtxFn = int (*)(void*);

void (*g_verifier)(void*) = nullptr;
void hkVerifier(void* task) {
    auto* data = static_cast<uint8_t*>(game::field<void*>(task, addr::PVTask_pData));
    void* mutex = game::field<void*>(data, addr::PVData_pMutex);
    const auto lock = reinterpret_cast<MtxFn>(rva(addr::Mtx_lock));
    const auto unlock = reinterpret_cast<MtxFn>(rva(addr::Mtx_unlock));
    for (;;) {
        if (lock(mutex) != 0) {   // as the game: on a lock error it gives up (std::_Throw_C_error)
            g_verifier(task);
            return;
        }
        int& n = *reinterpret_cast<int*>(data + addr::PVData_nQueue);
        const bool had = n != 0;
        n = 0;
        const bool quit = *reinterpret_cast<volatile bool*>(data + addr::PVData_bCanQuit);
        unlock(mutex);
        if (quit && !had) return;
        if (!had) Sleep(1);
    }
}

} // namespace

// The start-up parts that work only while loading end here, and report.
void onLoadingDone() {
    logf("startup: loading done (InitEU4 returned)");   // tools/startup_timeline.py waits for this line
    endStartupTriggers();
    endStartupVfs();
    reportStartupMeta();
    reportStartupZip();
    reportStartupMusic();
    reportModifierDefs();
}

bool installStartup() {
    g_databasesLoaded = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_databasesLoaded) return false;
    // LoadDatabases first: the checksum must never wait for a hook that is not there.
    bool ok = hook(addr::EU4Application_LoadDatabases, &hkLoadDatabases, &g_loadDatabases,
                   "CEU4Application::LoadDatabases");
    if (ok) ok &= hook(addr::Version_SetupFromManifestFile, &hkSetupFromManifest, &g_setupFromManifest,
                       "CVersion::SetupFromManifestFile");
    ok &= hook(addr::EU4Application_InitEU4, &hkInitEU4, &g_initEU4, "CEU4Application::InitEU4");
    ok &= hook(addr::PdxTraceCallStack, &hkTrace, &g_trace, "PdxTraceCallStack");
    ok &= hook(addr::ModifierPictureVerifierTask_Run, &hkVerifier, &g_verifier, "CModifierPictureVerifierTask::operator()");
    return ok;
}

} // namespace perf::patches
