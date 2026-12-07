// modifiers_fast, army searches (GOG only; the idea from Bellows' army_search_memo, MIT; docs/tick.md «army_search_memo»).
//
// The AI's daily target search of an army (CArmyTargetSearch::FindNextTarget), a unit's path search (CPathFind::Find)
// and the listing of a unit's moves from a province (CNeighborFinder::FindValidNeighborsAndTravelTime) price every move
// they look at. For each one CUnit::WillFortsBlock asks GetAnyModifierBoolean(unit, 0xE0, false) (whether forts' zones
// of control may be ignored) and CArmy::GetMovementSpeedInternal asks GetAnyModifierValue(unit, out, 0xFB, false, null)
// (the army's speed modifier): each call merges the modifiers of the leader, the unit, all its regiments (a modifier
// built and freed for the call) and the country. None of it depends on the move, and the searches only read the game's
// state (the AI's daily task hands its decisions on as commands; the path search and the move listing only compute).
// So inside one search the answer for a unit is kept after the first call; a search entered inside another one starts
// with nothing kept, and calls outside a search, from other callers or with a tooltip, are the game's.
//
// CArmy::HaveAccess(army, province, ...) is asked for the same province again and again in one search (IsValidTarget and
// AdjacencyCost for every edge into it): inside a search its answer is kept per (army, province, arguments) too. The
// country-pair part the game keeps itself (CCountryFlagCache); the rest depends on the province (owner IsPrimitive,
// land/sea and a loadable navy, impassable, terra incognita) and the army, all constant while a search only reads. Not
// kept: calls with a tooltip.
//
// tick_verify=1: every kept answer is also asked of the game and compared; the game's answer is what is returned.
#include <windows.h>

#include <intrin.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "Tick.h"
#include "patches/Patches.h"

