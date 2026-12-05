#include "measure/Measure.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>

#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "Tick.h"
#include "measure/Counters.h"

namespace perf::measure {
namespace {

// Timing pass-through for functions with at most 4 integer/pointer arguments (RCX, RDX, R8, R9 untouched, RAX back).
template <Id id>
struct Timed {
    static inline uint64_t (*orig)(void*, void*, void*, void*) = nullptr;
    static uint64_t hk(void* a, void* b, void* c, void* d) {
        const int64_t t0 = now();
        const uint64_t r = orig(a, b, c, d);
        add(id, now() - t0);
        return r;
    }
};

template <Id id>
bool timed(uint64_t absolute, const char* name) {
    return hook(absolute, &Timed<id>::hk, &Timed<id>::orig, name);
}

// Frames: the main loop's UpdateOneFrame contains the day it runs, frames drawn inside a day nest in it.
thread_local int t_frameDepth = 0;
void (*g_frame)(void*, bool) = nullptr;
void hkFrame(void* app, bool a) {
    const int64_t t0 = now();
    const bool nested = t_frameDepth > 0;
    ++t_frameDepth;
    g_frame(app, a);
    --t_frameDepth;
    add(nested ? FramesInDay : FramesMain, now() - t0);
}

// --- Reports (main thread, at the end of each day) -------------------------------------------------------------------

using game::Ymd;
using game::toYmd;

struct Period {
    Snapshot start;
    int64_t wallStart = 0;
    int days = 0;
    int64_t maxDay = 0;

    void reset(int64_t wall) {
        start = snapshot();
        wallStart = wall;
        days = 0;
        maxDay = 0;
    }
};

bool g_started = false;
int32_t g_lastDate = 0;
Ymd g_current{};
Period g_month, g_year;

void reportMonth(const Ymd& m, int64_t wall) {
    const Snapshot s = snapshot();
    const Snapshot& b = g_month.start;
    const int d = std::max(1, g_month.days);
    const double k = msPerTick();
    const double wallS = (wall - g_month.wallStart) * k / 1000.0;
    auto msd = [&](Id id) { return (s.ticks[id] - b.ticks[id]) * k / d; };
    auto perDay = [&](Id id) { return double(s.calls[id] - b.calls[id]) / d; };
    const int64_t months = std::max<int64_t>(1, s.calls[Monthly] - b.calls[Monthly]);
    const double inDayFrames = double(s.calls[FramesInDay] - b.calls[FramesInDay]);

    logf("%04d-%02d days=%d %.2f d/s | day %.1f ms (max %.0f) = daily %.1f [serialCountry %.1f, ai %.1f, provinces %.1f]"
         " + monthly %.0f ms/month | frames: main %.1f/s, inside days %.1f/s at %.1f ms | days_per_frame ran %.0f%%%s"
         " | tradition: suppressed %.1f/d, recalculated by us %.2f/d, by the game %.1f/d"
         " | diplomacy check: skipped %.0f/d, ran %.0f/d | estate checks answered %.0f/d | dead tags skipped %.0f/month",
         m.year, m.month, d, wallS > 0 ? d / wallS : 0.0, msd(Day), g_month.maxDay * k, msd(Daily), msd(SerialCountry),
         msd(AI), msd(Provinces), (s.ticks[Monthly] - b.ticks[Monthly]) * k / months,
         wallS > 0 ? (s.calls[FramesMain] - b.calls[FramesMain]) / wallS : 0.0, wallS > 0 ? inDayFrames / wallS : 0.0,
         inDayFrames > 0 ? (s.ticks[FramesInDay] - b.ticks[FramesInDay]) * k / inDayFrames : 0.0, perDay(ExtraDays) * 100,
         s.calls[DpfNoAdvance] != b.calls[DpfNoAdvance] ? " (SOME QUEUED DAYS DID NOT RUN)" : "", perDay(TradSuppressed),
         perDay(TradOwnRecalc), perDay(TradGameRecalc), perDay(DiploSkipped), perDay(DiploRun), perDay(EstatesSkipped),
         double(s.calls[DeadSkipped] - b.calls[DeadSkipped]) / months);

    char row[2048];
    int n = std::snprintf(row, sizeof row, "%04d-%02d,%d,%.3f,%.3f", m.year, m.month, g_month.days, wallS,
                          g_month.maxDay * k);
    for (int i = 0; i < kIdCount; ++i)
        n += std::snprintf(row + n, sizeof row - n, ",%lld,%.3f", static_cast<long long>(s.calls[i] - b.calls[i]),
                           (s.ticks[i] - b.ticks[i]) * k);
    csvf("%s", row);
    g_month.reset(wall);
}

void reportYear(int year, int64_t wall) {
    const Snapshot s = snapshot();
    const int d = std::max(1, g_year.days);
    const double k = msPerTick();
    const double wallS = (wall - g_year.wallStart) * k / 1000.0;
    logf("== %d: %d days in %.1f s = %.2f d/s, day %.1f ms", year, g_year.days, wallS, wallS > 0 ? d / wallS : 0.0,
         (s.ticks[Day] - g_year.start.ticks[Day]) * k / d);
    g_year.reset(wall);
}

void onDayEnd(int64_t dayTicks) {
    add(Day, dayTicks);
    const int64_t wall = now();
    const int32_t date = game::currentDate();
    const Ymd y = toYmd(date);
    // First day, or the date went backwards / jumped (new game, loaded save): start over.
    if (!g_started || date < g_lastDate || date - g_lastDate > 24 * 3) {
        g_started = true;
        g_lastDate = date;
        g_current = y;
        g_month.reset(wall);
        g_year.reset(wall);
        logf("counting from %04d-%02d-%02d", y.year, y.month, y.day);
        return;
    }
    g_lastDate = date;
    ++g_month.days;
    ++g_year.days;
    g_month.maxDay = std::max(g_month.maxDay, dayTicks);
    if (y.month != g_current.month) {
        reportMonth(g_current, wall);
        if (y.year != g_current.year) reportYear(g_current.year, wall);
        g_current = y;
    }
}

} // namespace

bool install() {
    char row[1024];
    int n = std::snprintf(row, sizeof row, "month,days,wall_s,max_day_ms");
    for (int i = 0; i < kIdCount; ++i)
        n += std::snprintf(row + n, sizeof row - n, ",%s_calls,%s_ms", kIdNames[i], kIdNames[i]);
    csvf("%s", row);

    bool ok = timed<Daily>(game::addr::GameState_DailyUpdate, "CGameState::DailyUpdate");
    ok &= timed<SerialCountry>(game::addr::GameState_DailyUpdateSerialCountry, "CGameState::DailyUpdateSerialCountry");
    ok &= timed<AI>(game::addr::GameState_DailyUpdateAI, "CGameState::DailyUpdateAI");
    ok &= timed<Provinces>(game::addr::GameState_DailyUpdateProvinces, "CGameState::DailyUpdateProvinces");
    ok &= timed<Monthly>(game::addr::GameState_MonthlyUpdate, "CGameState::MonthlyUpdate");
    ok &= hook(game::addr::Application_UpdateOneFrame, &hkFrame, &g_frame, "CApplication::UpdateOneFrame");
    tick::onDayEnd(&onDayEnd);
    return ok;
}

} // namespace perf::measure
