#include "measure/Counters.h"

#include <windows.h>

#include <atomic>

namespace perf::measure {
namespace {

struct Counter {
    std::atomic<int64_t> calls{0}, ticks{0};
};
Counter g_counters[kIdCount];

} // namespace

const char* const kIdNames[kIdCount] = {"day",          "daily",          "serialCountry", "ai",
                                        "provinces",    "monthly",        "framesMain",    "framesInDay",
                                        "extraDays",    "dpfNoAdvance",   "tradSuppressed", "tradOwnRecalc",
                                        "tradGameRecalc", "diploSkipped", "diploRun",
                                        "estatesSkipped", "deadSkipped", "monthlySpread"};

int64_t now() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

void add(Id id, int64_t ticks) {
    g_counters[id].calls.fetch_add(1, std::memory_order_relaxed);
    if (ticks) g_counters[id].ticks.fetch_add(ticks, std::memory_order_relaxed);
}

Snapshot snapshot() {
    Snapshot s;
    for (int i = 0; i < kIdCount; ++i) {
        s.calls[i] = g_counters[i].calls.load(std::memory_order_relaxed);
        s.ticks[i] = g_counters[i].ticks.load(std::memory_order_relaxed);
    }
    return s;
}

double msPerTick() {
    static const double v = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return 1000.0 / static_cast<double>(f.QuadPart);
    }();
    return v;
}

} // namespace perf::measure
