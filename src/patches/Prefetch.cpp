// prefetch. The daily serial country loop (DailyUpdateSerialCountry over _ActiveCountries) takes one 40 KB CCountry
// after another, the main thread waits on DRAM for ~30% of its cycles, and the worker cores idle meanwhile. A helper
// thread reads the next two countries of the loop (one byte per 64-byte line) while the main thread works on the
// current one: they come into the L3 cache all cores share. Measured: the loop ~3.7% faster (~0.5 ms a day); the same
// on the monthly loop gave nothing.
//
// It only reads, so the game computes exactly what it did. The array may be reallocated under the helper (a new
// country): its reads are guarded by SEH and a bad read only stops that round.
#include <windows.h>

#include <intrin.h>

#include <atomic>
#include <cstdint>

#include "CountryHooks.h"
#include "Game.h"
#include "Log.h"
#include "measure/Counters.h"
#include "patches/Patches.h"

namespace perf::patches {
namespace {

namespace addr = game::addr;
using game::field;
using game::rva;

constexpr int kAhead = 2;   // countries read ahead
int64_t g_spinTicks = 0;    // the helper spins this long after the last country, then sleeps

#pragma warning(push)
#pragma warning(disable : 4324)   // padded on purpose: the main thread's and the helper's fields on separate lines
struct Shared {
    alignas(64) std::atomic<uint64_t> seq{0};
    std::atomic<void* const*> arr{nullptr};
    std::atomic<int> n{0};
    std::atomic<int> idx{0};
    std::atomic<int64_t> last{0};
    alignas(64) std::atomic<bool> sleeping{false};
} g;
#pragma warning(pop)

// --- Helper thread ---------------------------------------------------------------------------------------------------

void* readSlot(void* const* arr, int i) {
    __try {
        return arr[i];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

bool touch(const uint8_t* p, uint32_t size) {
    __try {
        uint32_t sink = 0;
        for (uint32_t off = 0; off < size; off += 64) sink += *reinterpret_cast<const volatile uint8_t*>(p + off);
        return sink != 0xFFFFFFFF;   // keep the loads
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

DWORD WINAPI helper(LPVOID) {
    uint64_t seen = 0;
    void* const* arr = nullptr;
    int doneUpTo = -1;   // last index of `arr` already read
    for (;;) {
        const uint64_t s = g.seq.load(std::memory_order_acquire);
        if (s == seen) {
            if (measure::now() - g.last.load(std::memory_order_relaxed) > g_spinTicks) {
                g.sleeping.store(true, std::memory_order_seq_cst);
                if (g.seq.load(std::memory_order_seq_cst) == seen) WaitOnAddress(&g.seq, &seen, sizeof seen, 50);
                g.sleeping.store(false, std::memory_order_relaxed);
            } else {
                _mm_pause();
            }
            continue;
        }
        seen = s;
        void* const* a = g.arr.load(std::memory_order_relaxed);
        const int n = g.n.load(std::memory_order_relaxed);
        const int i = g.idx.load(std::memory_order_relaxed);
        if (a != arr || i < doneUpTo - 4 * kAhead) doneUpTo = i;   // a new day's loop (or a new array)
        arr = a;
        if (doneUpTo < i) doneUpTo = i;
        for (int j = doneUpTo + 1; j < n && j <= i + kAhead; ++j) {
            if (g.seq.load(std::memory_order_relaxed) != seen) break;   // the main thread moved on: follow it
            void* c = readSlot(a, j);
            if (!c || !touch(static_cast<const uint8_t*>(c), addr::kCountrySize)) break;
            doneUpTo = j;
        }
    }
}

// --- Main thread -----------------------------------------------------------------------------------------------------

int t_idx = -1;

void onCountryDaily(void* country, void* ret) {
    if (ret != rva(addr::Ret_DailyUpdateSerialCountry_Country)) return;
    void* gs = game::gameState();
    if (!gs) return;
    void* const* arr = field<void* const*>(gs, addr::GS_ActiveCountries_pData);
    const int n = field<int32_t>(gs, addr::GS_ActiveCountries_nSize);
    int i = t_idx + 1;
    if (i >= n || arr[i] != country) {   // the loop's first country, or something changed: look it up
        i = 0;
        while (i < n && arr[i] != country) ++i;
        if (i == n) return;
    }
    t_idx = i;
    g.arr.store(arr, std::memory_order_relaxed);
    g.n.store(n, std::memory_order_relaxed);
    g.idx.store(i, std::memory_order_relaxed);
    g.last.store(measure::now(), std::memory_order_relaxed);
    g.seq.fetch_add(1, std::memory_order_seq_cst);
    if (g.sleeping.load(std::memory_order_seq_cst)) WakeByAddressSingle(&g.seq);
}

} // namespace

bool installPrefetch() {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g_spinTicks = f.QuadPart / 2000;   // 0.5 ms
    HANDLE t = CreateThread(nullptr, 0, &helper, nullptr, 0, nullptr);
    if (!t) {
        logf("patch prefetch: CreateThread failed (%lu)", GetLastError());
        return false;
    }
    SetThreadDescription(t, L"EU4Perf prefetch");
    CloseHandle(t);
    return country::onDaily(&onCountryDaily);
}

} // namespace perf::patches
