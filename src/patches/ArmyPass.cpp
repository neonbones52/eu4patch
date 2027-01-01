// work_spread, army_pass_parallel (a departure from the game; docs/PATCHES.md; the idea of a pass after
// the movement from EU4EX, the code is ours). In the daily loop over countries CArmy::DailyUpdate works out each army's
// attrition level and, for an army the AI's threat map does not know yet or on its day of 30, its entries in that map. Both
// are left out there and done for all armies at once right after the loop, on parfor_pool's threads.
//
// Why it may be done this way (A unless marked; docs/PATCHES.md):
//  - nothing in CArmy::DailyUpdate after the two depends on them; the AI reads the map later in the day (DailyUpdateAI);
//  - CArmy::GetAttritionLevel 0x1401A50B0 writes nothing but its result; the caller puts it into the army (+0x138);
//  - CAIThreatEvaluation::UpdateArmy 0x140195E40 changes the army's own node of the version table (version, date) and
//    appends entries to the provinces' vectors at one place, 0x1401967AE; its search buffers are its own and it does not
//    read the map. In the pass that place puts the entry into the army's own list instead.
//  - The table's insertions (armies it does not know) are made one by one before the search, so the search only finds.
//  - The lists go into the map one by one, in the armies' order: the readers add floats in the order of the entries (B).
// Old entries are not removed by UpdateArmy: they stop counting once the army's version has grown.
//
// The sites (A). 0x1401A2E84, before the attrition: go on at the epilogue 0x1401A2FA4; r14 is restored from [rsp+0x30], as
// the part left out does, rbx by the epilogue. 0x14075B28A, in CGameState::DailyUpdate after the loop over countries: the
// pass; nothing of the registers is used after it but r13. 0x1401967AE: ebx = the province, [rsp+0x40] = the entry; go on
// at 0x1401967CC, which reads neither rcx nor rdx.
//
// The armies are gathered anew for the pass, from the active countries' unit lists: a unit seen in the loop may be gone by
// its end. The updates of an army that has just moved (CUnit::SetLocation) stay in the loop.
//
// tick_verify: both are worked out again one by one and compared: the attrition, and the entries of each army of the day
// (with its version taken back by one). report: a line per month.
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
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
using game::field;
using game::rva;

constexpr uint32_t kUnits = 0xD18;                          // CCountry: the first node {unit, -, next +0x10}
constexpr uint32_t kDailyUpdateSlot = 0xD0;                 // CUnit's vtable: DailyUpdate
constexpr uint32_t kArmyId = 0x20, kArmyIdNumber = 0x24;    // CID; its number
constexpr uint32_t kLocation = 0xE8, kAttrition = 0x138;    // CProvince*; CFixedPoint
constexpr uint32_t kSlotR14 = 0x30;                         // CArmy::DailyUpdate's frame
constexpr uint32_t kSlotEntry = 0x40;                       // UpdateArmy's frame
// CAIThreatEvaluation: a vector of vectors of entries by province id; the version table; whether it is in use
constexpr uint32_t kMap = 0, kVersions = 0x30, kReady = 0x74;
constexpr uint32_t kNodeVersion = 0x18;                     // uint8
constexpr uint32_t kIdlerAISlot = 0x80, kAIOn1 = 0x54, kAIOn2 = 0x55;   // as CArmy::DailyUpdate asks

// NAiThreat::SThreatEntry. The game fills 13 bytes and copies all 16: the last three are whatever was on its stack (A:
// 0x1401968BD..0x1401968DD), so they are left out of the comparison.
struct Entry {
    uint16_t day;
    uint8_t steps, version;
    uint32_t id[2];
    uint8_t blocked, junk[3];
    bool operator==(const Entry& o) const {
        return day == o.day && steps == o.steps && version == o.version && id[0] == o.id[0] && id[1] == o.id[1] &&
               blocked == o.blocked;
    }
};
static_assert(sizeof(Entry) == 16);
struct Put {
    int32_t province;
    Entry entry;
    bool operator==(const Put&) const = default;
};
struct EntryVector {
    Entry *first, *last, *end;
};
static_assert(sizeof(EntryVector) == 24);

