// save_timing (or measure=1): one EU4Perf.log line per save and per save load, with the time of each stage and the
// thread it ran on. docs/PATCHES.md. Only functions of saving and loading are hooked: nothing runs while the game ticks.
//
// The chain of a save (Game.h, "Saves"): SaveHelper_Autosave (an autosave) -> ... -> SaveHelper_Save -> GameState_Save
// -> GameStateSaveTask_Run: SaveToSaveGame x3 (gamestate, meta, ai) into memory, the zip in memory (AddFile, or for
// "ai" WriteDeflateCompressed directly), the archive written to the .tmp file; then MoveLocalSaveToBackup and a rename.
// "write" below is the task minus serialisation and compression (the archive's bytes to the file, the central
// directory); "outside" is the outermost call minus GameState_Save (opening, backup, rename, the busy cursor...).
#include "measure/SaveTiming.h"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <string>

#include "Game.h"
#include "Hook.h"
#include "Log.h"

namespace perf::measure {
namespace {

namespace addr = game::addr;

double msSince(int64_t t0) {
    static const double k = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return 1000.0 / static_cast<double>(f.QuadPart);
    }();
    LARGE_INTEGER t{};
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart - t0) * k;
}
int64_t now() {
    LARGE_INTEGER t{};
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

int fileLength(void* file) {   // CFile vtable slot FileVt_Length, as WriteDeflateCompressed calls it
    auto vt = *reinterpret_cast<void***>(file);
    return reinterpret_cast<int (*)(void*)>(vt[addr::FileVt_Length / 8])(file);
}

struct Stage {
    double ms = 0;
    int calls = 0;
    DWORD tid = 0;
    bool otherThread = false;
    void add(double t, DWORD outer) {
        ms += t;
        ++calls;
        const DWORD me = GetCurrentThreadId();
        if (!tid) tid = me;
        if (me != outer) otherThread = true;
    }
};

// One save or one load at a time, on the thread that runs it (the main thread: docs/PATCHES.md).
int g_depth = 0;          // outermost save call = 1
DWORD g_outerTid = 0;
bool g_autosave = false;
Stage g_gsSave, g_task, g_serialize, g_zip, g_backup;
double g_serMs[4] = {};
int g_serBytes[4] = {};
uint64_t g_zipIn = 0, g_zipOut = 0;
int g_zipEntries = 0;
thread_local int t_inAddFile = 0;
thread_local int t_inTask = 0;

void beginSave(bool autosave) {
    if (g_depth++ > 0) return;
    g_outerTid = GetCurrentThreadId();
    g_autosave = autosave;
    g_gsSave = g_task = g_serialize = g_zip = g_backup = Stage{};
    for (int i = 0; i < 4; ++i) g_serMs[i] = 0, g_serBytes[i] = 0;
    g_zipIn = g_zipOut = 0;
    g_zipEntries = 0;
}

void endSave(double totalMs, int result) {
    if (--g_depth > 0) return;
    const double write = g_task.ms - g_serialize.ms - g_zip.ms;
    const double outside = totalMs - g_gsSave.ms;
    std::string ser;
    for (int i = 0; i < g_serialize.calls && i < 4; ++i) {
        char b[64];
        snprintf(b, sizeof b, "%s%.0f ms/%.1f MB", i ? ", " : "", g_serMs[i], g_serBytes[i] / 1048576.0);
        ser += b;
    }
    const bool other = g_gsSave.otherThread || g_task.otherThread || g_serialize.otherThread || g_zip.otherThread ||
                       g_backup.otherThread;
    logf("save_timing: %s %.0f ms (result %d, thread %lu%s): CCurrentGameState::Save %.0f ms = serialise %.0f ms "
         "[%s] + zip %.0f ms (%d entries, %.1f -> %.1f MB) + write %.0f ms; outside it %.0f ms (backup %.0f ms)",
         g_autosave ? "autosave" : "save", totalMs, result, static_cast<unsigned long>(g_outerTid),
         other ? ", SOME STAGES ON OTHER THREADS" : ", all stages on it", g_gsSave.ms, g_serialize.ms, ser.c_str(),
         g_zip.ms, g_zipEntries, g_zipIn / 1048576.0, g_zipOut / 1048576.0, write, outside, g_backup.ms);
    // (with the saves patch the compressed size is in its own "saves: zip entry" line: here it shows 0)
}

// void EU4SaveGameHelper::Autosave()
void (*g_autosaveFn)() = nullptr;
void hkAutosave() {
    beginSave(true);
    const int64_t t0 = now();
    g_autosaveFn();
    endSave(msSince(t0), -1);
}

// ESaveStatusEnum EU4SaveGameHelper::Save(SSaveGameParameters*)
int (*g_helperSave)(void*) = nullptr;
int hkHelperSave(void* params) {
    beginSave(false);
    const int64_t t0 = now();
    const int r = g_helperSave(params);
    endSave(msSince(t0), r);
    return r;
}

// bool MoveLocalSaveToBackup(SSaveGameParameters*)
bool (*g_backupFn)(void*) = nullptr;
bool hkBackup(void* params) {
    const int64_t t0 = now();
    const bool r = g_backupFn(params);
    if (g_depth > 0) g_backup.add(msSince(t0), g_outerTid);
    return r;
}

// bool CCurrentGameState::Save(this, CFile*, bool, bool, bool, bool)
bool (*g_gsSaveFn)(void*, void*, bool, bool, bool, bool) = nullptr;
bool hkGsSave(void* gs, void* file, bool a, bool b, bool c, bool d) {
    const int64_t t0 = now();
    const bool r = g_gsSaveFn(gs, file, a, b, c, d);
    if (g_depth > 0) g_gsSave.add(msSince(t0), g_outerTid);
    return r;
}

// void CGameStateSaveTask::operator()(this)
void (*g_taskFn)(void*) = nullptr;
void hkTask(void* task) {
    const int64_t t0 = now();
    ++t_inTask;
    g_taskFn(task);
    --t_inTask;
    if (g_depth > 0) g_task.add(msSince(t0), g_outerTid);
}

// bool SaveGame::SaveToSaveGame(CFile*, CPersistent*, const char*, uint64)
bool (*g_serFn)(void*, void*, const char*, uint64_t) = nullptr;
bool hkSer(void* file, void* state, const char* key, uint64_t keyLen) {
    const int64_t t0 = now();
    const bool r = g_serFn(file, state, key, keyLen);
    if (g_depth > 0 && t_inTask > 0) {
        const double ms = msSince(t0);
        const int i = g_serialize.calls;
        if (i < 4) {
            g_serMs[i] = ms;
            g_serBytes[i] = fileLength(file);   // the task's memory files (CMemoryFile)
        }
        g_serialize.add(ms, g_outerTid);
    }
    return r;
}

// bool CZipArchive::AddFile(this, CFile*, CString*, ECompressionMethodType, ECompressionLevelType)
bool (*g_addFileFn)(void*, void*, void*, int, int) = nullptr;
bool hkAddFile(void* zip, void* src, void* name, int method, int level) {
    if (g_depth == 0 || t_inTask == 0) return g_addFileFn(zip, src, name, method, level);
    const int len = fileLength(src);
    const int64_t t0 = now();
    ++t_inAddFile;
    const bool r = g_addFileFn(zip, src, name, method, level);
    --t_inAddFile;
    g_zip.add(msSince(t0), g_outerTid);
    ++g_zipEntries;
    g_zipIn += static_cast<uint64_t>(len > 0 ? len : 0);
    return r;
}

// int CZipArchive::WriteDeflateCompressed(this, CFile* src, uchar* scratch, uint64 scratchSize, uint* crc, level)
int (*g_deflateFn)(void*, void*, uint8_t*, uint64_t, uint32_t*, int) = nullptr;
int hkDeflate(void* zip, void* src, uint8_t* scratch, uint64_t size, uint32_t* crc, int level) {
    if (g_depth == 0 || t_inTask == 0) return g_deflateFn(zip, src, scratch, size, crc, level);
    const int len = fileLength(src);
    const int64_t t0 = now();
    const int r = g_deflateFn(zip, src, scratch, size, crc, level);
    const double ms = msSince(t0);
    g_zipOut += static_cast<uint64_t>(r > 0 ? r : 0);
    if (t_inAddFile == 0) {   // the "ai" entry: the task's inlined AddFile calls it directly
        g_zip.add(ms, g_outerTid);
        ++g_zipEntries;
        g_zipIn += static_cast<uint64_t>(len > 0 ? len : 0);
    }
    return r;
}

// --- Loading -------------------------------------------------------------------------------------------------------

int g_loadDepth = 0;
Stage g_unzip, g_extract;
uint64_t g_extractBytes = 0;

double g_parseMs = 0;
DWORD g_loadTid = 0;   // the thread of the outermost load call; ExtractFile may run on a TBB worker under LoadFile
DWORD loadTid() { return g_loadTid; }

void beginLoad() {
    if (g_loadDepth++ == 0) {
        g_unzip = g_extract = Stage{};
        g_extractBytes = 0;
        g_parseMs = 0;
        g_loadTid = GetCurrentThreadId();
    }
}
void endLoad(double ms, bool r, const char* what) {
    if (--g_loadDepth == 0)
        logf("save_timing: load (%s) %.0f ms (result %d, thread %lu): CCurrentGameState::Load %.0f ms; ExtractFile "
             "%.0f ms, %d calls, %.1f MB out%s (in CSaveGameLoader::UnzipFile %.0f ms, %d calls)",
             what, ms, r ? 1 : 0, static_cast<unsigned long>(GetCurrentThreadId()), g_parseMs, g_extract.ms,
             g_extract.calls, g_extractBytes / 1048576.0, g_extract.otherThread ? " on another thread" : "",
             g_unzip.ms, g_unzip.calls);
}

// bool NGameSetup::LoadFile(CEU4Application*, CSession*, const char*, CBlob*, bool)
bool (*g_loadFileFn)(void*, void*, const char*, void*, bool) = nullptr;
bool hkLoadFile(void* app, void* session, const char* path, void* blob, bool b) {
    beginLoad();
    const int64_t t0 = now();
    const bool r = g_loadFileFn(app, session, path, blob, b);
    endLoad(msSince(t0), r, "NGameSetup::LoadFile");
    return r;
}

// bool CCurrentGameState::Load(this, CSaveGameLoader*)
bool (*g_loadFn)(void*, void*) = nullptr;
bool hkLoad(void* gs, void* loader) {
    beginLoad();
    const int64_t t0 = now();
    const bool r = g_loadFn(gs, loader);
    const double ms = msSince(t0);
    g_parseMs += ms;
    endLoad(ms, r, "CCurrentGameState::Load");
    return r;
}

// bool CSaveGameLoader::UnzipFile(CFile* zip, CMemoryFile* out, CString* name)
bool (*g_unzipFn)(void*, void*, void*) = nullptr;
bool hkUnzip(void* zip, void* out, void* name) {
    const int64_t t0 = now();
    const bool r = g_unzipFn(zip, out, name);
    if (g_loadDepth > 0) g_unzip.add(msSince(t0), loadTid());
    return r;
}

// bool CZipArchive::ExtractFile(this, CFile* out, CString* name)
bool (*g_extractFn)(void*, void*, void*) = nullptr;
bool hkExtract(void* zip, void* out, void* name) {
    const int64_t t0 = now();
    const bool r = g_extractFn(zip, out, name);
    if (g_loadDepth > 0) {
        g_extract.add(msSince(t0), loadTid());
        const int len = fileLength(out);
        g_extractBytes += static_cast<uint64_t>(len > 0 ? len : 0);
    }
    return r;
}

} // namespace

