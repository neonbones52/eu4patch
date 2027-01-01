// modifiers_fast, the monthly country x country loops (the same effects as the game: docs/PATCHES.md). Idea: Bellows' month_loops / relation_month (MIT); the code is ours.
//
// CCountry::MonthlyUpdateSerial (A: 0x1402F3670) has two loops over all ~1380 tags for each of ~660 live countries:
// (1) 0x1402F3EA9..0x1402F4055: for each C of the game state's all-countries vector (+0x1CE8) that IsReal and is not
//     this: row = this._Statuses[C] (CCountryDiplomacy at country +0x14F8, rows +0x18 of it, 72 B). C's capital
//     (+0x14B0) with bit 0x10 at +0x959 and its discovered bitset (+0x5D8) lacking us (we valid, not an observer):
//     CDiplomacyStatus::CheckCBExpirations(row) (A: 0x140A6ACB0: nothing unless HasCasusBelli(parent, target)); else
//     CheckExpirations(row, C owns provinces || C is an observer) (A: 0x140A6AEA0): the war reparations with the
//     target (and returns there when C is dead); for a live C: the row's bit 0x46.3 := a spy action 0x3378 of ours in
//     C's capital list (+0x4F0), the byte +0x2884 of both countries := 1, CheckCBExpirations, then 20-odd relations,
//     each looked up in one of the parent's 27 containers (+0x48..+0x2D0: pairs {int target, T*} at +8, count +0x14).
// (2) 0x1402F406E..0x1402F41C7: for each own row: UpdateTruce (A: 0x140A66570: nothing when the truce bit 0x45.0 is
//     clear and the target is at war with us, or _LastWar +0x34 is after today or not after the date at game state
//     +0x1DD4, or today is the default date), UpdateSpyNetwork (A: 0x140A66510: nothing while building, bit 0x46.3, or
//     at size +0x18 <= 0), and the row's timed opinions (parent +0x308 by target, else +0x318) with RemoveOpinion.
//
// The patch walks only the pairs where something can happen, in the game's order, and does there exactly what the
// game's loop body does (the game's functions; the trivial ones written out). A pair is left out when its target is
// in none of the 27 containers, has no casus belli list with entries, the row's spy bit is clear and no spy action of
// ours sits in its capital, and its +0x2884 byte is known to be 1 (and ours is 1): then neither function would change
// anything, whichever the game chose. The +0x2884 bytes are read once per pass (the monthly loop over countries) and
// the only code that clears one, the UI's CCountryDiplomacyView::UpdateDiplomaticInformation (A: fieldscan, frames are
// drawn inside the loop every 10 countries), is hooked to mark its country. The spy actions of all capitals are
// gathered once per pass. After a call that changed our containers or casus belli lists the set is worked out again.
// To the game's loop: an unusual all-countries vector (an entry whose index is not its place), our +0x2884 byte 0.
// A row of (2) is left out when all three calls would do nothing.
// tick_verify=1: the game's loops run; before each call they make, the patch says whether it would have left the pair
// or row out, and when it would, the state the call may change (the row, both +0x2884 bytes, our 27 containers'
// counts, our casus belli lists) is compared before and after.
#include <windows.h>

#include <intrin.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <vector>

#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "MidHook.h"
#include "Tick.h"
#include "measure/Counters.h"
#include "patches/Patches.h"

