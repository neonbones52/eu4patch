#pragma once
// The speed patches. Each one changes what the game does, so each has its own switch (Config.h); why each is safe and
// what it measured: docs/PATCHES.md.

#include <cstdint>

namespace perf::patches {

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
// compared with it (docs/saves.md).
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
// report = a line per game month (docs/tick.md).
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
// modifiers_fast, province modifiers reset in place (patches/ProvinceRebuild.cpp): CProvince::CalculateModifier's fresh
// CProvinceModifiers and its move into the province are replaced by a reset of the province's members to the same
// contents, keeping their buffers.
bool installProvinceRebuild(bool verify, bool report);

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

// heap = game | mimalloc | mimalloc_large | mimalloc_fixed: the game's heap on mimalloc, optionally on large pages. Installed from
// DllMain, before the game's CRT starts (the mode is read even earlier, in a TLS callback); reported once the log is open.
bool installHeap();
bool heapActive();   // the game's allocations go to mimalloc
void heapReport();

} // namespace perf::patches
