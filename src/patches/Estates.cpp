// estates_monthly_validity. Every day CCountry::DailyUpdateSerial calls UpdateEstates for every country, and that
// evaluates the script condition (CEstateType::IsValidForCountry) of every estate type of the database to add the
// estates that became valid and remove those that no longer are (VTune: ~3.6% of the main thread). On the country's own
// day of the month (the game's monthlyDay argument) the game also decays loyalty and so on.
// The patch keeps that daily call, but outside the country's own day it answers IsValidForCountry with "valid exactly
// when the country already has the estate", which makes the add/remove loop a no-op and leaves the rest of the daily
// work as it is. Estates appear or disappear on the country's own day, up to a month later than in the game. The other
// callers (reform changes, tag changes, new states, trade cities, estate kingdoms) re-check at once, as in the game.
// Not while a save loads, not in multiplayer. Why: docs/PATCHES.md.
#include <windows.h>

#include <intrin.h>

#include <cstdint>

#include "Game.h"
#include "Hook.h"
#include "measure/Counters.h"
#include "patches/Patches.h"

namespace perf::patches {
namespace {

namespace addr = game::addr;
using game::field;
using game::rva;

thread_local void* t_country = nullptr;   // set while the daily UpdateEstates of this country runs, not on its own day

int16_t tagIndex(uint64_t tag) { return static_cast<int16_t>(tag >> 32); }

void (*g_update)(void*, bool, bool) = nullptr;
void hkUpdate(void* country, bool monthlyDay, bool b) {
    if (monthlyDay || _ReturnAddress() != rva(addr::Ret_DailyUpdateSerial_UpdateEstates) || game::keepVanilla()) {
        g_update(country, monthlyDay, b);
        return;
    }
    t_country = country;
    g_update(country, monthlyDay, b);
    t_country = nullptr;
}

bool (*g_valid)(void*, uint64_t, void*) = nullptr;
bool hkValid(void* type, uint64_t tag, void* error) {
    void* c = t_country;
    if (!c || tagIndex(tag) != tagIndex(field<uint64_t>(c, addr::C_Tag))) return g_valid(type, tag, error);
    measure::add(measure::EstatesSkipped);
    return reinterpret_cast<bool (*)(void*, void*)>(rva(addr::Country_HasEstate))(c, type);
}

} // namespace

bool installEstatesMonthlyValidity() {
    bool ok = hook(addr::Country_UpdateEstates, &hkUpdate, &g_update, "CCountry::UpdateEstates");
    ok &= hook(addr::EstateType_IsValidForCountry, &hkValid, &g_valid, "CEstateType::IsValidForCountry");
    return ok;
}

} // namespace perf::patches
