// modifiers_fast: two modifier primitives of the tick done faster with the same result, bit for bit (docs/PATCHES.md).
//
// CModifier::operator+=(this, const CModifier& src) (A: its assembly, 0x1408E9650). A CModifier keeps (type, value)
// pairs; a dense one keeps type t at index t for t < 0x286 (_MODIFIER_NONE_ = 0x286 marks an empty slot), so a dense
// source is ~650 pairs, nearly all empty, and the game walks every one. Each pair it adds to the destination: into a
// dense destination by index (type < 0x286), otherwise by a linear search of the destination - so a dense source added
// into a sparse destination (CSubUnit::GetAllModifiers for every ship when the fleet score is counted) is quadratic.
// The patch finds the non-empty pairs of a dense source with SIMD and looks types up in a per-thread index of the
// destination, then does exactly the game's additions and appends in the game's order. When the destination must grow
// it grows once to the capacity the game's doubling would end with (the game's operator new[], the array's own free),
// so the array ends up the same: elements, size and capacity. Left to the game: a sparse source with a small
// destination (nothing to gain), adding a modifier to itself, a negative type, a full _Added list (its growth is the
// game's), anything unusual in the layout.
//
// CCountryCachedData::GetModifiers(this) (A: 0x14093C980) looks up a tbb thread-local first and only then checks
// whether the modifiers are being calculated (_State == 1) and by whom; when they are not being calculated the answer
// is &_Modifiers whatever the lookup says. The patch checks the state first and skips the lookup (~0.75% of the main
// thread, hs_patched).
//
// CModifier::GetValue(this, out, type) (A: 0x1408E5E00). A dense modifier
// answers type <= 0x286 by index; any other is scanned pair by pair for the first element of the type (0 when none), one
// compare and branch per pair - and sparse lists of provinces and units hold hundreds of pairs. The value then goes to
// the type's value object (definitions + type * 96 + 0x40) when there is one, else to *out. The patch scans 8 pairs a
// step (AVX2: two 32-byte loads; SSE2: four 16-byte ones), the first pair of the type still wins, and reads exactly the
// list's pairs; the rest is the game's code written out. A negative type goes to the game's function.
//
// The idea from Bellows' province_modifier_view (MIT): CCountry::GetTolerance(this, out, province, religion)
// (A: 0x1402FFC10) copies the province's whole modifier list (allocations, a string, reference counts) only so that
// GetToleranceOfGroup can read the first pair of type 0x266 or 0x267 from it (Game.h). The copy keeps every pair but the
// 0x286 placeholders, in order, so the first pair of any other type is the province list's own: the patch calls the
// game's GetTolerance(this, out, CModifier*, religion) with a sparse view of the province's pairs instead (dense flag 0,
// the pairs and their count, the rest zero), while the value objects of 0x266 and 0x267 are unset (they get the list).
// RefreshKnowledge calls it for every owned province of the country, AI code too.
//
// tick_verify=1 (not written to the ini): every fast call also runs the game's function and compares: operator+= on a
// copy of the destination's elements, GetModifiers the returned pointer, GetValue the value (without a value object).
// The game's result is what stays.
#include <windows.h>

#include <immintrin.h>
#include <intrin.h>

#include <atomic>
#include <cstdint>
#include <cstring>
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
using game::field;

// --- Per-thread counters (the primitives run on every thread; a shared atomic would bounce between cores) ---------

enum Stat {
    AddFast, AddGame, AddGrow, GetFast, GetGame, Checked, ValIndex, ValScan, ValScanLen, ValGame, TolView, TolGame, TolNoProvince,
    kStatCount
};
struct alignas(64) Counters {
    std::atomic<uint64_t> v[kStatCount] = {};
};
std::mutex g_cMutex;
std::vector<Counters*> g_counters;
thread_local Counters* t_c = nullptr;
bool g_report = false;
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
void addv(Stat s, uint64_t n) {
    if (!g_report) return;
    Counters* c = t_c;
    if (!c) {
        inc(s);   // makes the counters; one too many, once per thread
        c = t_c;
    }
    c->v[s].store(c->v[s].load(std::memory_order_relaxed) + n, std::memory_order_relaxed);
}
uint64_t sum(Stat s) {
    std::lock_guard lock(g_cMutex);
    uint64_t n = 0;
    for (Counters* c : g_counters) n += c->v[s].load(std::memory_order_relaxed);
    return n;
}
std::atomic<uint64_t> g_mismatch{0};
bool g_verify = false;

