# How the patches work

Where a game day goes at speed 5 (observer, 1444, vanilla, i5-9400F): the main thread is busy ~96% of the time, the
five worker threads 10–20% each. A day is one long serial pass over ~670 active countries (`CCountry::DailyUpdateSerial`),
a parallel AI phase, a province pass, a monthly tick on the 1st, and a frame drawn after every day. The profile is flat
(no function above ~7%), and about a third of the main thread's cycles wait on DRAM: a `CCountry` is ~40 KB, a
`CProvince` ~12 KB, and most of the work walks one country against all the others.

So the patches do not make the game compute faster. They remove work the game repeats without need, draw fewer frames,
and make memory cheaper. Profiles: Intel VTune (hotspots, microarchitecture and memory events); addresses and field
offsets: Ghidra with the game's own `eu4.pdb`, checked in the assembly where it matters (`src/Game.h` marks each).

Every patch that changes what the game computes stands aside while a save loads and in multiplayer
(`game::keepVanilla()`), except `tradition_refresh` (see the README: single player only).

## `tradition_refresh` (+19%, off by default)

**The game.** `SetArmyTradition` / `SetNavyTradition` raise the country's "needs refresh" flag on any change, and the
next `DailyUpdateSerial` of that country rebuilds everything derived: knowledge of other countries, modifiers, casus
belli, power projection, the opinion cache. Tradition decays every month for every country, so every country did a full
rebuild every month for that alone.

**The patch.** Of the rebuild only the modifiers read the tradition (`CalcArmyTraditionModifiers` /
`CalcNavyTraditionModifiers` inside `CalculateModifier`); a scan of the code paths of the other parts finds no read of
the tradition. A refresh raised *only* by a tradition setter during a day is taken back and the country marked pending.
If the game runs `CalculateModifier` for it anyway (the monthly update does right after the decay), the mark is
dropped; otherwise the patch runs `CalculateModifier` at the start of the country's next daily update — where the
game's refresh would have run. Changes between days (player commands, events) take the game's own path.

**Why it is off by default.** Nothing but the modifiers reads the tradition — but because tradition decays every month
for almost every country, that decay was also an incidental *monthly full refresh* of every country, and some data is
refreshed only there. Without it these update when something else refreshes the country (a province changes hands,
autonomy changes, a building, an event, a diplomatic action) — often for active countries, months apart for quiet ones:

- country aggregates that only the full refresh computes: the loan size (`GetLoanSize`, the number of loans), average
  unrest and autonomy (scripted triggers such as `average_unrest`, government reform progress), ships protecting trade
  and privateering, state development;
- for AI countries, the full rebuild of their cached opinions of others (the AI's view when it weighs a proposal). Every
  explicit change still updates it at once (opinion modifiers and their decay, aggressive expansion, wars, alliances,
  rivals…), and it is rebuilt yearly and whenever the AI recalculates its strategy; what drifts is what changes by
  itself: rulers and dynasties, government, country modifiers, hegemony and the like. The player's own cache is
  rebuilt monthly anyway.

Power projection, casus belli and the modifiers are unaffected: they have their own monthly updates. Turn it on with
`tradition_refresh=1` if you prefer the speed.

## `speed5_frame_interval` (+10%)

Inside a day `RenderFrameIfNeeded` draws an extra frame whenever more than `gGameSpeedRenderInterval[speed]` seconds
passed since the last; at speed 5 that is 0.05 s, so the long monthly tick stopped for a frame every 0.05 s. The patch
sets that one value in the table to 0.25 s. The table is read only there.

## `days_per_frame` (+15%)

At speed 5 the game runs exactly one day per main-loop frame, and a frame (GUI, map, render) costs ~20 ms, a fifth to
a quarter of a day. After a frame that queued a day the patch runs that day right away and queues the next, up to `days_per_frame - 1`
times; the last one runs at the start of the next frame as usual. Two things the game does between queueing and running
a day are done by hand (the session must send the posted command on to the server first). Running extra days in the
middle of the frame crashed the map render that followed, so they run only after the frame is complete. Stops when the
game is paused, the speed changes, or in multiplayer. Autosave is a flag handled in a later frame, so it is not lost.

## `diplomacy_change_monthly` (+3…8%)

`DailyUpdateSerialCheckDiplomacyChange` runs for every country every day and walks all its diplomatic statuses (72
bytes each, one per country in the database) to clear the `_bHasChanged` bit that ~35 diplomatic setters raise. Outside
a save load that is all it does, and the bit is read only by the save writer. The walk touches every cache line of the
array — the single hottest function of the main thread, almost all of it waiting on memory. The patch lets it run on
the 1st of each month only (and always while a save loads): the game state is the same; a save records the statuses
changed during the month instead of during the day.

## `estates_monthly_validity` and `monthly_skip_dead_tags` (+5…7% together)

**Estates.** Every day, for every country, `UpdateEstates` evaluates the script condition of every estate type to add
the estates that became valid and remove those that no longer are (~3.6% of the main thread, all of it in the scripted
triggers). The patch keeps the daily call but, outside the country's own day of the month (the day the game itself uses
for the monthly part of estates), answers the condition with "valid exactly when the country already has the estate",
which makes the add/remove step do nothing. Estates therefore appear or disappear on the country's own day, up to a
month later than in vanilla. The other callers — reform changes, tag changes, new states, trading cities, estate
kingdoms — re-check at once, as in the game.