bool installSaveTiming(bool savesPatched) {
    bool ok = hook(addr::SaveHelper_Autosave, &hkAutosave, &g_autosaveFn, "EU4SaveGameHelper::Autosave");
    ok &= hook(addr::SaveHelper_Save, &hkHelperSave, &g_helperSave, "EU4SaveGameHelper::Save");
    ok &= hook(addr::Save_MoveLocalSaveToBackup, &hkBackup, &g_backupFn, "MoveLocalSaveToBackup");
    ok &= hook(addr::GameState_Save, &hkGsSave, &g_gsSaveFn, "CCurrentGameState::Save");
    ok &= hook(addr::GameStateSaveTask_Run, &hkTask, &g_taskFn, "CGameStateSaveTask::operator()");
    ok &= hook(addr::SaveGame_SaveToSaveGame, &hkSer, &g_serFn, "SaveGame::SaveToSaveGame");
    ok &= hook(addr::Zip_AddFile, &hkAddFile, &g_addFileFn, "CZipArchive::AddFile");
    if (!savesPatched)
        ok &= hook(addr::Zip_WriteDeflateCompressed, &hkDeflate, &g_deflateFn, "CZipArchive::WriteDeflateCompressed");
    ok &= hook(addr::GameSetup_LoadFile, &hkLoadFile, &g_loadFileFn, "NGameSetup::LoadFile");
    ok &= hook(addr::GameState_LoadLoader, &hkLoad, &g_loadFn, "CCurrentGameState::Load(CSaveGameLoader*)");
    ok &= hook(addr::SaveGameLoader_UnzipFile, &hkUnzip, &g_unzipFn, "CSaveGameLoader::UnzipFile");
    if (!savesPatched) ok &= hook(addr::Zip_ExtractFile, &hkExtract, &g_extractFn, "CZipArchive::ExtractFile");
    return ok;
}

} // namespace perf::measure