namespace perf::patches {
namespace {

namespace addr = game::addr;

template <class T>
T at(const void* p, size_t off) {
    return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(p) + off);
}

// CCountry, CCountryDiplomacy, CDiplomacyStatus (A: the functions named above)
constexpr size_t kDiplo = 0x14F8, kRows = 0x1510, kRowsEnd = 0x1518, kRowSize = 72, kDirty = 0x2884;
constexpr size_t kOwned = 0x1330 + 0x14, kCapital = 0x14B0;
constexpr size_t kAllCountries = 0x1CE8, kAllCountriesEnd = 0x1CF0, kStartDate = 0x1DD4;
constexpr size_t kContainers = 0x48, kContainerStride = 0x18, kContainerData = 8, kContainerSize = 0x14;
constexpr int kNumContainers = 27;
constexpr size_t kWars = 0x48;
constexpr size_t kCbHead = 0x338;   // the casus belli map's list: nodes {next, prev, int key +0x10, CList +0x18 (count +0x28)}
constexpr size_t kOpinions = 0x308, kOpinionsCount = 0x314, kNullOpinions = 0x318;
constexpr size_t kCapSpyList = 0x4F0, kCapFlags = 0x959, kCapDiscovered = 0x5D8;
constexpr int32_t kSpyBuildAction = 0x3378;

int16_t tagIndex(uint64_t tag) { return static_cast<int16_t>(tag >> 32); }
uint8_t tagType(uint64_t tag) { return static_cast<uint8_t>(tag >> 48); }
bool tagValid(uint64_t tag) { return (tag >> 56) != 0; }

int32_t g_rebel = 0, g_pirate = 0, g_natives = 0;
const int32_t* g_pRebel = nullptr;
const int32_t* g_pPirate = nullptr;
const int32_t* g_pNatives = nullptr;
const int32_t* g_defaultDate = nullptr;
bool isReal(uint64_t tag) {   // A: CCountryTag::IsReal (0x1400D0020)
    const int32_t i = tagIndex(tag);
    return tagValid(tag) && tagType(tag) != 7 && i != *g_pRebel && i != *g_pPirate && i != *g_pNatives;
}

using RowFn = void (*)(void* row);
using RowBoolFn = void (*)(void* row, bool alive);
using RemoveFn = void (*)(void* row, void* opinion, int32_t n);
using ViewFn = void (*)(void* view);
RowFn g_cbExp = nullptr, g_truce = nullptr, g_spy = nullptr;
RowBoolFn g_exp = nullptr;
RemoveFn g_remove = nullptr;
ViewFn g_viewOrig = nullptr;
RowFn g_cbExpOrig = nullptr, g_truceOrig = nullptr, g_spyOrig = nullptr;
RowBoolFn g_expOrig = nullptr;
uintptr_t g_pairsDone = 0, g_rowsStart = 0, g_rowsDone = 0;
uintptr_t g_retExp = 0, g_retCbExp = 0, g_retTruce = 0, g_retSpy = 0;
bool g_verify = false, g_report = false;

// --- the pass: state gathered once per monthly loop over countries ------------------------------------------------

struct Pass {
    int32_t date = -1;
    const uint8_t* const* begin = nullptr;
    size_t n = 0;
    bool orderOk = false;
    std::vector<uint8_t> dirtyMaybe0;   // +0x2884 may be 0 (read 0 at the start, or the UI cleared it since)
    std::vector<uint32_t> spyPairs;     // (attacker << 16) | target: a spy action 0x3378 of the attacker in the capital
};
Pass g_pass;

uint8_t* countryOf(int32_t i) {
    const auto* db = *static_cast<const uint8_t* const*>(game::rva(addr::CountryDataBase_pInstance));
    return at<uint8_t* const*>(db, 0x118)[i];
}

void gatherPass(const uint8_t* gs) {
    Pass& p = g_pass;
    p.date = at<int32_t>(gs, addr::GS_CurrentDate);
    p.begin = at<const uint8_t* const*>(gs, kAllCountries);
    p.n = static_cast<size_t>(at<const uint8_t* const*>(gs, kAllCountriesEnd) - p.begin);
    p.orderOk = true;
    p.dirtyMaybe0.assign(p.n, 0);
    p.spyPairs.clear();
    for (size_t k = 0; k < p.n; ++k) {
        const uint8_t* c = p.begin[k];
        if (!c || tagIndex(at<uint64_t>(c, addr::C_Tag)) != static_cast<int16_t>(k)) {
            p.orderOk = false;
            continue;
        }
        p.dirtyMaybe0[k] = at<uint8_t>(c, kDirty) == 0;
        const uint8_t* cap = at<const uint8_t*>(c, kCapital);
        if (!cap) continue;
        for (const uint8_t* node = at<const uint8_t*>(cap, kCapSpyList); node; node = at<const uint8_t*>(node, 0x10)) {
            auto* action = at<uint8_t*>(node, 0);
            using TypeFn = int32_t (*)(void*);
            if ((*reinterpret_cast<TypeFn* const*>(action))[0x70 / 8](action) != kSpyBuildAction) continue;
            const int32_t attacker = tagIndex(at<uint64_t>(action, 0x18));
            p.spyPairs.push_back((static_cast<uint32_t>(static_cast<uint16_t>(attacker)) << 16) | static_cast<uint32_t>(k));
        }
    }
    std::sort(p.spyPairs.begin(), p.spyPairs.end());
}

bool passCurrent(const uint8_t* gs) {
    const Pass& p = g_pass;
    return p.date == at<int32_t>(gs, addr::GS_CurrentDate) && p.begin == at<const uint8_t* const*>(gs, kAllCountries) &&
           p.n == static_cast<size_t>(at<const uint8_t* const*>(gs, kAllCountriesEnd) - p.begin);
}

// CCountryDiplomacyView::UpdateDiplomaticInformation (A: 0x140F00570): the only code that sets +0x2884 to 0, for the
// country of the view's tag (+0x138).
void hkView(void* view) {
    const int32_t i = tagIndex(at<uint64_t>(view, 0x138));
    if (i >= 0 && static_cast<size_t>(i) < g_pass.dirtyMaybe0.size()) g_pass.dirtyMaybe0[static_cast<size_t>(i)] = 1;
    g_viewOrig(view);
}

// --- the pairs that may change: a bit per target ---------------------------------------------------------------------

struct Sig {   // what a call may change on our side: the containers' counts and the casus belli lists
    int32_t sizes[kNumContainers];
    int64_t cb;
};
Sig signature(const uint8_t* diplo) {
    Sig s{};
    for (int i = 0; i < kNumContainers; ++i)
        s.sizes[i] = at<int32_t>(diplo, kContainers + kContainerStride * i + kContainerSize);
    const uint8_t* head = at<const uint8_t*>(diplo, kCbHead);
    int64_t h = 0;
    for (const uint8_t* n = at<const uint8_t*>(head, 0); n && n != head; n = at<const uint8_t*>(n, 0))
        h = h * 1000003 + (int64_t(at<int32_t>(n, 0x10)) << 20) + at<int32_t>(n, 0x28);
    s.cb = h;
    return s;
}
bool same(const Sig& a, const Sig& b) { return std::memcmp(&a, &b, sizeof a) == 0; }

void setBit(std::vector<uint64_t>& w, int64_t k) {
    if (k >= 0 && static_cast<size_t>(k) < w.size() * 64) w[static_cast<size_t>(k) >> 6] |= 1ull << (k & 63);
}

// The targets whose pair the patch walks; n targets in all.
void candidates(const uint8_t* me, size_t n, std::vector<uint64_t>& w) {
    w.assign((n + 63) / 64, 0);
    const uint8_t* diplo = me + kDiplo;
    for (int i = 0; i < kNumContainers; ++i) {
        const uint8_t* c = diplo + kContainers + kContainerStride * i;
        const uint8_t* d = at<const uint8_t*>(c, kContainerData);
        const int32_t cnt = at<int32_t>(c, kContainerSize);
        for (int32_t e = 0; e < cnt; ++e) setBit(w, at<int32_t>(d, 16 * size_t(e)));
    }
    const uint8_t* head = at<const uint8_t*>(diplo, kCbHead);
    for (const uint8_t* nd = at<const uint8_t*>(head, 0); nd && nd != head; nd = at<const uint8_t*>(nd, 0))
        if (at<int32_t>(nd, 0x28) > 0) setBit(w, at<int32_t>(nd, 0x10));
    const Pass& p = g_pass;
    for (size_t k = 0; k < n && k < p.dirtyMaybe0.size(); ++k)
        if (p.dirtyMaybe0[k]) setBit(w, int64_t(k));
    const uint8_t* rows = at<const uint8_t*>(me, kRows);
    const size_t nRows = static_cast<size_t>(at<const uint8_t*>(me, kRowsEnd) - rows) / kRowSize;
    for (size_t k = 0; k < n; ++k)
        if (k >= nRows || (rows[k * kRowSize + 0x46] & 8)) setBit(w, int64_t(k));
    const uint32_t meIdx = static_cast<uint16_t>(tagIndex(at<uint64_t>(me, addr::C_Tag)));
    auto it = std::lower_bound(p.spyPairs.begin(), p.spyPairs.end(), meIdx << 16);
    for (; it != p.spyPairs.end() && (*it >> 16) == meIdx; ++it) setBit(w, int64_t(*it & 0xFFFF));
}

// --- (1): the loop body of the game, for one target ------------------------------------------------------------------

enum Stat {
    PairsWalked, PairsLeft, RowsWalked, RowsLeft, Passes, Fallbacks, Rebuilds, Ticks1, Ticks2, Calls1, Calls2,
    VChecked, VDiffer, kStats
};
int64_t g_stat[kStats] = {};   // the main thread only

// Returns whether CheckExpirations ran on a live target (which sets both +0x2884 bytes to 1).
bool pairBody(uint8_t* me, const uint8_t* c) {
    const uint64_t tag = at<uint64_t>(c, addr::C_Tag);
    const uint64_t myTag = at<uint64_t>(me, addr::C_Tag);
    if (!isReal(tag) || tagIndex(tag) == tagIndex(myTag)) return false;
    auto* rows = at<uint8_t*>(me, kRows);
    uint8_t* row = rows + size_t(int64_t(tagIndex(tag))) * kRowSize;
    if (!row) return false;
    const uint8_t* cap = at<const uint8_t*>(c, kCapital);
    bool cbPath = false;
    if ((at<uint8_t>(cap, kCapFlags) & 0x10) && tagValid(myTag) && tagType(myTag) != 7) {
        const auto* words = at<const uint32_t*>(cap, kCapDiscovered + 8);
        const uint32_t bit = static_cast<uint32_t>(int32_t(tagIndex(myTag)));
        cbPath = ((words[bit >> 5] >> (bit & 31)) & 1) == 0;
    }
    if (cbPath) {
        g_cbExp(row);
        return false;
    }
    const bool alive = at<int32_t>(c, kOwned) != 0 || tagType(tag) == 7;
    g_exp(row, alive);
    return alive;
}

void walkAll(uint8_t* me, const uint8_t* const* begin, size_t n) {
    for (size_t k = 0; k < n; ++k) {
        const bool set = pairBody(me, begin[k]);
        if (set && k < g_pass.dirtyMaybe0.size()) g_pass.dirtyMaybe0[k] = 0;
    }
    g_stat[PairsWalked] += int64_t(n);
}

thread_local std::vector<uint64_t> t_words;

void pairsLoop(uint8_t* me, const uint8_t* gs) {
    const auto* begin = at<const uint8_t* const*>(gs, kAllCountries);
    const size_t n = static_cast<size_t>(at<const uint8_t* const*>(gs, kAllCountriesEnd) - begin);
    if (!passCurrent(gs)) {
        gatherPass(gs);
        ++g_stat[Passes];
    }
    if (!g_pass.orderOk || at<uint8_t>(me, kDirty) == 0) {
        ++g_stat[Fallbacks];
        walkAll(me, begin, n);
        return;
    }
    const uint8_t* diplo = me + kDiplo;
    std::vector<uint64_t>& w = t_words;
    candidates(me, n, w);
    int64_t walked = 0;
    for (size_t word = 0; word < w.size(); ++word) {
        while (w[word]) {
            unsigned long b;
            _BitScanForward64(&b, w[word]);
            w[word] &= w[word] - 1;
            const size_t k = word * 64 + b;
            if (k >= n) break;
            const Sig before = signature(diplo);
            const bool set = pairBody(me, begin[k]);
            ++walked;
            if (set) g_pass.dirtyMaybe0[k] = 0;
            if (!same(before, signature(diplo)) || at<uint8_t>(me, kDirty) == 0) {
                // our relations changed: the rest is worked out again (the bits up to k are done)
                ++g_stat[Rebuilds];
                if (at<uint8_t>(me, kDirty) == 0) {
                    for (size_t j = k + 1; j < n; ++j) {
                        const bool s = pairBody(me, begin[j]);
                        if (s) g_pass.dirtyMaybe0[j] = 0;
                        ++walked;
                    }
                    g_stat[PairsWalked] += walked;
                    g_stat[PairsLeft] += int64_t(n) - walked;
                    return;
                }
                candidates(me, n, w);
                for (size_t j = 0; j <= k && (j >> 6) < w.size(); ++j) w[j >> 6] &= ~(1ull << (j & 63));
            }
        }
    }
    g_stat[PairsWalked] += walked;
    g_stat[PairsLeft] += int64_t(n) - walked;
}

// --- (2): the rows ---------------------------------------------------------------------------------------------------

const uint8_t* opinionsOf(const uint8_t* row) {   // A: CDiplomacyStatus::GetTimedOpinions (0x140A6EF80)
    const uint8_t* parent = at<const uint8_t*>(row, 0);
    const int32_t i = tagIndex(at<uint64_t>(row, 0x10));
    if (i >= 0 && i < at<int32_t>(parent, kOpinionsCount)) {
        const uint8_t* list = at<const uint8_t*>(parent, kOpinions) + size_t(i) * 0x18;
        if (at<int32_t>(list, 0x14) != 0) return list;
    }
    return parent + kNullOpinions;
}

bool inWars(const uint8_t* row) {
    const uint8_t* parent = at<const uint8_t*>(row, 0);
    const int32_t i = tagIndex(at<uint64_t>(row, 0x10));
    const uint8_t* d = at<const uint8_t*>(parent, kWars + kContainerData);
    const int32_t n = at<int32_t>(parent, kWars + kContainerSize);
    for (int32_t e = 0; e < n; ++e)
        if (at<int32_t>(d, 16 * size_t(e)) == i) return true;
    return false;
}

bool truceIdle(const uint8_t* row, const uint8_t* gs) {
    if (at<uint8_t>(row, 0x45) & 1) return false;
    const int32_t lastWar = at<int32_t>(row, 0x34), now = at<int32_t>(gs, addr::GS_CurrentDate);
    return lastWar <= at<int32_t>(gs, kStartDate) || lastWar > now || now == *g_defaultDate || inWars(row);
}
bool spyIdle(const uint8_t* row) { return (at<uint8_t>(row, 0x46) & 8) || at<int16_t>(row, 0x18) <= 0; }
bool opinionsIdle(const uint8_t* row) { return at<int32_t>(opinionsOf(row), 0x14) <= 0; }

void rowBody(uint8_t* row, int32_t date) {
    g_truce(row);
    g_spy(row);
    int32_t n = at<int32_t>(opinionsOf(row), 0x14);
    int64_t off = 0;
    for (int32_t i = 0; i < n; ++i, off += 8) {
        auto* op = at<uint8_t*>(at<const uint8_t*>(opinionsOf(row), 8), static_cast<size_t>(off));
        bool remove;
        if (at<int32_t>(op, 0x18) < date && at<uint8_t>(op, 0x26) == 0) remove = true;
        else remove = at<int32_t>(op, 0x20) / 1000 == 0 && at<uint8_t>(op, 0x24) == 0;
        if (remove) {
            g_remove(row, op, -1);
            --i;
            off -= 8;
            --n;
        }
    }
}

int32_t rowsLoop(uint8_t* me, const uint8_t* gs, int32_t date) {
    int32_t i = 0;
    for (;; ++i) {
        auto* rows = at<uint8_t*>(me, kRows);
        const int32_t count =
            static_cast<int32_t>(static_cast<size_t>(at<uint8_t*>(me, kRowsEnd) - rows) / kRowSize);
        if (i >= count) return count;
        uint8_t* row = rows + size_t(i) * kRowSize;
        if (!row) continue;
        if (truceIdle(row, gs) && spyIdle(row) && opinionsIdle(row)) {
            ++g_stat[RowsLeft];
            continue;
        }
        ++g_stat[RowsWalked];
        rowBody(row, date);
    }
}

// --- the sites -------------------------------------------------------------------------------------------------------

// 0x1402F3EA9 (lea rcx, [r12+0x1330]): this IsReal; r12 = the country, r13 = the game state.
void atPairs(MidContext* ctx) {
    if (g_verify || game::keepVanilla()) return;
    auto* me = reinterpret_cast<uint8_t*>(ctx->r12);
    const auto* gs = reinterpret_cast<const uint8_t*>(ctx->r13);
    // the game's guard: own provinces, or an observer
    if (at<int32_t>(me, kOwned) == 0 && tagType(at<uint64_t>(me, addr::C_Tag)) != 7) {
        ctx->rip = g_rowsStart;
        return;
    }
    const int64_t t0 = g_report ? measure::now() : 0;
    pairsLoop(me, gs);
    if (g_report) g_stat[Ticks1] += measure::now() - t0, ++g_stat[Calls1];
    ctx->rip = g_pairsDone;
}

// 0x1402F406E (lea rcx, [r12+0x1510]): the rows loop; esi = r14d = 0.
void atRows(MidContext* ctx) {
    if (g_verify || game::keepVanilla()) return;
    auto* me = reinterpret_cast<uint8_t*>(ctx->r12);
    const auto* gs = static_cast<const uint8_t*>(game::gameState());
    const int32_t date = *reinterpret_cast<const int32_t*>(ctx->rbp + 0x98);
    const int64_t t0 = g_report ? measure::now() : 0;
    const int32_t count = rowsLoop(me, gs, date);
    if (g_report) g_stat[Ticks2] += measure::now() - t0, ++g_stat[Calls2];
    // the registers as the game's loop leaves them (A: 0x1402F41A4..0x1402F41C1)
    ctx->rsi = static_cast<uint32_t>(count);
    *reinterpret_cast<int32_t*>(ctx->rbp + 0x278) = count;
    ctx->rdi = reinterpret_cast<uint64_t>(me + kDiplo);
    ctx->r14 = 0;
    ctx->rip = g_rowsDone;
}

// --- tick_verify: the game's loops, the patch's decisions checked call by call ----------------------------------------

struct VState {
    const uint8_t* me = nullptr;
    std::vector<uint64_t> words;
};
VState g_v;
int64_t g_vLogged = 0;

struct Snap {
    uint8_t row[kRowSize];
    uint8_t dirtyMe, dirtyThem;
    Sig sig;
};
Snap snap(const uint8_t* row) {
    Snap s{};
    std::memcpy(s.row, row, kRowSize);
    const uint8_t* diplo = at<const uint8_t*>(row, 0);
    const uint8_t* me = diplo - kDiplo;
    s.dirtyMe = at<uint8_t>(me, kDirty);
    s.dirtyThem = at<uint8_t>(countryOf(tagIndex(at<uint64_t>(row, 0x10))), kDirty);
    s.sig = signature(diplo);
    return s;
}
bool sameSnap(const Snap& a, const Snap& b) {
    return std::memcmp(a.row, b.row, kRowSize) == 0 && a.dirtyMe == b.dirtyMe && a.dirtyThem == b.dirtyThem &&
           same(a.sig, b.sig);
}
void differs(const char* what, const uint8_t* row, const Snap& a, const Snap& b) {
    ++g_stat[VDiffer];
    if (g_vLogged++ >= 16) return;
    int firstByte = -1;
    for (int i = 0; i < int(kRowSize); ++i)
        if (a.row[i] != b.row[i]) {
            firstByte = i;
            break;
        }
    logf("country_pairs: %s DIFFERS (target %d: row byte %d, +0x2884 %d->%d / %d->%d, relations %s)", what,
         tagIndex(at<uint64_t>(row, 0x10)), firstByte, a.dirtyMe, b.dirtyMe, a.dirtyThem, b.dirtyThem,
         same(a.sig, b.sig) ? "same" : "changed");
}

// Whether the patch would leave this pair out (the same decision as pairsLoop's, on the game's state now).
bool wouldLeave(const uint8_t* row) {
    const uint8_t* me = at<const uint8_t*>(row, 0) - kDiplo;
    const uint8_t* gs = static_cast<const uint8_t*>(game::gameState());
    if (!passCurrent(gs)) gatherPass(gs);
    if (!g_pass.orderOk || at<uint8_t>(me, kDirty) == 0) return false;
    if (g_v.me != me) {
        g_v.me = me;
        candidates(me, g_pass.n, g_v.words);
    }
    const size_t k = static_cast<size_t>(int64_t(tagIndex(at<uint64_t>(row, 0x10))));
    return k < g_v.words.size() * 64 && !((g_v.words[k >> 6] >> (k & 63)) & 1);
}

template <class Call>
void checkPair(const char* what, void* rowV, Call call) {
    const auto* row = static_cast<const uint8_t*>(rowV);
    const bool leave = wouldLeave(row);
    const Snap a = snap(row);
    call();
    const Snap b = snap(row);
    if (!same(a.sig, b.sig)) g_v.me = nullptr;   // worked out again, as pairsLoop does
    if (!leave) return;
    ++g_stat[VChecked];
    if (!sameSnap(a, b)) differs(what, row, a, b);
}

void hkExp(void* row, bool alive) {
    if (reinterpret_cast<uintptr_t>(_ReturnAddress()) != g_retExp) return g_expOrig(row, alive);
    checkPair("CheckExpirations", row, [&] { g_expOrig(row, alive); });
    if (alive) {   // the game set the target's +0x2884
        const size_t k = static_cast<size_t>(int64_t(tagIndex(at<uint64_t>(row, 0x10))));
        if (k < g_pass.dirtyMaybe0.size()) g_pass.dirtyMaybe0[k] = 0;
    }
}
void hkCbExp(void* row) {
    if (reinterpret_cast<uintptr_t>(_ReturnAddress()) != g_retCbExp) return g_cbExpOrig(row);
    checkPair("CheckCBExpirations", row, [&] { g_cbExpOrig(row); });
}
// (2): the row's decision before UpdateTruce, its state compared after UpdateSpyNetwork (the opinions part is a loop
// over an empty list when left out)
bool g_rowLeave = false;
Snap g_rowBefore;
const uint8_t* g_rowAt = nullptr;
void hkTruce(void* row) {
    if (reinterpret_cast<uintptr_t>(_ReturnAddress()) != g_retTruce) return g_truceOrig(row);
    const auto* r = static_cast<const uint8_t*>(row);
    g_rowLeave = truceIdle(r, static_cast<const uint8_t*>(game::gameState())) && spyIdle(r) && opinionsIdle(r);
    g_rowBefore = snap(r);
    g_rowAt = r;
    g_truceOrig(row);
}
void hkSpy(void* row) {
    if (reinterpret_cast<uintptr_t>(_ReturnAddress()) != g_retSpy) return g_spyOrig(row);
    g_spyOrig(row);
    if (!g_rowLeave || row != g_rowAt) return;
    ++g_stat[VChecked];
    const Snap b = snap(static_cast<const uint8_t*>(row));
    if (!sameSnap(g_rowBefore, b)) differs("UpdateTruce/UpdateSpyNetwork", static_cast<const uint8_t*>(row), g_rowBefore, b);
}

// --- report ----------------------------------------------------------------------------------------------------------

int32_t g_lastMonth = -1;
int64_t g_prev[kStats] = {};
void onDayEnd(int64_t) {
    const game::Ymd y = game::toYmd(game::currentDate());
    const int32_t m = y.year * 12 + y.month;
    if (m == g_lastMonth) return;
    const bool first = g_lastMonth < 0;
    g_lastMonth = m;
    int64_t v[kStats];
    for (int i = 0; i < kStats; ++i) v[i] = g_stat[i] - g_prev[i], g_prev[i] = g_stat[i];
    if (first) return;
    const double k = measure::msPerTick();
    if (g_verify)
        logf("country_pairs verify %04d-%02d: %lld calls the patch would leave out checked, %lld differ (%lld in all)",
             y.year, y.month, static_cast<long long>(v[VChecked]), static_cast<long long>(v[VDiffer]),
             static_cast<long long>(g_stat[VDiffer]));
    else
        logf("country_pairs %04d-%02d: (1) %lld countries, pairs walked %lld, left out %lld, %.1f ms (passes %lld, "
             "to the game's way %lld, worked out again %lld) | (2) rows walked %lld, left out %lld, %.1f ms",
             y.year, y.month, static_cast<long long>(v[Calls1]), static_cast<long long>(v[PairsWalked]),
             static_cast<long long>(v[PairsLeft]), v[Ticks1] * k, static_cast<long long>(v[Passes]),
             static_cast<long long>(v[Fallbacks]), static_cast<long long>(v[Rebuilds]),
             static_cast<long long>(v[RowsWalked]), static_cast<long long>(v[RowsLeft]), v[Ticks2] * k);
}

} // namespace