**Dead tags.** The monthly tick runs `CCountry::MonthlyUpdateSerial` for all ~1360 tags, about half of them without
provinces. For those it only ages the tag's own state (relations, temporary modifiers…); the parts that touch other
countries run for living countries only. The patch skips that call for tags without provinces: their state stays as it
was when they died. A released tag is created through `CreateCountry`, which runs its daily and monthly update itself.

## `heap` (+7% `mimalloc`, +12% more `mimalloc_large`)

The game holds ~2.8 GB on 4 KB pages, and its main thread spent ~17% of its cycles in page walks (TLB misses). The game's
static CRT allocates through four `kernel32` imports on the process heap. The patch points the `HeapAlloc` import of
`eu4.exe` at mimalloc and hooks `RtlFreeHeap`, `RtlReAllocateHeap` and `RtlSizeHeap` in ntdll for the whole process, so
a block the game allocated still goes back to mimalloc if another DLL frees it; other blocks go on to the real heap.
It must be in place before the game's CRT allocates anything, so it is installed from `DllMain` (`version.dll` is an
import of `eu4.exe` and loads before the game starts), and the mode is read in a TLS callback that runs before
mimalloc's own, so that large pages can be requested. With 2 MB pages page walks drop to ~0.6% of cycles. The game
computes exactly the same: only where its memory comes from changes.

Large pages need the "Lock pages in memory" right (`tools/grant_lock_pages.ps1`). Before mimalloc starts, EU4Perf
enables the right and takes one 2 MB page as a test; only then are large pages asked for. Without the right (or with
no free large page) `mimalloc_large` runs exactly as `mimalloc`, and the log says why. Until 1.0.3 mimalloc was asked
anyway: it only warned, then committed its memory 1 GB at a time (~0.9 GB more at the peak) and retried large pages
on every request. If mimalloc ever runs out of memory, the block comes from the Windows heap instead of failing
(and mimalloc is left alone for a second, so that a long load does not crawl).

## `prefetch` (~1%)

The daily serial loop takes one 40 KB country after another while the worker cores idle. A helper thread reads the next
two countries of the loop (one byte per 64-byte cache line) while the main thread works on the current one, so they are
in the shared L3 cache when their turn comes. Measured: the loop ~3.7% faster (~0.5 ms a day). It only reads; its reads
are guarded, since the array may be reallocated under it.

## What was tried and dropped

- Lock-free reads in `CFocalPoint::IsInactive` and a silent debug logger: they looked hot in a profiler mode that
  inflates the cost of locks; measured properly, no effect.
- Prefetching the monthly country loop: no effect.
- Updating small, peaceful countries less often ("LOD"): would give ~6% by delaying their AI; the AI is left as it is.

## Finding the game's code: signatures

The patches need 30 values from `eu4.exe`: functions to hook, the return addresses by which a hook recognises its
caller, a few globals (the game state pointer, the frame-interval table, two string literals), and two field offsets.
The stores do not ship one binary: the GOG `eu4.exe` 1.37.5 is built from a later fix branch than the Steam one, and
store-specific code makes a few functions differ — `CApplication::UpdateOneFrame` starts with an extra call on Steam,
and the idler classes have extra fields there, so `_pGameSpeed` and the application pointer sit at 0x418/0x330 instead
of 0x408/0x328. So the DLL uses no fixed addresses: for each value `src/SigTable.inc` holds a run of whole
instructions with the bytes that depend on the build masked out — call and jump targets, RIP-relative displacements,
array offsets from the image base, and the stack frame (`sub rsp, …`, where the frame pointer sits, `[rsp+…]`/`[rbp+…]`
offsets of locals, which move when a build inlines differently). Offsets from any other register are struct fields and
stay in the pattern, except for the two that differ: those are masked and read from the matched instruction. At start
the DLL searches `.text` for each (Boyer–Moore–Horspool on the longest fixed run, then the full pattern) and takes the
result from the match: the match itself for a function, the end of the `call` for a return address, the target of a
`call` for `UpdateOneFrame`, the instruction's displacement for a global or a field offset.

It refuses rather than guesses: every signature must match exactly once, every call site must call the function found
for it, every global must lie inside `eu4.exe` and every offset inside a plausible object, and on the GOG and Steam
builds every result must equal the value checked there. If any check fails, no game patch is installed. The other field
offsets are constants; every one of them was checked in both builds, in the same instructions of the same functions.

`tools/make_sigs.py` makes the signatures from the GOG `eu4.exe` (capstone) and checks them against the Steam one: the
window around each place grows instruction by instruction until it matches exactly once in both builds and gives the
expected value in both, then by up to two instructions of margin while it still does, never past the end of the
function. An Epic build was not available; it is found by the signatures alone.

## Measurement

`measure=1` times the day and its phases (`EU4Perf.log`, a line per game month and per year; `EU4Perf.csv`, a row per
month). Runs are compared by milliseconds per game day over whole months at speed 5, not by single-month days per
second, which vary by ±15%.