// --- operator+= ------------------------------------------------------------------------------------------------------

struct Pair {
    int32_t id, val;
};
constexpr int32_t kNone = addr::kModNone;   // 0x286

using AddAssignFn = void* (*)(void*, const void*);
using NewArrFn = void* (*)(size_t);
AddAssignFn g_addOrig = nullptr;
NewArrFn g_newArr = nullptr;
bool g_avx2 = false;

// An operation on the destination, in the source's order.
struct Op {
    int32_t id, val;
    int32_t pos;   // >= 0: add to that element; -1: dense slot `id` (id and value written); -2: append
};

// Positions of types in the destination: a per-thread table stamped per call, so it never needs clearing.
constexpr int32_t kMapIds = 4096;
struct PosMap {
    uint32_t gen = 0;
    uint32_t stamp[kMapIds] = {};
    int32_t pos[kMapIds] = {};
};
thread_local PosMap* t_map = nullptr;

// Indices i in [0, n) with src[i].id != kNone, in order.
int nonEmpty(const Pair* src, int32_t n, std::vector<int32_t>& out) {
    out.clear();
    int32_t i = 0;
    if (g_avx2) {
        const __m256i none = _mm256_set1_epi32(kNone);
        for (; i + 4 <= n; i += 4) {
            const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src + i));
            unsigned m = ~static_cast<unsigned>(_mm256_movemask_ps(_mm256_castsi256_ps(_mm256_cmpeq_epi32(v, none)))) &
                         0x55u;   // the ids: even lanes
            while (m) {
                unsigned long b;
                _BitScanForward(&b, m);
                out.push_back(i + static_cast<int32_t>(b >> 1));
                m &= m - 1;
            }
        }
    } else {
        const __m128i none = _mm_set1_epi32(kNone);
        for (; i + 2 <= n; i += 2) {
            const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i));
            unsigned m = ~static_cast<unsigned>(_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(v, none)))) & 0x5u;
            while (m) {
                unsigned long b;
                _BitScanForward(&b, m);
                out.push_back(i + static_cast<int32_t>(b >> 1));
                m &= m - 1;
            }
        }
    }
    for (; i < n; ++i)
        if (src[i].id != kNone) out.push_back(i);
    return static_cast<int>(out.size());
}

// The destination as the plan sees it.
struct Dst {
    bool dense;
    Pair* data;
    int32_t size, cap;
};

// Plans src added into dst; false = leave it to the game (nothing changed). finalSize/finalCap: what the game's
// array ends with.
bool plan(const Dst& d, bool srcDense, const Pair* src, int32_t n, std::vector<Op>& ops, int32_t& finalSize,
          int32_t& finalCap) {
    thread_local std::vector<int32_t> idx;
    ops.clear();
    if (srcDense) {
        nonEmpty(src, n, idx);
        for (int32_t i : idx) {
            const int32_t id = src[i].id;
            if (id < 0) return false;
            if (id <= kNone && id >= n) return false;   // the game would read past the source
            ops.push_back({id, id <= kNone ? src[id].val : src[i].val, 0});
        }
    } else {
        for (int32_t i = 0; i < n; ++i) {
            const int32_t id = src[i].id;
            if (id == kNone) continue;
            if (id < 0) return false;
            ops.push_back({id, src[i].val, 0});
        }
    }
    // Lookups in the destination.
    PosMap* map = nullptr;
    bool mapped = false;
    int32_t size = d.size, cap = d.cap;
    int32_t appended = 0;
    auto buildMap = [&]() -> bool {
        if (!t_map) t_map = new PosMap;
        map = t_map;
        if (++map->gen == 0) {   // wrapped: clear once
            std::memset(map->stamp, 0, sizeof map->stamp);
            map->gen = 1;
        }
        for (int32_t p = 0; p < d.size; ++p) {
            const int32_t id = d.data[p].id;
            // In a dense array a slot below 0x286 holding a larger type would interact with the slot writes: unusual.
            if (d.dense && p < kNone && id > kNone) return false;
            if (id >= 0 && id < kMapIds && map->stamp[id] != map->gen) {
                map->stamp[id] = map->gen;
                map->pos[id] = p;
            }
        }
        mapped = true;
        return true;
    };
    for (size_t k = 0; k < ops.size(); ++k) {
        Op& op = ops[k];
        if (d.dense && op.id < kNone) {
            op.pos = -1;
            continue;
        }
        if (!mapped && !buildMap()) return false;
        int32_t found = -1;
        if (op.id < kMapIds) {
            if (map->stamp[op.id] == map->gen) found = map->pos[op.id];
        } else {
            for (int32_t p = 0; p < d.size && found < 0; ++p)
                if (d.data[p].id == op.id) found = p;
            for (size_t j = 0; j < k && found < 0; ++j)   // appended by this call
                if (ops[j].pos == -2 && ops[j].id == op.id) return false;   // rare: let the game do it
        }
        if (found >= 0) {
            op.pos = found;
            continue;
        }
        op.pos = -2;
        if (op.id < kMapIds) {
            map->stamp[op.id] = map->gen;
            map->pos[op.id] = size;
        }
        // The game's growth: when full, max(2 * capacity, size + 1).
        if (size + 1 > cap) {
            int32_t c = static_cast<int32_t>(static_cast<uint32_t>(cap) * 2u);
            if (size + 1 > c) c = size + 1;
            cap = c;
        }
        ++size;
        ++appended;
    }
    finalSize = size;
    finalCap = cap;
    return true;
}

