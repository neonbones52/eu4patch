#pragma once
// EU4Perf.ini next to eu4.exe, section [patches]. A missing key is written with its default, so the file always shows
// every switch. Read once at startup: changes take effect on the next game start.

namespace perf {

struct Config {
    bool traditionRefresh = true;      // patches/Tradition.cpp; on by default since 1.0.5: changes how
                                       // often some caches refresh
    float speed5FrameInterval = 0.5f;  // patches/FrameInterval.cpp; 0 = the game's 0.05 s (0.5 by default since 1.0.5)
    int daysPerFrame = 1;              // patches/DaysPerFrame.cpp; 1 = the game's one day per frame (default since 1.0.4)
    bool diplomacyChangeMonthly = true; // patches/DiplomacyChange.cpp
    bool estatesMonthlyValidity = true; // patches/Estates.cpp
    bool monthlySkipDeadTags = true;   // patches/DeadTags.cpp
    // work_spread: the same work spread over days and CPU cores: monthly_spread (patches/MonthlySpread.cpp) with
    // province_modifiers_parallel (ProvinceParallel.cpp), country_modifiers_parallel (CountryParallel.cpp),
    // army_pass_parallel (ArmyPass.cpp), army_power_weekly (ArmyPower.cpp), war_days_spread (WarDays.cpp).
    bool workSpread = true;
    bool prefetch = true;              // patches/Prefetch.cpp
    bool startup = true;               // patches/Startup*.cpp: start-up to the main menu, all its parts
    // startup_verify=1 (not written to the ini, set by hand): every startup part also runs the game's own code and
    // logs differences - slower, for checking.
    bool startupVerify = false;
    bool saves = true;                 // patches/SaveZip.cpp: saving (and loading) faster, the same save content
    bool savesVerify = false;          // saves_verify=1 (not written to the ini): check against the game's own
    bool measure = false;              // measure/Measure.cpp: EU4Perf.log month lines + EU4Perf.csv
    // save_timing=1 (not written to the ini): a log line per save and save load (measure/SaveTiming.cpp); measure=1
    // turns it on too.
    bool saveTiming = false;
    bool modifiersFast = true;         // patches/Modifiers.cpp and its parts (Patches.h)
    bool tickVerify = false;           // tick_verify=1 (not written to the ini): the tick patches also run the game's
                                       // code and log differences
    // knowledge_index (third_party/bellows): CCountry::RefreshKnowledge's loop from indexes
    // (no difference in the checked runs, -1.8 ms per game day).
    bool knowledgeIndex = true;
    // trade_range_cache (patches/TradeRange.cpp): IsInTradeRange answers kept up to 30 game days; a small
    // departure from the game (an answer can be late: 17 of 2 million in a test).
    bool tradeRangeCache = true;
    // pops_pacing (patches/PopsPacing.cpp): at speed 5 in single player, Paradox's online-service pump (pops_api.dll) at
    // most every 500 ms per context instead of twice a frame; a small departure (online callbacks up to ~0.5 s late).
    bool popsPacing = true;
    // parfor_pool (patches/ParforPool.cpp): the daily tick's parallel loops on EU4Perf's own threads
    // (every index exactly once, -1.6 ms per game day).
    bool parforPool = true;
};

Config loadConfig();

} // namespace perf
