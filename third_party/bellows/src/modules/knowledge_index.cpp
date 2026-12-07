// Modified for EU4Perf (2026-12-07), from Bellows by Happy Dwarf Team, src/modules/knowledge_index.cpp at commit
// 48286ee (MIT, third_party/bellows/LICENSE and README.md). Changes:
// - Anvil's API is replaced by EU4Perf's: addresses from Sig.cpp (GOG only; SigTable.inc), the struct offsets as
//   constants below (the values Bellows reads out of its pinned bytes, read from the same bytes of the GOG eu4.exe),
//   MinHook for the function hooks (RefreshKnowledge through CountryHooks), src/MidHook for
//   the sites inside RefreshKnowledge, EU4Perf's log and a line per game month instead of the counters file.
// - The sampled check of every 256th refresh in "on", and turning a part off for good after a difference, are removed
//   (the user's decision 2026-12-07: small differences from the game are allowed, no rollback). "verify" (tick_verify=1)
//   lets the game run everything and counts the differences of the bits and of the bodies (no whole-country compare,
//   no check of the loop site).
// - The save reader's hook is gone (EU4Perf's save_timing hooks the same function): a refresh while
//   CCurrentGameState::_pSaveGameLoader is set, or in multiplayer with other players (game::keepVanilla), is the game's
//   and marks the index for a rebuild; InitGameData, which follows every load, renews the session as before.
// Addresses in the comments below are Bellows' (the Steam build); the GOG ones are in SigTable.inc and docs/tick.md.
//
// knowledge_index: the four per-pair bits of a country's daily knowledge refresh from indexes, and the pair's body
// skipped where all of its branches are shut.
//
// The refresh 0x93FE30 of a country S runs a block for every other living country C (the list at root + 0x1D08). The
// block's body (0x94152D..0x941DC7) tests C against about twenty lists and fields of S, C and the relation row S->C;
// then a walk over every province C owns (0x941DC7..0x941FD7) sets four bits of the row's +0x45: some province of C has
// a culture of S's primary culture's group (0x10), a core of S (0x08), a claim of S (0x04), or passes the colony-claim
// test (0x40: C's top overlord is not S, the province is far from C's capital unless C's tag is of kind 1, far from S's
// capital, and either S holds the papal grant of its colonial region or a neighbour belongs to S or to a subject of S).
//
// The module gives the bits from:
// - core and claim: S's own lists of the provinces it has a core and a claim on (+0x1378, +0x1390), each entry checked
//   against the province's cores (+0x490..+0x498) or claims (+0x4C0) as the walk reads them; the owner of each
//   confirmed province gets the bit. Each index rebuild also counts, per country index, the owned provinces that hold
//   it; a refresh whose lists confirm fewer is the game's.
// - culture group: the provinces of each culture group, rebuilt each day, after a culture change (0xA15C60), an owner
//   change, a tag switch and around the game data setup (0x81AB20).
// - colony claim: the provinces that list a province of S or of a country whose overlord is S among their neighbours
//   (a superset of where 0xA1D330 can be true), from a reverse neighbour index built per session; for each, the game's
//   own tests (0x3D7C00, 0x9FABE0, 0xA1D330) for its owner. A refresh where S holds any papal colonial grant is the
//   game's.
//
// A refresh is the game's while a save loads or the game data is set up, while a province changes owner or culture or
// a tag switch runs (they call the refresh themselves), when S has no capital or culture or has the country index 0,
// and for a refresh inside a refresh. A pair is the game's when C has no capital and its tag is not of kind 1.
//
// The loop: one site at the loop's head runs the elements in a row: a C the head's filter skips gets only what the
// loop's tail does for it (CalculateIsFriend and the bit of S + 0x1B50), and a pair with a trivial body and known bits
// gets the body, the write of +0x45 and the call of UpdateOpinionCache that the walk's end makes when the claim bit
// changes, then the same. At the first element that is neither, the site stores the element in rsi and the loop's slot
// (rsp + 0x60) and the game runs it from the head, with the pair and walk sites as above; after the last, the site
// leaves after the loop (r12 = 0).
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <vector>

#include "CountryHooks.h"
#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "MidHook.h"
#include "Tick.h"
#include "measure/Counters.h"
#include "modules/knowledge_index_core.hpp"
#include "patches/Patches.h"