void apply(Pair* data, int32_t size, const std::vector<Op>& ops) {
    for (const Op& op : ops) {
        if (op.pos == -1) {
            data[op.id].id = op.id;
            data[op.id].val += op.val;
        } else if (op.pos >= 0) {
            data[op.pos].val += op.val;
        } else {
            data[size].id = op.id;
            data[size].val = op.val;
            ++size;
        }
    }
}

// Worth doing ourselves: a dense source (mostly empty pairs), or a sparse one into a big sparse destination.
bool worthIt(bool srcDense, int32_t n, bool dstDense, int32_t dstSize) {
    if (srcDense) return true;
    return !dstDense && static_cast<int64_t>(n) * dstSize >= 256;
}

void* hkAddAssign(void* dstV, const void* srcV) {
    auto* dst = static_cast<uint8_t*>(dstV);
    const auto* src = static_cast<const uint8_t*>(srcV);
    if (!dst || !src || dst == src) {
        inc(AddGame);
        return g_addOrig(dstV, srcV);
    }
    const bool srcDense = *reinterpret_cast<const bool*>(src + addr::Mod_bDense);
    const int32_t n = *reinterpret_cast<const int32_t*>(src + addr::Mod_nSize);
    const auto* srcData = *reinterpret_cast<const Pair* const*>(src + addr::Mod_pData);
    Dst d{field<bool>(dst, addr::Mod_bDense), field<Pair*>(dst, addr::Mod_pData), field<int32_t>(dst, addr::Mod_nSize),
          field<int32_t>(dst, addr::Mod_nCapacity)};
    void**& addedLast = field<void**>(dst, addr::Mod_AddedLast);
    void** const addedEnd = field<void**>(dst, addr::Mod_AddedEnd);
    if (n <= 0 || !srcData || !d.data || d.size < 0 || d.cap < d.size || addedLast == addedEnd ||
        !worthIt(srcDense, n, d.dense, d.size)) {
        inc(AddGame);
        return g_addOrig(dstV, srcV);
    }
    thread_local std::vector<Op> ops;
    int32_t finalSize = 0, finalCap = 0;
    if (!plan(d, srcDense, srcData, n, ops, finalSize, finalCap)) {
        inc(AddGame);
        return g_addOrig(dstV, srcV);
    }
    if (g_verify) {
        // ours on a copy, the game's on the real thing
        std::vector<Pair> mine(static_cast<size_t>(finalCap > d.size ? finalCap : d.size));
        std::memcpy(mine.data(), d.data, sizeof(Pair) * static_cast<size_t>(d.size));
        apply(mine.data(), d.size, ops);
        void** const added0 = addedLast;
        g_addOrig(dstV, srcV);
        const int32_t gSize = field<int32_t>(dst, addr::Mod_nSize), gCap = field<int32_t>(dst, addr::Mod_nCapacity);
        const Pair* gData = field<Pair*>(dst, addr::Mod_pData);
        const bool same = gSize == finalSize && gCap == finalCap &&
                          std::memcmp(gData, mine.data(), sizeof(Pair) * static_cast<size_t>(finalSize)) == 0 &&
                          field<void**>(dst, addr::Mod_AddedLast) == added0 + 1 && added0[0] == srcV;
        inc(Checked);
        if (!same && g_mismatch.fetch_add(1) < 16)
            logf("modifiers_fast: operator+= DIFFERS (src %s %d, dst %s %d/%d -> game %d/%d, ours %d/%d)",
                 srcDense ? "dense" : "sparse", n, d.dense ? "dense" : "sparse", d.size, d.cap, gSize, gCap, finalSize,
                 finalCap);
        inc(AddFast);
        return dstV;
    }
    Pair* data = d.data;
    if (finalCap != d.cap) {
        // grow once to the game's final capacity: new[], copy, the array's own free (vtable slot 2 of _Elements)
        data = static_cast<Pair*>(g_newArr(sizeof(Pair) * static_cast<uint64_t>(static_cast<uint32_t>(finalCap))));
        if (d.size > 0) std::memcpy(data, d.data, sizeof(Pair) * static_cast<size_t>(d.size));
        uint8_t* elements = dst + 0x50;
        auto vt = *reinterpret_cast<void (***)(void*)>(elements);
        vt[2](elements);
        field<Pair*>(dst, addr::Mod_pData) = data;
        field<int32_t>(dst, addr::Mod_nCapacity) = finalCap;
        inc(AddGrow);
    }
    apply(data, d.size, ops);
    field<int32_t>(dst, addr::Mod_nSize) = finalSize;
    *addedLast = const_cast<void*>(srcV);
    ++addedLast;
    inc(AddFast);
    return dstV;
}

