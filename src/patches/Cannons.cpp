// modifiers_fast, fleet cannons (the same answers as the game: docs/tick.md «Пушки флота»). Idea: Bellows'
// cannon_merge (MIT); the code is ours.
//
// CUnit::GetTotalNumOfCannons(unit) (A: 0x140D52DB0) sums CShip::GetCannons over the fleet's ships (unit +0x30..+0x38).
// For each ship it builds a sparse CModifier on its stack - CSubUnit::GetDrillModifier (constructs it),
// GetRegimentCategoryModifier, += the mercenary company's modifier and the admiral's personality, += the tech country's
// cached modifiers (dense, ~650 slots), += the navy flagship's modifiers - hands it to CShip::GetCannons (A: 0x140AEA8D0)
// and destroys it (~CModifier inlined, A: the same steps as 0x1400943A0). GetCannons reads 8 types of it (first pair of
// the type, then the type's value object if one is set): 0x23F, 0x1FA, 0x15C, 0x15B and one of 0x201..0x204 by ship
// type. After the loop the function works out a flagship sum it never returns (A: the result is the loop's sum).
//
// The patch builds the ship's modifier the game's way up to the two big merges, and adds what the country's and the
// flagship's modifiers would add to the 8 types instead of merging them: operator+= adds a source's pair to the first
// pair of its type in a sparse destination or appends it (patches/Modifiers.cpp), so the first pair of a type ends as
// its value before the merges plus the sources' contributions; a dense source contributes, for each slot holding the
// type, the value of the type's own slot. Then GetCannons' arithmetic, the game's rounding and 32-bit wrap-around.
// The tail after the loop (virtual getters of CNavy and of the unit's mission, GetModifiers, a std::function that only
// adds to a local) is skipped. To the game's function: a unit that is not a CNavy, a value object set for any of the
// 8 types or 0x168 (the tail's), a dense ship modifier, a negative type or a slot past the end in a source.
// tick_verify=1: the game's function runs too, differences are counted (the first ones logged) and its answer returned.
#include <windows.h>

#include <intrin.h>

#include <atomic>
#include <cstdint>
#include <cstring>

#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "Tick.h"
#include "measure/Counters.h"
#include "patches/Patches.h"

