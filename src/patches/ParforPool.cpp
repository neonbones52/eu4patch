// parfor_pool (the same items, run by other threads: docs/PATCHES.md). Idea and protocol: Bellows'
// parfor_pool (MIT); the code is ours.
//
// The game's parallel loops (ParallelFor3/5 and a few more) build a local CPdxWorkSet with behaviour 2 (TryStealSpin),
// call Start(ws, unused, start, count, item, onEnd) (A: 0x1401798D0) and then SpinTryStealWait(ws) (A: 0x140179EC0).
// Start allocates the shared work data (0xD0 bytes and four counters, CPdxWorkSet::Init) and, for the machine's
// threads - 1 tasks whatever the item count, a task each with its own heap objects, a lock of the task queue and a
// signal; the tasks and the waiting caller then claim one index at a time with `lock xadd` on one counter, and the
// caller spins (without a pause) until the finished count reaches the end. The item function is a
// std::function<void(int, CPdxAtomic32&)>: its callable at +0x38, called through vtable slot 2 (+0x10) with
// (callable, &index, &flag), where the flag object holds a pointer to the loop's abort int (A: SpinTryStealWait,
// work data +0x60 / +0xA0).
//
// The patch runs a loop of the daily tick's thread (inside HandleDailyTick, not inside an item of one of its own loops)
// with behaviour 2, an item function, no end function and no work data yet, inside Start: inline on the caller when its
// call site's items are measured to take less than a wake-up of the workers (4 us), else on its own threads (the
// process's CPUs - 1), which claim chunks of consecutive indices with one compare-and-swap (about 3 us of work a claim,
// at most a quarter of an even share and 64). Start returns once every claimed index has finished; the work set keeps no
// work data, as before Start, and the wait returns at once for it. Every other loop is the game's.
//
// Why the results are the game's: every index runs exactly once, with the game's item function, the game's index and
// an abort flag of the loop, before the caller goes on, and inside the caller's random-draw guard (CRandom::
// _bForbiddenZone is set around the loop). Which thread runs which index already differs between machines (the task
// count is the machine's) and between runs; a thread here runs ascending indices, as with the game's claim.
//
// tick_verify=1: each index's runs are counted, after the loop every index must have run once (a loop an item aborted
// is not compared). Report (measure=1 or tick_verify=1): a line per game month.
#include <windows.h>

#include <intrin.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <new>

#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "Tick.h"
#include "measure/Counters.h"
#include "patches/Patches.h"

#pragma comment(lib, "Synchronization.lib")

namespace perf::patches {
namespace {

namespace addr = game::addr;
using game::field;

constexpr uint32_t kWsWorkData = 0x10, kWsBehaviour = 0x20, kFunctionImpl = 0x38;
constexpr int32_t kTryStealSpin = 2;

// The game's abort flag object: a pointer to the loop's abort int (an item that aborts writes 1 there).
struct GameAtomic32 {
    volatile long* value;
};
using ImplCall = void (*)(void* impl, int32_t* index, GameAtomic32* flag);
void* impl(const void* function) { return function ? field<void*>(const_cast<void*>(function), kFunctionImpl) : nullptr; }

int64_t now() { return measure::now(); }

// --- the pool ----------------------------------------------------------------------------------------------------

using ItemCall = void (*)(void* context, int32_t index, volatile long* abort);
constexpr int kMaxWorkers = 31;
constexpr uint32_t kClosed = 0xFFFFFFFFu;

struct RunResult {
    int32_t claimed = 0, chunks = 0, helped = 0;
    int64_t busy = 0;   // QPC ticks all threads spent in their chunks
    bool aborted = false;
};

// One loop at a time, run by the caller and the workers. The job's state is generation << 32 | next index; a claim is
// one compare-and-swap of it while the job of that generation is open, so each index goes to one thread. The caller
// closes the job when it finds nothing left, then waits until the claimed indices have finished: a worker that wakes
// late finds the job closed and touches nothing of it. Nothing is allocated per loop.
class Pool {
public:
    Pool(int workers, int64_t spinTicks) : spin_(spinTicks) {
        workers = std::clamp(workers, 0, kMaxWorkers);
        for (int i = 0; i < workers; ++i) {
            HANDLE h = CreateThread(nullptr, 0, &Pool::main, this, 0, nullptr);
            if (!h) break;
            SetThreadDescription(h, L"EU4Perf parfor_pool");
            CloseHandle(h);
            ++count_;
        }
    }
    int workers() const { return count_; }

