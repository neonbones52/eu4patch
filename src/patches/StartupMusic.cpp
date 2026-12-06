// startup_music: the music files' metadata read on worker threads while the main thread goes on. docs/startup.md.
//
// For every music asset AudioMusicCreate makes the entity and then calls AudioMusicOpen(desc, true): it reads the whole
// .ogg into memory (from a DLC zip: inflating it - 600 MB on GOG, 3.3 GB with the Steam copy's language-lesson DLCs),
// opens it with vorbisfile and writes four fields of the entity's SMusicDesc (channels, rate, total PCM, total time),
// and AudioMusicCreate at once throws the file away (ov_clear, delete). All on the main thread before the loading thread
// starts: ~1 s on GOG with startup_zip, ~6 s on the Steam copy.
//
// Inside LoadAssetsAudio the patch hands these calls - recognised by their return address in AudioMusicCreate - to
// worker threads (one per core but one) and returns nullptr, so AudioMusicCreate skips its own ov_clear/delete; the worker runs the
// game's own AudioMusicOpen on the same desc and then does that ov_clear/delete. When LoadAssetsAudio returns, the
// patch waits for all of them: from then on the entities are as the game leaves them. Same function, same input, the
// same four fields; only when they are written changes. Nothing reads them before that (B): AudioMusicCreate inserts the
// entity into the audio context's map before AudioMusicOpen and returns it; its caller, CAssetFactoryAudio::ReadMember,
// does not use the result; the global g_bReloadingAudio that ReadMember sets around the call is read by AudioMusicCreate
// before AudioMusicOpen, not by AudioMusicOpen. AudioMusicOpen opens files through the game's VFS (its own lock), PhysFS
// and vorbisfile on a per-file OggVorbis_File - as the loading thread does in parallel with the main thread later.
// AudioMusicPlayHandle's calls (playing music) are left alone.
#include <windows.h>

#include <atomic>
#include <cstring>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#include <intrin.h>

#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "patches/Patches.h"

namespace perf::patches {
namespace {

namespace addr = game::addr;

// Worker threads: one per core but one (the main thread only waits for them), 2..8 - each holds up to two copies of
// a music file (the game's buffer and startup_zip's shadow).
int workerCount() {
    const unsigned n = std::thread::hardware_concurrency();
    return n <= 3 ? 2 : (n - 1 > 8 ? 8 : static_cast<int>(n - 1));
}
int g_workerCount = 4;
constexpr size_t kOggVorbisFileSize = 0x350;   // AudioMusicOpen's operator new, AudioMusicCreate's sized delete (A)

using OpenFn = void* (*)(void* desc, bool inMemory);
using ClearFn = int (*)(void* ovf);
using DeleteFn = void (*)(void* p, size_t n);
OpenFn g_open = nullptr;
ClearFn g_ovClear = nullptr;
DeleteFn g_delete = nullptr;
// (AudioContextAUDIO*, bool, const char*, const char*, CArray<CString>*, const char*) (B), void
void (*g_loadAssetsAudio)(void*, bool, void*, void*, void*, void*) = nullptr;
bool g_installed = false;
bool g_verify = false;

// SMusicDesc (A: AudioMusicCreate copies it as raw qwords): name and path are char arrays, then volume, total PCM,
// total time, channels and rate - the fields AudioMusicOpen writes are in [0xC8, 0xE0).
constexpr size_t kDescSize = 0xE0, kFieldsAt = 0xC8;
struct Check {
    void* desc;
    uint8_t game[kDescSize - kFieldsAt];
};
std::vector<Check> g_checks;   // startup_verify: the game's own result, on a copy of the desc
uint64_t g_mismatch = 0;

std::atomic<DWORD> g_deferThread{0};   // the thread inside LoadAssetsAudio whose calls are deferred, 0 = none
std::mutex g_mutex;
std::condition_variable g_wake;
std::deque<void*> g_queue;
bool g_closing = false;
std::vector<std::thread> g_workers;
std::atomic<uint64_t> g_deferred{0};
double g_waitedMs = 0, g_loadMs = 0;

void worker() {
    for (;;) {
        void* desc = nullptr;
        {
            std::unique_lock<std::mutex> lock(g_mutex);
            g_wake.wait(lock, [] { return g_closing || !g_queue.empty(); });
            if (g_queue.empty()) return;
            desc = g_queue.front();
            g_queue.pop_front();
        }
        // What AudioMusicCreate does with the result: ov_clear and delete it.
        if (void* ovf = g_open(desc, true)) {
            g_ovClear(ovf);
            g_delete(ovf, kOggVorbisFileSize);
        }
    }
}

// AudioMusicFileAUDIOFILE* AudioMusicOpen(SMusicDesc*, bool inMemory)
void* hkOpen(void* desc, bool inMemory) {
    if (!inMemory || g_deferThread.load(std::memory_order_relaxed) != GetCurrentThreadId() ||
        _ReturnAddress() != game::rva(addr::Ret_AudioMusicCreate_Open))
        return g_open(desc, inMemory);
    if (g_verify) {   // the game's result on a copy, now, on this thread
        alignas(16) uint8_t copy[kDescSize];
        memcpy(copy, desc, kDescSize);
        if (void* ovf = g_open(copy, true)) {
            g_ovClear(ovf);
            g_delete(ovf, kOggVorbisFileSize);
        }
        Check c{desc, {}};
        memcpy(c.game, copy + kFieldsAt, sizeof c.game);
        g_checks.push_back(c);
    }
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_workers.empty()) {
            g_closing = false;
            for (int i = 0; i < g_workerCount; ++i) g_workers.emplace_back(worker);
        }
        g_queue.push_back(desc);
    }
    g_wake.notify_one();
    g_deferred.fetch_add(1, std::memory_order_relaxed);
    return nullptr;   // AudioMusicCreate then skips its ov_clear/delete; the worker does them
}