// --- GetModifiers ----------------------------------------------------------------------------------------------------

void* (*g_getOrig)(void*) = nullptr;
std::atomic<bool> g_getOn{false}, g_getQuiet{false};   // getModifiersQuiet
void* hkGetModifiers(void* ccd) {
    void* mine = static_cast<uint8_t*>(ccd) + addr::CCD_Modifiers;
    if (field<int32_t>(ccd, addr::CCD_Modifiers) == 1) {   // CALCULATING: the game decides (and logs if it is not us)
        if (g_getQuiet.load(std::memory_order_relaxed)) return mine;
        inc(GetGame);
        return g_getOrig(ccd);
    }
    if (g_verify && !g_getQuiet.load(std::memory_order_relaxed)) {
        void* game = g_getOrig(ccd);
        inc(Checked);
        if (game != mine && g_mismatch.fetch_add(1) < 16) logf("modifiers_fast: GetModifiers DIFFERS");
        inc(GetFast);
        return game;
    }
    inc(GetFast);
    return mine;
}

// --- GetValue ----------------------------------------------------------------------------------------------------

using GetValueFn = int32_t* (*)(void*, int32_t*, int32_t);
GetValueFn g_valOrig = nullptr;
const uint8_t* const* g_defs = nullptr;   // where the game keeps the definitions table's address
bool g_valVerify = false;
bool g_valOn = false;

// The first pair of type `id` among n >= 8 pairs, 8 a step; i = where the scalar tail starts.
int32_t scanAvx2(const Pair* p, int32_t n, int32_t id, int32_t& i, bool& hit) {
    const __m256i key = _mm256_set1_epi32(id);
    int32_t r = 0;
    hit = false;
    for (; i + 8 <= n; i += 8) {
        const __m256i a = _mm256_cmpeq_epi32(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(p + i)), key);
        const __m256i b = _mm256_cmpeq_epi32(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(p + i + 4)), key);
        // the ids are the even lanes: bit 2k of the mask is pair k
        const unsigned m = (static_cast<unsigned>(_mm256_movemask_ps(_mm256_castsi256_ps(a))) & 0x55u) |
                           ((static_cast<unsigned>(_mm256_movemask_ps(_mm256_castsi256_ps(b))) & 0x55u) << 8);
        if (m) {
            unsigned long bit;
            _BitScanForward(&bit, m);
            r = p[i + static_cast<int32_t>(bit >> 1)].val;
            hit = true;
            break;
        }
    }
    _mm256_zeroupper();   // the game's code is SSE: no dirty upper halves left behind
    return r;
}

int32_t scanSse2(const Pair* p, int32_t n, int32_t id, int32_t& i, bool& hit) {
    const __m128i key = _mm_set1_epi32(id);
    hit = false;
    for (; i + 8 <= n; i += 8) {
        const auto* q = reinterpret_cast<const __m128i*>(p + i);
        const auto mask = [&](int k) {
            return static_cast<unsigned>(_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(_mm_loadu_si128(q + k), key)))) & 0x5u;
        };
        const unsigned m = mask(0) | (mask(1) << 4) | (mask(2) << 8) | (mask(3) << 12);
        if (m) {
            unsigned long bit;
            _BitScanForward(&bit, m);
            hit = true;
            return p[i + static_cast<int32_t>(bit >> 1)].val;
        }
    }
    return 0;
}