    RunResult run(int32_t count, int32_t chunk, ItemCall call, void* context) {
        RunResult r;
        if (count <= 0) return r;
        const long gen = generation_ + 1;
        job_.call = call;
        job_.context = context;
        job_.count = count;
        job_.chunk = std::max<int32_t>(chunk, 1);
        job_.abort = 0;
        job_.finished = 0;
        job_.chunks = 0;
        job_.helped = 0;
        job_.busy = 0;
        InterlockedExchange64(&job_.state, state(gen, 0));
        InterlockedExchange(&generation_, gen);   // a full barrier: the job is published, then sleepers are read
        if (sleepers_) WakeByAddressAll(const_cast<long*>(&generation_));
        participate(static_cast<uint32_t>(gen), false);
        const int64_t last = InterlockedExchange64(&job_.state, state(gen, kClosed));
        const uint32_t next = static_cast<uint32_t>(last);
        r.claimed = next == kClosed ? count : static_cast<int32_t>(std::min<uint32_t>(next, count));
        while (job_.finished < r.claimed) _mm_pause();
        MemoryBarrier();   // the items' writes, made before their finished counts, are seen from here on
        r.chunks = job_.chunks;
        r.helped = job_.helped;
        r.busy = job_.busy;
        r.aborted = job_.abort != 0;
        return r;
    }

private:
    struct alignas(64) Job {
        volatile int64_t state = 0;
        ItemCall call = nullptr;
        void* context = nullptr;
        int32_t count = 0, chunk = 1;
        alignas(64) volatile long abort = 0;
        alignas(64) volatile long finished = 0;
        volatile long chunks = 0, helped = 0;
        volatile int64_t busy = 0;
    };
    static int64_t state(long gen, uint32_t next) {
        return static_cast<int64_t>((static_cast<uint64_t>(static_cast<uint32_t>(gen)) << 32) | next);
    }

    void participate(uint32_t gen, bool worker) {
        // Read once the generation is seen. A claim succeeds only while the job of `gen` is open, and the caller writes
        // the next job's fields only after closing it, so a successful claim used this job's fields.
        const ItemCall call = job_.call;
        void* const context = job_.context;
        const int32_t count = job_.count, chunk = job_.chunk;
        for (;;) {
            if (job_.abort) return;
            const int64_t s = job_.state;
            if (static_cast<uint32_t>(static_cast<uint64_t>(s) >> 32) != gen) return;
            const uint32_t next = static_cast<uint32_t>(s);
            if (next >= static_cast<uint32_t>(count)) return;   // all claimed, or closed
            const uint32_t take = std::min<uint32_t>(chunk, count - next);
            if (InterlockedCompareExchange64(&job_.state, s + take, s) != s) continue;
            const int64_t t0 = now();
            for (uint32_t i = next; i < next + take; ++i) {
                if (job_.abort) break;   // the game's tasks stop after the item that aborted too
                call(context, static_cast<int32_t>(i), &job_.abort);
            }
            InterlockedExchangeAdd64(&job_.busy, now() - t0);
            InterlockedIncrement(&job_.chunks);
            if (worker) InterlockedIncrement(&job_.helped);
            InterlockedExchangeAdd(&job_.finished, static_cast<long>(take));   // last: the caller may go on after it
        }
    }

    static DWORD WINAPI main(void* self) {
        static_cast<Pool*>(self)->work();
        return 0;
    }
    void work() {
        long seen = 0;   // the generation at construction: a late start must not take a newer one as seen
        for (;;) {
            const int64_t until = now() + spin_;
            while (generation_ == seen && now() < until) _mm_pause();
            while (generation_ == seen) {
                InterlockedIncrement(&sleepers_);
                long expected = seen;
                if (generation_ == seen) WaitOnAddress(const_cast<long*>(&generation_), &expected, sizeof(long), INFINITE);
                InterlockedDecrement(&sleepers_);
            }
            seen = generation_;
            participate(static_cast<uint32_t>(seen), true);
        }
    }