using AttritionFn = int32_t* (*)(void* army, int32_t* out, void*, void*, void* province, int32_t);
using UpdateFn = void (*)(void* threat, void* army);
struct Emplaced {
    uint8_t* node;
    bool added;
};
using EmplaceFn = Emplaced* (*)(void* table, Emplaced* out, const void* id);
using GrowFn = void* (*)(EntryVector* v, Entry* at, const Entry* entry);
using DateFn = int32_t (*)(const void* date);

bool g_on = false, g_verify = false;

// The daily tick's thread only.
int32_t g_date = -1;
bool g_pending = false;   // today's pass is still to come: the loop leaves the two out
int g_skipped = 0;

void newDay() {
    const int32_t date = game::currentDate();
    if (date == g_date) return;
    g_date = date;
    g_pending = !game::keepVanilla();
    g_skipped = 0;
}

// 0x1401A2E84 (mov dword ptr [rsp+0x28], -1), in CArmy::DailyUpdate.
void atArmy(MidContext* ctx) {
    if (!tick::inDay()) return;
    newDay();
    if (!g_pending) return;
    ++g_skipped;
    ctx->r14 = *reinterpret_cast<const uint64_t*>(ctx->rsp + kSlotR14);
    ctx->rip = reinterpret_cast<uint64_t>(rva(addr::ADU_Epilogue));
}

// 0x1401967AE (mov rdx, [rcx+8]; cmp rdx, [rcx+0x10]), in UpdateArmy, on any thread.
thread_local std::vector<Put>* t_out = nullptr;   // the army's list, in the pass
void atEntry(MidContext* ctx) {
    if (!t_out) return;
    Put p;
    p.province = static_cast<int32_t>(ctx->rbx);
    std::memcpy(&p.entry, reinterpret_cast<const void*>(ctx->rsp + kSlotEntry), sizeof(Entry));
    t_out->push_back(p);
    ctx->rip = reinterpret_cast<uint64_t>(rva(addr::TE_EntryDone));
}

// --- the pass --------------------------------------------------------------------------------------------------------

struct Due {
    void* army;
    uint8_t* node;   // of the version table; it stays where it is
};
std::vector<void*> g_armies;
std::vector<Due> g_due;
std::vector<std::vector<Put>> g_lists;   // by place in g_due; kept from day to day

struct Totals {
    int days = 0, armies = 0, due = 0, added = 0, entries = 0, unlike = 0, checked = 0, checkedDue = 0, differ = 0, differDue = 0;
    int unlikeBy = 0;
    int64_t gather = 0, attrition = 0, attritionBusy = 0, threat = 0, threatBusy = 0, merge = 0;
};
Totals g_t;
int g_logged = 0, g_loggedDue = 0, g_differAll = 0, g_differDueAll = 0;

void gather() {
    g_armies.clear();
    const void* daily = rva(addr::ADU_Attrition - addr::kArmyDailyUpdateToAttrition);   // CArmy::DailyUpdate
    void* gs = game::gameState();
    void* const* countries = field<void**>(gs, addr::GS_ActiveCountries_pData);
    const int n = field<int32_t>(gs, addr::GS_ActiveCountries_nSize);
    for (int i = 0; i < n; ++i)
        for (void** node = field<void**>(countries[i], kUnits); node; node = static_cast<void**>(node[2])) {
            void* unit = node[0];
            if (*reinterpret_cast<void* const*>(field<uint8_t*>(unit, 0) + kDailyUpdateSlot) != daily) continue;   // a navy
            if (field<void*>(unit, kLocation)) g_armies.push_back(unit);
        }
}

int32_t attritionOf(void* army) {
    int32_t out = 0;
    return *reinterpret_cast<AttritionFn>(rva(addr::Army_GetAttritionLevel))(army, &out, nullptr, nullptr, nullptr, -1);
}

void attrition() {
    constexpr int32_t kChunk = 16;   // an army takes well under a microsecond
    const auto n = static_cast<int32_t>(g_armies.size());
    g_t.attritionBusy += poolRun((n + kChunk - 1) / kChunk, [](void*, int32_t c) {
        const size_t from = static_cast<size_t>(c) * kChunk, to = (std::min)(from + kChunk, g_armies.size());
        for (size_t i = from; i < to; ++i) field<int32_t>(g_armies[i], kAttrition) = attritionOf(g_armies[i]);
    }, nullptr);
}

