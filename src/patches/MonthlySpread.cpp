// work_spread, monthly_spread (a departure from the game; docs/PATCHES.md). On the 1st CGameState::MonthlyUpdate brings
// every province and every country up to date in one go: most of the monthly hitch. The patch leaves the 1st to the
// countries and provinces of the human players; an AI country is updated on day 2 + tag index % 27, a province no human
// owns on day 2 + id % 27. The rest of MonthlyUpdate (trade, ranks, wars, papacy...) stays on the 1st.
//
// The day's share runs right after CGameState::DailyUpdate, where HandleDailyTick itself runs MonthlyUpdate, in its
// order and with its own functions: the provinces' parallel pass and MonthlyUpdateSerial, then the countries' three
// parallel passes and MonthlyUpdateSerial. The parallel passes get an array of the day's objects instead of the game's.
//
// The day follows from the number alone, so a save needs nothing: loaded in the middle of a month, the AI objects whose
// day is still to come get their update. Once this session has seen the month's 1st, it also knows what was updated:
// nothing is updated twice when a country or province changes hands or tags, and day 28 picks up what was missed. The
// month a game starts in is left alone (InitializeNewGame has just updated everyone), as is multiplayer.
//
// _bDelayedDecay: the first parallel pass clears it on the opinions a country holds, and a country improving relations
// sets it again in its own MonthlyUpdateSerial; YearlyUpdate on 1 January does not decay the opinions that have it. In
// the game both happen on the 1st. Spread, about half of them would be found cleared, so the pass's clearing is undone
// for the relations a diplomat is still working on.
//
// report: a line per game month, among others how many countries and provinces were updated 0, 1 and more times.
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "CountryHooks.h"
#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "SessionHooks.h"
#include "Tick.h"
#include "measure/Counters.h"
#include "patches/Patches.h"