void countryPairsNewPass() {
    g_pass.date = -1;
    g_v.me = nullptr;
}

bool installCountryPairs(bool verify, bool report) {
    if (!addr::MUS_PairsLoop || !addr::MUS_RowsLoop || !addr::DiploView_UpdateDiplomaticInformation) {
        logf("country_pairs: this build has not got its addresses, the game's loops stay");
        return true;
    }
    g_verify = verify;
    g_report = report || verify;
    g_pRebel = static_cast<const int32_t*>(game::rva(addr::RebelIndex));
    g_pPirate = static_cast<const int32_t*>(game::rva(addr::PirateIndex));
    g_pNatives = static_cast<const int32_t*>(game::rva(addr::NativesIndex));
    g_defaultDate = static_cast<const int32_t*>(game::rva(addr::DefaultDate));
    g_pairsDone = reinterpret_cast<uintptr_t>(game::rva(addr::MUS_PairsDone));
    g_rowsStart = reinterpret_cast<uintptr_t>(game::rva(addr::MUS_RowsStart));
    g_rowsDone = reinterpret_cast<uintptr_t>(game::rva(addr::MUS_RowsDone));
    g_exp = reinterpret_cast<RowBoolFn>(game::rva(addr::Diplo_CheckExpirations));
    g_cbExp = reinterpret_cast<RowFn>(game::rva(addr::Diplo_CheckCBExpirations));
    g_truce = reinterpret_cast<RowFn>(game::rva(addr::Diplo_UpdateTruce));
    g_spy = reinterpret_cast<RowFn>(game::rva(addr::Diplo_UpdateSpyNetwork));
    g_remove = reinterpret_cast<RemoveFn>(game::rva(addr::Diplo_RemoveOpinion));
    bool ok = hook(addr::DiploView_UpdateDiplomaticInformation, &hkView, &g_viewOrig,
                   "CCountryDiplomacyView::UpdateDiplomaticInformation");
    if (verify) {
        g_retExp = reinterpret_cast<uintptr_t>(game::rva(addr::Ret_MUS_CheckExpirations));
        g_retCbExp = reinterpret_cast<uintptr_t>(game::rva(addr::Ret_MUS_CheckCBExpirations));
        g_retTruce = reinterpret_cast<uintptr_t>(game::rva(addr::Ret_MUS_UpdateTruce));
        g_retSpy = reinterpret_cast<uintptr_t>(game::rva(addr::Ret_MUS_UpdateSpyNetwork));
        ok = ok && hook(addr::Diplo_CheckExpirations, &hkExp, &g_expOrig, "CDiplomacyStatus::CheckExpirations");
        ok = ok && hook(addr::Diplo_CheckCBExpirations, &hkCbExp, &g_cbExpOrig, "CDiplomacyStatus::CheckCBExpirations");
        ok = ok && hook(addr::Diplo_UpdateTruce, &hkTruce, &g_truceOrig, "CDiplomacyStatus::UpdateTruce");
        ok = ok && hook(addr::Diplo_UpdateSpyNetwork, &hkSpy, &g_spyOrig, "CDiplomacyStatus::UpdateSpyNetwork");
    } else {
        static const uint8_t kPairs[8] = {0x49, 0x8D, 0x8C, 0x24, 0x30, 0x13, 0x00, 0x00};
        static const uint8_t kRowsSite[8] = {0x49, 0x8D, 0x8C, 0x24, 0x10, 0x15, 0x00, 0x00};
        ok = ok && midHook(addr::MUS_PairsLoop, 8, kPairs, &atPairs, "MonthlyUpdateSerial: the pairs loop");
        ok = ok && midHook(addr::MUS_RowsLoop, 8, kRowsSite, &atRows, "MonthlyUpdateSerial: the rows loop");
    }
    if (g_report) tick::onDayEnd(&onDayEnd);
    logf("country_pairs: %s", ok ? (verify ? "verify (the game's loops)" : "on") : "FAILED");
    return ok;
}

} // namespace perf::patches
