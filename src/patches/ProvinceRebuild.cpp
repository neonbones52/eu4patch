// modifiers_fast, province modifiers reset in place (the same contents as the game: docs/PATCHES.md).
//
// CProvince::CalculateModifier (A: 0x1409F84E0) builds a fresh CProvinceModifiers (9320 B) on its stack (constructor
// 0x14095B790: default members, no heap), move-assigns it to the province's +0x988 (0x1409F85B0) and destroys it
// (0x1409D48A0, nothing left to free), then CProvinceModifiers::Calculate fills the province's one again. The move frees
// what the province's members hold (strings, vectors: ~53 heap blocks a province a month) and Calculate's steps
// copy the static modifiers from the database into them again (~62 allocations).
//
// What the move does to each member (A: CModifier 0x14032A0E0, CStaticModifier 0x140329F00, CProvinceModifiers
// 0x1409F85B0), the fresh one's value in brackets:
//   CModifier: +8 int and the bytes +0x10..+0x12 (_bDense, _bReligious, _bSyncretic) [copied]; _Name +0x18 (string),
//     _Added +0x38 (vector<const CModifier*>), _OwnedSubModifiers +0xA8 (vector<shared_ptr<CModifier>>) [freed, the
//     fresh empty one taken]; _Elements +0x50 (CPdxHybridArray: data +0x58, count +0x64): count 0, then the fresh
//     one's 0 inline elements appended (the buffer stays).
//   CStaticModifier (a CGraphicalModifier): +0xC0 byte, +0x150..+0x152 bytes, +0x154 int [copied]; _Modifiers +0xC8
//     (vector<ModifierType>), _Pictures +0xE0 and _IconInfo +0xF8 (vector<CString>), _BasePicture +0x110,
//     _ExpireMessageType +0x130, _Tag +0x158 (strings) [freed, the empty one taken].
//   CProvinceModifiers: _State +0, the province +8 and +0xD0 (_Modifier's), _EstateModifier's _LocalizeName +0x198
//     (string), the tail +0x2440..+0x2463 (winter, monsoon, forts, local unrest, rebel suppression) [copied / taken].
// Here: the copied fields from a CProvinceModifiers the game's constructor built once; a string gets length 0 in its
// own buffer, a vector of pointers or ints size 0 in its own; a vector of CString or shared_ptr that is not empty goes
// through the game's own _Tidy (0x140094E90, 0x140094330), as in the move. The same contents, the buffers kept: the
// steps' copies then fit in them. During loading and in multiplayer (game::keepVanilla) the game's way.
//
// Site 0x1409F8539 (mov rdx, rdi; lea rcx, [rsp+0x20]: the constructor's call), rdi = the province: reset, go on at
// 0x1409F8561 (after the destructor's call: the Calculate test, nothing live but rdi). tick_verify: a hook on
// CalculateModifier runs it twice, our way and then the game's, and compares every member after each (capacities aside;
// the sub-modifiers a pass makes anew by contents, _Added's pointers to them by owner and index); the game's result
// stays. Differences: "province_rebuild ... DIFFERS" with the member and the field.
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "MidHook.h"
#include "Tick.h"
#include "patches/Patches.h"