namespace perf::patches {
namespace {

namespace ki = sb::knowledge_index;
namespace addr = game::addr;
using ki::Load;

// Offsets (A: the values Bellows reads from its pinned bytes of RefreshKnowledge, IsAdjacentToEmpireProvince,
// ValidateCoreAndClaimProvinces, the map's province lookup, CheckDiplomacyChange and UpdateTruce; the GOG bytes are
// the same, SHA-256, docs/tick.md «knowledge_index»).
struct Offsets {
    std::size_t religion = 0xF30, papacy = 0x578, rows = 0x1510, rowsEnd = 0x1518, capital = 0x14B0, rowFlags = 0x46;
    std::size_t atWar = 0x289B, warSet = 0x15B8, subsidyList = 0x1608, subsidyCount = 0x1614, list1590 = 0x1590;
    std::size_t list1590Count = 0x159C, allyList = 0x1578, allyCount = 0x1584, list17a0 = 0x17A0, list17a0Count = 0x17AC;
    std::size_t list1668 = 0x1668, list1668Count = 0x1674, coalitionTarget = 0x18F8, marriageList = 0x1560;
    std::size_t marriageCount = 0x156C, league = 0x1948, leagueSlot = 0x40, set1720 = 0x1720, set1738 = 0x1738;
    std::size_t rowBits = 0x45, owned = 0x1338, ownedCount = 0x1344, provinceSize = 0x2E10, provinces = 0x1CA8;
    std::size_t primaryCulture = 0x1228, cultureGroup = 0x88, provinceCulture = 0x440, coresBegin = 0x490;
    std::size_t coresEnd = 0x498, tag = 0x20, claims = 0x4C0, colonialRegion = 0x8A0, grants = 0x78;
    std::size_t countryCount = 0x100, staticData = 0x28, adjacencyBegin = 0x168, adjacencyEnd = 0x170, owner = 0x468;
    std::size_t countryList = 0x118, overlord = 0x18F0, mapProvinces = 0x6F0, coreList = 0x1378, claimList = 0x1390;
    std::size_t listNext = 0x10, provincePtrsBegin = 0x1C90, provincePtrsEnd = 0x1C98, loader = 0x74C8;
    std::size_t today = 0x1DD0, start = 0x1DD4, rowSelf = 0x8, rowOther = 0x10, opinionList = 0x118;
    std::size_t friendBits = 0x1B50;
} const o;

// The pinned functions' own offsets.
constexpr std::size_t kSetData = 8, kSetCount = 0x14;                // 0x28D950
constexpr std::size_t kCoalitionSize = 0x1920;                        // 0x2C6370: the target's +0x1920 > 0
constexpr std::size_t kParent1a0 = 0x1A0, kParent1b8 = 0x1B8, kParent128 = 0x128, kParentCount = 0xC;
constexpr std::size_t kRegionIndex1 = 0x10, kRegionIndex2 = 0x10;   // region + 0x10 -> + 0x10
constexpr std::size_t kLinkSize = 0x24;                               // 0xA1D330's links
constexpr std::size_t kLoopSlot = 0x60;  // rsp + 0x60: the loop's element, reloaded after each pair's walk

using TopOverlordFn = const void* (*)(void* country, void* result, bool flag);
using OverseasFn = bool (*)(void* province, const void* other, bool flag);
using AdjacentFn = bool (*)(void* province, std::uint64_t tag);
using PapacyDataFn = const void* (*)(const void* papacy);
using FriendFn = bool (*)(void*, void*, std::uint64_t, void*);
using OpinionFn = void (*)(void*, std::uint64_t, unsigned char);

void (*g_setCulture)(void*, const void*, bool, bool) = nullptr;
void (*g_setOwner)(void*, const void*) = nullptr;
void (*g_changeTags)(void*, void*, void*) = nullptr;
void (*g_initGame)(void*) = nullptr;
TopOverlordFn g_topOverlord = nullptr;
OverseasFn g_overseas = nullptr;
AdjacentFn g_adjacent = nullptr;
PapacyDataFn g_papacyData = nullptr;
FriendFn g_friend = nullptr;
OpinionFn g_opinion = nullptr;
std::uintptr_t g_walkStart = 0, g_walkEnd = 0, g_pairsDone = 0;
const int* g_rebelIndex = nullptr;
const int* g_pirateIndex = nullptr;
const int* g_nativesIndex = nullptr;
const unsigned char* const* g_root = nullptr;       // CCurrentGameState::_pInstance
const unsigned char* const* g_countryDb = nullptr;  // CCountryDataBase::_pInstance (also the opinion call's)
const unsigned char* const* g_map = nullptr;        // CMap

bool g_verify = false;
bool g_report = false;
volatile LONG g_session = 1;       // session events
volatile LONG g_mutating = 0;      // threads inside an owner or culture change, a tag switch or the setup
volatile LONG g_cultureDirty = 1;  // the culture groups and the tallies are to be rebuilt

// Counters (since the start; the month line takes differences).
enum Stat {
    Calls, Ours, CallsIndex, CallsBody, NativeLoading, NativeMutating, NativeNested, NativeGrant, NativeMissing, NativeIndex,
    NativeZero, NativeAlloc, NativeLists, ListUnconfirmed, LoopRuns, LoopPairs, LoopFiltered, LoopHanded, LoopOpinion,
    Pairs, PairsHit, PairsMiss, BodiesTrivial, BodySkipped, RebuildDays, RebuildSessions, Candidates, Evaluations,
    Checked, DiffCulture, DiffCore, DiffClaim, DiffColony, BodyChecks, BodyDiffs, OwnerCalls, CultureCalls, TagCalls,
    InitCalls, TicksIndexed, TicksNative, TicksBuild, kStatCount
};
volatile LONG64 g_stat[kStatCount] = {};
void inc(Stat s) { InterlockedIncrement64(&g_stat[s]); }
void add(Stat s, LONG64 v) {
    if (v) InterlockedAdd64(&g_stat[s], v);
}
volatile LONG g_logged = 0;
constexpr LONG kMaxLogs = 40;
bool Logging() noexcept { return InterlockedIncrement(&g_logged) <= kMaxLogs; }

struct ScopedTicks {
    Stat s;
    int64_t t0 = measure::now();
    explicit ScopedTicks(Stat st) : s(st) {}
    ~ScopedTicks() { add(s, measure::now() - t0); }
};

// The shared index: the culture groups and the reverse neighbours.
SRWLOCK g_lock = SRWLOCK_INIT;
struct Index {
    LONG session = 0;
    std::int32_t day = INT32_MIN;
    std::size_t provinces = 0;
    const void* base = nullptr;   // the province array the reverse index was built from
    const void* probe = nullptr;  // province 1's static data then
    bool reverseOk = false;
    bool groupsOk = false;
    bool talliesOk = false;
    ki::Tally cores, claims;  // per country index, the provinces holding it
    ki::Groups groups;
    ki::Reverse reverse;
};
Index* g_index = nullptr;

// One refresh in progress on this thread (depth 1 only).
struct Call {
    unsigned char* s = nullptr;
    const unsigned char* root = nullptr;
    int sIndex = -1;
    std::uint64_t sTag = 0;
    bool bits = false;   // the module answers the walks
    bool body = false;   // the module may skip bodies
    bool built = false;
    std::size_t countries = 0;
    // verify: the previous pair's prediction, compared at the next pair or at the end
    unsigned char* pendingRow = nullptr;
    std::uint8_t pendingBits = 0;
    int pendingIndex = -1;
    // verify: a trivial body, compared at the walk
    bool bodyPending = false;
    unsigned char* bodyRow = nullptr;
    unsigned char* bodyReverse = nullptr;
    // Per refresh facts of the body test.
    bool coalition = false;
    int coalitionTarget = -1;
    bool leagueActive = false;
    std::int32_t today = 0, start = 0;
    std::int64_t grants = -1;   // papal grants: the region count, or -1 without a papacy
};

struct Work {
    ki::Stamped<std::uint8_t> bits;    // by country index: the four bits
    ki::Stamped<std::uint8_t> native;  // by country index: the walk is the game's
    ki::Stamped<std::uint8_t> top;     // by country index: 1 top overlord is S, 2 not
    ki::Stamped<std::uint8_t> seen;    // by province: a candidate already tried
    ki::Stamped<std::uint8_t> listed;  // by province: an entry of S's core (1) or claim (2) list already seen
    unsigned char row[ki::kRowSize] = {};
    unsigned char reverse[ki::kRowSize] = {};
};

thread_local Call t_callStore;
thread_local Call* t_call = nullptr;
thread_local int t_depth = 0;
thread_local int64_t t_t0 = 0;
thread_local Work* t_work = nullptr;

Work& WorkOf() {
    if (t_work == nullptr) t_work = new Work();
    return *t_work;
}

const unsigned char* Root() noexcept { return *g_root; }

unsigned char* CountryAt(int index) noexcept {
    const unsigned char* db = *g_countryDb;
    if (db == nullptr || index < 0 || index >= Load<std::int32_t>(db, o.countryCount)) return nullptr;
    auto* const* list = Load<unsigned char* const*>(db, o.countryList);
    return list != nullptr ? list[index] : nullptr;
}

std::size_t ProvinceCount(const unsigned char* root) noexcept {
    const auto b = Load<std::uintptr_t>(root, o.provincePtrsBegin);
    const auto e = Load<std::uintptr_t>(root, o.provincePtrsEnd);
    return e > b ? static_cast<std::size_t>((e - b) / 8) : 0;
}

unsigned char* Province(const unsigned char* root, int id) noexcept {
    return Load<unsigned char*>(root, o.provinces) + static_cast<std::size_t>(id) * o.provinceSize;
}

// The owner's country index of a province, or -1.
int OwnerOf(const unsigned char* province) noexcept {
    const auto tag = Load<std::uint64_t>(province, o.owner);
    return ki::TagSet(tag) ? ki::TagIndex(tag) : -1;
}

// --- the shared index ------------------------------------------------------------------------------------------------

void RebuildGroups(const unsigned char* root, std::size_t count) {
    Index& x = *g_index;
    x.groups.Clear();
    for (std::size_t i = 0; i < count; ++i) {
        const unsigned char* p = Province(root, static_cast<int>(i));
        const auto* culture = Load<const unsigned char*>(p, o.provinceCulture);
        if (culture == nullptr) continue;
        x.groups.Add(Load<const void*>(culture, o.cultureGroup), static_cast<int>(i));
    }
    x.groupsOk = true;
}

// The owned provinces that hold each country index among their cores and claims, as the walk reads them: S's lists
// must hold all of them (an unowned province gives no country a bit).
void RebuildTallies(const unsigned char* root, std::size_t count) {
    Index& x = *g_index;
    x.talliesOk = false;
    const unsigned char* db = *g_countryDb;
    const auto countries = static_cast<std::size_t>(std::max(0, Load<std::int32_t>(db, o.countryCount)));
    x.cores.Begin(countries);
    x.claims.Begin(countries);
    std::vector<int> ids;
    for (std::size_t i = 0; i < count; ++i) {
        const unsigned char* p = Province(root, static_cast<int>(i));
        if (OwnerOf(p) < 0) continue;
        ids.clear();
        const auto* b = Load<const std::uint64_t*>(p, o.coresBegin);
        const auto* e = Load<const std::uint64_t*>(p, o.coresEnd);
        for (const std::uint64_t* tag = b; b != nullptr && tag < e; ++tag) ids.push_back(ki::TagIndex(*tag));
        x.cores.AddProvince(ids.data(), ids.data() + ids.size());
        ids.clear();
        int guard = 0;
        for (const unsigned char* node = Load<const unsigned char*>(p, o.claims); node != nullptr && guard < (1 << 20);
             node = Load<const unsigned char*>(node, o.listNext), ++guard) {
            ids.push_back(ki::TagIndex(Load<std::uint64_t>(node, 0)));
        }
        x.claims.AddProvince(ids.data(), ids.data() + ids.size());
    }
    x.talliesOk = true;
}

void RebuildReverse(const unsigned char* root, std::size_t count) {
    Index& x = *g_index;
    std::vector<std::pair<int, int>> links;
    links.reserve(count * 7);
    for (std::size_t i = 0; i < count; ++i) {
        const unsigned char* p = Province(root, static_cast<int>(i));
        const auto* data = Load<const unsigned char*>(p, o.staticData);
        if (data == nullptr) continue;
        const auto* b = Load<const unsigned char*>(data, o.adjacencyBegin);
        const auto* e = Load<const unsigned char*>(data, o.adjacencyEnd);
        for (const unsigned char* l = b; l != nullptr && l + kLinkSize <= e; l += kLinkSize) {
            links.emplace_back(static_cast<int>(i), Load<std::int32_t>(l, 0));
        }
    }
    x.reverse.Build(count, links);
    x.reverseOk = true;
}

// Brings the index up to date for today; false when it cannot be used.
bool EnsureIndex(const unsigned char* root) {
    const std::int32_t today = Load<std::int32_t>(root, o.today);
    const LONG session = g_session;
    const std::size_t count = ProvinceCount(root);
    const void* base = Load<const void*>(root, o.provinces);
    const void* probe = count > 1 ? Load<const void*>(Province(root, 1), o.staticData) : nullptr;
    AcquireSRWLockShared(&g_lock);
    const Index& x = *g_index;
    const ki::IndexKey built{x.session, x.day, x.provinces, x.base, x.probe};
    const ki::IndexKey now{session, today, count, base, probe};
    const bool fresh = ki::IndexFresh(built, now, g_cultureDirty != 0) && x.groupsOk && x.reverseOk && x.talliesOk;
    ReleaseSRWLockShared(&g_lock);
    if (fresh) return true;
    const ScopedTicks t(TicksBuild);
    AcquireSRWLockExclusive(&g_lock);
    Index& w = *g_index;
    const unsigned char* map = *g_map;
    bool ok = count > 1 && map != nullptr && Load<const void*>(map, o.mapProvinces) == base;
    bool failed = false;
    if (!ok) {
        w.groupsOk = w.reverseOk = w.talliesOk = false;
    } else {
        try {
            if (w.session != session || w.provinces != count || w.base != base || w.probe != probe || !w.reverseOk) {
                w.reverseOk = false;
                RebuildReverse(root, count);
                inc(RebuildSessions);
                w.base = base;
                w.probe = probe;
            }
            // Cleared before the rebuild: a change during it marks the index again.
            InterlockedExchange(&g_cultureDirty, 0);
            w.groupsOk = false;
            RebuildGroups(root, count);
            RebuildTallies(root, count);
            inc(RebuildDays);
            w.session = session;
            w.day = today;
            w.provinces = count;
        } catch (...) {
            w.groupsOk = w.reverseOk = w.talliesOk = false;
            w.groups.Clear();
            InterlockedExchange(&g_cultureDirty, 1);
            ok = false;
            failed = true;
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
    if (!ok && Logging())
        logf(failed ? "knowledge_index: the index could not be built; refreshes are the game's"
                    : "knowledge_index: the province arrays do not match; refreshes are the game's");
    return ok;
}

// --- the bits of one refresh -----------------------------------------------------------------------------------------

bool ProvinceHasCore(const unsigned char* p, int sIndex) noexcept {
    return ki::TagsHold(Load<const std::uint64_t*>(p, o.coresBegin), Load<const std::uint64_t*>(p, o.coresEnd), sIndex);
}

bool ProvinceHasClaim(const unsigned char* p, int sIndex) noexcept {
    int guard = 0;
    for (const unsigned char* node = Load<const unsigned char*>(p, o.claims); node != nullptr && guard < (1 << 20);
         node = Load<const unsigned char*>(node, o.listNext), ++guard) {
        if (static_cast<std::int16_t>(Load<std::uint64_t>(node, 0) >> 32) == static_cast<std::int16_t>(sIndex)) return true;
    }
    return false;
}

// S's core or claim list: the owner of each owned province that confirms the entry gets the bit. Returns the
// confirmed provinces, each once.
std::int32_t MarkList(const unsigned char* root, const unsigned char* s, int sIndex, std::size_t listOffset,
                      std::uint8_t bit, std::size_t provinces, Work& w) {
    const bool core = bit == ki::kCoreBit;
    std::int64_t unconfirmed = 0;
    const auto each = [&](auto fn) {
        int guard = 0;
        for (const unsigned char* node = Load<const unsigned char*>(s, listOffset); node != nullptr && guard < (1 << 22);
             node = Load<const unsigned char*>(node, o.listNext), ++guard) {
            fn(Load<std::int32_t>(node, 0));
        }
    };
    const auto confirms = [&](int id) {
        const unsigned char* p = Province(root, id);
        return OwnerOf(p) >= 0 && (core ? ProvinceHasCore(p, sIndex) : ProvinceHasClaim(p, sIndex));
    };
    const auto mark = [&](int id) {
        if (std::uint8_t* b = w.bits.At(OwnerOf(Province(root, id)))) *b |= bit;
    };
    const std::int32_t n = ki::MarkConfirmed(each, provinces, w.listed, core ? 1 : 2, confirms, mark, unconfirmed);
    add(ListUnconfirmed, unconfirmed);
    return n;
}

void AddOwned(const unsigned char* country, std::vector<int>& out) {
    const auto* ids = Load<const std::int32_t*>(country, o.owned);
    const std::int32_t n = Load<std::int32_t>(country, o.ownedCount);
    if (ids == nullptr) return;
    for (std::int32_t i = 0; i < n; ++i) out.push_back(ids[i]);
}

// The colony-claim test of a province for its owner C, as the walk runs it.
bool ColonyClaim(Call& c, Work& w, const unsigned char* province, unsigned char* country, int cIndex) {
    std::uint8_t* top = w.top.At(cIndex);
    if (top == nullptr) return false;
    if (*top == 0) {
        std::uint64_t buffer = 0;
        const auto* t = static_cast<const std::uint64_t*>(g_topOverlord(country, &buffer, true));
        *top = (t != nullptr && ki::TagIndex(*t) == c.sIndex) ? 1 : 2;
    }
    if (*top == 1) return false;
    const auto tag = Load<std::uint64_t>(country, o.tag);
    const auto* capital = Load<const void*>(country, o.capital);
    inc(Evaluations);
    if (ki::TagKind(tag) != 1 && !g_overseas(const_cast<unsigned char*>(province), capital, true)) return false;
    if (!g_overseas(const_cast<unsigned char*>(province), Load<const void*>(c.s, o.capital), true)) return false;
    // No grant is S's (the refresh is the game's otherwise); the game reads the grant of the region.
    return g_adjacent(const_cast<unsigned char*>(province), c.sTag);
}

// The bits under the index's shared lock; BuildBits catches what it throws. False when S's lists miss a province that
// holds S's core or claim (the walks are then the game's).
bool BuildBitsLocked(Call& c, Work& w, const Index& x, std::size_t provinces, std::size_t n) {
    const unsigned char* root = c.root;
    const unsigned char* s = c.s;
    w.seen.Begin(provinces);
    w.listed.Begin(provinces);
    if (MarkList(root, s, c.sIndex, o.coreList, ki::kCoreBit, provinces, w) != x.cores.Count(c.sIndex) ||
        MarkList(root, s, c.sIndex, o.claimList, ki::kClaimBit, provinces, w) != x.claims.Count(c.sIndex)) {
        return false;
    }
    const auto* culture = Load<const unsigned char*>(s, o.primaryCulture);
    if (const std::vector<int>* group = x.groups.Find(Load<const void*>(culture, o.cultureGroup))) {
        for (const int id : *group) {
            if (std::uint8_t* b = w.bits.At(OwnerOf(Province(root, id)))) *b |= ki::kCultureBit;
        }
    }
    // The colony claim: provinces next to S's and its subjects'. The subjects come from every country of the
    // database, not the living-country list (it can lag the provinces' owners).
    std::vector<int> base;
    AddOwned(s, base);
    const std::int32_t all = Load<std::int32_t>(*g_countryDb, o.countryCount);
    for (std::int32_t k = 0; k < all; ++k) {
        const unsigned char* country = CountryAt(k);
        if (country == nullptr || country == s) continue;
        const auto lord = Load<std::uint64_t>(country, o.overlord);
        if (ki::TagSet(lord) && ki::TagIndex(lord) == c.sIndex) AddOwned(country, base);
    }
    for (const int q : base) {
        x.reverse.Each(q, [&](int p) {
            std::uint8_t* seen = w.seen.At(p);
            if (seen == nullptr || *seen != 0) return;
            *seen = 1;
            inc(Candidates);
            const unsigned char* province = Province(root, p);
            const int owner = OwnerOf(province);
            if (owner < 0 || owner == c.sIndex || static_cast<std::size_t>(owner) >= n) return;
            std::uint8_t* bits = w.bits.At(owner);
            if (bits == nullptr || (*bits & ki::kColonyBit) != 0 || w.native.Get(owner) != 0) return;
            unsigned char* country = CountryAt(owner);
            if (country == nullptr) {
                *w.native.At(owner) = 1;
                return;
            }
            const auto tag = Load<std::uint64_t>(country, o.tag);
            if (ki::TagKind(tag) != 1 && Load<const void*>(country, o.capital) == nullptr) {
                *w.native.At(owner) = 1;  // the game would compare with no capital
                return;
            }
            if (c.grants >= 0) {
                if (const auto* region = Load<const unsigned char*>(province, o.colonialRegion)) {
                    const auto* inner = Load<const unsigned char*>(region, kRegionIndex1);
                    const std::uint32_t r = inner != nullptr ? Load<std::uint32_t>(inner, kRegionIndex2) : UINT32_MAX;
                    if (inner == nullptr || static_cast<std::int64_t>(r) >= c.grants) {
                        *w.native.At(owner) = 1;  // a grant the module cannot read as the game does
                        return;
                    }
                }
            }
            if (ColonyClaim(c, w, province, country, owner)) *bits |= ki::kColonyBit;
        });
    }
    return true;
}

// The four bits toward every country, for the refresh `c`; false when they are the game's.
bool BuildBits(Call& c) {
    Work& w = WorkOf();
    const unsigned char* s = c.s;
    const std::size_t rows = (Load<std::uintptr_t>(s, o.rowsEnd) - Load<std::uintptr_t>(s, o.rows)) / ki::kRowSize;
    const unsigned char* db = *g_countryDb;
    std::size_t n = static_cast<std::size_t>(std::max(0, Load<std::int32_t>(db, o.countryCount)));
    if (rows < n) n = rows;
    c.countries = n;
    w.bits.Begin(n);
    w.native.Begin(n);
    w.top.Begin(n);
    AcquireSRWLockShared(&g_lock);
    const Index& x = *g_index;
    const std::size_t provinces = x.provinces;
    if (!x.groupsOk || !x.reverseOk || provinces != ProvinceCount(c.root)) {
        ReleaseSRWLockShared(&g_lock);
        return false;
    }
    bool covered = false;
    try {
        covered = BuildBitsLocked(c, w, x, provinces, n);
    } catch (...) {
        ReleaseSRWLockShared(&g_lock);
        inc(NativeAlloc);
        return false;
    }
    ReleaseSRWLockShared(&g_lock);
    if (!covered) {
        inc(NativeLists);
        return false;
    }
    c.built = true;
    return true;
}

// --- the body test ---------------------------------------------------------------------------------------------------

bool Holds(const unsigned char* base, std::size_t data, std::size_t count, int index) noexcept {
    return ki::HoldsIndex(Load<const unsigned char*>(base, data), Load<std::int32_t>(base, count), index);
}

bool BodyTrivial(const Call& c, const unsigned char* row, const unsigned char* country, int cIndex,
                 unsigned char** reverseOut) {
    const unsigned char* s = c.s;
    const auto* rowsC = Load<unsigned char*>(country, o.rows);
    const std::size_t countC =
        (Load<std::uintptr_t>(country, o.rowsEnd) - reinterpret_cast<std::uintptr_t>(rowsC)) / ki::kRowSize;
    if (rowsC == nullptr || c.sIndex < 0 || static_cast<std::size_t>(c.sIndex) >= countC) return false;
    unsigned char* reverse = const_cast<unsigned char*>(rowsC) + static_cast<std::size_t>(c.sIndex) * ki::kRowSize;
    const auto* parent = Load<const unsigned char*>(row, ki::kRowParent);
    if (parent == nullptr) return false;
    ki::PairFacts f;
    f.rowFlags = row[o.rowFlags];
    f.reverseFlags = reverse[o.rowFlags];
    f.rowBits = row[o.rowBits];
    f.rowAttitude = row[ki::kRowAttitude];
    f.rowSpy = Load<std::int16_t>(row, ki::kRowSpy);
    f.reverseSpy = Load<std::int16_t>(reverse, ki::kRowSpy);
    f.rowSurrender = Load<std::int32_t>(row, ki::kRowSurrender);
    f.rowLastWar = Load<std::int32_t>(row, ki::kRowLastWar);
    f.today = c.today;
    f.start = c.start;
    f.atWarInSet = country[o.atWar] != 0 && Holds(s, o.warSet + kSetData, o.warSet + kSetCount, cIndex);
    f.inLists = Holds(s, o.subsidyList, o.subsidyCount, cIndex) || Holds(s, o.list1590, o.list1590Count, cIndex) ||
                Holds(s, o.allyList, o.allyCount, cIndex) || Holds(s, o.list17a0, o.list17a0Count, cIndex) ||
                Holds(country, o.list17a0, o.list17a0Count, c.sIndex) ||
                Holds(s, o.list1668, o.list1668Count, cIndex) || Holds(s, o.marriageList, o.marriageCount, cIndex) ||
                Holds(s, o.set1720 + kSetData, o.set1720 + kSetCount, cIndex) ||
                Holds(s, o.set1738 + kSetData, o.set1738 + kSetCount, cIndex);
    f.coalition = c.coalition && ki::TagIndex(Load<std::uint64_t>(country, o.coalitionTarget)) == c.coalitionTarget;
    f.parentHolds = Holds(parent, kParent1a0, kParent1a0 + kParentCount, cIndex) ||
                    Holds(parent, kParent1b8, kParent1b8 + kParentCount, cIndex) ||
                    Holds(parent, kParent128, kParent128 + kParentCount, cIndex);
    f.league = c.leagueActive && Load<const void*>(s, o.league) == Load<const void*>(country, o.league);
    if (!ki::BodyIsTrivial(f)) return false;
    *reverseOut = reverse;
    return true;
}

// --- verify ----------------------------------------------------------------------------------------------------------

void FinishPending(Call& c) {
    if (c.pendingRow == nullptr) return;
    const std::uint8_t game = static_cast<std::uint8_t>(c.pendingRow[o.rowBits] & ki::kWalkBits);
    const std::uint8_t mine = c.pendingBits;
    c.pendingRow = nullptr;
    inc(Checked);
    if (game == mine) return;
    const std::uint8_t d = static_cast<std::uint8_t>(game ^ mine);
    if (d & ki::kCultureBit) inc(DiffCulture);
    if (d & ki::kCoreBit) inc(DiffCore);
    if (d & ki::kClaimBit) inc(DiffClaim);
    if (d & ki::kColonyBit) inc(DiffColony);
    if (Logging())
        logf("knowledge_index: DIFFERS: country %d toward %d: the game's bits 0x%02X, ours 0x%02X", c.sIndex,
             c.pendingIndex, game, mine);
}

void CheckBody(Call& c, const unsigned char* row) {
    c.bodyPending = false;
    if (row != c.bodyRow) return;
    Work& w = WorkOf();
    inc(BodyChecks);
    ki::ApplyTrivialBody(w.row);
    std::ptrdiff_t at = ki::FirstDifference(w.row, row, ki::kRowSize);
    const char* where = "row";
    if (at < 0) {
        at = ki::FirstDifference(w.reverse, c.bodyReverse, ki::kRowSize);
        where = "reverse row";
    }
    if (at < 0) return;
    inc(BodyDiffs);
    if (Logging())
        logf("knowledge_index: DIFFERS: country %d: a body we would skip changed the %s at +0x%zX", c.sIndex, where,
             static_cast<std::size_t>(at));
}

// --- the sites -------------------------------------------------------------------------------------------------------

Call* Current(const MidContext& cpu) noexcept {
    Call* c = t_call;
    if (c == nullptr || t_depth != 1 || reinterpret_cast<unsigned char*>(cpu.rdi) != c->s) return nullptr;
    return c;
}

// After a failed allocation at a site: the rest of the refresh is the game's.
void LeaveToGame(Call& c) noexcept {
    c.bits = false;
    c.body = false;
    c.bodyPending = false;
    c.pendingRow = nullptr;
    inc(NativeAlloc);
}

void AtPairImpl(MidContext& cpu, Call* c) {
    FinishPending(*c);
    c->bodyPending = false;
    if (!c->body) return;
    auto* row = reinterpret_cast<unsigned char*>(cpu.r13);
    auto* country = reinterpret_cast<unsigned char*>(cpu.r12);
    const int cIndex = ki::TagIndex(Load<std::uint64_t>(country, o.tag));
    unsigned char* reverse = nullptr;
    if (!BodyTrivial(*c, row, country, cIndex, &reverse)) return;
    inc(BodiesTrivial);
    if (g_verify) {
        Work& w = WorkOf();
        std::memcpy(w.row, row, ki::kRowSize);
        std::memcpy(w.reverse, reverse, ki::kRowSize);
        c->bodyPending = true;
        c->bodyRow = row;
        c->bodyReverse = reverse;
        return;
    }
    ki::ApplyTrivialBody(row);
    inc(BodySkipped);
    cpu.rip = g_walkStart;   // the walk site (hooked too)
}

void AtPair(MidContext* cpu) {
    Call* c = Current(*cpu);
    if (c == nullptr) return;
    try {
        AtPairImpl(*cpu, c);
    } catch (...) {
        LeaveToGame(*c);
    }
}

void AtWalkImpl(MidContext& cpu, Call* c) {
    auto* row = reinterpret_cast<unsigned char*>(cpu.r13);
    if (c->bodyPending) CheckBody(*c, row);
    if (!c->bits) return;
    if (!c->built && !BuildBits(*c)) {
        c->bits = false;
        return;
    }
    inc(Pairs);
    auto* country = reinterpret_cast<unsigned char*>(cpu.r12);
    const int cIndex = ki::TagIndex(Load<std::uint64_t>(country, o.tag));
    Work& w = WorkOf();
    if (cIndex < 0 || static_cast<std::size_t>(cIndex) >= c->countries || w.native.Get(cIndex) != 0) {
        inc(PairsMiss);
        return;
    }
    const std::uint8_t bits = w.bits.Get(cIndex);
    if (g_verify) {
        c->pendingRow = row;
        c->pendingBits = bits;
        c->pendingIndex = cIndex;
        return;
    }
    const ki::WalkRegisters r = ki::Registers(bits);
    cpu.r15 = r.r15;
    cpu.rcx = r.rcx;
    cpu.r8 = r.r8;
    cpu.r9 = r.r9;
    cpu.rip = g_walkEnd;
    inc(PairsHit);
}

void AtWalk(MidContext* cpu) {
    Call* c = Current(*cpu);
    if (c == nullptr) return;
    try {
        AtWalkImpl(*cpu, c);
    } catch (...) {
        LeaveToGame(*c);
    }
}

// One element of the loop: what the head .. the back edge does for a filtered C or a pair with a trivial body and
// known bits. False, before any write, when the element is the game's.
bool LoopElement(Call& c, Work& w, unsigned char* country, LONG64& pairs, LONG64& filtered, LONG64& opinions) {
    unsigned char* s = c.s;
    const auto cTag = Load<std::uint64_t>(country, o.tag);
    const int cIndex = ki::TagIndex(cTag);
    if (cIndex < 0) return false;
    auto* const friendBits = Load<std::uint32_t*>(s, o.friendBits);
    if (friendBits == nullptr) return false;
    if (ki::LoopSkipsPair(Load<std::uint64_t>(s, o.tag), cTag, *g_rebelIndex, *g_pirateIndex, *g_nativesIndex)) {
        ++filtered;
    } else {
        if (static_cast<std::size_t>(cIndex) >= c.countries || w.native.Get(cIndex) != 0) return false;
        unsigned char* row = Load<unsigned char*>(s, o.rows) + static_cast<std::size_t>(cIndex) * ki::kRowSize;
        unsigned char* reverse = nullptr;
        if (!BodyTrivial(c, row, country, cIndex, &reverse)) return false;
        const ki::WalkRegisters r = ki::Registers(w.bits.Get(cIndex));
        const auto old = static_cast<std::uint8_t>(row[o.rowBits] & 0x5F);  // after the body
        const bool opinion = ki::ClaimChanged(old, r);
        unsigned char* self = nullptr;
        if (opinion) {
            // The walk's end: the country of the row's own tag, from the country list without a bound.
            const unsigned char* db = *g_countryDb;
            const int selfIndex = ki::TagIndex(Load<std::uint64_t>(row, o.rowSelf));
            if (db == nullptr || selfIndex < 0 || selfIndex >= Load<std::int32_t>(db, o.countryCount)) return false;
            self = Load<unsigned char* const*>(db, o.opinionList)[selfIndex];
            if (self == nullptr) return false;
        }
        ki::ApplyTrivialBody(row);
        row[o.rowBits] = ki::WriteBits(old, r);
        if (opinion) {
            g_opinion(self, Load<std::uint64_t>(row, o.rowOther), ki::ColonyArgument(r));
            ++opinions;
        }
        ++pairs;
    }
    ki::SetFriendBit(friendBits, cIndex, g_friend(s, country, cTag, nullptr));
    return true;
}

void AtLoopImpl(MidContext& cpu, Call* c) {
    if (!c->bits || !c->body) return;
    if (!c->built && !BuildBits(*c)) {
        c->bits = false;
        return;
    }
    Work& w = WorkOf();
    auto** it = reinterpret_cast<unsigned char**>(cpu.rsi);
    auto** const end = reinterpret_cast<unsigned char**>(cpu.r14);
    LONG64 pairs = 0, filtered = 0, opinions = 0;
    unsigned char** at = it;
    try {
        while (at != end && LoopElement(*c, w, *at, pairs, filtered, opinions)) ++at;
    } catch (...) {
        // The game runs `at` and the rest. A throw before the row write leaves `at` unwritten; one from the game's
        // calls after it leaves a trivial row the game's own run of `at` writes again to the same bytes.
        LeaveToGame(*c);
    }
    inc(LoopRuns);
    add(LoopPairs, pairs);
    add(Pairs, pairs);
    add(BodiesTrivial, pairs);
    add(PairsHit, pairs);
    add(BodySkipped, pairs);
    add(LoopFiltered, filtered);
    add(LoopOpinion, opinions);
    if (at == it) return;  // the first element is the game's
    // The slot the loop reloads its element from after a pair's walk, and the register the head reads.
    *reinterpret_cast<unsigned char***>(cpu.rsp + kLoopSlot) = at;
    cpu.rsi = reinterpret_cast<std::uintptr_t>(at);
    if (at != end) {
        inc(LoopHanded);
        return;  // the game runs this element from the head
    }
    cpu.r12 = 0;  // as the loop's exit does
    cpu.rip = g_pairsDone;
}

void AtLoop(MidContext* cpu) {
    if (g_verify) return;   // verify: the game runs every element
    Call* c = Current(*cpu);
    if (c == nullptr) return;
    try {
        AtLoopImpl(*cpu, c);
    } catch (...) {
        LeaveToGame(*c);
    }
}

// --- the refresh -----------------------------------------------------------------------------------------------------

// Whether S holds a papal grant; the region count of the grants in `regions`, or -1 without a papacy.
bool HoldsGrant(const unsigned char* s, int sIndex, std::int64_t* regions) {
    *regions = -1;
    const auto* religion = Load<const unsigned char*>(s, o.religion);
    if (religion == nullptr) return true;
    const void* papacy = Load<const void*>(religion, o.papacy);
    if (papacy == nullptr) return false;
    const auto* data = static_cast<const unsigned char*>(g_papacyData(papacy));
    if (data == nullptr) return true;
    const auto* b = Load<const std::uint64_t*>(data, o.grants);
    const auto* e = Load<const std::uint64_t*>(data, o.grants + 8);
    if (b == nullptr || e < b) return true;
    *regions = e - b;
    for (const std::uint64_t* t = b; t != e; ++t) {
        if (ki::TagIndex(*t) == sIndex) return true;
    }
    return false;
}

void Renew() noexcept {
    InterlockedIncrement(&g_session);
    InterlockedExchange(&g_cultureDirty, 1);
}

// CountryHooks: before the game's RefreshKnowledge. Decides whether this refresh is ours (t_call) or the game's.
void RefreshBefore(void* country, const char*) {
    inc(Calls);
    if (t_depth++ != 0) {   // a refresh inside a refresh: the game's (Current() needs depth 1)
        inc(NativeNested);
        return;
    }
    t_t0 = measure::now();
    t_call = nullptr;
    auto* s = static_cast<unsigned char*>(country);
    const unsigned char* root = Root();
    Stat reason = kStatCount;
    if (root == nullptr || Load<const void*>(root, o.loader) != nullptr || game::keepVanilla()) {
        reason = NativeLoading;
        if (root != nullptr && Load<const void*>(root, o.loader) != nullptr) Renew();
    } else if (g_mutating != 0) {
        reason = NativeMutating;
    }
    if (reason != kStatCount) {
        inc(reason);
        return;
    }
    Call& call = t_callStore;
    call = Call{};
    call.s = s;
    call.root = root;
    try {
        call.sTag = Load<std::uint64_t>(s, o.tag);
        call.sIndex = ki::TagIndex(call.sTag);
        call.today = Load<std::int32_t>(root, o.today);
        call.start = Load<std::int32_t>(root, o.start);
        const void* league = Load<const void*>(s, o.league);
        if (league != nullptr) {
            // The body's league test calls this slot of S's league for every pair.
            using Slot = bool (*)(const void*);
            const Slot* vtable = *static_cast<const Slot* const*>(league);
            call.leagueActive = vtable[o.leagueSlot / sizeof(void*)](league);
            const auto target = Load<std::uint64_t>(s, o.coalitionTarget);
            call.coalitionTarget = ki::TagIndex(target);
            if (ki::TagSet(target)) {
                const unsigned char* t = CountryAt(call.coalitionTarget);
                call.coalition = t == nullptr || Load<std::int32_t>(t, kCoalitionSize) > 0;
            }
            call.body = true;
        }
        Stat why = kStatCount;
        if (Load<const void*>(s, o.primaryCulture) == nullptr || Load<const void*>(s, o.capital) == nullptr) {
            why = NativeMissing;
        } else if (call.sIndex <= 0) {
            why = NativeZero;
        } else if (HoldsGrant(s, call.sIndex, &call.grants)) {
            why = NativeGrant;
        } else if (!EnsureIndex(root)) {
            why = NativeIndex;
        } else {
            call.bits = true;
        }
        if (why != kStatCount) inc(why);
    } catch (...) {
        call.bits = call.body = false;
        inc(NativeAlloc);
    }
    if (call.bits) inc(CallsIndex);
    if (call.body) inc(CallsBody);
    if (call.bits || call.body) {
        t_call = &call;
        inc(Ours);
    }
}

void RefreshAfter(void*) {
    if (--t_depth != 0) return;
    if (Call* c = t_call) {
        FinishPending(*c);
        t_call = nullptr;
        add(TicksIndexed, measure::now() - t_t0);
    } else {
        add(TicksNative, measure::now() - t_t0);
    }
}

void CultureDetour(void* province, const void* culture, bool a, bool b) {
    inc(CultureCalls);
    InterlockedIncrement(&g_mutating);
    g_setCulture(province, culture, a, b);
    InterlockedExchange(&g_cultureDirty, 1);
    InterlockedDecrement(&g_mutating);
}

void OwnerDetour(void* province, const void* params) {
    inc(OwnerCalls);
    InterlockedIncrement(&g_mutating);
    g_setOwner(province, params);
    InterlockedExchange(&g_cultureDirty, 1);  // the tallies count owned provinces
    InterlockedDecrement(&g_mutating);
}

void TagsDetour(void* state, void* first, void* second) {
    inc(TagCalls);
    InterlockedIncrement(&g_mutating);
    g_changeTags(state, first, second);
    InterlockedExchange(&g_cultureDirty, 1);
    InterlockedDecrement(&g_mutating);
}

// The game data setup (after every load and for a new game): its refreshes are the game's, the index is rebuilt after.
void InitDetour(void* idler) {
    inc(InitCalls);
    Renew();
    InterlockedIncrement(&g_mutating);
    g_initGame(idler);
    Renew();
    InterlockedDecrement(&g_mutating);
}

// --- a line per game month -------------------------------------------------------------------------------------------

int32_t g_lastMonth = -1;
LONG64 g_prev[kStatCount] = {};
void OnDayEnd(int64_t) {
    const game::Ymd y = game::toYmd(game::currentDate());
    const int32_t m = y.year * 12 + y.month;
    if (m == g_lastMonth) return;
    const bool first = g_lastMonth < 0;
    g_lastMonth = m;
    LONG64 v[kStatCount];
    for (int i = 0; i < kStatCount; ++i) {
        const LONG64 s = g_stat[i];
        v[i] = s - g_prev[i];
        g_prev[i] = s;
    }
    if (first) return;
    const double ms = measure::msPerTick();
    const LONG64 outer = v[Calls] - v[NativeNested];
    const LONG64 indexed = v[Ours];
    logf("knowledge_index %04d-%02d: refreshes %lld (ours %lld, %.3f ms each; the game's %lld, %.3f ms each) | to the "
         "game: loading %lld, changing %lld, nested %lld, grant %lld, no capital/culture %lld, index %lld, lists %lld, "
         "failed %lld | pairs %lld (from the index %lld, walked %lld), in the loop site %lld, filtered %lld, handed "
         "back %lld, opinion calls %lld | bodies skipped %lld | index rebuilds %lld (sessions %lld) %.2f ms",
         y.year, y.month, outer, indexed, indexed ? v[TicksIndexed] * ms / indexed : 0.0, outer - indexed,
         outer - indexed ? v[TicksNative] * ms / (outer - indexed) : 0.0, v[NativeLoading], v[NativeMutating],
         v[NativeNested], v[NativeGrant], v[NativeMissing], v[NativeIndex], v[NativeLists], v[NativeAlloc], v[Pairs],
         v[PairsHit], v[PairsMiss], v[LoopPairs], v[LoopFiltered], v[LoopHanded], v[LoopOpinion], v[BodySkipped],
         v[RebuildDays], v[RebuildSessions], v[TicksBuild] * ms);
    if (g_verify)
        logf("knowledge_index verify %04d-%02d: pairs checked %lld, bits differ: culture %lld, core %lld, claim %lld, "
             "colony %lld | trivial bodies checked %lld, changed something %lld | differences in all: %lld",
             y.year, y.month, v[Checked], v[DiffCulture], v[DiffCore], v[DiffClaim], v[DiffColony], v[BodyChecks],
             v[BodyDiffs],
             g_stat[DiffCulture] + g_stat[DiffCore] + g_stat[DiffClaim] + g_stat[DiffColony] + g_stat[BodyDiffs]);
}

} // namespace

bool installKnowledgeIndex(bool verify, bool report) {
    const uint64_t need[] = {addr::Country_RefreshKnowledge, addr::Country_UpdateOpinionCachePair,
                             addr::Country_CalculateIsFriend, addr::Country_GetTopOverlord, addr::Province_IsOverseas,
                             addr::Province_IsAdjacentToEmpireProvince, addr::Papacy_AccessInstanceData,
                             addr::Province_SetCulture, addr::Province_SetOwner, addr::GameState_ChangeTags,
                             addr::InGameIdler_InitGameData, addr::RK_LoopHead, addr::RK_Pair, addr::RK_Walk,
                             addr::RK_WalkEnd, addr::RK_PairsDone, addr::RebelIndex, addr::PirateIndex,
                             addr::NativesIndex, addr::Map_pInstance, addr::CountryDataBase_pInstance,
                             addr::CurrentGameState_pInstance};
    for (uint64_t a : need)
        if (!a) {
            logf("knowledge_index: this build has not got its addresses (GOG only), the patch stays off");
            return true;
        }
    g_verify = verify;
    g_report = report || verify;
    g_index = new Index();
    const auto P = [](uint64_t a) { return game::rva(a); };
    g_rebelIndex = static_cast<const int*>(P(addr::RebelIndex));
    g_pirateIndex = static_cast<const int*>(P(addr::PirateIndex));
    g_nativesIndex = static_cast<const int*>(P(addr::NativesIndex));
    g_root = static_cast<const unsigned char* const*>(P(addr::CurrentGameState_pInstance));
    g_countryDb = static_cast<const unsigned char* const*>(P(addr::CountryDataBase_pInstance));
    g_map = static_cast<const unsigned char* const*>(P(addr::Map_pInstance));
    g_friend = reinterpret_cast<FriendFn>(P(addr::Country_CalculateIsFriend));
    g_opinion = reinterpret_cast<OpinionFn>(P(addr::Country_UpdateOpinionCachePair));
    g_topOverlord = reinterpret_cast<TopOverlordFn>(P(addr::Country_GetTopOverlord));
    g_overseas = reinterpret_cast<OverseasFn>(P(addr::Province_IsOverseas));
    g_adjacent = reinterpret_cast<AdjacentFn>(P(addr::Province_IsAdjacentToEmpireProvince));
    g_papacyData = reinterpret_cast<PapacyDataFn>(P(addr::Papacy_AccessInstanceData));
    g_walkStart = reinterpret_cast<std::uintptr_t>(P(addr::RK_Walk));
    g_walkEnd = reinterpret_cast<std::uintptr_t>(P(addr::RK_WalkEnd));
    g_pairsDone = reinterpret_cast<std::uintptr_t>(P(addr::RK_PairsDone));

    bool ok = hook(addr::Province_SetCulture, &CultureDetour, &g_setCulture, "CProvince::SetCulture");
    ok &= hook(addr::Province_SetOwner, &OwnerDetour, &g_setOwner, "CProvince::SetOwner");
    ok &= hook(addr::GameState_ChangeTags, &TagsDetour, &g_changeTags, "CGameState::ChangeTags");
    ok &= hook(addr::InGameIdler_InitGameData, &InitDetour, &g_initGame, "CInGameIdler::InitGameData");
    // The sites (A: docs/tick.md «knowledge_index»): whole instructions, position independent, nothing jumps inside.
    static constexpr uint8_t kLoop[8] = {0x4C, 0x8B, 0x26, 0x4C, 0x89, 0x64, 0x24, 0x40};   // mov r12,[rsi]; mov [rsp+40],r12
    static constexpr uint8_t kPair[5] = {0x41, 0xF6, 0x45, 0x46, 0x02};                     // test byte [r13+46], 2
    static constexpr uint8_t kWalk[5] = {0x45, 0x32, 0xFF, 0x32, 0xC9};                     // xor r15b,r15b; xor cl,cl
    if (ok) ok &= midHook(addr::RK_Walk, 5, kWalk, &AtWalk, "RefreshKnowledge: the walk");
    if (ok) ok &= midHook(addr::RK_Pair, 5, kPair, &AtPair, "RefreshKnowledge: a pair's body");
    if (ok) ok &= midHook(addr::RK_LoopHead, 8, kLoop, &AtLoop, "RefreshKnowledge: the loop's head");
    if (ok) ok &= country::onRefreshKnowledge(&RefreshBefore, &RefreshAfter);
    if (g_report) tick::onDayEnd(&OnDayEnd);
    logf("knowledge_index: %s", ok ? (verify ? "checking: the game runs everything, differences are counted"
                                            : "the walk and the empty pair bodies from the index")
                                   : "FAILED to install");
    return ok;
}

} // namespace perf::patches
