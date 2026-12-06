// startup_vfs: PhysFS's file lookups during start-up answered from directory listings. docs/startup.md.
//
// To find a file PhysFS asks every search path in turn (the game folder, DLC folders, the user folder, mods): one
// __PHYSFS_platformStat - GetFileAttributesExW - per path and file, most of them for files that are not there, and
// a CreateFileW in doOpen for each try. ~12% of the loading thread on GOG (hs_104). The cache
// (third_party/nsyw/.../physfs_vfs_cache.cpp, GPL-3.0, modified) lists a folder once (FindFirstFileExW) and answers
// stat from the listing, found or not; a doOpen for a file the listing does not have fails at once with the error
// the system would give. A file that is there is opened by the game as before.
//
// Same answers as the game's (B: decompilation of __PHYSFS_platformStat, doOpen, platformDelete, platformMkDir):
// - Only for paths under the game folder, the user folder's content subfolders (mod, common, ...), workshop mods and the
//   default user folder; never logs, saves, settings, caches, fonts, shaders, json, dds (the cache's policy). Names that
//   are not plain ASCII, with '~', '..', a trailing dot or space, case collisions, reparse points: the game's own call.
// - PHYSFS_Stat filled as the game fills it, times by the game's own converter (local time zone, _mktime64).
// - A miss sets the Win32 last error and the PhysFS error code as the game's failed call does.
// - Anything that writes (doOpen for writing or appending, delete, mkdir) drops the cached folder before and after.
// - Only until loading is done (the picture verifier ends, patches/Startup.cpp): then every call is the game's again.
//
// Glue after EU4 Performance Accelerator's src/games/eu4/native/parser_accel.cpp (InitEu4DirLower,
// DetourPhysfsPlatformStat/OpenRead/Delete), Copyright (c) 2026 EU4 Performance Accelerator Contributors, MIT
// (THIRD_PARTY_NOTICES.txt), on EU4Perf's hooks and signatures. Ours: mkdir, the opened-file path left to the game,
// startup_verify=1 (stat by both, compared).
#include <windows.h>

#include <knownfolders.h>
#include <shlobj.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "patches/Patches.h"
#include "sdk/clausewitz_kit/src/physfs_vfs_cache.h"