namespace perf::patches {
namespace {

namespace addr = game::addr;

constexpr size_t kPm = 0x988, kPmSize = 9320;

enum Kind { KMod, KProvMod, KNamed, KStatic };
struct Member {
    uint32_t off;
    Kind kind;
    const char* name;
};
// CProvinceModifiers' members (eu4.pdb; the order of CProvinceModifiers::operator=)
const Member kMembers[] = {
    {0x0010, KProvMod, "_Modifier"},
    {0x00D8, KNamed, "_EstateModifier"},
    {0x01B8, KStatic, "_PopModifier"},
    {0x0330, KStatic, "_MerchantRepublicModifier"},
    {0x04A8, KStatic, "_LocalAutonomyModifier"},
    {0x0620, KStatic, "_OccupationModifier"},
    {0x0798, KStatic, "_DevastationModifier"},
    {0x0910, KStatic, "_NativesAgressiveModifier"},
    {0x0A88, KStatic, "_TaxModifier"},
    {0x0C00, KStatic, "_ProductionModifier"},
    {0x0D78, KStatic, "_ManpowerModifier"},
    {0x0EF0, KStatic, "_DevelopmentModifier"},
    {0x1068, KStatic, "_DevelopmentModifierScaled"},
    {0x11E0, KStatic, "_ToleranceModifier"},
    {0x1358, KStatic, "_PatriarchAuthorityModifier"},
    {0x14D0, KStatic, "_FriendlyRegimentsModifier"},
    {0x1648, KStatic, "_NativesModifier"},
    {0x17C0, KStatic, "_NationalismModifier"},
    {0x1938, KStatic, "_UnrestModifier"},
    {0x1AB0, KStatic, "_LocalAutonomyMultiplicativeModifier"},
    {0x1C28, KStatic, "_PatriarchModifier"},
    {0x1DA0, KStatic, "_PashaModifier"},
    {0x1F18, KStatic, "_TradeCompanyModifier"},
    {0x2090, KMod, "_RevolutionModifier"},
    {0x2150, KStatic, "_ExpandedInfrastructureModifier"},
    {0x22C8, KStatic, "_CentralizeStateModifier"},
};
constexpr int kMembersN = int(sizeof kMembers / sizeof kMembers[0]);
constexpr uint32_t kTail = 0x2440, kTailEnd = 0x2464;

template <class T>
T& ref(void* p, size_t off) {
    return *reinterpret_cast<T*>(static_cast<uint8_t*>(p) + off);
}
template <class T>
T at(const void* p, size_t off) {
    return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(p) + off);
}

// MSVC std::string: buffer or pointer +0, size +0x10, capacity +0x18 (> 15: on the heap)
const char* strData(const uint8_t* s) {
    return at<uint64_t>(s, 0x18) > 15 ? at<const char*>(s, 0) : reinterpret_cast<const char*>(s);
}
void strClear(uint8_t* s) {
    const_cast<char*>(strData(s))[0] = 0;
    ref<uint64_t>(s, 0x10) = 0;
}
// std::vector: first +0, last +8, end +0x10
bool vecEmpty(const uint8_t* v) { return at<const uint8_t*>(v, 0) == at<const uint8_t*>(v, 8); }
void vecClear(uint8_t* v) { ref<uint8_t*>(v, 8) = ref<uint8_t*>(v, 0); }   // trivial elements

using TidyFn = void (*)(void* vec);
TidyFn g_tidyStrings = nullptr, g_tidyShared = nullptr;
using CtorFn = void* (*)(void* self, void* province);

std::atomic<int64_t> g_resets{0}, g_gameWay{0}, g_tidied{0}, g_checked{0}, g_differ{0};
std::atomic<int> g_logged{0};

alignas(16) uint8_t g_tmpl[kPmSize];
std::once_flag g_tmplOnce;
bool g_tmplOk = false;

// the fresh one's strings, vectors and elements must be empty for the reset to equal the move
void buildTemplate(void* province) {
    reinterpret_cast<CtorFn>(game::rva(addr::ProvinceModifiers_Ctor))(g_tmpl, province);
    bool ok = true;
    auto strEmpty = [&](uint32_t off) { ok = ok && at<uint64_t>(g_tmpl, off + 0x10) == 0; };
    auto vEmpty = [&](uint32_t off) { ok = ok && vecEmpty(g_tmpl + off); };
    for (const Member& m : kMembers) {
        strEmpty(m.off + 0x18);
        vEmpty(m.off + 0x38);
        vEmpty(m.off + 0xA8);
        ok = ok && at<int32_t>(g_tmpl, m.off + 0x64) == 0;
        if (m.kind == KNamed) strEmpty(m.off + 0xC0);
        if (m.kind == KStatic) {
            for (uint32_t v : {0xC8u, 0xE0u, 0xF8u}) vEmpty(m.off + v);
            for (uint32_t s : {0x110u, 0x130u, 0x158u}) strEmpty(m.off + s);
        }
    }
    g_tmplOk = ok;
    logf("province_rebuild: %s", ok ? "the constructor's members are empty, reset in place on"
                                    : "the constructor left something not empty: the game's way stays");
}

void resetModifier(uint8_t* m, const uint8_t* t) {
    ref<int32_t>(m, 8) = at<int32_t>(t, 8);
    m[0x10] = t[0x10], m[0x11] = t[0x11], m[0x12] = t[0x12];
    strClear(m + 0x18);
    vecClear(m + 0x38);
    ref<int32_t>(m, 0x64) = 0;
    if (!vecEmpty(m + 0xA8)) g_tidyShared(m + 0xA8), g_tidied.fetch_add(1, std::memory_order_relaxed);
}

void reset(uint8_t* pm, void* province) {
    const uint8_t* t = g_tmpl;
    ref<int32_t>(pm, 0) = at<int32_t>(t, 0);
    ref<void*>(pm, 8) = province;
    for (const Member& mm : kMembers) {
        uint8_t* m = pm + mm.off;
        const uint8_t* s = t + mm.off;
        resetModifier(m, s);
        switch (mm.kind) {
        case KProvMod: ref<void*>(m, 0xC0) = province; break;
        case KNamed: strClear(m + 0xC0); break;
        case KStatic:
            m[0xC0] = s[0xC0];
            vecClear(m + 0xC8);
            for (uint32_t v : {0xE0u, 0xF8u})
                if (!vecEmpty(m + v)) g_tidyStrings(m + v), g_tidied.fetch_add(1, std::memory_order_relaxed);
            strClear(m + 0x110);
            strClear(m + 0x130);
            m[0x150] = s[0x150], m[0x151] = s[0x151], m[0x152] = s[0x152];
            ref<int32_t>(m, 0x154) = at<int32_t>(s, 0x154);
            strClear(m + 0x158);
            break;
        case KMod: break;
        }
    }
    ref<uint64_t>(pm, 0x2440) = at<uint64_t>(t, 0x2440);
    ref<uint64_t>(pm, 0x2448) = at<uint64_t>(t, 0x2448);
    pm[0x2450] = t[0x2450];
    for (uint32_t o : {0x2454u, 0x2458u, 0x245Cu, 0x2460u}) ref<int32_t>(pm, o) = at<int32_t>(t, o);
}

enum Force { FNone, FOurs, FGame };
thread_local Force t_force = FNone;
uintptr_t g_afterDtor = 0;

// 0x1409F8539: the constructor's call; rdi = the province
void atRebuild(MidContext* ctx) {
    if (t_force == FGame) return;
    if (t_force != FOurs && game::keepVanilla()) {
        g_gameWay.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    auto* province = reinterpret_cast<uint8_t*>(ctx->rdi);
    std::call_once(g_tmplOnce, buildTemplate, province);
    if (!g_tmplOk) return;
    reset(province + kPm, province);
    g_resets.fetch_add(1, std::memory_order_relaxed);
    ctx->rip = g_afterDtor;
}

// --- tick_verify ------------------------------------------------------------------------------------------------------

// A member's contents, field by field (marks name the field a difference starts in). _Added holds pointers: one into
// this CProvinceModifiers goes as its offset, one to a sub-modifier owned by a member (_OwnedSubModifiers, made anew by
// each pass) as that member and index, any other as the pointer; owned sub-modifiers go by their contents.
struct Out {
    std::string b;
    std::vector<std::pair<size_t, const char*>> marks;
    void field(const char* n) { marks.emplace_back(b.size(), n); }
    void put(const void* p, size_t n) { b.append(static_cast<const char*>(p), n); }
    template <class T>
    void val(T v) { put(&v, sizeof v); }
    void clear() { b.clear(), marks.clear(); }
    const char* fieldAt(size_t k) const {
        const char* n = "?";
        for (const auto& m : marks)
            if (m.first <= k) n = m.second;
        return n;
    }
};
void putStr(Out& o, const uint8_t* s) {
    const uint64_t n = at<uint64_t>(s, 0x10);
    o.val(n);
    o.put(strData(s), size_t(n));
}
void putVec(Out& o, const uint8_t* v) {
    const auto* a = at<const uint8_t*>(v, 0);
    const uint64_t n = uint64_t(at<const uint8_t*>(v, 8) - a);
    o.val(n);
    if (n) o.put(a, size_t(n));
}
void putStrings(Out& o, const uint8_t* v) {
    const auto* a = at<const uint8_t*>(v, 0);
    const auto* e = at<const uint8_t*>(v, 8);
    o.val(uint64_t(e - a) / 32);
    for (; a != e; a += 32) putStr(o, a);
}
void putElements(Out& o, const uint8_t* m) {
    const int32_t n = at<int32_t>(m, 0x64);
    o.val(n);
    if (n > 0) o.put(at<const uint8_t*>(m, 0x58), size_t(n) * 8);
}
void putCore(Out& o, const uint8_t* m) {   // a sub-modifier: +8, flags, name, elements, the counts of its lists
    o.put(m + 8, 4);
    o.put(m + 0x10, 3);
    putStr(o, m + 0x18);
    putElements(o, m);
    o.val(uint64_t(at<const uint8_t*>(m, 0x40) - at<const uint8_t*>(m, 0x38)));
    o.val(uint64_t(at<const uint8_t*>(m, 0xB0) - at<const uint8_t*>(m, 0xA8)));
}
struct Owned {
    const uint8_t* p;
    int32_t member, idx;
};
thread_local std::vector<Owned> t_owned;
void putAdded(Out& o, const uint8_t* v, const uint8_t* pm) {
    const auto* a = at<const uint8_t* const*>(v, 0);
    const auto* e = at<const uint8_t* const*>(v, 8);
    o.val(uint64_t(e - a));
    for (; a != e; ++a) {
        const uint8_t* q = *a;
        if (q >= pm && q < pm + kPmSize) {
            o.val(uint8_t(1)), o.val(uint64_t(q - pm));
            continue;
        }
        const Owned* w = nullptr;
        for (const Owned& x : t_owned)
            if (x.p == q) w = &x;
        if (w) o.val(uint8_t(2)), o.val(w->member), o.val(w->idx);
        else o.val(uint8_t(3)), o.val(q);
    }
}
void putOwned(Out& o, const uint8_t* v) {
    const auto* a = at<const uint8_t*>(v, 0);
    const auto* e = at<const uint8_t*>(v, 8);
    o.val(uint64_t(e - a) / 16);
    for (; a != e; a += 16) {
        const uint8_t* sub = at<const uint8_t*>(a, 0);
        o.val(uint8_t(sub != nullptr));
        if (sub) putCore(o, sub);
    }
}

struct Snap {
    Out part[kMembersN + 1];   // the members, then _State, the province and the tail
};
void take(Snap& s, const uint8_t* pm) {
    t_owned.clear();
    for (int i = 0; i < kMembersN; ++i) {
        const uint8_t* v = pm + kMembers[i].off + 0xA8;
        int32_t k = 0;
        for (const uint8_t* a = at<const uint8_t*>(v, 0); a != at<const uint8_t*>(v, 8); a += 16)
            t_owned.push_back({at<const uint8_t*>(a, 0), i, k++});
    }
    for (int i = 0; i < kMembersN; ++i) {
        Out& o = s.part[i];
        o.clear();
        const uint8_t* m = pm + kMembers[i].off;
        o.field("+8/flags"), o.put(m + 8, 4), o.put(m + 0x10, 3);
        o.field("_Name"), putStr(o, m + 0x18);
        o.field("_Added"), putAdded(o, m + 0x38, pm);
        o.field("_Elements"), putElements(o, m);
        o.field("_OwnedSubModifiers"), putOwned(o, m + 0xA8);
        switch (kMembers[i].kind) {
        case KProvMod: o.field("_pProvince"), o.put(m + 0xC0, 8); break;
        case KNamed: o.field("_LocalizeName"), putStr(o, m + 0xC0); break;
        case KStatic:
            o.field("+0xC0"), o.put(m + 0xC0, 1);
            o.field("_Modifiers"), putVec(o, m + 0xC8);
            o.field("_Pictures"), putStrings(o, m + 0xE0);
            o.field("_IconInfo"), putStrings(o, m + 0xF8);
            o.field("_BasePicture"), putStr(o, m + 0x110);
            o.field("_ExpireMessageType"), putStr(o, m + 0x130);
            o.field("flags +0x150"), o.put(m + 0x150, 3), o.put(m + 0x154, 4);
            o.field("_Tag"), putStr(o, m + 0x158);
            break;
        case KMod: break;
        }
    }
    Out& o = s.part[kMembersN];
    o.clear();
    o.field("_State/_pProvince"), o.put(pm, 4), o.put(pm + 8, 8);
    o.field("winter/monsoon"), o.put(pm + 0x2440, 16);
    o.field("forts/unrest/suppression"), o.put(pm + 0x2450, 1), o.put(pm + 0x2454, kTailEnd - 0x2454);
}

// The first difference, or false: the member and field of `b` it is in.
bool differs(const Snap& s, const Snap& t, std::string& what) {
    for (int i = 0; i <= kMembersN; ++i) {
        const std::string& a = s.part[i].b;
        const std::string& b = t.part[i].b;
        if (a == b) continue;
        size_t k = 0;
        while (k < a.size() && k < b.size() && a[k] == b[k]) ++k;
        what = std::string(i < kMembersN ? kMembers[i].name : "_State/province/tail") + ": " + t.part[i].fieldAt(k) +
               ", byte " + std::to_string(k) + " of " + std::to_string(a.size()) + " / " + std::to_string(b.size());
        return true;
    }
    return false;
}

using PcmFn = void (*)(void* province);
PcmFn g_pcmOrig = nullptr;
thread_local Snap t_ours, t_game;

void hkPcm(void* province) {
    if (t_force != FNone || game::keepVanilla()) return g_pcmOrig(province);
    const auto* pm = static_cast<const uint8_t*>(province) + kPm;
    t_force = FOurs;
    g_pcmOrig(province);
    take(t_ours, pm);
    t_force = FGame;
    g_pcmOrig(province);
    take(t_game, pm);
    t_force = FNone;
    g_checked.fetch_add(1, std::memory_order_relaxed);
    std::string what;
    if (!differs(t_ours, t_game, what)) return;
    g_differ.fetch_add(1, std::memory_order_relaxed);
    if (g_logged.fetch_add(1) < 16) logf("province_rebuild: province %d DIFFERS: %s", at<int32_t>(province, 0x20), what.c_str());
}

// --- report ----------------------------------------------------------------------------------------------------------

bool g_verify = false;
int32_t g_lastMonth = -1;
int64_t g_prev[5] = {};
void onDayEnd(int64_t) {
    const game::Ymd y = game::toYmd(game::currentDate());
    const int32_t m = y.year * 12 + y.month;
    if (m == g_lastMonth) return;
    const bool first = g_lastMonth < 0;
    g_lastMonth = m;
    const int64_t now[5] = {g_resets.load(), g_gameWay.load(), g_tidied.load(), g_checked.load(), g_differ.load()};
    int64_t v[5];
    for (int i = 0; i < 5; ++i) v[i] = now[i] - g_prev[i], g_prev[i] = now[i];
    if (first) return;
    if (g_verify)
        logf("province_rebuild verify %04d-%02d: %lld calls checked, %lld differ (%lld in all); vectors of strings or "
             "sub-modifiers through the game's _Tidy %lld",
             y.year, y.month, static_cast<long long>(v[3]), static_cast<long long>(v[4]), static_cast<long long>(now[4]),
             static_cast<long long>(v[2]));
    else
        logf("province_rebuild %04d-%02d: reset in place %lld, the game's way (loading/multiplayer) %lld; vectors of "
             "strings or sub-modifiers through the game's _Tidy %lld",
             y.year, y.month, static_cast<long long>(v[0]), static_cast<long long>(v[1]), static_cast<long long>(v[2]));
}

} // namespace

bool provinceModifiersSameAlone(void* province, std::string& what) {
    const auto* pm = static_cast<const uint8_t*>(province) + kPm;
    take(t_ours, pm);
    if (g_pcmOrig) {   // tick_verify: past the hook, which would run it twice
        t_force = FOurs;
        g_pcmOrig(province);
        t_force = FNone;
    } else {
        reinterpret_cast<PcmFn>(game::rva(addr::Province_CalculateModifier))(province);
    }
    take(t_game, pm);
    return !differs(t_ours, t_game, what);
}

bool installProvinceRebuild(bool verify, bool report) {
    if (!addr::PCM_Rebuild || !addr::PCM_AfterDtor || !addr::ProvinceModifiers_Ctor) {
        logf("province_rebuild: this build has not got its addresses, the game's way stays");
        return true;
    }
    g_verify = verify;
    g_afterDtor = reinterpret_cast<uintptr_t>(game::rva(addr::PCM_AfterDtor));
    g_tidyStrings = reinterpret_cast<TidyFn>(game::rva(addr::VecCString_Tidy));
    g_tidyShared = reinterpret_cast<TidyFn>(game::rva(addr::VecSharedModifier_Tidy));
    static const uint8_t kSite[8] = {0x48, 0x8B, 0xD7, 0x48, 0x8D, 0x4C, 0x24, 0x20};
    bool ok = midHook(addr::PCM_Rebuild, 8, kSite, &atRebuild, "CProvince::CalculateModifier: the rebuild");
    if (verify) ok = ok && hook(addr::Province_CalculateModifier, &hkPcm, &g_pcmOrig, "CProvince::CalculateModifier");
    if (report || verify) tick::onDayEnd(&onDayEnd);
    logf("province_rebuild: %s", ok ? (verify ? "verify (both ways, compared)" : "on") : "FAILED");
    return ok;
}

} // namespace perf::patches