namespace perf::patches {
namespace {

namespace addr = game::addr;

// --- Per-thread memo: a frame per search, a few units each --------------------------------------------------------------

constexpr int kFrames = 8, kSlots = 8;
struct Slot {
    const void* unit;
    int32_t type;
    bool flag;
    int32_t value;
};
// HaveAccess answers: an open-addressing table per frame, stamped per search so it never needs clearing.
constexpr uint32_t kAccessSlots = 1024, kAccessMax = 768;
struct AccessEntry {
    const void* army;
    const void* province;
    uint64_t tag;
    uint32_t gen;
    uint8_t args;   // the bool arguments
    uint8_t result;
};
struct AccessTable {
    uint32_t gen = 0, n = 0;
    AccessEntry e[kAccessSlots] = {};
};
struct Frame {
    int n = 0;
    Slot s[kSlots];
    AccessTable* access = nullptr;   // made on first use
};
struct Memo {
    int depth = 0;   // searches this thread is inside
    Frame f[kFrames];
};
thread_local Memo t_memo;

Frame* top() {
    Memo& m = t_memo;
    return m.depth > 0 && m.depth <= kFrames ? &m.f[m.depth - 1] : nullptr;
}
const Slot* find(const Frame* fr, const void* unit, int32_t type, bool flag) {
    for (int i = 0; i < fr->n; ++i)
        if (fr->s[i].unit == unit && fr->s[i].type == type && fr->s[i].flag == flag) return &fr->s[i];
    return nullptr;
}
void keep(Frame* fr, const void* unit, int32_t type, bool flag, int32_t value) {
    Slot& s = fr->s[fr->n < kSlots ? fr->n++ : kSlots - 1];   // full: the last slot is reused
    s = {unit, type, flag, value};
}

struct Scope {
    Scope() {
        Memo& m = t_memo;
        if (++m.depth <= kFrames) {
            Frame& f = m.f[m.depth - 1];
            f.n = 0;
            if (f.access) {
                if (++f.access->gen == 0) {   // wrapped: clear once
                    for (AccessEntry& x : f.access->e) x.gen = 0;
                    f.access->gen = 1;
                }
                f.access->n = 0;
            }
        }
    }
    ~Scope() { --t_memo.depth; }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
};

// --- Counters (per thread, as in Modifiers.cpp: the searches run on every AI thread) ----------------------------------

enum Stat { BoolHit, BoolMiss, ValueHit, ValueMiss, AccessHit, AccessMiss, AccessGame, Checked, kStatCount };
struct alignas(64) Counters {
    std::atomic<uint64_t> v[kStatCount] = {};
};
std::mutex g_cMutex;
std::vector<Counters*> g_counters;
thread_local Counters* t_c = nullptr;
bool g_report = false, g_verify = false;
std::atomic<uint64_t> g_mismatch{0};
void inc(Stat s) {
    if (!g_report) return;
    Counters* c = t_c;
    if (!c) {
        c = t_c = new Counters;
        std::lock_guard lock(g_cMutex);
        g_counters.push_back(c);
    }
    c->v[s].store(c->v[s].load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}
uint64_t sum(Stat s) {
    std::lock_guard lock(g_cMutex);
    uint64_t n = 0;
    for (Counters* c : g_counters) n += c->v[s].load(std::memory_order_relaxed);
    return n;
}

// --- The memoised calls -------------------------------------------------------------------------------------------------

using AnyBoolFn = bool (*)(void* unit, int32_t type, bool flag, void* unused);
using AnyValueFn = int32_t* (*)(void* unit, int32_t* out, int32_t type, bool flag, void* tooltip);
AnyBoolFn g_boolOrig = nullptr;
AnyValueFn g_valueOrig = nullptr;
void* g_retBool = nullptr;
void* g_retValue = nullptr;

bool hkAnyBool(void* unit, int32_t type, bool flag, void* unused) {
    Frame* fr = top();
    if (!fr || _ReturnAddress() != g_retBool) return g_boolOrig(unit, type, flag, unused);
    if (const Slot* s = find(fr, unit, type, flag)) {
        inc(BoolHit);
        if (g_verify) {
            const bool game = g_boolOrig(unit, type, flag, unused);
            inc(Checked);
            if (game != (s->value != 0) && g_mismatch.fetch_add(1) < 16)
                logf("army searches: GetAnyModifierBoolean(0x%X) DIFFERS (the game's %d, kept %d)", type, game, s->value);
            return game;
        }
        return s->value != 0;
    }
    inc(BoolMiss);
    const bool r = g_boolOrig(unit, type, flag, unused);
    keep(fr, unit, type, flag, r ? 1 : 0);
    return r;
}

int32_t* hkAnyValue(void* unit, int32_t* out, int32_t type, bool flag, void* tooltip) {
    Frame* fr = top();
    if (!fr || tooltip || _ReturnAddress() != g_retValue) return g_valueOrig(unit, out, type, flag, tooltip);
    if (const Slot* s = find(fr, unit, type, flag)) {
        inc(ValueHit);
        if (g_verify) {
            int32_t* r = g_valueOrig(unit, out, type, flag, tooltip);
            inc(Checked);
            if (*out != s->value && g_mismatch.fetch_add(1) < 16)
                logf("army searches: GetAnyModifierValue(0x%X) DIFFERS (the game's %d, kept %d)", type, *out, s->value);
            return r;
        }
        *out = s->value;
        return out;
    }
    inc(ValueMiss);
    int32_t* r = g_valueOrig(unit, out, type, flag, tooltip);
    keep(fr, unit, type, flag, *out);
    return r;
}

using HaveAccessFn = bool (*)(void* army, void* province, bool log, bool b3, bool b4, uint64_t tag, void* tooltip, bool b7,
                              void* cache);
HaveAccessFn g_accessOrig = nullptr;

AccessEntry* accessSlot(AccessTable& t, const void* army, const void* province, uint64_t tag, uint8_t args, bool& found) {
    uint64_t h = (reinterpret_cast<uintptr_t>(province) >> 4) * 0x9E3779B97F4A7C15ull ^ (reinterpret_cast<uintptr_t>(army) >> 4) ^
                 tag * 31 ^ args;
    for (uint32_t i = 0; i < 16; ++i) {
        AccessEntry& x = t.e[(h + i) & (kAccessSlots - 1)];
        if (x.gen != t.gen) {
            found = false;
            return &x;
        }
        if (x.province == province && x.army == army && x.tag == tag && x.args == args) {
            found = true;
            return &x;
        }
    }
    found = false;
    return nullptr;   // a long chain: not kept
}

bool hkHaveAccess(void* army, void* province, bool log, bool b3, bool b4, uint64_t tag, void* tooltip, bool b7, void* cache) {
    Frame* fr = top();
    if (!fr || tooltip) {
        inc(AccessGame);
        return g_accessOrig(army, province, log, b3, b4, tag, tooltip, b7, cache);
    }
    if (!fr->access) fr->access = new AccessTable{1, 0, {}};
    AccessTable& t = *fr->access;
    const uint8_t args = static_cast<uint8_t>((b3 ? 1 : 0) | (b4 ? 2 : 0) | (b7 ? 4 : 0));
    bool found = false;
    AccessEntry* x = accessSlot(t, army, province, tag, args, found);
    if (found) {
        inc(AccessHit);
        if (g_verify) {
            const bool game = g_accessOrig(army, province, log, b3, b4, tag, tooltip, b7, cache);
            inc(Checked);
            if (game != (x->result != 0) && g_mismatch.fetch_add(1) < 16)
                logf("army searches: HaveAccess DIFFERS (the game's %d, kept %d)", game, x->result);
            return game;
        }
        return x->result != 0;
    }
    inc(AccessMiss);
    const bool r = g_accessOrig(army, province, log, b3, b4, tag, tooltip, b7, cache);
    if (x && t.n < kAccessMax) {
        *x = {army, province, tag, t.gen, args, static_cast<uint8_t>(r ? 1 : 0)};
        ++t.n;
    }
    return r;
}

// --- The searches (exact signatures from the pdb) -----------------------------------------------------------------------

using FindNextTargetFn = int (*)(void*, int, void*, void*, float*, float*, bool*, bool*, bool*, bool, bool, void*);
FindNextTargetFn g_targetOrig = nullptr;
int hkFindNextTarget(void* self, int a1, void* army, void* flags, float* f1, float* f2, bool* b1, bool* b2, bool* b3,
                     bool b4, bool b5, void* list) {
    const Scope scope;
    return g_targetOrig(self, a1, army, flags, f1, f2, b1, b2, b3, b4, b5, list);
}

using PathFindFn = bool (*)(void*, void*, void*, void*, void*, void*, void**, uint8_t*);
PathFindFn g_pathOrig = nullptr;
bool hkPathFind(void* self, void* unit, void* from, void* to, void* path, void* settings, void** p6, uint8_t* p7) {
    const Scope scope;
    return g_pathOrig(self, unit, from, to, path, settings, p6, p7);
}

using NeighborsFn = void (*)(void*, void*, int, bool, void*, void*);
NeighborsFn g_neighborsOrig = nullptr;
void hkNeighbors(void* self, void* army, int province, bool b, void* results, void* set) {
    const Scope scope;
    g_neighborsOrig(self, army, province, b, results, set);
}

// --- A line per game month -------------------------------------------------------------------------------------------

int32_t g_lastMonth = -1;
uint64_t g_prev[kStatCount] = {};
void onDayEnd(int64_t) {
    const game::Ymd y = game::toYmd(game::currentDate());
    const int32_t m = y.year * 12 + y.month;
    if (m == g_lastMonth) return;
    const bool first = g_lastMonth < 0;
    g_lastMonth = m;
    uint64_t v[kStatCount];
    for (int i = 0; i < kStatCount; ++i) {
        const uint64_t s = sum(static_cast<Stat>(i));
        v[i] = s - g_prev[i];
        g_prev[i] = s;
    }
    if (first) return;
    logf("army searches %04d-%02d: zone-of-control flag kept %llu, asked %llu | speed modifier kept %llu, asked %llu | "
         "HaveAccess kept %llu, asked %llu, outside a search %llu",
         y.year, y.month, v[BoolHit], v[BoolMiss], v[ValueHit], v[ValueMiss], v[AccessHit], v[AccessMiss], v[AccessGame]);
    if (g_verify)
        logf("army searches verify %04d-%02d: %llu checked, %llu differences in all", y.year, y.month, v[Checked],
             g_mismatch.load());
}

} // namespace

bool installArmySearchMemo(bool verify, bool report) {
    if (!addr::Unit_GetAnyModifierBoolean || !addr::Unit_GetAnyModifierValue || !addr::ArmyTargetSearch_FindNextTarget ||
        !addr::PathFind_Find || !addr::NeighborFinder_FindValidNeighbors || !addr::Ret_WillFortsBlock_AnyModifierBoolean ||
        !addr::Ret_MovementSpeed_AnyModifierValue || !addr::Army_HaveAccess) {
        logf("modifiers_fast: army searches stay the game's on this build (their addresses are GOG only)");
        return true;
    }
    g_verify = verify;
    g_report = report || verify;
    g_retBool = game::rva(addr::Ret_WillFortsBlock_AnyModifierBoolean);
    g_retValue = game::rva(addr::Ret_MovementSpeed_AnyModifierValue);
    bool ok = hook(addr::Unit_GetAnyModifierBoolean, &hkAnyBool, &g_boolOrig, "CUnit::GetAnyModifierBoolean");
    ok &= hook(addr::Unit_GetAnyModifierValue, &hkAnyValue, &g_valueOrig, "CUnit::GetAnyModifierValue");
    ok &= hook(addr::Army_HaveAccess, &hkHaveAccess, &g_accessOrig, "CArmy::HaveAccess");
    // the searches last: a scope only matters once the memoised calls are hooked
    ok &= hook(addr::ArmyTargetSearch_FindNextTarget, &hkFindNextTarget, &g_targetOrig, "CArmyTargetSearch::FindNextTarget");
    ok &= hook(addr::PathFind_Find, &hkPathFind, &g_pathOrig, "CPathFind::Find");
    ok &= hook(addr::NeighborFinder_FindValidNeighbors, &hkNeighbors, &g_neighborsOrig,
               "CNeighborFinder::FindValidNeighborsAndTravelTime");
    if (g_report) tick::onDayEnd(&onDayEnd);
    logf("modifiers_fast: army searches %s", ok ? "keep the zone-of-control flag, the speed modifier and HaveAccess" : "FAILED");
    return ok;
}

} // namespace perf::patches
