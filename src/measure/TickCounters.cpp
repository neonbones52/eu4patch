// tick_counters=1 (not written to the ini, set by hand): how often the expensive parts of the country tick run, from
// where, for how long, and how often their result did not change - to find work done more often than its inputs change
// (docs/tick.md). A block of lines in EU4Perf.log per game month. Diagnostics only: it hooks hot functions
// (CModifier::operator+=, CAndTrigger::Evaluate) and costs a few ms per game day; do not compare its speed with other
// runs.
//
// What is counted, per game day (all threads unless said otherwise):
// - CCountry::CalculateModifier by caller (inside the daily / monthly country update, other) and by fileline: calls,
//   ms, how many left the country's total modifier exactly as it was, how many were a second one for the same country
//   on the same day.
// - CCountry::RefreshKnowledge by caller and fileline.
// - CCountry::UpdateOpinionCache(bool) (all countries) with how many cache entries changed; UpdateOpinionCache(tag).
// - The casus belli cache: UpdateCasusBellisIfNeeded (and how often it ran), UpdateCasusBellis by fileline,
//   UpdateCasusBellisGainLostCache (and how often nothing was gained or lost), UpdateGainedCasusBellisCache with the
//   CB trigger evaluations inside it.
// - Primitives: CModifier::operator+= (dense/sparse operands), CModifier::GetValue, CCountryCachedData::GetModifiers
//   (and how often the modifiers were being calculated), CUnit::GetTotalNumOfCannons, CCountry::CalcScoreForDiplomacy.
//   operator+= and GetModifiers are left to patches/Modifiers.cpp when modifiers_fast is on (one hook per function).
#include "measure/TickCounters.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "CountryHooks.h"
#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "Tick.h"
#include "measure/Counters.h"

