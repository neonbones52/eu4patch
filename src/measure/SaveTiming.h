#pragma once
// save_timing=1 (not written to the ini) or measure=1: an EU4Perf.log line per save and per save load, with the time
// of each stage (serialisation, compression, writing) and the thread it ran on. docs/PATCHES.md.

namespace perf::measure {

// savesPatched: the saves patch owns WriteDeflateCompressed (MinHook hooks a function once): the zip stage is then
// AddFile only (the small "ai" entry, compressed without AddFile, counts as write).
bool installSaveTiming(bool savesPatched);

} // namespace perf::measure
