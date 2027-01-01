// EU4Perf: speed patches for eu4.exe 1.37.5, loaded as version.dll; does nothing in any other process.
// What each patch does and why it is safe: docs/PATCHES.md.
#include <windows.h>

#include <string>

#include "Config.h"
#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "MidHook.h"
#include "Tick.h"
#include "measure/Measure.h"
#include "measure/SaveTiming.h"
#include "patches/Patches.h"

namespace {

bool isEu4() {
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring s(path);
    const auto slash = s.find_last_of(L"\\/");
    std::wstring exe = slash == std::wstring::npos ? s : s.substr(slash + 1);
    for (auto& c : exe) c = static_cast<wchar_t>(towlower(c));
    return exe == L"eu4.exe";
}

constexpr int kResolveAttempts = 5;

// Everything hooked here runs only once a game is ticking, long after startup, except the start-up patch, whose first
// target (LoadDatabases) runs seconds after the hooks are in (~0.5 s; GOG +15 s waiting for Galaxy): a thread is early
// enough and keeps the hooking out of the loader lock. The heap is the exception, installed from DllMain (patches/Heap.cpp).
DWORD WINAPI initThread(LPVOID) {
    using namespace perf;
    const Config cfg = loadConfig();
    logInit(cfg.measure);
    logf("EU4Perf %s", EU4PERF_VERSION);
    patches::heapReport();
    logf("eu4.exe: TimeDateStamp 0x%08X, SizeOfImage 0x%X%s", game::imageTimeDateStamp(), game::imageSize(),
         game::knownBuild() == game::Build::Gog     ? " (the GOG build)"
         : game::knownBuild() == game::Build::Steam ? " (the Steam build)"
                                                    : " (not a build the signatures were checked against)");
    // A protected exe may decrypt its code only once it runs: a few tries before giving up.
    bool found = false;
    for (int attempt = 1; attempt <= kResolveAttempts && !found; ++attempt) {
        found = game::resolveAddresses(attempt == kResolveAttempts);
        if (!found && attempt < kResolveAttempts) Sleep(2000);
    }
    if (!found) {
        logf("EU4Perf: this eu4.exe does not fit the signatures, no game patch installed (the game runs as vanilla)");
        return 0;
    }
    if (!hookInit()) return 0;
    bool ok = patches::installDiplomacyClearFix();
    logf("patch startup: %s%s", cfg.startup ? "on" : "off", cfg.startup && cfg.startupVerify ? " (verify)" : "");
    if (cfg.startup) {   // first: the game is still starting
        ok &= patches::installStartup();
        ok &= patches::installStartupMeta(cfg.startupVerify);
        ok &= patches::installStartupVfs(cfg.startupVerify);
        ok &= patches::installStartupZip(cfg.startupVerify);
        ok &= patches::installStartupTriggers(cfg.startupVerify);
        ok &= patches::installStartupMusic(cfg.startupVerify);
    }
    ok &= tick::install();
    logf("patch prefetch: %s", cfg.prefetch ? "on" : "off");
    if (cfg.prefetch) ok &= patches::installPrefetch();   // first: its signal goes out before the others run
    logf("patch tradition_refresh: %s", cfg.traditionRefresh ? "on" : "off");
    if (cfg.traditionRefresh) ok &= patches::installTradition();
    patches::applyFrameInterval(cfg.speed5FrameInterval);
    ok &= patches::installDaysPerFrame(cfg.daysPerFrame);
    logf("patch diplomacy_change_monthly: %s", cfg.diplomacyChangeMonthly ? "on" : "off");
    if (cfg.diplomacyChangeMonthly) ok &= patches::installDiplomacyChangeMonthly();
    logf("patch estates_monthly_validity: %s", cfg.estatesMonthlyValidity ? "on" : "off");
    if (cfg.estatesMonthlyValidity) ok &= patches::installEstatesMonthlyValidity();
    logf("patch monthly_skip_dead_tags: %s", cfg.monthlySkipDeadTags ? "on" : "off");
    if (cfg.monthlySkipDeadTags) ok &= patches::installMonthlySkipDeadTags();
    logf("patch work_spread: %s%s", cfg.workSpread ? "on" : "off", cfg.workSpread && cfg.tickVerify ? " (verify)" : "");
    if (cfg.workSpread) {
        ok &= patches::installMonthlySpread(cfg.measure);
        ok &= patches::installProvinceParallel(cfg.tickVerify, cfg.measure);
        ok &= patches::installCountryParallel(cfg.tickVerify, cfg.measure);
        ok &= patches::installArmyPass(cfg.tickVerify, cfg.measure);
        ok &= patches::installArmyPowerWeekly(cfg.measure);
        ok &= patches::installWarDaysSpread(cfg.measure);
    }
    logf("patch saves: %s%s", cfg.saves ? "on" : "off", cfg.saves && cfg.savesVerify ? " (verify)" : "");
    if (cfg.saves) {
        ok &= patches::installSaveZip(cfg.savesVerify);
        ok &= patches::installSaveWriter(cfg.savesVerify);
        ok &= patches::installSaveWake(cfg.saveTiming);
    }
    logf("patch modifiers_fast: %s%s", cfg.modifiersFast ? "on" : "off", cfg.modifiersFast && cfg.tickVerify ? " (verify)" : "");
    if (cfg.modifiersFast) {
        ok &= patches::installModifiersFast(cfg.tickVerify, cfg.measure);
        ok &= patches::installArmySearchMemo(cfg.tickVerify, cfg.measure);
        ok &= patches::installTradeDownstream(cfg.tickVerify, cfg.measure);
        ok &= patches::installCannonsFast(cfg.tickVerify, cfg.measure);
        ok &= patches::installCountryPairs(cfg.tickVerify, cfg.measure);
        ok &= patches::installProvinceRebuild(cfg.tickVerify, cfg.measure);
    }
    logf("measure: %s", cfg.measure ? "on (EU4Perf.csv, a line per game month)" : "off");
    if (cfg.measure) ok &= measure::install();
    logf("save_timing: %s", cfg.saveTiming ? "on (a line per save and save load)" : "off");
    if (cfg.saveTiming) ok &= measure::installSaveTiming(cfg.saves);
    logf("patch trade_range_cache: %s%s", cfg.tradeRangeCache ? "on" : "off",
         cfg.tradeRangeCache && cfg.tickVerify ? " (verify)" : "");
    if (cfg.tradeRangeCache) ok &= patches::installTradeRangeCache(cfg.tickVerify, cfg.measure);
    logf("patch knowledge_index: %s%s", cfg.knowledgeIndex ? "on" : "off", cfg.knowledgeIndex && cfg.tickVerify ? " (verify)" : "");
    if (cfg.knowledgeIndex)
        ok &= patches::installKnowledgeIndex(cfg.tickVerify, cfg.measure);
    logf("patch parfor_pool: %s%s", cfg.parforPool ? "on" : "off", cfg.parforPool && cfg.tickVerify ? " (verify)" : "");
    if (cfg.parforPool)
        ok &= patches::installParforPool(cfg.tickVerify, cfg.measure);
    logf("patch pops_pacing: %s%s", cfg.popsPacing ? "on" : "off", cfg.popsPacing && cfg.tickVerify ? " (verify)" : "");
    if (cfg.popsPacing) ok &= patches::installPopsPacing(cfg.tickVerify, cfg.measure);
    logf("EU4Perf: eu4.exe base %p, %s", reinterpret_cast<void*>(game::base()), ok ? "installed" : "SOME HOOKS FAILED");
    return 0;
}

} // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        if (isEu4()) {
            // The heap goes in here, synchronously: before eu4.exe's CRT allocates anything (patches/Heap.cpp).
            // With mimalloc on, thread notifications stay on: its TLS callbacks release the heaps of ending threads.
            // It needs no address of the game: any eu4.exe 1.37.5 gets it.
            perf::game::init();
            const bool heapOn = perf::patches::installHeap() && perf::patches::heapActive();
            if (!heapOn) DisableThreadLibraryCalls(module);
            if (HANDLE t = CreateThread(nullptr, 0, &initThread, nullptr, 0, nullptr)) CloseHandle(t);
        } else {
            DisableThreadLibraryCalls(module);
        }
    }
    return TRUE;
}
