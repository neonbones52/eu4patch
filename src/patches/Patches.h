#pragma once
// The speed patches. Each one changes what the game does, so each has its own switch (Config.h); why each is safe and
// what it measured: docs/PATCHES.md.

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

// heap = game | mimalloc | mimalloc_large: the game's heap on mimalloc, optionally on large pages. Installed from
// DllMain, before the game's CRT starts (the mode is read even earlier, in a TLS callback); reported once the log is open.
bool installHeap();
bool heapActive();   // the game's allocations go to mimalloc
void heapReport();

} // namespace perf::patches