    Job job_;
    alignas(64) volatile long generation_ = 0;
    alignas(64) volatile long sleepers_ = 0;
    int64_t spin_;
    int count_ = 0;
};

// --- call sites ----------------------------------------------------------------------------------------------------

constexpr double kInlineNs = 4000.0;   // below this a loop runs on the caller: about one wake-up of the workers
constexpr double kChunkNs = 3000.0;    // the work one claim aims at
constexpr int32_t kMaxChunk = 64;
constexpr double kSpinUs = 30.0;       // a worker's spin after a loop before it parks

struct Site {
    uintptr_t rva = 0;
    double nsPerItem = 0.0;   // 0: not measured yet
};
constexpr int kSites = 64;
Site g_sites[kSites];   // the daily tick's thread only
Site* findSite(uintptr_t rva) {
    size_t i = static_cast<size_t>((rva * 0x9E3779B97F4A7C15ull) >> 58) % kSites;
    for (int n = 0; n < kSites; ++n, i = (i + 1) % kSites) {
        if (g_sites[i].rva == rva) return &g_sites[i];
        if (!g_sites[i].rva) {
            g_sites[i].rva = rva;
            return &g_sites[i];
        }
    }
    return nullptr;
}

using StartFn = void (*)(void* ws, int unused, int start, int count, void* item, void* onEnd);
using WaitFn = void (*)(void* ws);
StartFn g_start = nullptr;
WaitFn g_wait = nullptr;
Pool* g_pool = nullptr;
bool g_verify = false, g_report = false;
double g_nsPerTick = 0.0;
uintptr_t g_imageBase = 0, g_imageEnd = 0;

// the daily tick's thread
thread_local void* t_ranWorkset = nullptr;   // the work set this patch ran (its wait returns at once)
thread_local bool t_inLoop = false;          // a loop of this patch is running (a loop inside its items is the game's)

struct Totals {
    uint64_t pooled = 0, inlined = 0, items = 0, chunks = 0, helped = 0, ticks = 0;
    uint64_t other = 0, checked = 0, differ = 0, aborted = 0;
} g_t, g_prevT;
uint64_t g_differAll = 0;
bool g_loggedDiffer = false;

struct Context {
    void* impl;
    ImplCall fn;
    int32_t first;
    std::atomic<uint8_t>* runs;   // verify, or null
};
void callItem(void* context, int32_t i, volatile long* abort) {
    auto* c = static_cast<Context*>(context);
    if (c->runs) c->runs[i].fetch_add(1, std::memory_order_relaxed);
    int32_t index = c->first + i;
    GameAtomic32 flag{abort};
    c->fn(c->impl, &index, &flag);
}

int workerCount();
Pool* pool() {
    if (!g_nsPerTick) g_nsPerTick = measure::msPerTick() * 1e6;
    if (!g_pool) {
        g_pool = new (std::nothrow) Pool(workerCount(), static_cast<int64_t>(kSpinUs * 1000.0 / g_nsPerTick));
        if (g_pool) logf("parfor_pool: %d worker threads", g_pool->workers());
    }
    return g_pool;
}

int workerCount() {
    DWORD_PTR process = 0, system = 0;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &process, &system) || !process) return 0;
    return std::min(kMaxWorkers, static_cast<int>(__popcnt64(process)) - 1);
}

void runLoop(void* ws, int32_t start, int32_t count, void* itemImpl, Site* s) {
    pool();
    const int workers = g_pool ? g_pool->workers() : 0;
    bool inlined = workers <= 0 || count <= 1;
    int32_t chunk = 1;
    if (!inlined && s && s->nsPerItem > 0.0) {
        if (s->nsPerItem * count <= kInlineNs) {
            inlined = true;
        } else {
            const int32_t byBalance = std::max<int32_t>(1, count / (4 * (workers + 1)));
            chunk = std::clamp<int32_t>(static_cast<int32_t>(kChunkNs / s->nsPerItem), 1, std::min(kMaxChunk, byBalance));
        }
    }
    std::unique_ptr<std::atomic<uint8_t>[]> runs;
    if (g_verify) runs.reset(new (std::nothrow) std::atomic<uint8_t>[count]());
    Context c{itemImpl, (*static_cast<ImplCall**>(itemImpl))[2], start, runs.get()};
    const int64_t t0 = now();
    t_inLoop = true;
    RunResult r;
    if (inlined) {
        volatile long abort = 0;
        for (int32_t i = 0; i < count && !abort; ++i) callItem(&c, i, &abort);
        r.busy = now() - t0;
        r.claimed = count;
        r.chunks = 1;
        r.aborted = abort != 0;
    } else {
        r = g_pool->run(count, chunk, &callItem, &c);
    }
    t_inLoop = false;
    t_ranWorkset = ws;
    const int64_t wall = now() - t0;
    (inlined ? g_t.inlined : g_t.pooled)++;
    g_t.items += count;
    g_t.chunks += r.chunks;
    g_t.helped += r.helped;
    g_t.ticks += wall;
    if (s) {
        if (!r.aborted && r.busy > 0 && count > 0) {
            const double per = r.busy * g_nsPerTick / count;
            s->nsPerItem = s->nsPerItem <= 0.0 ? per : s->nsPerItem + (per - s->nsPerItem) * 0.25;
        }
    }
    if (r.aborted) ++g_t.aborted;
    if (runs && !r.aborted) {
        ++g_t.checked;
        bool same = true;
        for (int32_t i = 0; i < count; ++i) same &= runs[i].load(std::memory_order_relaxed) == 1;
        if (!same) {
            ++g_t.differ;
            ++g_differAll;
            if (!g_loggedDiffer) {
                g_loggedDiffer = true;
                logf("parfor_pool verify: a loop of %d items (site 0x%llX) did not run every index once", count,
                     static_cast<unsigned long long>(s ? s->rva : 0));
            }
        }
    }
}