int32_t scan(const Pair* p, int32_t n, int32_t id) {
    int32_t i = 0;
    if (n >= 8) {
        bool hit;
        const int32_t r = g_avx2 ? scanAvx2(p, n, id, i, hit) : scanSse2(p, n, id, i, hit);
        if (hit) return r;
    }
    for (; i < n; ++i)
        if (p[i].id == id) return p[i].val;
    return 0;
}

int32_t* hkGetValue(void* modV, int32_t* out, int32_t id) {
    if (id < 0) {
        inc(ValGame);
        return g_valOrig(modV, out, id);
    }
    const auto* mod = static_cast<const uint8_t*>(modV);
    const Pair* data = *reinterpret_cast<const Pair* const*>(mod + addr::Mod_pData);
    int32_t v;
    if (*reinterpret_cast<const bool*>(mod + addr::Mod_bDense) && id <= kNone) {
        v = data[id].val;
        inc(ValIndex);
    } else {
        const int32_t n = *reinterpret_cast<const int32_t*>(mod + addr::Mod_nSize);
        v = n > 0 ? scan(data, n, id) : 0;
        inc(ValScan);
        if (n > 0) addv(ValScanLen, static_cast<uint64_t>(n));
    }
    void* obj = *reinterpret_cast<void* const*>(*g_defs + static_cast<uint64_t>(static_cast<uint32_t>(id)) * addr::kModDefSize +
                                                addr::ModDef_pValueObject);
    if (g_valVerify && !obj) {
        g_valOrig(modV, out, id);
        inc(Checked);
        if (*out != v && g_mismatch.fetch_add(1) < 16)
            logf("modifiers_fast: GetValue DIFFERS (type %d: the game's %d, ours %d)", id, *out, v);
        return out;
    }
    if (obj) {
        using ValueFn = void (*)(void*, int32_t*, const void*, int32_t*);
        (*reinterpret_cast<ValueFn* const*>(obj))[1](obj, out, modV, &v);
        return out;
    }
    *out = v;
    return out;
}

// --- GetTolerance --------------------------------------------------------------------------------------------------

using TolProvinceFn = int32_t* (*)(void* country, int32_t* out, void* province, void* religion);
using TolModifierFn = int32_t* (*)(void* country, int32_t* out, const void* modifier, void* religion);
TolProvinceFn g_tolOrig = nullptr;
TolModifierFn g_tolWithModifier = nullptr;
bool g_tolOn = false;

bool tolValueObjectsUnset() {
    const uint8_t* defs = *g_defs;
    const auto obj = [&](int32_t t) {
        return *reinterpret_cast<void* const*>(defs + static_cast<uint64_t>(t) * addr::kModDefSize + addr::ModDef_pValueObject);
    };
    return defs && !obj(addr::kModTolHeretic) && !obj(addr::kModTolHeathen);
}

int32_t* hkGetTolerance(void* country, int32_t* out, void* province, void* religion) {
    if (!province) {
        inc(TolNoProvince);
        return g_tolOrig(country, out, province, religion);
    }
    if (!tolValueObjectsUnset()) {
        inc(TolGame);
        return g_tolOrig(country, out, province, religion);
    }
    const auto* list = static_cast<const uint8_t*>(province) + addr::P_Modifier;
    alignas(16) uint8_t view[0xC8] = {};   // a CModifier as GetToleranceOfGroup reads it: sparse, the province's pairs
    *reinterpret_cast<const void**>(view + addr::Mod_pData) = *reinterpret_cast<const void* const*>(list + addr::Mod_pData);
    *reinterpret_cast<int32_t*>(view + addr::Mod_nSize) = *reinterpret_cast<const int32_t*>(list + addr::Mod_nSize);
    if (g_valVerify) {
        int32_t mine = 0;
        g_tolWithModifier(country, &mine, view, religion);
        int32_t* r = g_tolOrig(country, out, province, religion);
        inc(Checked);
        inc(TolView);   // compared through the view
        if (*out != mine && g_mismatch.fetch_add(1) < 16)
            logf("modifiers_fast: GetTolerance DIFFERS (the game's %d, ours %d)", *out, mine);
        return r;
    }
    inc(TolView);
    return g_tolWithModifier(country, out, view, religion);
}