namespace perf::patches {
namespace {

namespace addr = game::addr;

struct Pair {
    int32_t id, val;
};
constexpr int32_t kNone = addr::kModNone;

// The types GetCannons reads (names from its tooltip, B): number_of_cannons, its modifier, the flagship's cannons and
// modifier, then the heavy / light / galley / transport ship modifier (ship type 3..6).
enum Slot { kCannons, kCannonsMod, kFlagCannons, kFlagMod, kShipType0, kSlots = 8 };
constexpr int32_t kTypes[kSlots] = {0x23F, 0x1FA, 0x15C, 0x15B, 0x201, 0x202, 0x203, 0x204};
constexpr int32_t kTailType = 0x168;
int8_t g_slotOf[kNone];   // type -> Slot, -1 for the others

// CSubUnit / CShip (A: GetTotalNumOfCannons, GetCannons): definition +0x20 (type +0x10, base cannons +0x38), unit +0x40,
// country tag +0x50, category +0x64, CFlagship* +0x88. CUnit: ships +0x30..+0x38, mercenary company +0x48, leader +0xD8.
constexpr size_t kShipDef = 0x20, kDefType = 0x10, kDefCannons = 0x38, kShipUnit = 0x40, kShipTag = 0x50,
                 kShipCategory = 0x64, kShipFlagship = 0x88;
constexpr size_t kUnitShips = 0x30, kUnitShipsEnd = 0x38, kUnitMerc = 0x48, kUnitLeader = 0xD8;
constexpr size_t kFlagshipModifier = 0x58;   // CFlagship::_Modifiers
constexpr size_t kCountries = 0x118, kCountryCached = 0x28C0;   // CCountryDataBase::_CountryPtrs, CCountry::_CachedData
constexpr size_t kModSize = 0xC0;

template <class T>
T at(const void* p, size_t off) {
    return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(p) + off);
}

using CannonsFn = int32_t (*)(void* unit);
using DrillFn = void* (*)(void* ship, void* out);
using CategoryFn = void (*)(int32_t category, uint64_t tag, void* mod);
using PtrFn = void* (*)(void*);
using TechFn = const uint64_t* (*)(void* ship, uint64_t* out);
using AddFn = void* (*)(void* dst, const void* src);
using BoolVfn = bool (*)(void*);
using PtrVfn = void* (*)(void*);

CannonsFn g_orig = nullptr;
DrillFn g_drill = nullptr;
CategoryFn g_category = nullptr;
PtrFn g_mercModifier = nullptr, g_personality = nullptr, g_getModifiers = nullptr, g_flagship = nullptr;
PtrFn g_dtor = nullptr;
TechFn g_tech = nullptr;
AddFn g_add = nullptr;
const uint8_t* const* g_defs = nullptr;
const uint8_t* const* g_countryDb = nullptr;
const void* g_navyVtable = nullptr;
bool g_verify = false, g_report = false;

std::atomic<uint64_t> g_calls{0}, g_ours{0}, g_ships{0}, g_notNavy{0}, g_valueObject{0}, g_unusual{0}, g_checked{0},
    g_differ{0};

bool valueObjectsUnset() {
    const uint8_t* defs = *g_defs;
    if (!defs) return false;
    const auto obj = [&](int32_t t) { return at<const void*>(defs, size_t(t) * addr::kModDefSize + addr::ModDef_pValueObject); };
    for (int32_t t : kTypes)
        if (obj(t)) return false;
    return !obj(kTailType);
}

// What src added by operator+= would add to the 8 types (wrapping like the game's int adds); false = unusual.
bool contribute(const uint8_t* src, uint32_t acc[kSlots]) {
    const int32_t n = at<int32_t>(src, addr::Mod_nSize);
    if (n <= 0) return true;
    const auto* p = at<const Pair*>(src, addr::Mod_pData);
    if (!p) return false;
    const bool dense = at<bool>(src, addr::Mod_bDense);
    for (int32_t i = 0; i < n; ++i) {
        const int32_t id = p[i].id;
        if (id == kNone) continue;
        if (id < 0) return false;
        if (dense && id < kNone && id >= n) return false;   // the game would read past the source
        if (id >= kNone) continue;
        const int k = g_slotOf[id];
        if (k < 0) continue;
        acc[k] += static_cast<uint32_t>(dense ? p[id].val : p[i].val);
    }
    return true;
}

// A source's contributions, worked out once per call (the fleet's ships share the country and the flagship).
struct Cached {
    const uint8_t* src;
    bool ok;
    uint32_t v[kSlots];
};
struct Cache {
    Cached e[4];
    int n = 0;
    bool add(const uint8_t* src, uint32_t acc[kSlots]) {
        for (int i = 0; i < n; ++i)
            if (e[i].src == src) {
                for (int k = 0; k < kSlots; ++k) acc[k] += e[i].v[k];
                return e[i].ok;
            }
        uint32_t v[kSlots] = {};
        const bool ok = contribute(src, v);
        if (n < 4) {
            e[n].src = src;
            e[n].ok = ok;
            std::memcpy(e[n].v, v, sizeof v);
            ++n;
        }
        for (int k = 0; k < kSlots; ++k) acc[k] += v[k];
        return ok;
    }
};

int32_t rounded(uint32_t v) {   // GetCannons: (v < 0 ? v - 500 : v + 500) / 1000, 32-bit
    const uint32_t r = static_cast<int32_t>(v) < 0 ? v - 500u : v + 500u;
    return static_cast<int32_t>(r) / 1000;
}

// CShip::GetCannons (A: 0x140AEA8D0) without a tooltip, from the 8 values.
int32_t shipCannons(const uint8_t* ship, const uint32_t v[kSlots]) {
    const uint8_t* def = at<const uint8_t*>(ship, kShipDef);
    uint32_t base = static_cast<uint32_t>(at<int32_t>(def, kDefCannons));
    uint32_t mult = 1000;
    const int32_t type = at<int32_t>(def, kDefType);
    const int typeSlot = type >= 3 && type <= 6 ? kShipType0 + (type - 3) : -1;
    if (at<const void*>(ship, kShipUnit)) {
        base += static_cast<uint32_t>(rounded(v[kCannons]));
        mult = v[kCannonsMod] + 1000u;
        if (typeSlot >= 0) mult += v[typeSlot];
    }
    if (at<const void*>(ship, kShipFlagship)) {
        base += static_cast<uint32_t>(rounded(v[kFlagCannons]));
        base += static_cast<uint32_t>(rounded(v[kCannons]));
        mult += v[kFlagMod];
        mult += v[kCannonsMod];
        if (typeSlot >= 0) mult += v[typeSlot];
    }
    const int64_t prod = int64_t(static_cast<int32_t>(base * 1000u)) * int64_t(static_cast<int32_t>(mult));
    return rounded(static_cast<uint32_t>(static_cast<uint64_t>(prod / 1000)));
}

int32_t firstOf(const uint8_t* mod, int32_t id) {
    const int32_t n = at<int32_t>(mod, addr::Mod_nSize);
    const auto* p = at<const Pair*>(mod, addr::Mod_pData);
    for (int32_t i = 0; i < n; ++i)
        if (p[i].id == id) return p[i].val;
    return 0;
}

// The fleet's cannons the patch's way; false = leave it to the game (nothing of the game's changed).
bool fleetCannons(uint8_t* unit, int32_t& out, uint64_t& ships) {
    if (at<const void*>(unit, 0) != g_navyVtable) {
        g_notNavy.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    if (!valueObjectsUnset()) {
        g_valueObject.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    auto* const* it = at<uint8_t* const*>(unit, kUnitShips);
    auto* const* end = at<uint8_t* const*>(unit, kUnitShipsEnd);
    const uint8_t* countries = at<const uint8_t*>(*g_countryDb, kCountries);
    Cache cache;
    void* lastNavy = nullptr;
    bool haveNavy = false;
    const uint8_t* lastFlagship = nullptr;
    uint32_t total = 0;
    ships = 0;
    for (; it != end; ++it) {
        uint8_t* ship = *it;
        alignas(16) uint8_t mod[kModSize];
        g_drill(ship, mod);
        g_category(at<int32_t>(ship, kShipCategory), at<uint64_t>(ship, kShipTag), mod);
        uint8_t* sub = at<uint8_t*>(ship, kShipUnit);
        if (sub) {
            if (void* merc = at<void*>(sub, kUnitMerc)) g_add(mod, g_mercModifier(merc));
            if (sub = at<uint8_t*>(ship, kShipUnit); sub) {
                if (void* leader = at<void*>(sub, kUnitLeader))
                    if (void* p = g_personality(leader)) g_add(mod, p);
            }
        }
        uint64_t tagOut[2];
        const uint64_t tag = *g_tech(ship, tagOut);
        const auto idx = static_cast<int16_t>(tag >> 32);
        auto* country = at<uint8_t*>(countries, size_t(int64_t(idx)) * 8);
        const auto* countryMod = static_cast<const uint8_t*>(g_getModifiers(country + kCountryCached)) + addr::CCD_Modifiers;
        const uint8_t* flagshipMod = nullptr;
        sub = at<uint8_t*>(ship, kShipUnit);
        if (sub) {
            auto vt = at<void* const*>(sub, 0);
            if (reinterpret_cast<BoolVfn>(vt[0x88 / 8])(sub)) {
                void* navy = reinterpret_cast<PtrVfn>(vt[0x78 / 8])(sub);
                if (!haveNavy || navy != lastNavy) {   // GetFlagship only reads (A): once per navy
                    const auto* fs = static_cast<const uint8_t*>(g_flagship(navy));
                    lastFlagship = fs ? at<const uint8_t*>(fs, kShipFlagship) : nullptr;
                    lastNavy = navy;
                    haveNavy = true;
                }
                if (lastFlagship) flagshipMod = lastFlagship + kFlagshipModifier;
            }
        }
        bool ok = !at<bool>(mod, addr::Mod_bDense);
        uint32_t v[kSlots];
        if (ok) {
            for (int k = 0; k < kSlots; ++k) v[k] = static_cast<uint32_t>(firstOf(mod, kTypes[k]));
            ok = cache.add(countryMod, v);
            if (ok && flagshipMod) ok = cache.add(flagshipMod, v);
        }
        g_dtor(mod);
        if (!ok) {
            g_unusual.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        total += static_cast<uint32_t>(shipCannons(ship, v));
        ++ships;
    }
    out = static_cast<int32_t>(total);
    return true;
}

int32_t oursOrGame(void* unit) {
    int32_t r = 0;
    uint64_t ships = 0;
    if (!fleetCannons(static_cast<uint8_t*>(unit), r, ships)) return g_orig(unit);
    if (g_report) {
        g_ours.fetch_add(1, std::memory_order_relaxed);
        g_ships.fetch_add(ships, std::memory_order_relaxed);
    }
    return r;
}

int32_t hk(void* unit) {
    if (g_report) g_calls.fetch_add(1, std::memory_order_relaxed);
    if (g_verify) {
        int32_t mine = 0;
        uint64_t ships = 0;
        const bool ours = fleetCannons(static_cast<uint8_t*>(unit), mine, ships);
        const int32_t theirs = g_orig(unit);
        if (ours) {
            g_ours.fetch_add(1, std::memory_order_relaxed);
            g_ships.fetch_add(ships, std::memory_order_relaxed);
            g_checked.fetch_add(1, std::memory_order_relaxed);
            if (mine != theirs && g_differ.fetch_add(1, std::memory_order_relaxed) < 16)
                logf("cannons_fast: GetTotalNumOfCannons DIFFERS (%llu ships: the game's %d, ours %d)",
                     static_cast<unsigned long long>(ships), theirs, mine);
        }
        return theirs;
    }
    return oursOrGame(unit);
}

constexpr int kN = 8;
int32_t g_lastMonth = -1;
uint64_t g_prev[kN] = {};
void onDayEnd(int64_t) {
    const game::Ymd y = game::toYmd(game::currentDate());
    const int32_t m = y.year * 12 + y.month;
    if (m == g_lastMonth) return;
    const bool first = g_lastMonth < 0;
    g_lastMonth = m;
    const uint64_t now[kN] = {g_calls.load(), g_ours.load(), g_ships.load(), g_notNavy.load(),
                              g_valueObject.load(), g_unusual.load(), g_checked.load(), g_differ.load()};
    uint64_t v[kN];
    for (int i = 0; i < kN; ++i) v[i] = now[i] - g_prev[i], g_prev[i] = now[i];
    if (first) return;
    logf("cannons_fast %04d-%02d: GetTotalNumOfCannons %llu calls, ours %llu (%llu ships), the game's: not a navy %llu, "
         "a value object set %llu, unusual %llu",
         y.year, y.month, v[0], v[1], v[2], v[3], v[4], v[5]);
    if (g_verify)
        logf("cannons_fast verify %04d-%02d: %llu checked, %llu differ (%llu in all)", y.year, y.month, v[6], v[7], now[7]);
}

} // namespace

bool installCannonsFast(bool verify, bool report) {
    if (!addr::Unit_GetTotalNumOfCannons || !addr::ModifierDefs_pData) {
        logf("cannons_fast: this build has not got its addresses, the game's function stays");
        return true;
    }
    for (int8_t& s : g_slotOf) s = -1;
    for (int k = 0; k < kSlots; ++k) g_slotOf[kTypes[k]] = static_cast<int8_t>(k);
    g_drill = reinterpret_cast<DrillFn>(game::rva(addr::SubUnit_GetDrillModifier));
    g_category = reinterpret_cast<CategoryFn>(game::rva(addr::SubUnit_GetRegimentCategoryModifier));
    g_mercModifier = reinterpret_cast<PtrFn>(game::rva(addr::MercenaryCompany_GetModifier));
    g_personality = reinterpret_cast<PtrFn>(game::rva(addr::Leader_GetPersonality));
    g_tech = reinterpret_cast<TechFn>(game::rva(addr::SubUnit_GetTechCountry));
    g_flagship = reinterpret_cast<PtrFn>(game::rva(addr::Navy_GetFlagship));
    g_dtor = reinterpret_cast<PtrFn>(game::rva(addr::Modifier_Dtor));
    // through the hooked entries, as the game's own calls go (patches/Modifiers.cpp)
    g_add = reinterpret_cast<AddFn>(game::rva(addr::Modifier_AddAssign));
    g_getModifiers = reinterpret_cast<PtrFn>(game::rva(addr::CountryCachedData_GetModifiers));
    g_defs = static_cast<const uint8_t* const*>(game::rva(addr::ModifierDefs_pData));
    g_countryDb = static_cast<const uint8_t* const*>(game::rva(addr::CountryDataBase_pInstance));
    g_navyVtable = game::rva(addr::Navy_vtable);
    g_verify = verify;
    g_report = report || verify;
    const bool ok = hook(addr::Unit_GetTotalNumOfCannons, &hk, &g_orig, "CUnit::GetTotalNumOfCannons");
    if (g_report) tick::onDayEnd(&onDayEnd);
    return ok;
}

} // namespace perf::patches
