// work_spread, province_modifiers_parallel (a departure from the game; docs/PATCHES.md). A part of
// monthly_spread: the day's provinces go through CProvince::MonthlyUpdateSerial in three steps instead of one after
// another. (1) One by one, the function up to its call of CalculateModifier: monthly devastation, gold depletion,
// looting, the autonomy limits. (2) CProvince::CalculateModifier of all of them, on parfor_pool's threads. (3) One by
// one, the rest: discoveries, forts, colonies, blockades, institutions, rebels. The game's own code runs in each step,
// each province once.
//
// Why (2) may run in parallel (A: CalculateModifier 0x1409F84E0, the 36 steps of the table 0x141CB8EF0 that
// CProvinceModifiers::Calculate goes through, and what they call): it writes the province's own CProvinceModifiers
// (+0x988) and its cached nationalism date (+0x2E04..+0x2E0D); shared sub-modifiers are counted with interlocked
// operations; there is no random draw. Of other provinces it reads the owner, controller, cores and institutions, which
// it does not write. CRandom::_bForbiddenZone is touched only while the game's random log is on (a debugging aid).
// The one exception is step 12, CalcGreatProjectModifiers: for every great project of the province, its area or region it
// calls CGreatProject::UpdateCachedData (0x1407D02F0), which clears and refills the project's own modifiers - an object
// many provinces share. So the projects the day's provinces can use are brought up to date one by one between (1) and
// (2), and the call does nothing during (2).
//
// The function is cut at two sites (A). 0x1409F25BC, the first instruction after its prologue: in step 3 execution goes
// on at 0x1409F28B9 with the registers and the stack slot the first part leaves for the rest: r13 the province, r15 0,
// r14 100000, rsi and [rsp+0x60] the game state, rdi the owner (nothing else is read there before it is written).
// 0x1409F28B1, `mov rcx, r13; call CalculateModifier`: step 1 leaves the function here, any other caller gets the call.
//
// tick_verify: after (2) each province's modifiers are worked out again alone, and the two results compared (also the
// difference of ProvinceRebuild.cpp's own check: it runs inside (2), on the pool's threads). report: a line per month.
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <string>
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

// MonthlyUpdateSerial's epilogue with a return: its own ends in a jump to SHostileCoreCreationCost::Update.
//   add rsp, 0x1A8; pop r15, r14, r13, r12, rdi, rsi, rbx, rbp; ret
#pragma section(".leave", read, execute)
__declspec(allocate(".leave")) extern const uint8_t kLeave[] = {0x48, 0x81, 0xC4, 0xA8, 0x01, 0x00, 0x00, 0x41, 0x5F, 0x41,
                                                                0x5E, 0x41, 0x5D, 0x41, 0x5C, 0x5F, 0x5E, 0x5B, 0x5D, 0xC3};
constexpr uint32_t kSlotGameState = 0x60;   // [rsp+0x60] of the function's frame

using ProvinceFn = void (*)(void*);
bool g_on = false, g_verify = false;

// The daily tick's thread only.
enum class Step { Whole, Before, After };
Step g_step = Step::Whole;
void* g_province = nullptr;   // the one going through g_step

void* owner(void* province) {
    const auto* db = *static_cast<uint8_t* const*>(rva(addr::CountryDataBase_pInstance));
    const auto index = static_cast<int16_t>(field<uint64_t>(province, addr::P_Owner) >> 32);
    return (*reinterpret_cast<void** const*>(db + addr::CDB_pCountries))[index];
}

// 0x1409F25BC (mov r13, rcx; mov rax, [rcx+0x28]): rcx = the province.
void atStart(MidContext* ctx) {
    void* province = reinterpret_cast<void*>(ctx->rcx);
    if (g_step != Step::After || province != g_province) return;
    const auto gs = reinterpret_cast<uint64_t>(game::gameState());
    ctx->r13 = ctx->rcx;
    ctx->r15 = 0;
    ctx->r14 = 100000;
    ctx->rsi = gs;
    *reinterpret_cast<uint64_t*>(ctx->rsp + kSlotGameState) = gs;
    ctx->rdi = reinterpret_cast<uint64_t>(owner(province));
    ctx->rip = reinterpret_cast<uint64_t>(rva(addr::MPS_AfterModifiers));
}

// 0x1409F28B1 (mov rcx, r13; call CalculateModifier): the copied call is relative, so execution never returns to it.
void atModifiers(MidContext* ctx) {
    void* province = reinterpret_cast<void*>(ctx->r13);
    if (g_step == Step::Before && province == g_province) {
        ctx->rip = reinterpret_cast<uint64_t>(&kLeave[0]);
        return;
    }
    reinterpret_cast<ProvinceFn>(rva(addr::Province_CalculateModifier))(province);
    ctx->rip = reinterpret_cast<uint64_t>(rva(addr::MPS_AfterModifiers));
}

void runStep(Step step, const std::vector<void*>& provinces, ProvinceFn serial) {
    g_step = step;
    for (void* p : provinces) {
        g_province = p;
        serial(p);
    }
    g_step = Step::Whole;
    g_province = nullptr;
}

// --- great projects --------------------------------------------------------------------------------------------------

std::atomic<bool> g_inParallel{false};
void (*g_updateProject)(void*) = nullptr;
void hkUpdateProject(void* project) {
    if (g_inParallel.load(std::memory_order_relaxed)) return;   // done before the pass
    g_updateProject(project);
}

