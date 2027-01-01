// work_spread, country_modifiers_parallel (a departure from the game; docs/PATCHES.md). A part of
// monthly_spread: the day's countries go through CCountry::MonthlyUpdateSerial in three steps instead of one after
// another. (1) One by one, the function up to its call of CalculateModifier: diplomacy, factions, events, expenses,
// manpower, tradition. (2) CCountry::CalculateModifier of all of them, on parfor_pool's threads, in waves. (3) One by one,
// the rest: income, subjects' taxes, loans, casus belli. The game's own code runs in each step, each country once.
//
// Why (2) may run in parallel, and why in waves (A unless marked: CalculateModifier 0x140327D50, the 120 steps of the
// table 0x141CB4E00 and what they call; docs/PATCHES.md). A country writes itself, except:
//  - step 112 rebuilds the subject -> overlord modifiers of each of its subjects (+0x96F8) and reads the subjects'
//    modifiers, while step 108 of a subject reads its overlord's. So a country and its overlord are never worked out at
//    the same time: a wave holds the countries with no subject left in a later or the same wave - subjects first;
//  - step 32 shows the local player a message about a subject: the player's subjects are worked out one by one, after
//    the waves (countries under human control never come here: theirs is the 1st);
//  - UpdateFactions, when the country has factions and no leading one: also one by one. (1) has just called it, so this
//    is not expected.
// Comparing subjects' strength calls GetModifiers for other countries and drops the result once their strength is known
// (+0x96C0, +0x96C8, +0x9968 not negative); for a country being worked out on another thread the game would log a call
// stack, so Modifiers.cpp's GetModifiers answers quietly during the pass. A country whose strength is not known yet is
// worked out one by one. Without that hook the countries go the game's way.
//
// The function is cut at two sites (A). 0x1402F642D, `mov rcx, r12; call CalculateModifier`: step 1 goes from here to the
// function's epilogue 0x1402F7DB8, any other caller gets the call. 0x1402F369C, the first instructions after the
// prologue: in step 3 execution goes on at 0x1402F6435 with what the first part left. What the rest reads before
// writing it, over all paths: rbx, r12, r13, r14 and four stack slots: the game state, the all-countries vector, the
// country's subject type and the date. They are kept from the first part's own registers and frame.
//
// tick_verify: after each wave its countries are worked out again alone, from the same innovativeness and fervor (which
// a run changes), and the results compared: the total modifiers, those for the overlord, innovativeness, fervor and
// morale. report: a line per month.
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "CountryHooks.h"
#include "Game.h"
#include "Log.h"
#include "MidHook.h"
#include "Tick.h"
#include "measure/Counters.h"
#include "patches/Patches.h"

