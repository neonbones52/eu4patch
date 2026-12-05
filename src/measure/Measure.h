#pragma once
// measure=1: times the day and its phases, counts frames, and writes one EU4Perf.log line and one EU4Perf.csv row per
// game month (plus a line per game year). For comparing runs of the patches; off for normal play and profiling.

namespace perf::measure {

bool install();

} // namespace perf::measure
