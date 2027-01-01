#pragma once
// Event counters (calls, QueryPerformanceCounter ticks). Patches report what they did here whether or not the
// measurement is on: an atomic add, nothing more. Measure.cpp turns them into the monthly report.
#include <cstdint>

namespace perf::measure {

enum Id {
    // timed by Measure.cpp when measure=1
    Day,             // CGameState::HandleDailyTick (outermost)
    Daily,           // CGameState::DailyUpdate
    SerialCountry,   // CGameState::DailyUpdateSerialCountry
    AI,              // CGameState::DailyUpdateAI
    Provinces,       // CGameState::DailyUpdateProvinces
    Monthly,         // CGameState::MonthlyUpdate
    FramesMain,      // outermost CApplication::UpdateOneFrame (count only: it contains the day it runs)
    FramesInDay,     // UpdateOneFrame nested inside a day
    // reported by the patches
    ExtraDays,       // days_per_frame: days run at the end of a frame (timed)
    DpfNoAdvance,    // days_per_frame: the queued day did not run (should stay 0)
    TradSuppressed,  // tradition_refresh: full refresh taken back
    TradOwnRecalc,   // tradition_refresh: CalculateModifier called by the patch (timed)
    TradGameRecalc,  // tradition_refresh: the game recalculated the modifiers itself first
    DiploSkipped,    // diplomacy_change_monthly: daily walk skipped
    DiploRun,        // diplomacy_change_monthly: walk run (1st of month, save load, multiplayer)
    EstatesSkipped,  // estates_monthly_validity: estate condition answered from the estates the country has
    DeadSkipped,     // monthly_skip_dead_tags: monthly update of a dead tag skipped
    MonthlySpread,   // monthly_spread: a day's share of the monthly province and country updates (timed)
    kIdCount
};

extern const char* const kIdNames[kIdCount];

int64_t now();   // QueryPerformanceCounter
void add(Id id, int64_t ticks = 0);

struct Snapshot {
    int64_t calls[kIdCount] = {}, ticks[kIdCount] = {};
};
Snapshot snapshot();
double msPerTick();

} // namespace perf::measure
