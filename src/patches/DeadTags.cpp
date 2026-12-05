// monthly_skip_dead_tags. CGameState::MonthlyUpdate runs CCountry::MonthlyUpdateSerial for all ~1360 tags of
// _AllCountries, about half of them dead (no provinces). For a dead tag the update only ages the tag's own state
// (relations, temporary modifiers, corruption, power projection, modifiers...); the branch that touches other countries
// runs for living countries only. Each call drags parts of a 40 KB CCountry and its relation array through the cache.
// The patch skips the call from that loop for tags without provinces: their state stays as it was when they died.
// When a tag is released, CreateCountry runs its daily and monthly updates itself, so it starts fresh. Not while a save
// loads, not in multiplayer. Why: docs/PATCHES.md.
#include <windows.h>

#include <cstdint>

#include "CountryHooks.h"
#include "Game.h"
#include "Hook.h"
#include "measure/Counters.h"
#include "patches/Patches.h"

namespace perf::patches {
namespace {

namespace addr = game::addr;
using game::field;
using game::rva;

bool skipDead(void* country, void* ret) {
    if (ret != rva(addr::Ret_MonthlyUpdate_CountrySerial) || field<int32_t>(country, addr::C_nOwnedProvinces) != 0 ||
        field<uint8_t>(country, addr::C_TagType) == 7 || game::keepVanilla())
        return false;
    measure::add(measure::DeadSkipped);
    return true;
}

} // namespace

bool installMonthlySkipDeadTags() {
    return country::onMonthly(&skipDead);
}

} // namespace perf::patches
