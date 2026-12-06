#pragma once
// tick_counters=1: per game month, how often the expensive parts of the country tick run and how often their result
// did not change (docs/tick.md). Diagnostics; costs a few ms per game day.

namespace perf::measure {

// modifiersPatch: patches/Modifiers.cpp owns CModifier::operator+= and CCountryCachedData::GetModifiers, which are
// then not counted here.
bool installTickCounters(bool modifiersPatch);

} // namespace perf::measure
