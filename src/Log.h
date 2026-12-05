#pragma once
// EU4Perf.log next to eu4.exe (what was installed; with measure=1 also a line per game month) and, with measure=1,
// EU4Perf.csv (a row per game month, for comparing runs). Both start empty at every game start.

void logInit(bool withCsv);
void logf(const char* fmt, ...);
void csvf(const char* fmt, ...);   // raw line, no timestamp
