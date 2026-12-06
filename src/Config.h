#pragma once
// EU4Perf.ini next to eu4.exe, section [patches]. A missing key is written with its default, so the file always shows
// every switch. Read once at startup: changes take effect on the next game start.

namespace perf {

struct Config {
    bool traditionRefresh = false;     // patches/Tradition.cpp; off by default: changes how often some caches refresh
    float speed5FrameInterval = 0.25f; // patches/FrameInterval.cpp; 0 = the game's 0.05 s
    int daysPerFrame = 1;              // patches/DaysPerFrame.cpp; 1 = the game's one day per frame (default since 1.0.4)
    bool diplomacyChangeMonthly = true; // patches/DiplomacyChange.cpp
    bool estatesMonthlyValidity = true; // patches/Estates.cpp
    bool monthlySkipDeadTags = true;   // patches/DeadTags.cpp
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
    // tick_counters=1 (not written to the ini): per game month, how often the expensive parts of the country tick run
    // (measure/TickCounters.cpp, docs/tick.md); diagnostics, a few ms per game day.
    bool tickCounters = false;
    bool modifiersFast = true;         // patches/Modifiers.cpp: CModifier::operator+= and GetModifiers, the same result
    bool tickVerify = false;           // tick_verify=1 (not written to the ini): the tick patches also run the game's
                                       // code and log differences
};

Config loadConfig();

} // namespace perf