// --- Report: a line per game month with verify or measure on ---------------------------------------------------------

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
    logf("modifiers_fast %04d-%02d: operator+= ours %llu (grown %llu), the game's %llu | GetModifiers ours %llu, the "
         "game's %llu%s",
         y.year, y.month, v[AddFast], v[AddGrow], v[AddGame], v[GetFast], v[GetGame], "");
    if (g_valOn)
        logf("modifiers_fast %04d-%02d: GetValue by index %llu, scanned %llu (%.1f pairs each), the game's %llu",
             y.year, y.month, v[ValIndex], v[ValScan], v[ValScan] ? double(v[ValScanLen]) / double(v[ValScan]) : 0.0,
             v[ValGame]);
    if (g_tolOn)
        logf("modifiers_fast %04d-%02d: GetTolerance without the copy %llu, the game's: a value object set %llu, no "
             "province %llu",
             y.year, y.month, v[TolView], v[TolGame], v[TolNoProvince]);
    if (g_verify || g_valVerify)
        logf("modifiers_fast verify: %llu checked this month, %llu differences in all", v[Checked], g_mismatch.load());
}

bool hasAvx2() {
    int r[4];
    __cpuid(r, 1);
    const bool osxsave = (r[2] & (1 << 27)) != 0, avx = (r[2] & (1 << 28)) != 0;
    if (!osxsave || !avx || (_xgetbv(0) & 6) != 6) return false;
    __cpuidex(r, 7, 0);
    return (r[1] & (1 << 5)) != 0;
}

bool g_dayHooked = false;
void hookDayEnd() {
    if (g_report && !g_dayHooked) {
        g_dayHooked = true;
        tick::onDayEnd(&onDayEnd);
    }
}

} // namespace

static bool installGetValue(bool verify, bool report) {
    if (!addr::ModifierDefs_pData) {
        logf("modifiers_fast: GetValue stays the game's on this build (it has not got its address)");
        return true;
    }
    g_valVerify = verify;
    g_report = g_report || report || verify;
    g_avx2 = hasAvx2();
    g_defs = static_cast<const uint8_t* const*>(game::rva(addr::ModifierDefs_pData));
    g_valOn = hook(addr::Modifier_GetValue, &hkGetValue, &g_valOrig, "CModifier::GetValue");
    logf("modifiers_fast: GetValue %s", g_avx2 ? "AVX2" : "SSE2");
    if (addr::Country_GetToleranceInProvince && addr::Country_GetToleranceWithModifier) {
        g_tolWithModifier = reinterpret_cast<TolModifierFn>(game::rva(addr::Country_GetToleranceWithModifier));
        g_tolOn = hook(addr::Country_GetToleranceInProvince, &hkGetTolerance, &g_tolOrig,
                       "CCountry::GetTolerance(CProvince*)");
    }
    hookDayEnd();
    return g_valOn && g_tolOn;
}

void reportModifierDefs() {
    if (!g_defs || !*g_defs) return;
    for (int32_t t : {addr::kModTolHeretic, addr::kModTolHeathen}) {
        void* obj = *reinterpret_cast<void* const*>(*g_defs + static_cast<uint64_t>(t) * addr::kModDefSize +
                                                    addr::ModDef_pValueObject);
        const uint64_t vt = obj ? *static_cast<const uint64_t*>(obj) : 0;
        logf("modifiers_fast: modifier type 0x%X: value object %p, vtable 0x%llX (absolute)", t, obj,
             static_cast<unsigned long long>(vt ? vt - game::base() + addr::kImageBase : 0));
    }
}

bool getModifiersHooked() { return g_getOn; }
void getModifiersQuiet(bool quiet) { g_getQuiet = quiet; }

bool installModifiersFast(bool verify, bool report) {
    g_verify = verify;
    g_report = g_report || report || verify;
    g_avx2 = hasAvx2();
    g_newArr = reinterpret_cast<NewArrFn>(game::rva(addr::Operator_NewArray));
    logf("modifiers_fast: %s", g_avx2 ? "AVX2" : "SSE2");
    bool ok = hook(addr::Modifier_AddAssign, &hkAddAssign, &g_addOrig, "CModifier::operator+=");
    g_getOn = hook(addr::CountryCachedData_GetModifiers, &hkGetModifiers, &g_getOrig, "CCountryCachedData::GetModifiers");
    ok &= g_getOn;
    ok &= installGetValue(verify, report);
    hookDayEnd();
    return ok;
}

} // namespace perf::patches