bool aiOn() {
    void* idler = field<void*>(game::gameState(), addr::GS_pGraphicsOwner);
    if (!idler) return false;
    void* ai = (*reinterpret_cast<void* (**)(void*)>(field<uint8_t*>(idler, 0) + kIdlerAISlot))(idler);
    return field<uint8_t>(ai, kAIOn1) || field<uint8_t>(ai, kAIOn2);
}

void* threatMap() { return rva(addr::TE_Instance); }

// The armies of the day, as CArmy::DailyUpdate picks them.
void pickDue() {
    g_due.clear();
    if (!aiOn() || !field<uint8_t>(threatMap(), kReady)) return;
    const void* date = &field<int32_t>(game::gameState(), addr::GS_CurrentDate);
    const int32_t day = reinterpret_cast<DateFn>(rva(addr::Date_GetYear))(date) * 365 +
                        reinterpret_cast<DateFn>(rva(addr::Date_GetDayOfYear))(date);
    const auto today = static_cast<uint32_t>(day % 30);
    const auto emplace = reinterpret_cast<EmplaceFn>(rva(addr::TE_VersionEmplace));
    for (void* army : g_armies) {
        Emplaced e{};
        emplace(static_cast<uint8_t*>(threatMap()) + kVersions, &e, &field<uint64_t>(army, kArmyId));
        if (e.added) ++g_t.added;
        if (e.added || field<uint32_t>(army, kArmyIdNumber) % 30 == today) g_due.push_back({army, e.node});
    }
}

void search(size_t i, std::vector<Put>& out) {
    out.clear();
    t_out = &out;
    reinterpret_cast<UpdateFn>(rva(addr::TE_UpdateArmy))(threatMap(), g_due[i].army);
    t_out = nullptr;
}

void merge(const std::vector<Put>& list) {
    auto* map = field<EntryVector*>(threatMap(), kMap);
    for (const Put& p : list) {
        EntryVector& v = map[p.province];
        if (v.last != v.end) *v.last++ = p.entry;
        else reinterpret_cast<GrowFn>(rva(addr::TE_EntryGrow))(&v, v.last, &p.entry);   // push_back's slow way
    }
}

void verifyAttrition() {
    for (void* army : g_armies) {
        ++g_t.checked;
        const int32_t ours = field<int32_t>(army, kAttrition), alone = attritionOf(army);
        if (ours == alone) continue;
        ++g_t.differ;
        ++g_differAll;
        if (g_logged++ < 8)
            logf("army_pass_parallel: army %u DIFFERS: attrition %d, alone %d", field<uint32_t>(army, kArmyIdNumber), ours, alone);
    }
}

void verifyThreat() {
    static std::vector<Put> alone;
    for (size_t i = 0; i < g_due.size(); ++i) {
        ++g_t.checkedDue;
        --g_due[i].node[kNodeVersion];
        search(i, alone);
        if (alone == g_lists[i]) continue;
        ++g_t.differDue;
        ++g_differDueAll;
        if (g_loggedDue++ >= 8) continue;
        const std::vector<Put>& ours = g_lists[i];
        size_t k = 0;
        while (k < alone.size() && k < ours.size() && alone[k] == ours[k]) ++k;
        const Put a = k < ours.size() ? ours[k] : Put{}, b = k < alone.size() ? alone[k] : Put{};
        logf("army_pass_parallel: army %u DIFFERS: %zu threat entries, alone %zu; the first other one is %zu: province %d day %u "
             "steps %u version %u blocked %u, alone province %d day %u steps %u version %u blocked %u",
             field<uint32_t>(g_due[i].army, kArmyIdNumber), ours.size(), alone.size(), k, a.province, a.entry.day,
             a.entry.steps, a.entry.version, a.entry.blocked, b.province, b.entry.day, b.entry.steps, b.entry.version,
             b.entry.blocked);
    }
}