void hkLoadAssetsAudio(void* a1, bool a2, void* a3, void* a4, void* a5, void* a6) {
    LARGE_INTEGER f{}, t0{}, t1{}, t2{};
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    const DWORD prev = g_deferThread.exchange(GetCurrentThreadId());
    g_loadAssetsAudio(a1, a2, a3, a4, a5, a6);
    g_deferThread.store(prev);
    QueryPerformanceCounter(&t1);
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_closing = true;
    }
    g_wake.notify_all();
    for (auto& t : g_workers) t.join();
    g_workers.clear();
    QueryPerformanceCounter(&t2);
    for (const Check& c : g_checks)
        if (memcmp(static_cast<uint8_t*>(c.desc) + kFieldsAt, c.game, sizeof c.game) != 0 && g_mismatch++ < 16)
            logf("startup_music: %.120s DIFFERS", static_cast<const char*>(c.desc) + 0x40);
    g_checks.clear();
    g_loadMs += (t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart;
    g_waitedMs += (t2.QuadPart - t1.QuadPart) * 1000.0 / f.QuadPart;
}

} // namespace

bool installStartupMusic(bool verify) {
    g_verify = verify;
    g_workerCount = workerCount();
    g_ovClear = reinterpret_cast<ClearFn>(game::rva(addr::Ogg_Clear));
    g_delete = reinterpret_cast<DeleteFn>(game::rva(addr::Operator_DeleteSized));
    bool ok = hook(addr::AudioMusicOpen, &hkOpen, &g_open, "AudioMusicOpen");
    if (ok) ok &= hook(addr::LoadAssetsAudio, &hkLoadAssetsAudio, &g_loadAssetsAudio, "NAssetFactoryAudio::LoadAssetsAudio");
    g_installed = ok;
    return ok;
}

void reportStartupMusic() {
    if (!g_installed) return;
    logf("startup_music: %llu music files opened on %d worker threads; LoadAssetsAudio %.0f ms, then waited %.0f ms for "
         "them; %llu differ%s", static_cast<unsigned long long>(g_deferred.load()), g_workerCount, g_loadMs, g_waitedMs,
         static_cast<unsigned long long>(g_mismatch), g_verify ? " (verified against the game's)" : " (not verified)");
}

} // namespace perf::patches