void* region(void* province) {
    void* area = field<void*>(field<void*>(province, addr::P_Template), addr::Template_pArea);
    return area ? field<void*>(area, addr::Area_pRegion) : nullptr;
}

struct Place {
    void* region;
    int16_t owner;
    bool operator==(const Place&) const = default;
};
Place placeOf(void* province) {
    return {region(province), static_cast<int16_t>(field<uint64_t>(province, addr::P_Owner) >> 32)};
}

// A province uses the projects of its own, of its area and of its region, the last two under the same owner: all of
// them stand in its region under its owner.
std::vector<Place> g_places;
int updateProjects(const std::vector<void*>& provinces) {
    g_places.clear();
    for (void* p : provinces) g_places.push_back(placeOf(p));
    void* gs = game::gameState();
    void* manager = field<void*>(gs, addr::GS_pGreatProjects);
    auto* all = field<uint8_t*>(gs, addr::GS_pProvinces);
    auto* project = field<uint8_t*>(manager, addr::GPM_pProjects);
    int n = 0;
    for (int i = 0, count = field<int32_t>(manager, addr::GPM_nProjects); i < count; ++i, project += addr::kGreatProjectSize) {
        const int32_t id = field<int32_t>(project, addr::GP_ProvinceId);
        if (id == 0) continue;   // CGreatProject::ExistsInGame
        const Place at = placeOf(all + static_cast<int64_t>(id) * addr::kProvinceSize);
        if (std::find(g_places.begin(), g_places.end(), at) == g_places.end()) continue;
        g_updateProject(project);
        ++n;
    }
    return n;
}

// --- report ----------------------------------------------------------------------------------------------------------

struct Totals {
    int days = 0, provinces = 0, projects = 0, checked = 0, differ = 0;
    int64_t before = 0, project = 0, modifiers = 0, busy = 0, after = 0;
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
    logf("province_modifiers_parallel %04d-%02d: %d provinces in %d days: before the modifiers %.1f ms, great projects %.1f ms "
         "(%d updates), modifiers %.1f ms (%.1f ms of work on all threads), after them %.1f ms",
         y.year, y.month, t.provinces, t.days, t.before * k, t.project * k, t.projects, t.modifiers * k, t.busy * k,
         t.after * k);
    if (g_verify)
        logf("province_modifiers_parallel verify %04d-%02d: %d provinces worked out again alone, %d differ (%d in all)", y.year,
             y.month, t.checked, t.differ, g_differAll);
}

void verify(const std::vector<void*>& provinces) {
    std::string what;
    for (void* p : provinces) {
        ++g_t.checked;
        if (provinceModifiersSameAlone(p, what)) continue;
        ++g_t.differ;
        ++g_differAll;
        if (g_logged++ < 16)
            logf("province_modifiers_parallel: province %d DIFFERS: %s", field<int32_t>(p, addr::P_Id), what.c_str());
    }
}

} // namespace

bool provincesMonthlyInSteps(const std::vector<void*>& provinces, void (*serial)(void*)) {
    if (!g_on || provinces.size() < 2) return false;
    const int64_t t0 = measure::now();
    runStep(Step::Before, provinces, serial);
    const int64_t t1 = measure::now();
    g_t.projects += updateProjects(provinces);
    const int64_t t2 = measure::now();
    g_inParallel.store(true);
    g_t.busy += poolRun(static_cast<int32_t>(provinces.size()), [](void* context, int32_t i) {
        reinterpret_cast<ProvinceFn>(rva(addr::Province_CalculateModifier))(static_cast<void* const*>(context)[i]);
    }, const_cast<void**>(provinces.data()));
    g_inParallel.store(false);
    const int64_t t3 = measure::now();
    if (g_verify) verify(provinces);
    const int64_t t4 = measure::now();
    runStep(Step::After, provinces, serial);
    g_t.before += t1 - t0;
    g_t.project += t2 - t1;
    g_t.modifiers += t3 - t2;
    g_t.after += measure::now() - t4;
    g_t.provinces += static_cast<int>(provinces.size());
    ++g_t.days;
    return true;
}

bool installProvinceParallel(bool verify, bool report) {
    if (!addr::MPS_Start || !addr::MPS_Modifiers || !addr::MPS_AfterModifiers || !addr::GreatProject_UpdateCachedData ||
        !addr::Province_CalculateModifier || !addr::CountryDataBase_pInstance) {
        logf("province_modifiers_parallel: this build has not got its addresses, the provinces go one by one");
        return true;
    }
    g_verify = verify;
    static const uint8_t kStart[7] = {0x4C, 0x8B, 0xE9, 0x48, 0x8B, 0x41, 0x28};
    static const uint8_t kModifiers[3] = {0x49, 0x8B, 0xCD};
    const bool ok = hook(addr::GreatProject_UpdateCachedData, &hkUpdateProject, &g_updateProject,
                         "CGreatProject::UpdateCachedData") &&
                    midHook(addr::MPS_Start, 7, kStart, &atStart, "CProvince::MonthlyUpdateSerial: its start") &&
                    midHookCall(addr::MPS_Modifiers, kModifiers, addr::Province_CalculateModifier, &atModifiers,
                                "CProvince::MonthlyUpdateSerial: the modifiers");
    if (ok && (report || verify)) tick::onDayEnd(&onDayEnd);
    g_on = ok;
    return ok;
}

} // namespace perf::patches