// 0x14075B28A (xor edx, edx; mov r9d, 0xF8E), in CGameState::DailyUpdate.
void atCountriesDone(MidContext*) {
    if (!tick::inDay()) return;
    newDay();
    if (!g_pending) return;
    g_pending = false;   // an army updated later today is the game's

    const int64_t t0 = measure::now();
    gather();
    const int64_t t1 = measure::now();
    attrition();
    const int64_t t2 = measure::now();
    if (g_verify) verifyAttrition();
    const int64_t t3 = measure::now();
    pickDue();
    if (g_lists.size() < g_due.size()) g_lists.resize(g_due.size());
    g_t.threatBusy += poolRun(static_cast<int32_t>(g_due.size()), [](void*, int32_t i) {
        search(static_cast<size_t>(i), g_lists[static_cast<size_t>(i)]);
    }, nullptr);
    const int64_t t4 = measure::now();
    if (g_verify) verifyThreat();
    const int64_t t5 = measure::now();
    for (size_t i = 0; i < g_due.size(); ++i) {
        merge(g_lists[i]);
        g_t.entries += static_cast<int>(g_lists[i].size());
    }
    g_t.gather += t1 - t0;
    g_t.attrition += t2 - t1;
    g_t.threat += t4 - t3;
    g_t.merge += measure::now() - t5;
    g_t.armies += static_cast<int>(g_armies.size());
    g_t.due += static_cast<int>(g_due.size());
    if (const int by = std::abs(g_skipped - static_cast<int>(g_armies.size()))) {
        ++g_t.unlike;
        g_t.unlikeBy = (std::max)(g_t.unlikeBy, by);
    }
    ++g_t.days;
}

// --- report ----------------------------------------------------------------------------------------------------------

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
    const double k = measure::msPerTick() / t.days, d = t.days;
    logf("army_pass_parallel %04d-%02d: a day %.0f armies, threat of %.1f (%.1f new, %.0f entries) | ms a day: gathering %.3f, "
         "attrition %.3f (%.3f of work), threat %.3f (%.3f of work), into the map %.3f | days when the loop left out another "
         "number of armies: %d of %d, by %d at most",
         y.year, y.month, t.armies / d, t.due / d, t.added / d, t.entries / d, t.gather * k, t.attrition * k,
         t.attritionBusy * k, t.threat * k, t.threatBusy * k, t.merge * k, t.unlike, t.days, t.unlikeBy);
    if (g_verify)
        logf("army_pass_parallel verify %04d-%02d: worked out again alone: attrition of %d armies, %d differ (%d in all); "
             "threat of %d, %d differ (%d in all)",
             y.year, y.month, t.checked, t.differ, g_differAll, t.checkedDue, t.differDue, g_differDueAll);
}

} // namespace

bool installArmyPass(bool verify, bool report) {
    if (!addr::ADU_Attrition || !addr::ADU_Epilogue || !addr::DU_CountriesDone || !addr::TE_Entry || !addr::TE_EntryDone ||
        !addr::Army_GetAttritionLevel || !addr::TE_UpdateArmy || !addr::TE_VersionEmplace ||
        !addr::TE_EntryGrow || !addr::TE_Instance || !addr::Date_GetYear || !addr::Date_GetDayOfYear) {
        logf("army_pass_parallel: this build has not got its addresses, the armies go one by one");
        return true;
    }
    g_verify = verify;
    static const uint8_t kAttritionSite[8] = {0xC7, 0x44, 0x24, 0x28, 0xFF, 0xFF, 0xFF, 0xFF};
    static const uint8_t kDoneSite[8] = {0x33, 0xD2, 0x41, 0xB9, 0x8E, 0x0F, 0x00, 0x00};
    static const uint8_t kEntrySite[8] = {0x48, 0x8B, 0x51, 0x08, 0x48, 0x3B, 0x51, 0x10};
    // The one that leaves the two out goes last: without the others it must not be in.
    g_on = midHook(addr::TE_Entry, 8, kEntrySite, &atEntry, "CAIThreatEvaluation::UpdateArmy: an entry") &&
           midHook(addr::DU_CountriesDone, 8, kDoneSite, &atCountriesDone, "CGameState::DailyUpdate: after the countries") &&
           midHook(addr::ADU_Attrition, 8, kAttritionSite, &atArmy, "CArmy::DailyUpdate: the attrition");
    if (g_on && (report || verify)) tick::onDayEnd(&onDayEnd);
    return g_on;
}

} // namespace perf::patches
