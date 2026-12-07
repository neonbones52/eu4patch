// modifiers_fast, trade nodes (GOG only; the same answers as the game: docs/tick.md «Торговые узлы»). Idea: Bellows'
// trade_downstream (MIT); the code is ours.
//
// CTradeNode::FindNodeDownStream(unused, a, b, manager) (A: 0x140B5A570) answers whether trade node b is a or lies
// downstream of it. It recurses into every outgoing link of a: node +0xA8 is its definition, whose vector +0x98..+0xA0
// holds 0x78-byte records; record +0x30 points to an object whose int +0xD8 is the target's index; an index in
// 1..count-1 (manager +0x24) is the node at manager +0x18 + index * 0x138, any other the null trade node
// (CNullTradeNode::Get). There is no visited set: a node reachable along several paths is walked once per path (Bellows:
// ~130 thousand instructions a call on average on the base game's graph, up to 4.4 million). Callers: the AI's
// BuildFreeMerchants (three calls), RebuildColonizeList, CCountry::CalcBestTradeCapital.
//
// The patch walks the same links of the live graph, entering each node once (per-thread stamps). A node whose walk ended
// holds neither b nor a way to it (else the game's walk would have answered yes there), so walking it again, as the game
// does, adds nothing: the answer is the game's. Nothing is kept between calls, so a change of the graph (a random New
// World rewrites links in place) needs no invalidation. To the game's function as it came: a cycle (the game's walk
// would not end), a link to the null node, a node without a definition or with a broken vector, a outside the array.
// tick_verify=1: the game's function runs too, differences are counted and its answer returned.
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <vector>

#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "Tick.h"
#include "measure/Counters.h"
#include "patches/Patches.h"

