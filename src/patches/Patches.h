#pragma once
// The speed patches. Each one changes what the game does, so each has its own switch (Config.h); why each is safe and
// what it measured: docs/PATCHES.md.

#include <cstdint>
#include <string>
#include <vector>

namespace perf::patches {

// A fix of the game's crash when a session with a subsidised subject ends; always on (patches/DiplomacyClear.cpp).
bool installDiplomacyClearFix();

// tradition_refresh: army/navy tradition changes inside a day recalculate the modifiers only, instead of the full
// country refresh (knowledge, opinions, casus belli, power projection).
bool installTradition();

// speed5_frame_interval: seconds between frames drawn inside a day at speed 5 (the game: 0.05).
void applyFrameInterval(float seconds);

// days_per_frame: up to this many game days per main-loop frame at speed 5 (the game: 1).
bool installDaysPerFrame(int days);

// diplomacy_change_monthly: the daily walk that clears CDiplomacyStatus::_bHasChanged runs on the 1st of the month only.
bool installDiplomacyChangeMonthly();

// estates_monthly_validity: estate types' script conditions are checked on the country's own day of the month only.
bool installEstatesMonthlyValidity();

// monthly_skip_dead_tags: the monthly country update skips tags without provinces.
bool installMonthlySkipDeadTags();

// prefetch: a helper thread reads the next countries of the daily serial country loop into the shared L3.
bool installPrefetch();

// startup: the file checksum waits until the databases are loaded (no fight over the VFS lock), and the call-stack log
// of CalculateNeighborPaths is skipped. Before the loading thread starts: installed with the others, ~0.5 s in.
bool installStartup();
// startup_meta: CMetaScriptTemplate argument/macro substitution in one pass instead of a rebuild per placeholder;
// verify = also run the game's and log differences. The report goes to the log when loading is done (InitEU4
// returns, patches/Startup.cpp).
bool installStartupMeta(bool verify);
void reportStartupMeta();
// startup_vfs: PhysFS stat (and opens of missing files) answered from folder listings until loading is done.
bool installStartupVfs(bool verify);
void endStartupVfs();   // loading is done (onLoadingDone): back to the game's calls, report to the log
// startup_zip: a zip entry read whole from its start is inflated by libdeflate in one call (stays on after loading).
bool installStartupZip(bool verify);
void reportStartupZip();
// startup_triggers: CTriggerOptimizer::GetProfileGuidedRank from numbered trees instead of a rebuilt tree per call.
bool installStartupTriggers(bool verify);
void endStartupTriggers();
// startup_music: inside LoadAssetsAudio, AudioMusicCreate's whole-file AudioMusicOpen (metadata only) on worker threads.
bool installStartupMusic(bool verify);
void reportStartupMusic();
void onLoadingDone();   // patches/Startup.cpp: InitEU4 returned (the loading thread is done)

// saves: a save's zip entries compressed in parallel by zlib-ng (other compressed bytes, the same content), and zip
// entries inflated by libdeflate when a save loads; verify = the game still writes and reads, the patch's results are
// compared with it (docs/PATCHES.md).
bool installSaveZip(bool verify);
// saves, serialisation: short arrays and fixed-point values written without the round trip through text (the same
// bytes).
bool installSaveWriter(bool verify);
// saves, save_wake: the loading-screen helper of saves, loads and cached-data rebuilds is woken when the
// main thread joins it, instead of finishing its 50 ms sleep; timing = a log line per such join.
bool installSaveWake(bool timing);
void takeSaveWriterStats(uint64_t& calls, uint64_t& elems, uint64_t& fixed, uint64_t& checked,
                         uint64_t& mismatch);   // since the last take

// modifiers_fast: CModifier::operator+= (dense sources, big sparse destinations) and CCountryCachedData::GetModifiers
// (no thread-local lookup when not calculating) and, on GOG, CModifier::GetValue (sparse lists scanned 8 pairs a
// step) with the game's result; verify = also run the game's and compare;
// report = a line per game month (docs/PATCHES.md).
bool installModifiersFast(bool verify, bool report);
void reportModifierDefs();
// modifiers_fast, army searches (patches/ArmySearch.cpp): inside one AI target search, path search or listing
// of a unit's moves, the army's zone-of-control flag and speed modifier are worked out once per unit, not per move.
bool installArmySearchMemo(bool verify, bool report);
// modifiers_fast, trade nodes (patches/TradeDownstream.cpp): CTradeNode::FindNodeDownStream walks each node
// once instead of once per path to it, the same answer.
bool installTradeDownstream(bool verify, bool report);
// modifiers_fast, fleet cannons (patches/Cannons.cpp): CUnit::GetTotalNumOfCannons adds up the 8 modifier
// types CShip::GetCannons reads instead of merging the country's and the flagship's whole modifiers into every ship's.
bool installCannonsFast(bool verify, bool report);
// modifiers_fast, the monthly country x country loops (patches/CountryPairs.cpp): CCountry::MonthlyUpdateSerial's
// loops over all countries and over its own relation rows walk only the pairs and rows where something can change.
bool installCountryPairs(bool verify, bool report);
void countryPairsNewPass();   // the next country gathers its state anew (monthly_spread, around each run of countries)

// The parts of work_spread, one key for them all (Config.h); the names are those of their log lines.
// monthly_spread (a departure): the monthly update of the AI countries (tag index % 27) and of the provinces no human
// owns (id % 27) on the 2nd to the 28th; the player's on the 1st. report = a line per game month.
bool installMonthlySpread(bool report);
// province_modifiers_parallel (a departure; patches/ProvinceParallel.cpp), a part of monthly_spread: the modifiers of the
// day's provinces on parfor_pool's threads, the rest of their monthly update one by one, before and after them. verify =
// each province's modifiers also worked out alone and compared; report = a line per game month.
bool installProvinceParallel(bool verify, bool report);
// False when it is not installed: the caller then runs serial(province) for each. serial: the game's CProvince::MonthlyUpdateSerial.
bool provincesMonthlyInSteps(const std::vector<void*>& provinces, void (*serial)(void*));
// country_modifiers_parallel (a departure; patches/CountryParallel.cpp), a part of monthly_spread: the modifiers of the day's
// countries on parfor_pool's threads, subjects before their overlords, the rest of their monthly update one by one, before
// and after them. verify = each country's modifiers also worked out alone and compared; report = a line per game month.
bool installCountryParallel(bool verify, bool report);
// False when it is not installed or modifiers_fast is off: the caller then updates the countries one by one. begin(country):
// right before its update, false = leave it out. serial: CCountry::MonthlyUpdateSerial, through the hook.
bool countriesMonthlyInSteps(const std::vector<void*>& countries, bool (*begin)(void*), void (*serial)(void*, bool, bool));
// modifiers_fast's GetModifiers: while quiet, a country being worked out on another thread is answered with its modifiers as
// they are, without the game's logged call stack (country_modifiers_parallel: the answers are not used).
bool getModifiersHooked();
void getModifiersQuiet(bool quiet);
// army_pass_parallel (a departure; patches/ArmyPass.cpp): the attrition level of every army and the AI's threat map for the
// armies of the day, left out of the daily loop over countries and done right after it on parfor_pool's threads. verify =
// both also worked out one by one and compared; report = a line per game month.
bool installArmyPass(bool verify, bool report);
// army_power_weekly (a departure): the daily army and military power of an AI country at peace once in 7 days.
// report = a line per game month.
bool installArmyPowerWeekly(bool report);
// war_days_spread (a departure): after a rush of refreshes the AI countries' opinion rows and casus belli caches are done
// over the next days. report = a line per game month.
bool installWarDaysSpread(bool report);
// modifiers_fast, province modifiers reset in place (patches/ProvinceRebuild.cpp): CProvince::CalculateModifier's fresh
// CProvinceModifiers and its move into the province are replaced by a reset of the province's members to the same
// contents, keeping their buffers.
bool installProvinceRebuild(bool verify, bool report);
// Works the province's modifiers out again; false when they come out other than they were, with where in `what`.
bool provinceModifiersSameAlone(void* province, std::string& what);

// trade_range_cache (a small departure: an answer can be up to 30 game days late): CCountry::IsInTradeRange
// kept per (country, province, threshold) until the country's province count changes or 30 days pass.
bool installTradeRangeCache(bool verify, bool report);   // the value objects GetTolerance's view depends on, to the log (loading done)

// knowledge_index (third_party/bellows/src/modules/knowledge_index.cpp): CCountry::RefreshKnowledge's loop
// over the living countries from indexes (the four bits of each relation row) and without the pair bodies that do
// nothing; verify = the game runs everything and the differences are counted; report = a line per game month.
// Returns true (and stays off) on a build without its addresses.
bool installKnowledgeIndex(bool verify, bool report);

// pops_pacing (a small departure: at speed 5 in single player Paradox's online callbacks come up to ~0.5 s later):
// eu4.exe's import of POPS_RunCallbacks (pops_api.dll) leaves a call out while the game runs at speed 5 and that context
// was pumped less than 500 ms ago (the library otherwise waits ~1 ms per call on the main thread). Any build: no game
// address. verify = nothing left out, what would be is timed; report = lines per game month.
bool installPopsPacing(bool verify, bool report);

// parfor_pool: the daily tick's parallel loops (CPdxWorkSet, behaviour TryStealSpin) run on EU4Perf's own
// threads in chunks sized by measured item cost, or inline when cheap; the same items, each once. verify = each
// index's runs counted; report = a line per game month.
bool installParforPool(bool verify, bool report);
// item(context, i) for each i in [0, count) on the same threads and the caller, whether parfor_pool is on or not; from the
// daily tick's thread. Returns the time all threads spent in items (QPC ticks).
int64_t poolRun(int32_t count, void (*item)(void* context, int32_t index), void* context);

// heap = game | mimalloc | mimalloc_large | mimalloc_fixed: the game's heap on mimalloc, optionally on large pages. Installed from
// DllMain, before the game's CRT starts (the mode is read even earlier, in a TLS callback); reported once the log is open.
bool installHeap();
bool heapActive();   // the game's allocations go to mimalloc
void heapReport();

} // namespace perf::patches