namespace perf::measure {
namespace {

namespace addr = game::addr;
using game::field;

// --- Per-thread counters for the hot paths (no shared cache line, no lock) -------------------------------------------

enum TL {
    AddAssign, AddSrcDense, AddDstDense, AddSrcElems, AddDstSparseSrcDense,
    GetValue, GetMods, GetModsCalculating,
    Cannons,
    TrigEvalInCB,
    kTLCount
};

struct alignas(64) ThreadCounters {
    std::atomic<uint64_t> v[kTLCount] = {};
};
std::mutex g_tlMutex;
std::vector<ThreadCounters*> g_threads;   // never freed: a thread's counters outlive it
thread_local ThreadCounters* t_counters = nullptr;
DWORD g_mainThread = 0;

void inc(TL i, uint64_t n = 1) {
    ThreadCounters* c = t_counters;
    if (!c) {
        c = t_counters = new ThreadCounters;
        std::lock_guard lock(g_tlMutex);
        g_threads.push_back(c);
    }
    c->v[i].store(c->v[i].load(std::memory_order_relaxed) + n, std::memory_order_relaxed);
}

uint64_t total(TL i) {
    std::lock_guard lock(g_tlMutex);
    uint64_t s = 0;
    for (ThreadCounters* c : g_threads) s += c->v[i].load(std::memory_order_relaxed);
    return s;
}

// --- Shared counters (calls up to a few thousand a day) ---------------------------------------------------------------

enum Ctx { Daily, Monthly, Other, kCtxCount };
const char* const kCtxNames[kCtxCount] = {"daily", "monthly", "other"};
Ctx context() {
    if (country::dailyDepth() > 0) return Daily;
    if (country::monthlyDepth() > 0) return Monthly;
    return Other;
}

struct Stat {
    std::atomic<int64_t> calls{0}, ticks{0}, extra{0}, extra2{0};
    void add(int64_t t, int64_t e = 0, int64_t e2 = 0) {
        calls.fetch_add(1, std::memory_order_relaxed);
        ticks.fetch_add(t, std::memory_order_relaxed);
        if (e) extra.fetch_add(e, std::memory_order_relaxed);
        if (e2) extra2.fetch_add(e2, std::memory_order_relaxed);
    }
    struct Copy {
        int64_t calls, ticks, extra, extra2;
    };
    Copy take() {
        return {calls.exchange(0), ticks.exchange(0), extra.exchange(0), extra2.exchange(0)};
    }
};

// By fileline (the const char* the game passes: a string literal "...\\file.cpp:line").
struct ByLine {
    struct V {
        int64_t calls = 0, ticks = 0;
    };
    std::mutex m;
    std::unordered_map<const char*, V> map;
    void add(const char* line, int64_t t) {
        std::lock_guard lock(m);
        V& v = map[line];
        ++v.calls;
        v.ticks += t;
    }
    std::vector<std::pair<const char*, V>> take() {
        std::lock_guard lock(m);
        std::vector<std::pair<const char*, V>> out(map.begin(), map.end());
        map.clear();
        std::sort(out.begin(), out.end(), [](auto& a, auto& b) { return a.second.ticks > b.second.ticks; });
        return out;
    }
};

const char* shortLine(const char* s) {
    if (!s) return "(null)";
    const char* p = std::strrchr(s, '\\');
    return p ? p + 1 : s;
}

// Same country again on the same game day.
struct SameDay {
    std::mutex m;
    std::unordered_map<void*, int32_t> last;
    bool again(void* country) {
        const int32_t d = game::currentDate();
        std::lock_guard lock(m);
        int32_t& l = last[country];
        const bool r = l == d;
        l = d;
        return r;
    }
};

// --- CalculateModifier -----------------------------------------------------------------------------------------------

Stat g_calc[kCtxCount];   // extra: result unchanged, extra2: second for the country that day
ByLine g_calcLines;
SameDay g_calcDay;

struct CalcFrame {
    int64_t t0;
    std::vector<uint64_t> before;   // the total modifier's elements (id, value)
    int32_t beforeSize;
    bool beforeDense;
    Ctx ctx;
    const char* line;
    bool again;
};
thread_local std::vector<CalcFrame> t_calc;

void* totalModifier(void* country) {
    return static_cast<uint8_t*>(country) + addr::C_CachedData + addr::CCD_Modifiers + addr::CM_Total;
}

void snapshotModifier(void* mod, std::vector<uint64_t>& out, int32_t& size, bool& dense) {
    size = field<int32_t>(mod, addr::Mod_nSize);
    dense = field<bool>(mod, addr::Mod_bDense);
    const uint64_t* data = field<const uint64_t*>(mod, addr::Mod_pData);
    if (size > 0 && size < (1 << 20) && data)
        out.assign(data, data + size);
    else
        out.clear();
}

void calcBefore(void* country, const char* line) {
    CalcFrame f;
    f.ctx = context();
    f.line = line;
    f.again = g_calcDay.again(country);
    snapshotModifier(totalModifier(country), f.before, f.beforeSize, f.beforeDense);
    f.t0 = now();
    t_calc.push_back(std::move(f));
}

void calcAfter(void* country) {
    if (t_calc.empty()) return;
    const int64_t t = now() - t_calc.back().t0;
    CalcFrame& f = t_calc.back();
    std::vector<uint64_t> after;
    int32_t size;
    bool dense;
    snapshotModifier(totalModifier(country), after, size, dense);
    const bool same = size == f.beforeSize && dense == f.beforeDense && after == f.before;
    g_calc[f.ctx].add(t, same ? 1 : 0, f.again ? 1 : 0);
    g_calcLines.add(f.line, t);
    t_calc.pop_back();
}

// --- RefreshKnowledge ------------------------------------------------------------------------------------------------

Stat g_refresh[kCtxCount];   // extra2: second for the country that day
ByLine g_refreshLines;
SameDay g_refreshDay;

void (*g_refreshOrig)(void*, const char*) = nullptr;
void hkRefresh(void* country, const char* line) {
    const Ctx ctx = context();
    const bool again = g_refreshDay.again(country);
    const int64_t t0 = now();
    g_refreshOrig(country, line);
    const int64_t t = now() - t0;
    g_refresh[ctx].add(t, 0, again ? 1 : 0);
    g_refreshLines.add(line, t);
}

// --- Opinion cache ---------------------------------------------------------------------------------------------------

Stat g_opinionAll[kCtxCount];   // extra: entries changed, extra2: entries
Stat g_opinionAllSame;          // calls that changed nothing (calls only)
Stat g_opinionPair[kCtxCount];

void (*g_opinionAllOrig)(void*, bool) = nullptr;
void hkOpinionAll(void* country, bool b) {
    const Ctx ctx = context();
    auto* const* vec = reinterpret_cast<int16_t* const*>(static_cast<uint8_t*>(country) + addr::C_OpinionCache);
    std::vector<int16_t> before(vec[0], vec[1]);
    const int64_t t0 = now();
    g_opinionAllOrig(country, b);
    const int64_t t = now() - t0;
    const size_t n = static_cast<size_t>(vec[1] - vec[0]);
    int64_t changed = 0;
    for (size_t i = 0; i < n; ++i) changed += i >= before.size() || before[i] != vec[0][i];
    g_opinionAll[ctx].add(t, changed, static_cast<int64_t>(n));
    if (!changed) g_opinionAllSame.add(0);
}

void (*g_opinionPairOrig)(void*, uint64_t, bool) = nullptr;
void hkOpinionPair(void* country, uint64_t tag, bool b) {
    const Ctx ctx = context();
    const int64_t t0 = now();
    g_opinionPairOrig(country, tag, b);
    g_opinionPair[ctx].add(now() - t0);
}

// --- Casus belli cache -----------------------------------------------------------------------------------------------

Stat g_cbIfNeeded[kCtxCount];   // extra: ran
Stat g_cbUpdate[kCtxCount];     // extra: with the cache (GainLost) part
ByLine g_cbUpdateLines;
Stat g_cbGainLost;              // extra: nothing gained or lost, extra2: gained + lost entries
Stat g_cbGainLostWorker;        // the same calls, on a thread other than the main one (calls only)
Stat g_cbGained;                // extra: CB trigger evaluations
thread_local int t_inGained = 0;
thread_local int t_evalDepth = 0;

bool (*g_cbIfNeededOrig)(void*, const char*) = nullptr;
bool hkCbIfNeeded(void* cbs, const char* line) {
    const Ctx ctx = context();
    const int64_t t0 = now();
    const bool r = g_cbIfNeededOrig(cbs, line);
    g_cbIfNeeded[ctx].add(now() - t0, r ? 1 : 0);
    return r;
}

void (*g_cbUpdateOrig)(void*, bool, const char*) = nullptr;
void hkCbUpdate(void* cbs, bool withCache, const char* line) {
    const Ctx ctx = context();
    const int64_t t0 = now();
    g_cbUpdateOrig(cbs, withCache, line);
    const int64_t t = now() - t0;
    g_cbUpdate[ctx].add(t, withCache ? 1 : 0);
    g_cbUpdateLines.add(line, t);
}

int64_t listsEntries(void* cbs, uint32_t off) {
    auto* const* outer = reinterpret_cast<uint8_t* const*>(static_cast<uint8_t*>(cbs) + off);   // first, last
    int64_t n = 0;
    for (uint8_t* p = outer[0]; p && p < outer[1]; p += 24) {
        auto* const* inner = reinterpret_cast<uint64_t* const*>(p);
        n += inner[1] - inner[0];
    }
    return n;
}

void (*g_cbGainLostOrig)(void*, int, int) = nullptr;
void hkCbGainLost(void* cbs, int a, int b) {
    const int64_t t0 = now();
    g_cbGainLostOrig(cbs, a, b);
    const int64_t t = now() - t0;
    const int64_t entries = listsEntries(cbs, addr::CB_Gained) + listsEntries(cbs, addr::CB_Lost);
    g_cbGainLost.add(t, entries == 0 ? 1 : 0, entries);
    if (GetCurrentThreadId() != g_mainThread) g_cbGainLostWorker.add(0);
}

using GainedFn = void (*)(void*, void*, void*, void*, void*, void*);
GainedFn g_cbGainedOrig = nullptr;
void hkCbGained(void* gained, void* country, void* scope1, void* scope2, void* gs, void* checked) {
    const uint64_t evals0 = t_counters ? t_counters->v[TrigEvalInCB].load(std::memory_order_relaxed) : 0;
    ++t_inGained;
    const int64_t t0 = now();
    g_cbGainedOrig(gained, country, scope1, scope2, gs, checked);
    const int64_t t = now() - t0;
    --t_inGained;
    const uint64_t evals1 = t_counters ? t_counters->v[TrigEvalInCB].load(std::memory_order_relaxed) : 0;
    g_cbGained.add(t, static_cast<int64_t>(evals1 - evals0));
}

bool (*g_evalOrig)(void*, void*) = nullptr;
bool hkEval(void* trigger, void* scope) {
    if (!t_inGained) return g_evalOrig(trigger, scope);
    if (t_evalDepth == 0) inc(TrigEvalInCB);
    ++t_evalDepth;
    const bool r = g_evalOrig(trigger, scope);
    --t_evalDepth;
    return r;
}

// --- Primitives ------------------------------------------------------------------------------------------------------

void* (*g_addAssignOrig)(void*, const void*) = nullptr;
void* hkAddAssign(void* dst, const void* src) {
    inc(AddAssign);
    const bool sd = field<bool>(const_cast<void*>(src), addr::Mod_bDense);
    const bool dd = field<bool>(dst, addr::Mod_bDense);
    if (sd) inc(AddSrcDense);
    if (dd) inc(AddDstDense);
    if (sd && !dd) inc(AddDstSparseSrcDense);
    const int32_t n = field<int32_t>(const_cast<void*>(src), addr::Mod_nSize);
    if (n > 0) inc(AddSrcElems, static_cast<uint64_t>(n));
    return g_addAssignOrig(dst, src);
}

int32_t* (*g_getValueOrig)(void*, int32_t*, int32_t) = nullptr;
int32_t* hkGetValue(void* mod, int32_t* out, int32_t type) {
    inc(GetValue);
    return g_getValueOrig(mod, out, type);
}

void* (*g_getModsOrig)(void*) = nullptr;
void* hkGetMods(void* ccd) {
    inc(GetMods);
    if (field<int32_t>(ccd, addr::CCD_Modifiers) == 1) inc(GetModsCalculating);
    return g_getModsOrig(ccd);
}

int (*g_cannonsOrig)(void*) = nullptr;
int hkCannons(void* unit) {
    inc(Cannons);
    return g_cannonsOrig(unit);
}

Stat g_score;   // CalcScoreForDiplomacy
Stat g_calcMods;   // CCountryCachedData::CalculateModifiers; extra: not inside CalculateModifier
// CFixedPoint is returned through a hidden pointer, so the arguments are passed on as they are (at most 4 registers).
uint64_t (*g_scoreOrig)(void*, void*, void*, void*) = nullptr;
uint64_t hkScore(void* a, void* b, void* c, void* d) {
    const int64_t t0 = now();
    const uint64_t r = g_scoreOrig(a, b, c, d);
    g_score.add(now() - t0);
    return r;
}
void (*g_calcModsOrig)(void*) = nullptr;
void hkCalcMods(void* ccd) {
    const bool inside = !t_calc.empty();
    const int64_t t0 = now();
    g_calcModsOrig(ccd);
    g_calcMods.add(now() - t0, inside ? 0 : 1);
}

// --- Report ----------------------------------------------------------------------------------------------------------

bool g_started = false;
int32_t g_lastDate = 0;
game::Ymd g_current{};
int g_days = 0;
uint64_t g_tlStart[kTLCount] = {};

void takeTL(uint64_t out[kTLCount]) {
    for (int i = 0; i < kTLCount; ++i) {
        const uint64_t v = total(static_cast<TL>(i));
        out[i] = v - g_tlStart[i];
        g_tlStart[i] = v;
    }
}

void report(const game::Ymd& m) {
    const double d = std::max(1, g_days);
    const double k = msPerTick();
    auto perDay = [&](int64_t v) { return v / d; };
    auto ms = [&](int64_t ticks) { return ticks * k / d; };
    char buf[1024];
    std::string s;

    // CalculateModifier
    Stat::Copy c[kCtxCount];
    for (int i = 0; i < kCtxCount; ++i) c[i] = g_calc[i].take();
    s = "";
    for (int i = 0; i < kCtxCount; ++i) {
        std::snprintf(buf, sizeof buf, "%s%s %.1f/d %.2f ms (unchanged %.1f, again same day %.1f)", i ? ", " : "",
                      kCtxNames[i], perDay(c[i].calls), ms(c[i].ticks), perDay(c[i].extra), perDay(c[i].extra2));
        s += buf;
    }
    logf("tick %04d-%02d (%d days) CalculateModifier: %s", m.year, m.month, g_days, s.c_str());
    auto lines = [&](ByLine& b, const char* what) {
        auto v = b.take();
        std::string t;
        for (size_t i = 0; i < v.size() && i < 8; ++i) {
            std::snprintf(buf, sizeof buf, "%s%s %.2f/d %.2f ms", i ? ", " : "", shortLine(v[i].first),
                          perDay(v[i].second.calls), ms(v[i].second.ticks));
            t += buf;
        }
        logf("  %s by fileline (%zu): %s", what, v.size(), t.c_str());
    };
    lines(g_calcLines, "CalculateModifier");
    const Stat::Copy cm = g_calcMods.take();
    logf("  CCountryCachedData::CalculateModifiers %.1f/d %.2f ms (outside CalculateModifier %.1f/d)", perDay(cm.calls),
         ms(cm.ticks), perDay(cm.extra));

    // RefreshKnowledge
    s = "";
    for (int i = 0; i < kCtxCount; ++i) {
        const Stat::Copy r = g_refresh[i].take();
        std::snprintf(buf, sizeof buf, "%s%s %.1f/d %.2f ms (again same day %.1f)", i ? ", " : "", kCtxNames[i],
                      perDay(r.calls), ms(r.ticks), perDay(r.extra2));
        s += buf;
    }
    logf("  RefreshKnowledge: %s", s.c_str());
    lines(g_refreshLines, "RefreshKnowledge");

    // Opinion cache
    s = "";
    for (int i = 0; i < kCtxCount; ++i) {
        const Stat::Copy o = g_opinionAll[i].take();
        std::snprintf(buf, sizeof buf, "%s%s %.1f/d %.2f ms (entries changed %.1f of %.0f per call)", i ? ", " : "",
                      kCtxNames[i], perDay(o.calls), ms(o.ticks), o.calls ? double(o.extra) / o.calls : 0.0,
                      o.calls ? double(o.extra2) / o.calls : 0.0);
        s += buf;
    }
    const Stat::Copy same = g_opinionAllSame.take();
    logf("  UpdateOpinionCache(all): %s; changed nothing %.1f/d", s.c_str(), perDay(same.calls));
    s = "";
    for (int i = 0; i < kCtxCount; ++i) {
        const Stat::Copy o = g_opinionPair[i].take();
        std::snprintf(buf, sizeof buf, "%s%s %.1f/d %.2f ms", i ? ", " : "", kCtxNames[i], perDay(o.calls), ms(o.ticks));
        s += buf;
    }
    logf("  UpdateOpinionCache(tag): %s", s.c_str());

    // Casus belli
    s = "";
    for (int i = 0; i < kCtxCount; ++i) {
        const Stat::Copy x = g_cbIfNeeded[i].take();
        std::snprintf(buf, sizeof buf, "%s%s %.1f/d ran %.1f %.2f ms", i ? ", " : "", kCtxNames[i], perDay(x.calls),
                      perDay(x.extra), ms(x.ticks));
        s += buf;
    }
    logf("  UpdateCasusBellisIfNeeded: %s", s.c_str());
    s = "";
    for (int i = 0; i < kCtxCount; ++i) {
        const Stat::Copy x = g_cbUpdate[i].take();
        std::snprintf(buf, sizeof buf, "%s%s %.1f/d (with cache %.1f) %.2f ms", i ? ", " : "", kCtxNames[i],
                      perDay(x.calls), perDay(x.extra), ms(x.ticks));
        s += buf;
    }
    logf("  UpdateCasusBellis: %s", s.c_str());
    lines(g_cbUpdateLines, "UpdateCasusBellis");
    const Stat::Copy gl = g_cbGainLost.take(), glw = g_cbGainLostWorker.take(), gd = g_cbGained.take();
    logf("  GainLostCache %.1f/d %.2f ms (nothing gained or lost %.1f/d, entries %.2f/d; on workers %.1f/d) | "
         "GainedCache %.1f/d %.2f ms, CB trigger evaluations %.0f/d (%.0f per call)",
         perDay(gl.calls), ms(gl.ticks), perDay(gl.extra), perDay(gl.extra2), perDay(glw.calls), perDay(gd.calls),
         ms(gd.ticks), perDay(gd.extra), gd.calls ? double(gd.extra) / gd.calls : 0.0);

    // Primitives
    uint64_t tl[kTLCount];
    takeTL(tl);
    const Stat::Copy sc = g_score.take();
    logf("  CModifier::operator+= %.0f/d (src dense %.0f, dst dense %.0f, dense into sparse %.0f; src elements %.0f per"
         " call) | GetValue %.0f/d | GetModifiers %.0f/d (calculating %.0f) | GetTotalNumOfCannons %.0f/d | "
         "CalcScoreForDiplomacy %.1f/d %.2f ms",
         perDay(tl[AddAssign]), perDay(tl[AddSrcDense]), perDay(tl[AddDstDense]), perDay(tl[AddDstSparseSrcDense]),
         tl[AddAssign] ? double(tl[AddSrcElems]) / tl[AddAssign] : 0.0, perDay(tl[GetValue]), perDay(tl[GetMods]),
         perDay(tl[GetModsCalculating]), perDay(tl[Cannons]), perDay(sc.calls), ms(sc.ticks));
}

void onDayEnd(int64_t) {
    if (!g_mainThread) g_mainThread = GetCurrentThreadId();   // the day ends on the game's main thread
    const int32_t date = game::currentDate();
    const game::Ymd y = game::toYmd(date);
    if (!g_started || date < g_lastDate || date - g_lastDate > 24 * 3) {
        g_started = true;
        g_lastDate = date;
        g_current = y;
        g_days = 0;
        // drop what was counted before: loading, a jump
        for (auto& x : g_calc) x.take();
        for (auto& x : g_refresh) x.take();
        for (auto& x : g_opinionAll) x.take();
        for (auto& x : g_opinionPair) x.take();
        for (auto& x : g_cbIfNeeded) x.take();
        for (auto& x : g_cbUpdate) x.take();
        g_opinionAllSame.take(), g_cbGainLost.take(), g_cbGainLostWorker.take(), g_cbGained.take(), g_score.take();
        g_calcMods.take(), g_calcLines.take(), g_refreshLines.take(), g_cbUpdateLines.take();
        uint64_t tl[kTLCount];
        takeTL(tl);
        logf("tick counters: counting from %04d-%02d-%02d", y.year, y.month, y.day);
        return;
    }
    g_lastDate = date;
    ++g_days;
    if (y.month != g_current.month) {
        report(g_current);
        g_current = y;
        g_days = 0;
    }
}

void noDaily(void*, void*) {}
bool noMonthly(void*, void*) { return false; }

} // namespace

bool installTickCounters(bool modifiersPatch) {
    bool ok = country::onDaily(&noDaily);  // for the caller context
    ok &= country::onMonthly(&noMonthly);
    ok &= country::onCalculateModifier(&calcBefore, &calcAfter);
    ok &= hook(addr::Country_RefreshKnowledge, &hkRefresh, &g_refreshOrig, "CCountry::RefreshKnowledge");
    ok &= hook(addr::Country_UpdateOpinionCacheAll, &hkOpinionAll, &g_opinionAllOrig, "CCountry::UpdateOpinionCache(bool)");
    ok &= hook(addr::Country_UpdateOpinionCachePair, &hkOpinionPair, &g_opinionPairOrig,
               "CCountry::UpdateOpinionCache(CCountryTag, bool)");
    ok &= hook(addr::CB_UpdateIfNeeded, &hkCbIfNeeded, &g_cbIfNeededOrig, "CCountryCasusBellis::UpdateCasusBellisIfNeeded");
    ok &= hook(addr::CB_Update, &hkCbUpdate, &g_cbUpdateOrig, "CCountryCasusBellis::UpdateCasusBellis");
    ok &= hook(addr::CB_UpdateGainLostCache, &hkCbGainLost, &g_cbGainLostOrig,
               "CCountryCasusBellis::UpdateCasusBellisGainLostCache");
    ok &= hook(addr::CB_UpdateGainedCache, &hkCbGained, &g_cbGainedOrig, "UpdateGainedCasusBellisCache");
    ok &= hook(addr::AndTrigger_Evaluate, &hkEval, &g_evalOrig, "CAndTrigger::Evaluate");
    if (!modifiersPatch) {
        ok &= hook(addr::Modifier_AddAssign, &hkAddAssign, &g_addAssignOrig, "CModifier::operator+=");
        ok &= hook(addr::CountryCachedData_GetModifiers, &hkGetMods, &g_getModsOrig, "CCountryCachedData::GetModifiers");
    }
    ok &= hook(addr::Modifier_GetValue, &hkGetValue, &g_getValueOrig, "CModifier::GetValue");
    ok &= hook(addr::Unit_GetTotalNumOfCannons, &hkCannons, &g_cannonsOrig, "CUnit::GetTotalNumOfCannons");
    ok &= hook(addr::Country_CalcScoreForDiplomacy, &hkScore, &g_scoreOrig, "CCountry::CalcScoreForDiplomacy");
    ok &= hook(addr::CountryCachedData_CalculateModifiers, &hkCalcMods, &g_calcModsOrig,
               "CCountryCachedData::CalculateModifiers");
    tick::onDayEnd(&onDayEnd);
    return ok;
}

} // namespace perf::measure