namespace perf::patches {
namespace {

namespace addr = game::addr;

constexpr size_t kManagerNodes = 0x18, kManagerCount = 0x24;
constexpr size_t kNodeStride = 0x138, kNodeDefinition = 0xA8;
constexpr size_t kOutBegin = 0x98, kOutEnd = 0xA0;
constexpr size_t kRecordStride = 0x78, kRecordTarget = 0x30, kTargetIndex = 0xD8;
constexpr int32_t kMaxNodes = 4096;

template <class T>
T at(const void* p, size_t off) {
    return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(p) + off);
}

struct Walk {
    struct Frame {
        const uint8_t* record;
        const uint8_t* end;
        int32_t node;
    };
    std::vector<uint32_t> stamps;   // 2*epoch: on the path, 2*epoch+1: walked to the end
    std::vector<Frame> path;
    uint32_t epoch = 0;
    uint64_t entered = 0;
};
thread_local Walk t_walk;

// 1 or 0 as the game would answer, -1 when only the game's walk can answer.
int downstream(const uint8_t* manager, const uint8_t* a, const uint8_t* b, Walk& w) {
    if (a == b) return 1;
    const auto* base = at<const uint8_t*>(manager, kManagerNodes);
    const int32_t count = at<int32_t>(manager, kManagerCount);
    if (!base || count <= 0 || count > kMaxNodes || a < base) return -1;
    const auto off = static_cast<size_t>(a - base);
    if (off % kNodeStride || off / kNodeStride >= static_cast<size_t>(count)) return -1;
    if (w.stamps.size() < static_cast<size_t>(count)) w.stamps.resize(count, 0);
    if (++w.epoch >= 0x7FFFFFFF) {   // the stamps wrap: start over
        std::fill(w.stamps.begin(), w.stamps.end(), 0);
        w.epoch = 1;
    }
    const uint32_t open = 2 * w.epoch, done = open + 1;
    w.path.clear();
    auto enter = [&](int32_t i) {
        const uint8_t* node = base + static_cast<size_t>(i) * kNodeStride;
        const auto* def = at<const uint8_t*>(node, kNodeDefinition);
        if (!def) return false;
        const auto* begin = at<const uint8_t*>(def, kOutBegin);
        const auto* end = at<const uint8_t*>(def, kOutEnd);
        if (end < begin || (end - begin) % kRecordStride) return false;
        w.stamps[i] = open;
        w.path.push_back({begin, end, i});
        ++w.entered;
        return true;
    };
    if (!enter(static_cast<int32_t>(off / kNodeStride))) return -1;
    while (!w.path.empty()) {
        Walk::Frame& f = w.path.back();
        if (f.record == f.end) {
            w.stamps[f.node] = done;
            w.path.pop_back();
            continue;
        }
        const auto* target = at<const uint8_t*>(f.record, kRecordTarget);
        f.record += kRecordStride;
        if (!target) return -1;
        const int32_t t = at<int32_t>(target, kTargetIndex);
        if (t < 1 || t >= count) return -1;   // the null trade node
        const uint32_t s = w.stamps[t];
        if (s == done) continue;
        if (s == open) return -1;             // a cycle
        if (base + static_cast<size_t>(t) * kNodeStride == b) return 1;
        if (!enter(t)) return -1;
    }
    return 0;
}

using DownstreamFn = bool (*)(const void* unused, const void* a, const void* b, const void* manager);
DownstreamFn g_orig = nullptr;
bool g_verify = false, g_report = false;
// calls, answered by the walk, nodes entered, ticks in answered calls; verify: compared, differing, the game's ticks
std::atomic<uint64_t> g_calls{0}, g_ours{0}, g_entered{0}, g_ticks{0}, g_checked{0}, g_differ{0}, g_gameTicks{0};

// The game's function recurses through its own address, i.e. through this hook: inside a call handed to it the nested
// calls go straight on to it (so its walk is the game's own, and is counted and timed once).
thread_local int t_inGame = 0;
bool callGame(const void* unused, const void* a, const void* b, const void* manager) {
    ++t_inGame;
    const bool r = g_orig(unused, a, b, manager);
    --t_inGame;
    return r;
}

bool hk(const void* unused, const void* a, const void* b, const void* manager) {
    if (t_inGame) return g_orig(unused, a, b, manager);
    const int64_t t0 = g_report ? measure::now() : 0;
    int r = -1;
    if (a && manager) {
        try {
            r = downstream(static_cast<const uint8_t*>(manager), static_cast<const uint8_t*>(a),
                           static_cast<const uint8_t*>(b), t_walk);
        } catch (...) {   // the scratch could not grow
            r = -1;
        }
    }
    if (!g_report) return r < 0 ? callGame(unused, a, b, manager) : r != 0;
    const int64_t t1 = measure::now();
    g_calls.fetch_add(1, std::memory_order_relaxed);
    if (r < 0) return callGame(unused, a, b, manager);
    g_ours.fetch_add(1, std::memory_order_relaxed);
    g_ticks.fetch_add(static_cast<uint64_t>(t1 - t0), std::memory_order_relaxed);
    g_entered.fetch_add(t_walk.entered, std::memory_order_relaxed);
    t_walk.entered = 0;
    if (!g_verify) return r != 0;
    const bool theirs = callGame(unused, a, b, manager);
    g_gameTicks.fetch_add(static_cast<uint64_t>(measure::now() - t1), std::memory_order_relaxed);
    g_checked.fetch_add(1, std::memory_order_relaxed);
    if (theirs != (r != 0)) g_differ.fetch_add(1, std::memory_order_relaxed);
    return theirs;
}

constexpr int kN = 7;
int32_t g_lastMonth = -1;
uint64_t g_prev[kN] = {};
int64_t g_days = 0;
void onDayEnd(int64_t) {
    ++g_days;
    const game::Ymd y = game::toYmd(game::currentDate());
    const int32_t m = y.year * 12 + y.month;
    if (m == g_lastMonth) return;
    const bool first = g_lastMonth < 0;
    g_lastMonth = m;
    const uint64_t now[kN] = {g_calls.load(), g_ours.load(), g_entered.load(), g_ticks.load(),
                              g_checked.load(), g_differ.load(), g_gameTicks.load()};
    uint64_t v[kN];
    for (int i = 0; i < kN; ++i) v[i] = now[i] - g_prev[i], g_prev[i] = now[i];
    const int64_t days = g_days;
    g_days = 0;
    if (first || !days) return;
    const double ms = measure::msPerTick();
    logf("trade_downstream %04d-%02d: FindNodeDownStream %llu calls (%.0f a day), walked %llu (%.1f nodes each, "
         "%.4f ms each, %.3f ms a day), to the game %llu",
         y.year, y.month, v[0], double(v[0]) / days, v[1], v[1] ? double(v[2]) / v[1] : 0.0,
         v[1] ? v[3] * ms / v[1] : 0.0, v[3] * ms / days, v[0] - v[1]);
    if (g_verify)
        logf("trade_downstream verify %04d-%02d: %llu checked, %llu differ (%llu in all); the game's walk %.4f ms each, "
             "%.3f ms a day", y.year, y.month, v[4], v[5], now[5], v[4] ? v[6] * ms / v[4] : 0.0, v[6] * ms / days);
}

} // namespace

bool installTradeDownstream(bool verify, bool report) {
    if (!addr::TradeNode_FindNodeDownStream) {
        logf("trade_downstream: this build has not got its address (GOG only), the game's walk stays");
        return true;
    }
    g_verify = verify;
    g_report = report || verify;
    const bool ok = hook(addr::TradeNode_FindNodeDownStream, &hk, &g_orig, "CTradeNode::FindNodeDownStream");
    if (g_report) tick::onDayEnd(&onDayEnd);
    return ok;
}

} // namespace perf::patches