namespace perf::patches {
namespace {

namespace addr = game::addr;
using game::field;
using game::rva;

// CCountry (A: the functions named above)
constexpr uint32_t kOverlord = 0x18F0;                         // CCountryTag; the top byte 0 = none
constexpr uint32_t kFactions = 0x21A8, kTopFaction = 0x21E8;   // int: how many; CFaction*
constexpr uint32_t kArmyPower = 0x96C0, kMilitaryPower = 0x96C8, kNavyScore = 0x9968;   // int64, negative = not known
constexpr uint32_t kInnovativeness = 0x2438, kFervor = 0xF60, kFervorValue = 0x28;
constexpr uint32_t kCached = 0x28C0;                           // CCountryCachedData
constexpr uint32_t kTotal = kCached + addr::CCD_Modifiers + 8, kForOverlord = kCached + 0x6E38;   // CModifier
constexpr uint32_t kMorale = kCached + 0x6FB4;                 // four ints
// CGameState: the local player, as step 32 reads it (A: 0x140931493)
constexpr uint32_t kPlayer = 0x1E60, kOtherPlayer = 0x1E68;

// The function's frame, from its rsp.
constexpr uint32_t kSlots[] = {0x90, 0xF0, 0x118, 0x170};
constexpr int kNumSlots = 4;

struct Item {
    void* country;
    uint64_t rbx, rsi, rdi, r12, r13, r14, r15;
    uint64_t slot[kNumSlots];
    const char* fileline;
    bool cut;   // step 1 came to CalculateModifier
    int wave;   // -1: one by one
    int32_t innovativeness, fervor;   // verify: before the pass
};
std::vector<Item> g_items;
bool g_on = false, g_verify = false;

// The daily tick's thread only.
enum class Step { Whole, Before, After };
Step g_step = Step::Whole;
Item* g_item = nullptr;   // the one going through g_step

using CalcFn = void (*)(void* country, const char* fileline, bool monthly);
void calculate(void* country, const char* fileline) {
    reinterpret_cast<CalcFn>(rva(addr::Country_CalculateModifier))(country, fileline, true);   // through the hook
}

// 0x1402F369C (movzx r13d, dl; mov r12, rcx): rcx = the country.
void atStart(MidContext* ctx) {
    if (g_step != Step::After || reinterpret_cast<void*>(ctx->rcx) != g_item->country) return;
    const Item& it = *g_item;
    ctx->rbx = it.rbx;
    ctx->rsi = it.rsi;
    ctx->rdi = it.rdi;
    ctx->r12 = it.r12;
    ctx->r13 = it.r13;
    ctx->r14 = it.r14;
    ctx->r15 = it.r15;
    for (int i = 0; i < kNumSlots; ++i) *reinterpret_cast<uint64_t*>(ctx->rsp + kSlots[i]) = it.slot[i];
    ctx->rip = reinterpret_cast<uint64_t>(rva(addr::MUC_AfterModifiers));
}

// 0x1402F642D (mov rcx, r12; call CalculateModifier): the copied call is relative, so execution never returns to it.
// rdx = the caller's "file:line", r8b = 1.
void atModifiers(MidContext* ctx) {
    void* country = reinterpret_cast<void*>(ctx->r12);
    const auto* fileline = reinterpret_cast<const char*>(ctx->rdx);
    if (g_step == Step::Before && country == g_item->country) {
        Item& it = *g_item;
        it.rbx = ctx->rbx;
        it.rsi = ctx->rsi;
        it.rdi = ctx->rdi;
        it.r12 = ctx->r12;
        it.r13 = ctx->r13;
        it.r14 = ctx->r14;
        it.r15 = ctx->r15;
        for (int i = 0; i < kNumSlots; ++i) it.slot[i] = *reinterpret_cast<const uint64_t*>(ctx->rsp + kSlots[i]);
        it.fileline = fileline;
        it.cut = true;
        ctx->rip = reinterpret_cast<uint64_t>(rva(addr::MUC_Epilogue));
        return;
    }
    calculate(country, fileline);
    ctx->rip = reinterpret_cast<uint64_t>(rva(addr::MUC_AfterModifiers));
}

// --- the waves -------------------------------------------------------------------------------------------------------

bool alive(void* country) {
    return field<int32_t>(country, addr::C_nOwnedProvinces) != 0 && field<uint8_t>(country, addr::C_TagType) != 7;
}
int tagIndex(uint64_t tag) { return static_cast<int16_t>(tag >> 32); }
bool valid(uint64_t tag) { return (tag >> 56) != 0; }

uint64_t localPlayer() {
    void* gs = game::gameState();
    const auto player = field<uint64_t>(gs, kPlayer), other = field<uint64_t>(gs, kOtherPlayer);
    return static_cast<uint8_t>(player >> 48) == 7 && valid(other) ? other : player;
}

std::vector<Item*> g_wave;
std::vector<int> g_itemOf;   // by tag index: 1 + the place in g_items

// Sets the items' waves; returns how many there are.
int planWaves() {
    const int player = tagIndex(localPlayer());
    int top = 0;
    for (const Item& it : g_items) top = (std::max)(top, tagIndex(field<uint64_t>(it.country, addr::C_Tag)));
    g_itemOf.assign(static_cast<size_t>(top) + 1, 0);
    for (size_t i = 0; i < g_items.size(); ++i) {
        Item& it = g_items[i];
        void* c = it.country;
        const auto tag = field<uint64_t>(c, addr::C_Tag), overlord = field<uint64_t>(c, kOverlord);
        const bool alone = !game::isAI(tag) || tagIndex(tag) == player ||
                           (valid(overlord) && (!game::isAI(overlord) || tagIndex(overlord) == player)) ||
                           (field<int32_t>(c, kFactions) != 0 && !field<void*>(c, kTopFaction)) ||
                           field<int64_t>(c, kArmyPower) < 0 || field<int64_t>(c, kMilitaryPower) < 0 ||
                           field<int64_t>(c, kNavyScore) < 0;
        it.wave = alone ? -1 : 0;
        if (!alone) g_itemOf[static_cast<size_t>(tagIndex(tag))] = static_cast<int>(i) + 1;
    }
    // An overlord one wave after its last subject. A chain longer than the passes (there is none) goes one by one.
    constexpr int kMaxWaves = 4;
    int last = 0;
    bool moved = true;
    while (moved) {
        moved = false;
        for (Item& it : g_items) {
            const auto overlord = field<uint64_t>(it.country, kOverlord);
            if (it.wave < 0 || !valid(overlord)) continue;
            const int k = tagIndex(overlord);
            if (k < 0 || k > top || !g_itemOf[static_cast<size_t>(k)]) continue;
            Item& o = g_items[static_cast<size_t>(g_itemOf[static_cast<size_t>(k)] - 1)];
            if (o.wave < 0 || o.wave > it.wave) continue;
            o.wave = it.wave + 1 < kMaxWaves ? it.wave + 1 : -1;
            last = (std::max)(last, o.wave);
            moved = true;
        }
    }
    return last + 1;
}

// --- verify ----------------------------------------------------------------------------------------------------------

int32_t* fervorOf(void* country) {
    void* f = field<void*>(country, kFervor);
    return f ? &field<int32_t>(f, kFervorValue) : nullptr;
}
void remember(Item& it) {
    it.innovativeness = field<int32_t>(it.country, kInnovativeness);
    const int32_t* f = fervorOf(it.country);
    it.fervor = f ? *f : 0;
}

struct Result {
    std::vector<int32_t> total, forOverlord;   // {type, value} pairs
    int32_t numbers[6];
};
void takeElements(std::vector<int32_t>& out, void* country, uint32_t modifier) {
    const int32_t n = field<int32_t>(country, modifier + addr::Mod_nSize);
    const auto* p = field<const int32_t*>(country, modifier + addr::Mod_pData);
    out.assign(p, p + (std::max)(n, 0) * 2);
}
void take(Result& r, void* country) {
    takeElements(r.total, country, kTotal);
    takeElements(r.forOverlord, country, kForOverlord);
    const int32_t* f = fervorOf(country);
    r.numbers[0] = field<int32_t>(country, kInnovativeness);
    r.numbers[1] = f ? *f : 0;
    std::memcpy(r.numbers + 2, &field<int32_t>(country, kMorale), 16);
}

std::string firstDifference(const Result& a, const Result& b) {
    const auto list = [](const char* name, const std::vector<int32_t>& x, const std::vector<int32_t>& y) -> std::string {
        if (x == y) return {};
        for (size_t i = 0; i + 1 < x.size() && i + 1 < y.size(); i += 2)
            if (x[i] != y[i] || x[i + 1] != y[i + 1])
                return std::string(name) + ": type " + std::to_string(x[i]) + " = " + std::to_string(x[i + 1]) +
                       ", alone type " + std::to_string(y[i]) + " = " + std::to_string(y[i + 1]);
        return std::string(name) + ": " + std::to_string(x.size() / 2) + " elements, alone " + std::to_string(y.size() / 2);
    };
    std::string s = list("modifiers", a.total, b.total);
    if (s.empty()) s = list("for the overlord", a.forOverlord, b.forOverlord);
    static const char* const kNames[6] = {"innovativeness", "fervor", "morale 1", "morale 2", "morale 3", "morale 4"};
    for (int i = 0; s.empty() && i < 6; ++i)
        if (a.numbers[i] != b.numbers[i])
            s = std::string(kNames[i]) + ": " + std::to_string(a.numbers[i]) + ", alone " + std::to_string(b.numbers[i]);
    return s;
}

// --- report ----------------------------------------------------------------------------------------------------------

struct Totals {
    int days = 0, countries = 0, later = 0, alone = 0, whole = 0, checked = 0, differ = 0;
    int64_t before = 0, modifiers = 0, busy = 0, one = 0, after = 0;
};
Totals g_t;
int g_logged = 0, g_differAll = 0;

int32_t g_lastMonth = -1;
void onDayEnd(int64_t) {
    const game::Ymd y = game::toYmd(game::currentDate());
    const int32_t m = y.year * 12 + y.month;
    if (m == g_lastMonth) return;
    const bool first = g_lastMonth < 0;
    g_lastMonth = m;
    const Totals t = g_t;
    g_t = Totals{};
    if (first || !t.days) return;
    const double k = measure::msPerTick();
    logf("country_modifiers_parallel %04d-%02d: %d countries in %d days (%d in a later wave, %d one by one, %d died on the "
         "way): before the modifiers %.1f ms, modifiers %.1f ms (%.1f ms of work on all threads), one by one %.1f ms, "
         "after them %.1f ms",
         y.year, y.month, t.countries, t.days, t.later, t.alone, t.whole, t.before * k, t.modifiers * k, t.busy * k,
         t.one * k, t.after * k);
    if (g_verify)
        logf("country_modifiers_parallel verify %04d-%02d: %d countries worked out again alone, %d differ (%d in all)", y.year,
             y.month, t.checked, t.differ, g_differAll);
}

void verifyWave() {
    static Result ours, theirs;
    for (Item* it : g_wave) {
        take(ours, it->country);
        field<int32_t>(it->country, kInnovativeness) = it->innovativeness;
        if (int32_t* f = fervorOf(it->country)) *f = it->fervor;
        calculate(it->country, it->fileline);
        take(theirs, it->country);
        ++g_t.checked;
        const std::string what = firstDifference(ours, theirs);
        if (what.empty()) continue;
        ++g_t.differ;
        ++g_differAll;
        if (g_logged++ < 16)
            logf("country_modifiers_parallel: country %.3s DIFFERS: %s", static_cast<const char*>(it->country) + addr::C_Tag,
                 what.c_str());
    }
}

void runWave(int wave) {
    g_wave.clear();
    for (Item& it : g_items)
        if (it.wave == wave) g_wave.push_back(&it);
    if (g_wave.empty()) return;
    if (g_verify)
        for (Item* it : g_wave) remember(*it);
    const int64_t t0 = measure::now();
    getModifiersQuiet(true);
    g_t.busy += poolRun(static_cast<int32_t>(g_wave.size()), [](void* context, int32_t i) {
        const Item& it = *static_cast<Item* const*>(context)[i];
        calculate(it.country, it.fileline);
    }, g_wave.data());
    getModifiersQuiet(false);
    g_t.modifiers += measure::now() - t0;
    if (wave > 0) g_t.later += static_cast<int>(g_wave.size());
    if (g_verify) verifyWave();
}

} // namespace

bool countriesMonthlyInSteps(const std::vector<void*>& countries, bool (*begin)(void*), void (*serial)(void*, bool, bool)) {
    if (!g_on || countries.size() < 2 || !getModifiersHooked()) return false;
    const int64_t t0 = measure::now();
    g_items.clear();
    g_items.reserve(countries.size());   // g_item points into it
    g_step = Step::Before;
    for (void* c : countries) {
        if (!begin(c)) continue;
        g_items.push_back(Item{c});
        g_item = &g_items.back();
        serial(c, false, true);   // the arguments of the game's loop in a daily tick
    }
    g_step = Step::Whole;
    g_item = nullptr;
    const size_t begun = g_items.size();
    std::erase_if(g_items, [](const Item& it) { return !it.cut || !alive(it.country); });
    g_t.whole += static_cast<int>(begun - g_items.size());
    const int64_t t1 = measure::now();
    g_t.before += t1 - t0;

    const int waves = planWaves();
    for (int w = 0; w < waves; ++w) runWave(w);
    const int64_t t2 = measure::now();
    for (const Item& it : g_items) {
        if (it.wave >= 0) continue;
        calculate(it.country, it.fileline);
        ++g_t.alone;
    }
    const int64_t t3 = measure::now();
    g_t.one += t3 - t2;

    g_step = Step::After;
    for (Item& it : g_items) {
        if (!alive(it.country)) continue;
        g_item = &it;
        country::monthlyAgain(it.country, false, true);
    }
    g_step = Step::Whole;
    g_item = nullptr;
    g_t.after += measure::now() - t3;
    g_t.countries += static_cast<int>(g_items.size());
    ++g_t.days;
    return true;
}

bool installCountryParallel(bool verify, bool report) {
    if (!addr::MUC_Start || !addr::MUC_Modifiers || !addr::MUC_AfterModifiers || !addr::MUC_Epilogue ||
        !addr::Country_CalculateModifier) {
        logf("country_modifiers_parallel: this build has not got its addresses, the countries go one by one");
        return true;
    }
    g_verify = verify;
    static const uint8_t kStart[7] = {0x44, 0x0F, 0xB6, 0xEA, 0x4C, 0x8B, 0xE1};
    static const uint8_t kModifiers[3] = {0x49, 0x8B, 0xCC};
    const bool ok = midHook(addr::MUC_Start, 7, kStart, &atStart, "CCountry::MonthlyUpdateSerial: its start") &&
                    midHookCall(addr::MUC_Modifiers, kModifiers, addr::Country_CalculateModifier, &atModifiers,
                                "CCountry::MonthlyUpdateSerial: the modifiers");
    if (ok && (report || verify)) tick::onDayEnd(&onDayEnd);
    g_on = ok;
    return ok;
}

} // namespace perf::patches