namespace perf::patches {
namespace {

namespace addr = game::addr;
using ckit::vfs::PhysfsStat;

ckit::vfs::PhysfsVfsCache g_cache;
bool g_installed = false;
std::string g_userDir;
bool g_verify = false;

using StatFn = int (*)(const char*, PhysfsStat*, int);
using OpenFn = HANDLE (*)(const char*, DWORD, DWORD);
using PathFn = int (*)(const char*);
using SetErrFn = void (*)(int32_t);
using MapErrFn = int32_t (*)(uint32_t);

StatFn g_stat = nullptr;
OpenFn g_open = nullptr;
PathFn g_delete = nullptr;
PathFn g_mkdir = nullptr;
SetErrFn g_setErr = nullptr;
MapErrFn g_mapErr = nullptr;

std::atomic<uint64_t> g_atimeOnly{0};
std::atomic<uint64_t> g_calls{0}, g_hits{0}, g_misses{0}, g_opensSkipped{0}, g_mismatch{0};

void bump(std::atomic<uint64_t>& a) { a.fetch_add(1, std::memory_order_relaxed); }

// startup_verify: the calls the cache leaves to the game, by folder (up to 8 path parts) with their time.
SRWLOCK g_diagLock = SRWLOCK_INIT;
std::map<std::string, std::pair<uint64_t, int64_t>> g_uncachedBy;
void noteUncached(const char* fname, int64_t ticks) {
    std::string k(fname ? fname : "");
    size_t pos = 0;
    for (int parts = 0; parts < 8 && pos != std::string::npos; ++parts) pos = k.find_first_of("\\/", pos + 1);
    if (pos != std::string::npos) k.resize(pos);
    AcquireSRWLockExclusive(&g_diagLock);
    auto& e = g_uncachedBy[k];
    ++e.first;
    e.second += ticks;
    ReleaseSRWLockExclusive(&g_diagLock);
}
void reportUncached() {
    LARGE_INTEGER f{};
    QueryPerformanceFrequency(&f);
    std::vector<std::pair<int64_t, std::string>> v;
    AcquireSRWLockExclusive(&g_diagLock);
    uint64_t n = 0;
    int64_t t = 0;
    for (auto& [k, e] : g_uncachedBy) {
        v.push_back({e.second, k + " (" + std::to_string(e.first) + ")"});
        n += e.first;
        t += e.second;
    }
    ReleaseSRWLockExclusive(&g_diagLock);
    std::sort(v.rbegin(), v.rend());
    logf("startup_vfs: %llu calls left to the game, %.0f ms", static_cast<unsigned long long>(n), t * 1000.0 / f.QuadPart);
    for (size_t i = 0; i < v.size() && i < 15; ++i) logf("  %.1f ms %s", v[i].first * 1000.0 / f.QuadPart, v[i].second.c_str());
}

// As the game's failed call leaves it: GetLastError, and the PhysFS error code when the mapping gives one.
void failAsGame(uint32_t winErr) {
    SetLastError(winErr);
    const int32_t e = g_mapErr(winErr);
    if (e != 0) g_setErr(e);
}

std::string lowerDir(std::string s) {
    for (auto& c : s) {
        if (c == '/') c = '\\';
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    }
    if (!s.empty() && s.back() != '\\') s.push_back('\\');
    return s;
}

// The policy of parser_accel.cpp's InitEu4DirLower: the game folder, and the user folder named by userdir.txt.
void configure() {
    char path[MAX_PATH]{};
    const DWORD n = GetModuleFileNameA(nullptr, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return;
    std::string exeDir(path);
    exeDir = exeDir.substr(0, exeDir.find_last_of("\\/") + 1);
    ckit::vfs::VfsPathPolicy pol{};
    pol.game_dir_lower = lowerDir(exeDir);
    HANDLE f = CreateFileA((exeDir + "userdir.txt").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        char raw[260]{};
        DWORD rd = 0;
        if (ReadFile(f, raw, sizeof raw - 1, &rd, nullptr) && rd > 0) {
            const char* s = raw;
            if (static_cast<uint8_t>(s[0]) == 0xEF && static_cast<uint8_t>(s[1]) == 0xBB) s += 3;
            std::string line(s);
            line = line.substr(0, line.find_first_of("\r\n"));
            while (!line.empty() && (line.front() == ' ' || line.front() == '\t' || line.front() == '"')) line.erase(0, 1);
            while (!line.empty() && strchr(" \t\"/\\", line.back())) line.pop_back();
            if (!line.empty()) {
                if (line.size() >= 2 && line[1] == ':') pol.user_dir_lower = lowerDir(line);
                else if (line[0] == '.' && (line.size() == 1 || line[1] == '/' || line[1] == '\\'))
                    pol.user_dir_lower = lowerDir(exeDir + (line.size() > 2 ? line.substr(2) : std::string()));
                else pol.user_dir_lower = lowerDir(exeDir + line);
            }
        }
        CloseHandle(f);
    }
    // Ours: without userdir.txt the user folder is Documents\Paradox Interactive\<name>; the GOG build's name ends in
    // " GOG", which the Steam marker below does not match (~47 000 lookups at start-up were left to the system).
    if (pol.user_dir_lower.empty()) {
        PWSTR docs = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &docs))) {
            char a[MAX_PATH]{};
            if (WideCharToMultiByte(CP_UTF8, 0, docs, -1, a, sizeof a, nullptr, nullptr) > 0)
                pol.user_dir_lower = lowerDir(std::string(a) + "\\Paradox Interactive\\Europa Universalis IV" +
                                              (game::knownBuild() == game::Build::Gog ? " GOG" : ""));
            CoTaskMemFree(docs);
        }
    }
    pol.workshop_marker = "\\workshop\\content\\236850\\";
    pol.user_mod_marker = "\\europa universalis iv\\mod\\";
    pol.user_root_marker = "\\europa universalis iv\\";
    pol.extra_deny_segments = {"eu4-unicode"};
    pol.extra_deny_substrings = {".eu4"};
    pol.fallback_ft_to_unix = reinterpret_cast<ckit::vfs::FallbackFileTimeFn>(game::rva(addr::Physfs_FileTimeToUnix));
    g_userDir = pol.user_dir_lower.empty() ? std::string("(no user folder)") : pol.user_dir_lower;
    g_cache.Configure(pol);
}

