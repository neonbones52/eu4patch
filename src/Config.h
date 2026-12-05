#pragma once
// EU4Perf.ini next to eu4.exe, section [patches]. A missing key is written with its default, so the file always shows
// every switch. Read once at startup: changes take effect on the next game start.

namespace perf {

struct Config {
    bool traditionRefresh = false;     // patches/Tradition.cpp; off by default: changes how often some caches refresh
    float speed5FrameInterval = 0.25f; // patches/FrameInterval.cpp; 0 = the game's 0.05 s
    int daysPerFrame = 3;              // patches/DaysPerFrame.cpp; 1 = the game's one day per frame
    bool diplomacyChangeMonthly = true; // patches/DiplomacyChange.cpp
    bool estatesMonthlyValidity = true; // patches/Estates.cpp
    bool monthlySkipDeadTags = true;   // patches/DeadTags.cpp
    bool prefetch = true;              // patches/Prefetch.cpp
    bool measure = false;              // measure/Measure.cpp: EU4Perf.log month lines + EU4Perf.csv
};

Config loadConfig();

} // namespace perf
