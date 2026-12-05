// diplomacy_change_monthly. CCountry::DailyUpdateSerialCheckDiplomacyChange runs for every country every day and walks
// all its CDiplomacyStatus entries (72 bytes, one per country of the database) to clear the _bHasChanged bit, which ~35
// diplomatic setters raise. Outside a save load that is all it does; the bit is read only by the save writer (it puts
// "has changed" into the file) and by this function's own load-time branch. The walk touches every cache line of the
// array and waits on DRAM most of the time (VTune: the hottest function of the main thread, ~3% of its cycles).
// The patch lets it run on the 1st of each month only, and always while a save loads or in multiplayer: the game state
// is the same, a save marks the statuses changed during the month instead of during the day. Why: docs/PATCHES.md.
#include <windows.h>

#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "measure/Counters.h"
#include "patches/Patches.h"

namespace perf::patches {
namespace {

namespace addr = game::addr;
using game::field;
using game::rva;

bool mustRun() { return game::toYmd(game::currentDate()).day == 1 || game::keepVanilla(); }

void (*g_orig)(void*) = nullptr;
void hk(void* country) {
    if (mustRun()) {
        g_orig(country);
        measure::add(measure::DiploRun);
    } else {
        measure::add(measure::DiploSkipped);
    }
}

} // namespace

bool installDiplomacyChangeMonthly() {
    return hook(addr::Country_CheckDiplomacyChange, &hk, &g_orig, "CCountry::DailyUpdateSerialCheckDiplomacyChange");
}

} // namespace perf::patches