void hkStart(void* ws, int unused, int start, int count, void* item, void* onEnd) {
    t_ranWorkset = nullptr;   // the wait follows its start: a new start means the last loop's wait has come or never will
    if (!tick::inDay() || t_inLoop) {   // a loop inside an item of one of this patch's loops: the game's
        g_start(ws, unused, start, count, item, onEnd);
        return;
    }
    void* itemImpl = impl(item);
    const bool fits = field<int32_t>(ws, kWsBehaviour) == kTryStealSpin && !field<void*>(ws, kWsWorkData) && itemImpl &&
                      !impl(onEnd) && count >= 0;
    if (!fits) {
        ++g_t.other;
        g_start(ws, unused, start, count, item, onEnd);
        return;
    }
    const auto ret = reinterpret_cast<uintptr_t>(_ReturnAddress());
    Site* s = findSite(ret >= g_imageBase && ret < g_imageEnd ? ret - g_imageBase : 1);
    runLoop(ws, start, count, itemImpl, s);
}

void hkWait(void* ws) {
    if (ws && ws == t_ranWorkset) {
        t_ranWorkset = nullptr;   // every item has finished inside the start
        return;
    }
    g_wait(ws);
}

int32_t g_lastMonth = -1;
int64_t g_days = 0;
void onDayEnd(int64_t) {
    ++g_days;
    const game::Ymd y = game::toYmd(game::currentDate());
    const int32_t m = y.year * 12 + y.month;
    if (m == g_lastMonth) return;
    const bool first = g_lastMonth < 0;
    g_lastMonth = m;
    const Totals t = g_t, p = g_prevT;
    g_prevT = g_t;
    const int64_t days = g_days;
    g_days = 0;
    if (first || !days) return;
    const double ms = measure::msPerTick();
    const uint64_t pl = t.pooled - p.pooled, il = t.inlined - p.inlined, it = t.items - p.items;
    logf("parfor_pool %04d-%02d: %lld days; ours: %llu loops on the pool + %llu inline, %llu items, %llu chunks (%llu by "
         "workers), %.1f ms (%.3f ms a day); other loops of the day's thread %llu, aborted %llu",
         y.year, y.month, static_cast<long long>(days), pl, il, it, t.chunks - p.chunks, t.helped - p.helped,
         (t.ticks - p.ticks) * ms, (t.ticks - p.ticks) * ms / days, t.other - p.other, t.aborted - p.aborted);
    if (g_verify)
        logf("parfor_pool verify %04d-%02d: %llu loops checked, %llu did not run every index once (%llu in all)", y.year,
             y.month, t.checked - p.checked, t.differ - p.differ, g_differAll);
}

} // namespace

int64_t poolRun(int32_t count, void (*item)(void*, int32_t), void* context) {
    struct Items {
        void (*item)(void*, int32_t);
        void* context;
    } items{item, context};
    Pool* p = pool();
    const int64_t t0 = now();
    if (!p || p->workers() <= 0 || t_inLoop) {
        for (int32_t i = 0; i < count; ++i) item(context, i);
        return now() - t0;
    }
    t_inLoop = true;
    const RunResult r = p->run(count, 1, [](void* c, int32_t i, volatile long*) {
        const auto* it = static_cast<const Items*>(c);
        it->item(it->context, i);
    }, &items);
    t_inLoop = false;
    return r.busy;
}

bool installParforPool(bool verify, bool report) {
    if (!addr::WorkSet_Start || !addr::WorkSet_SpinTryStealWait) {
        logf("parfor_pool: this build has not got its addresses, the game's loops stay");
        return true;
    }
    g_verify = verify;
    g_report = report || verify;
    g_nsPerTick = measure::msPerTick() * 1e6;
    g_imageBase = game::base();
    g_imageEnd = g_imageBase + game::imageSize();
    // The wait first: until the start's hook runs a loop, the wait's only calls on.
    bool ok = hook(addr::WorkSet_SpinTryStealWait, &hkWait, &g_wait, "CPdxWorkSet::SpinTryStealWait");
    ok = ok && hook(addr::WorkSet_Start, &hkStart, &g_start, "CPdxWorkSet::Start");
    if (ok && g_report) tick::onDayEnd(&onDayEnd);
    return ok;
}

} // namespace perf::patches