// int __PHYSFS_platformStat(const char* utf8, PHYSFS_Stat*, int follow)
int hkStat(const char* fname, PhysfsStat* st, int follow) {
    if (g_cache.IsStartupDone()) return g_stat(fname, st, follow);
    bump(g_calls);
    PhysfsStat mine{};
    int ret = 0;
    bool neg = false;
    uint32_t err = ERROR_FILE_NOT_FOUND;
    if (!g_cache.TryStat(fname, &mine, ret, neg, err)) {
        if (!g_verify) return g_stat(fname, st, follow);
        LARGE_INTEGER t0{}, t1{};
        QueryPerformanceCounter(&t0);
        const int r = g_stat(fname, st, follow);
        QueryPerformanceCounter(&t1);
        noteUncached(fname, t1.QuadPart - t0.QuadPart);
        return r;
    }
    bump(neg ? g_misses : g_hits);
    if (g_verify) {
        PhysfsStat game{};
        const int r = g_stat(fname, &game, follow);
        bool same = r == ret;
        if (same && r != 0)
            same = mine.filesize == game.filesize && mine.modtime == game.modtime && mine.createtime == game.createtime &&
                   mine.filetype == game.filetype && mine.readonly == game.readonly;
        if (same && r != 0 && mine.accesstime != game.accesstime) g_atimeOnly.fetch_add(1, std::memory_order_relaxed);
        if (!same && g_mismatch.fetch_add(1, std::memory_order_relaxed) < 16)
            logf("startup_vfs: stat DIFFERS ret %d/%d size %lld/%lld type %d/%d ro %d/%d mtime %lld/%lld ctime %lld/%lld "
                 "atime %lld/%lld: %.160s", ret, r, mine.filesize, game.filesize, mine.filetype, game.filetype,
                 mine.readonly, game.readonly, mine.modtime, game.modtime, mine.createtime, game.createtime,
                 mine.accesstime, game.accesstime, fname);
        if (r != 0 && st) *st = game;
        return r;
    }
    if (neg) {
        failAsGame(err);
        return 0;
    }
    if (st) *st = mine;
    return 1;
}

// HANDLE doOpen(const char* utf8, DWORD access, DWORD creation): the common part of platformOpenRead/Write/Append;
// INVALID_HANDLE_VALUE on failure.
HANDLE hkOpen(const char* fname, DWORD access, DWORD creation) {
    if (fname && (access != GENERIC_READ || creation != OPEN_EXISTING)) {
        g_cache.InvalidatePath(fname);
        HANDLE h = g_open(fname, access, creation);
        g_cache.InvalidatePath(fname);
        return h;
    }
    if (g_verify || !fname || g_cache.IsStartupDone()) return g_open(fname, access, creation);
    PhysfsStat st{};
    int ret = 0;
    bool neg = false;
    uint32_t err = ERROR_FILE_NOT_FOUND;
    if (g_cache.TryStat(fname, &st, ret, neg, err) && neg) {
        bump(g_opensSkipped);
        failAsGame(err);
        return INVALID_HANDLE_VALUE;
    }
    return g_open(fname, access, creation);
}

int hkDelete(const char* fname) {
    g_cache.InvalidatePath(fname);
    const int r = g_delete(fname);
    g_cache.InvalidatePath(fname);
    return r;
}

int hkMkdir(const char* fname) {
    g_cache.InvalidatePath(fname);
    const int r = g_mkdir(fname);
    g_cache.InvalidatePath(fname);
    return r;
}

} // namespace

bool installStartupVfs(bool verify) {
    g_verify = verify;
    g_setErr = reinterpret_cast<SetErrFn>(game::rva(addr::Physfs_SetErrorCode));
    g_mapErr = reinterpret_cast<MapErrFn>(game::rva(addr::Physfs_WinErrMap));
    configure();
    logf("startup_vfs: cached folders: the game folder and %s", g_userDir.c_str());
    // The writers first: once stat is cached, every change must already drop the folder.
    bool ok = hook(addr::Physfs_PlatformDelete, &hkDelete, &g_delete, "__PHYSFS_platformDelete");
    ok &= hook(addr::Physfs_PlatformMkDir, &hkMkdir, &g_mkdir, "__PHYSFS_platformMkDir");
    if (ok) ok &= hook(addr::Physfs_DoOpen, &hkOpen, &g_open, "PhysFS doOpen");
    if (ok) ok &= hook(addr::Physfs_PlatformStat, &hkStat, &g_stat, "__PHYSFS_platformStat");
    g_installed = ok;
    if (!ok) g_cache.ReclaimAfterStartup();
    return ok;
}

void endStartupVfs() {
    if (!g_installed) return;
    const uint32_t dirs = g_cache.CachedDirCount();
    if (g_verify) reportUncached();
    g_cache.ReclaimAfterStartup();
    logf("startup_vfs: %llu stat calls during loading, %llu answered as found, %llu as missing, %llu opens of "
         "missing files skipped, %u folders listed; %llu differ%s, %llu only in the last access time",
         static_cast<unsigned long long>(g_calls.load()), static_cast<unsigned long long>(g_hits.load()),
         static_cast<unsigned long long>(g_misses.load()), static_cast<unsigned long long>(g_opensSkipped.load()),
         dirs, static_cast<unsigned long long>(g_mismatch.load()),
         g_verify ? " (verified against the game's)" : " (not verified)", static_cast<unsigned long long>(g_atimeOnly.load()));
}

} // namespace perf::patches