namespace perf::patches {
namespace {

namespace addr = game::addr;
using game::field;
using game::rva;

constexpr int32_t kDateDay = 24;   // game dates count hours
constexpr int kClasses = 27, kFirstDay = 2, kLastDay = kFirstDay + kClasses - 1;   // the 2nd to the 28th

// CPdxArray<T*>, as the ParallelFor3 instances read it (A)
struct PtrArray {
    void* vtable;
    void** data;
    int32_t capacity, size;
};
static_assert(sizeof(PtrArray) == 0x18);
PtrArray arrayOf(std::vector<void*>& v) {
    const auto n = static_cast<int32_t>(v.size());
    return {nullptr, v.data(), n, n};
}

// What this session knows about an object's updates; `month` is the month of the last one.
struct Mark {
    int32_t month = -1;
    int runs = 0;       // by the game's monthly loop or by the patch, in `month`
    bool made = false;  // countries: updated by the game elsewhere (CreateCountry)
};
struct Province {
    void* p;
    int id;
};
std::unordered_map<void*, Mark> g_countryMarks;   // by object: ChangeTags swaps the objects' tags, not their state
std::vector<Mark> g_provinceMarks;                // by id
std::vector<Province> g_provinces;                // _UsedProvinces; its ids kept here, away from the 12 KB objects
void** g_provincesData = nullptr;

int32_t g_month = -1;       // the current month (year * 12 + month)
int32_t g_seenMonth = -1;   // the month whose 1st went through the patch: the marks are complete for it
int32_t g_doneMonth = -1;   // a month the game updated everyone in: nothing to do
int32_t g_date = -1;        // the last day seen
bool g_first = false;       // today is the 1st: MonthlyUpdate leaves the AI out
void* g_updating = nullptr; // the country the patch is updating
bool g_report = false;

bool alive(void* country) {
    return field<int32_t>(country, addr::C_nOwnedProvinces) != 0 && field<uint8_t>(country, addr::C_TagType) != 7;
}
int tagIndex(uint64_t tag) { return static_cast<int16_t>(tag >> 32); }

bool countryAI(void* country) { return game::isAI(field<uint64_t>(country, addr::C_Tag)); }
bool provinceAI(void* province) {   // or nobody's
    const auto owner = field<uint64_t>(province, addr::P_Owner);
    return (owner >> 56) == 0 || game::isAI(owner);
}

void mark(Mark& m, bool made) {
    if (m.month != g_month) m = Mark{g_month};
    if (made) m.made = true;
    else ++m.runs;
}
Mark& provinceMark(int id) {
    if (static_cast<size_t>(id) >= g_provinceMarks.size()) g_provinceMarks.resize(id + 1);
    return g_provinceMarks[id];
}

void readProvinces() {
    const auto& used = field<PtrArray>(game::gameState(), addr::GS_UsedProvinces);
    if (used.data == g_provincesData && static_cast<size_t>(used.size) == g_provinces.size()) return;
    g_provincesData = used.data;
    g_provinces.clear();
    for (int i = 0; i < used.size; ++i) g_provinces.push_back({used.data[i], field<int32_t>(used.data[i], addr::P_Id)});
}

// Whether an object whose day is `itsDay` gets its update today; ai() is asked only when it decides.
template <class AI>
bool due(int today, int itsDay, int32_t updatedIn, AI ai) {
    if (g_seenMonth == g_month) return updatedIn != g_month && (itsDay == today || today == kLastDay);
    return itsDay == today && updatedIn != g_month && ai();   // the player's had theirs on the 1st
}

// --- _bDelayedDecay --------------------------------------------------------------------------------------------------

// CCountryDiplomacy (country +0x14F8): _ImproveRelations +0x1C8, _GettingImproveRelations +0x1E0, arrays of {int tag,
// CImproveRelation*}; _TimedOpinions2 +0x300, an array by target of arrays of CTimedOpinionModifier*. B: pdb; A: the
// pass itself (0x1402F34A9..0x1402F3526) and CImproveRelation::ProgressOneStepInternal (0x140A72A50).
constexpr uint32_t kImprove[2] = {0x14F8 + 0x1C8, 0x14F8 + 0x1E0};
constexpr uint32_t kOpinions = 0x14F8 + 0x300;
constexpr uint32_t kRelationFirst = 0x10, kRelationSecond = 0x18, kRelationEnvoy = 0x30;
constexpr uint32_t kDelayedDecay = 0x24;

std::vector<void*> g_delayed;
void collectDelayed(void* country) {
    struct Pair {
        int32_t tag;
        void* relation;
    };
    struct Row {
        void* vtable;
        void** data;
        int32_t capacity, size;
    };
    const int me = tagIndex(field<uint64_t>(country, addr::C_Tag));
    const auto& opinions = field<PtrArray>(country, kOpinions);
    const auto* rows = reinterpret_cast<const Row*>(opinions.data);
    for (const uint32_t offset : kImprove) {
        const auto& relations = field<PtrArray>(country, offset);
        const auto* pairs = reinterpret_cast<const Pair*>(relations.data);
        for (int i = 0; i < relations.size; ++i) {
            void* r = pairs[i].relation;
            if (!r || !field<void*>(r, kRelationEnvoy)) continue;
            const int first = tagIndex(field<uint64_t>(r, kRelationFirst));
            const int other = first != me ? first : tagIndex(field<uint64_t>(r, kRelationSecond));
            if (other < 0 || other >= opinions.size) continue;
            for (int k = 0; k < rows[other].size; ++k)
                if (field<uint8_t>(rows[other].data[k], kDelayedDecay)) g_delayed.push_back(rows[other].data[k]);
        }
    }
}

// --- the parallel passes ---------------------------------------------------------------------------------------------

using ParFn = void (*)(void* array, void* functor);
ParFn g_provinceMonthly = nullptr, g_countryMonthly = nullptr, g_favors = nullptr, g_powerBalance = nullptr;

void runCountryMonthly(std::vector<void*>& countries, void* functor) {
    g_delayed.clear();
    for (void* c : countries) collectDelayed(c);
    PtrArray a = arrayOf(countries);
    g_countryMonthly(&a, functor);
    for (void* opinion : g_delayed) field<uint8_t>(opinion, kDelayedDecay) = 1;
}

std::vector<void*> g_list;   // the 1st: what the game's pass gets

bool firstOf(void* array, uint32_t offset) {
    return g_first && tick::inDay() && array == static_cast<uint8_t*>(game::gameState()) + offset;
}
bool humanCountries(void* array) {
    if (!firstOf(array, addr::GS_ActiveCountries)) return false;
    const auto& a = *static_cast<PtrArray*>(array);
    g_list.clear();
    for (int i = 0; i < a.size; ++i)
        if (!alive(a.data[i]) || !countryAI(a.data[i])) g_list.push_back(a.data[i]);
    return true;
}
void hkProvinceMonthly(void* array, void* functor) {
    if (!firstOf(array, addr::GS_UsedProvinces)) return g_provinceMonthly(array, functor);
    readProvinces();
    g_list.clear();
    for (const Province& p : g_provinces)
        if (!provinceAI(p.p)) g_list.push_back(p.p);
    PtrArray a = arrayOf(g_list);
    g_provinceMonthly(&a, functor);
}
void hkCountryMonthly(void* array, void* functor) {
    if (!humanCountries(array)) return g_countryMonthly(array, functor);
    runCountryMonthly(g_list, functor);
}
void hkFavors(void* array, void* functor) {
    if (!humanCountries(array)) return g_favors(array, functor);
    PtrArray a = arrayOf(g_list);
    g_favors(&a, functor);
}
void hkPowerBalance(void* array, void* functor) {   // also called when a save is loaded (ApplySavegameFixes)
    if (!humanCountries(array)) return g_powerBalance(array, functor);
    PtrArray a = arrayOf(g_list);
    g_powerBalance(&a, functor);
}

// --- the serial updates ----------------------------------------------------------------------------------------------

void (*g_provinceSerial)(void*) = nullptr;
void hkProvinceSerial(void* province) {
    if (tick::inDay()) {
        if (g_first && provinceAI(province)) return;
        mark(provinceMark(field<int32_t>(province, addr::P_Id)), false);
    }
    g_provinceSerial(province);
}

bool onCountryMonthly(void* country, void* ret) {
    if (country == g_updating) return false;   // marked by countriesOf
    const bool loop = ret == rva(addr::Ret_MonthlyUpdate_CountrySerial);
    if (loop && (!tick::inDay() || !alive(country))) return false;   // the dead: monthly_skip_dead_tags
    if (loop && g_first && countryAI(country)) return true;
    mark(g_countryMarks[country], !loop);
    return false;
}

// --- report ----------------------------------------------------------------------------------------------------------

struct Month {
    int64_t provinceTicks = 0, cacheTicks = 0, countryTicks = 0, maxDay = 0;
    int longest = 0, provinces = 0, countries = 0, days = 0;
    int kept = 0;   // _bDelayedDecay
};
Month g_m;

struct Tally {
    int zero = 0, once = 0, more = 0;
    std::string odd;
    void add(const Mark* m, const std::string& name) {
        const bool current = m && m->month == g_month;
        const int runs = current ? m->runs : 0;
        const bool none = runs == 0 && !(current && m->made);
        ++(none ? zero : runs > 1 ? more : once);
        if ((none || runs > 1) && odd.size() < 60) odd += " " + name + "=" + std::to_string(runs);
    }
};

// Before the new month's marks, with g_month still the old one.
void reportMonth(int year, int month) {
    if (!g_report || g_seenMonth != g_month || g_month < 0) return;
    void* gs = game::gameState();
    Tally c, p;
    for (void **i = field<void**>(gs, addr::GS_AllCountries), **e = field<void**>(gs, addr::GS_AllCountries + 8); i < e; ++i) {
        if (!alive(*i)) continue;
        const auto it = g_countryMarks.find(*i);
        c.add(it != g_countryMarks.end() ? &it->second : nullptr,
              std::string(static_cast<const char*>(*i) + addr::C_Tag, 3));
    }
    readProvinces();
    for (const Province& q : g_provinces) p.add(&provinceMark(q.id), std::to_string(q.id));
    const double k = measure::msPerTick();
    logf("monthly_spread, the month before %04d-%02d-01: countries updated 0 times %d, once %d, more %d%s%s | provinces "
         "0 times %d, once %d, more %d%s%s | spread over %d days: %d provinces %.1f ms, %d countries: caches %.1f ms, "
         "serial %.1f ms; the longest share %.1f ms on day %d | delayed decay kept %d",
         year, month, c.zero, c.once, c.more, c.odd.empty() ? "" : " (SOME COUNTRIES NOT UPDATED ONCE):", c.odd.c_str(),
         p.zero, p.once, p.more, p.odd.empty() ? "" : " (SOME PROVINCES NOT UPDATED ONCE):", p.odd.c_str(), g_m.days,
         g_m.provinces, g_m.provinceTicks * k, g_m.countries, g_m.cacheTicks * k, g_m.countryTicks * k, g_m.maxDay * k,
         g_m.longest, g_m.kept);
}

// --- the day's share -------------------------------------------------------------------------------------------------

std::vector<void*> g_today;

void provincesOf(int day, void* functor) {
    readProvinces();
    g_today.clear();
    for (const Province& p : g_provinces)
        if (due(day, kFirstDay + p.id % kClasses, provinceMark(p.id).month, [&] { return provinceAI(p.p); }))
            g_today.push_back(p.p);
    if (g_today.empty()) return;
    PtrArray a = arrayOf(g_today);
    g_provinceMonthly(&a, functor);
    for (void* p : g_today) mark(provinceMark(field<int32_t>(p, addr::P_Id)), false);
    if (!provincesMonthlyInSteps(g_today, g_provinceSerial))   // province_modifiers_parallel
        for (void* p : g_today) g_provinceSerial(p);
    g_m.provinces += static_cast<int>(g_today.size());
}

void countriesOf(int day, void* functor, int32_t* random) {
    void* gs = game::gameState();
    void** all = field<void**>(gs, addr::GS_AllCountries);
    const auto n = static_cast<int>(field<void**>(gs, addr::GS_AllCountries + 8) - all);
    // A country's place in the list is its tag index (A: CountryPairs.cpp checks it).
    const bool everyone = g_seenMonth == g_month && day == kLastDay;
    g_today.clear();
    for (int i = everyone ? 1 : day - kFirstDay; i < n; i += everyone ? 1 : kClasses) {
        if (i == 0 || !alive(all[i])) continue;
        const auto it = g_countryMarks.find(all[i]);
        if (due(day, kFirstDay + i % kClasses, it != g_countryMarks.end() ? it->second.month : -1,
                [&] { return countryAI(all[i]); }))
            g_today.push_back(all[i]);
    }
    if (g_today.empty()) return;
    const int64_t t0 = measure::now();
    const auto& active = field<PtrArray>(gs, addr::GS_ActiveCountries);
    g_list.clear();
    for (void* c : g_today)
        if (std::find(active.data, active.data + active.size, c) != active.data + active.size) g_list.push_back(c);
    reinterpret_cast<void (*)(const char*, int, int32_t*)>(rva(addr::Random_GetIntegersForMacro))(nullptr, 0xE31, random);
    runCountryMonthly(g_list, functor);
    g_m.kept += static_cast<int>(g_delayed.size());
    PtrArray a = arrayOf(g_list);
    g_favors(&a, functor);
    g_powerBalance(&a, functor);
    const int64_t t1 = measure::now();
    countryPairsNewPass();   // its state is gathered once per run of countries
    const auto update =
        reinterpret_cast<void (*)(void*, bool, bool)>(rva(addr::Country_MonthlyUpdateSerial));   // through the hook
    const auto begin = [](void* c) {
        if (!alive(c)) return false;
        mark(g_countryMarks[c], false);
        g_updating = c;
        ++g_m.countries;
        return true;
    };
    if (!countriesMonthlyInSteps(g_today, begin, update))   // country_modifiers_parallel
        for (void* c : g_today)
            if (begin(c)) update(c, false, true);   // the arguments of the game's loop in a daily tick
    g_updating = nullptr;
    countryPairsNewPass();
    g_m.cacheTicks += t1 - t0;
    g_m.countryTicks += measure::now() - t1;
}

void runDay(int day) {
    static int32_t random[1000];   // the game's array for the first pass; a country reads two by its own index
    int32_t* numbers = random;
    void* functor = &numbers;   // the passes' functor: one captured reference (only the first country pass follows it)
    const int64_t t0 = measure::now();
    provincesOf(day, &functor);
    g_m.provinceTicks += measure::now() - t0;
    countriesOf(day, &functor, random);
    const int64_t ticks = measure::now() - t0;
    measure::add(measure::MonthlySpread, ticks);
    ++g_m.days;
    if (ticks > g_m.maxDay) g_m.maxDay = ticks, g_m.longest = day;
}

// Another game: nothing is known about its objects.
void forget() {
    g_countryMarks.clear();
    g_provinceMarks.clear();
    g_provinces.clear();
    g_provincesData = nullptr;
    g_month = g_seenMonth = g_doneMonth = g_date = -1;
    g_first = false;
    g_m = Month{};
}

// Right after the day's CGameState::DailyUpdate, before a MonthlyUpdate.
void afterDailyUpdate() {
    const int32_t date = game::currentDate();
    if (g_date >= 0 && date != g_date + kDateDay) forget();
    g_date = date;
    const game::Ymd y = game::toYmd(date);
    const bool vanilla = game::keepVanilla();
    g_first = false;
    if (y.day == 1) {
        reportMonth(y.year, y.month);
        g_m = Month{};
        g_provincesData = nullptr;   // the list is read anew once a month
        g_month = y.year * 12 + y.month;
        (vanilla ? g_doneMonth : g_seenMonth) = g_month;
        g_first = !vanilla;
        return;
    }
    g_month = y.year * 12 + y.month;
    if (vanilla || y.day > kLastDay || g_doneMonth == g_month) return;
    const game::Ymd start = game::toYmd(field<int32_t>(game::gameState(), addr::GS_StartDate));
    if (start.year * 12 + start.month == g_month) return;
    runDay(y.day);
}

} // namespace

bool installMonthlySpread(bool report) {
    if (!addr::Par_ProvinceMonthly || !addr::Par_CountryMonthly || !addr::Par_CountryFavors ||
        !addr::Par_CountryPowerBalance || !addr::Province_MonthlyUpdateSerial || !addr::Random_GetIntegersForMacro) {
        logf("monthly_spread: this build has not got its addresses, the game's monthly update stays");
        return true;
    }
    g_report = report;
    // The day's share last: g_first is set there, so without it the hooks before it change nothing.
    return session::onInitGameData(&forget, nullptr) && country::onMonthly(&onCountryMonthly) &&
           hook(addr::Province_MonthlyUpdateSerial, &hkProvinceSerial, &g_provinceSerial,
                "CProvince::MonthlyUpdateSerial") &&
           hook(addr::Par_ProvinceMonthly, &hkProvinceMonthly, &g_provinceMonthly, "ParallelFor3: provinces, monthly") &&
           hook(addr::Par_CountryMonthly, &hkCountryMonthly, &g_countryMonthly, "ParallelFor3: countries, monthly") &&
           hook(addr::Par_CountryFavors, &hkFavors, &g_favors, "ParallelFor3: countries, UpdateFavors") &&
           hook(addr::Par_CountryPowerBalance, &hkPowerBalance, &g_powerBalance,
                "ParallelFor3: countries, power balance") &&
           tick::onDailyUpdateDone(&afterDailyUpdate);
}

} // namespace perf::patches
