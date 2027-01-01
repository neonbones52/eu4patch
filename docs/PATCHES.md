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

## `tradition_refresh`

*+19%.*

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

**What it changes.** Nothing but the modifiers reads the tradition — but because tradition decays every month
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

Power projection, casus belli and the modifiers are unaffected: they have their own monthly updates; `tradition_refresh=0` brings the game's monthly refresh back.

## `speed5_frame_interval`

*+10%.*

Inside a day `RenderFrameIfNeeded` draws an extra frame whenever more than `gGameSpeedRenderInterval[speed]` seconds
passed since the last; at speed 5 that is 0.05 s, so the long monthly tick stopped for a frame every 0.05 s. The patch
sets that one value in the table to `speed5_frame_interval` seconds (0.5 by default). The table
is read only there.

## `days_per_frame`

*+15% with `3`; default `1`.*

At speed 5 the game runs exactly one day per main-loop frame, and a frame (GUI, map, render) costs ~20 ms, a fifth to
a quarter of a day. After a frame that queued a day the patch runs that day right away and queues the next, up to `days_per_frame - 1`
times; the last one runs at the start of the next frame as usual. Two things the game does between queueing and running
a day are done by hand (the session must send the posted command on to the server first). Running extra days in the
middle of the frame crashed the map render that followed, so they run only after the frame is complete. Stops when the
game is paused, the speed changes, or in multiplayer. Autosave is a flag handled in a later frame, so it is not lost.
The default is `1` (exactly the game's one day per frame): the game is fast
enough without this setting, but `2` or `3` still adds ~15% at speed 5.

## `diplomacy_change_monthly`

*+3…8%.*

`DailyUpdateSerialCheckDiplomacyChange` runs for every country every day and walks all its diplomatic statuses (72
bytes each, one per country in the database) to clear the `_bHasChanged` bit that ~35 diplomatic setters raise. Outside
a save load that is all it does, and the bit is read only by the save writer. The walk touches every cache line of the
array, the single hottest function of the main thread, almost all of it waiting on memory. The patch lets it run on
the 1st of each month only (and always while a save loads): the game state is the same; a save records the statuses
changed during the month instead of during the day.

## `estates_monthly_validity` and `monthly_skip_dead_tags`

*+5…7% together.*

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

## `heap`

*+7% with `mimalloc`, +12% more with `mimalloc_large`.*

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
no free large page) `mimalloc_large` runs exactly as `mimalloc`, and the log says why.

`heap=mimalloc_fixed` (not the default) sends blocks of 1 MB and more to the Windows heap and keeps the small
ones in mimalloc. The game reads some big arrays without a bounds check: a mod's province id beyond the map, for
example, makes it read past the end of the province array. In the Windows heap such a read lands in other allocated
memory and goes unnoticed, as in vanilla; in mimalloc a big block can end right at reserved but uncommitted memory, and
the same read crashes every time ([Bellows](https://github.com/happy-dwarf-team/bellows) found this with a mod).

### The crash when a session ends

Before 1.1 the game could crash on loading a save while another game was running, with every `heap` but `game`
(issue #4). It is a use after free in the game:

- When a session ends, `CDiplomacy::Clear` goes through each country's list of relations: it takes a relation and **the
  next node of the list**, disables the relation (which takes its node out of the list and frees it), deletes it and goes
  on with the node it took.
- Disabling a dependency (a vassal, a union…) also disables the subsidies between the two countries. If the overlord
  subsidises its subject and the subsidy stands right after the dependency in the list, the node taken in advance has just
  been freed.
- The Windows heap seems to leave the old contents there, so the game gets away with it. mimalloc writes a link of its
  free list into the first 8 bytes, where the pointer to the relation was: a call through garbage.

To see it without the fix: 1444, Aragon, give subsidies to Naples, save, load. `src/patches/DiplomacyClear.cpp` empties the
lists before the game's function does, always going on from the list's first node. It has no key and is always on;
`EU4Perf.log` has a `relations_clear` line whenever the game would have used a freed node.

## `prefetch`

*~1%.*

The daily serial loop takes one 40 KB country after another while the worker cores idle. A helper thread reads the next
two countries of the loop (one byte per 64-byte cache line) while the main thread works on the current one, so they are
in the shared L3 cache when their turn comes. Measured: the loop ~3.7% faster (~0.5 ms a day). It only reads; its reads
are guarded, since the array may be reallocated under it.

## `startup`

*To the main menu: old SATA SSD 26 → 13 s, old HDD 33 → 18 s.*

Start-up, from the first line of the game's logs to the main menu. The game loads the same things and ends up in the
same state; what changes is how much work it takes to get there. Every part below was checked against the game's own
code: with `startup_verify=1` (not written to the ini; add it by hand) each part also runs the game's code and logs
any difference. On GOG and Steam there were none.

- **The file checksum waits for the databases.** A worker hashes every file of `checksum_manifest.txt` while the
  loading thread reads the databases; every PhysFS open and close takes one global spin lock, so the two fought over
  it. The checksum now runs once the databases are loaded. Same files, same checksum (the main menu shows the same
  `491d` as vanilla). Idea and hook points: [EU4 Performance Accelerator](https://github.com/nsYW/EU4-Perf-Accelerator)
  by [nsYW](https://github.com/nsYW).
- **No call-stack dump in `CalculateNeighborPaths`** (it loaded the symbols of every module just to log a stack).
- **The modifier picture check does not spin** on a core while its queue is empty, and does not check the pictures:
  that check only reports missing ones to `error.log` (none in vanilla). Modders who want the report: `startup=0`.
- **Scripted effects and triggers are expanded in one pass.** At every call site the game turns the template back into
  text, rebuilding the whole text once per `$argument$`. The one-pass expander is EU4 Performance Accelerator's.
- **File lookups come from folder listings.** To find a file, PhysFS asks every search path (game, DLCs, user folder,
  mods) whether it has it - ~140 000 file-system queries, most for files that are not there. A folder is listed once
  and the answers come from the list, until loading ends. EU4 Performance Accelerator's cache, changed: file times are
  converted by the game's own function (local time zone), and the GOG user folder is covered.
- **Zip files are inflated by libdeflate** instead of PhysFS's miniz (DLC music, meshes). Same bytes.
- **Trigger ranks without rebuilding trees.** After loading, the game asks a profile for the rank of each of 2.3
  million triggers, copying each trigger's whole subtree for every one of its ancestors. The patch numbers each distinct
  tree once, bottom up, and looks the number up; the game's tree comparison decides equality the same way.
- **Music length on worker threads.** For every music track the game decompresses the whole `.ogg` only to read its length, on the main thread before loading starts. These
  calls run on worker threads, and the game waits for all of them before going on.

## `modifiers_fast`

*The same results, bit for bit. Fleet cannons, the monthly country passes and province modifiers together: −2.5 ms per
game day.*

A modifier (`CModifier`) is a list of (type, value) pairs. A *dense* one keeps type t in slot t for every t below
0x286 (~650 slots; an empty slot holds 0x286, `_MODIFIER_NONE_`), a *sparse* one only the pairs it has. The country's
total modifiers and much else are built by adding modifiers into each other with `CModifier::operator+=`, and the game
does it pair by pair: from a dense source it walks all ~650 slots, nearly all empty, and into a sparse destination it
finds each type by a linear search of the destination, so adding a dense modifier into a sparse one is quadratic. The
biggest case found in the profile: for the great power ranking, every month, the fleet score of every country counts
the cannons of every ship, and each ship's modifiers are built by adding the country's dense modifiers into a sparse
one (~1% of the main thread; `operator+=` all in all ~2%).

The patch (`src/patches/Modifiers.cpp`) does the same additions and appends in the same order, faster: the non-empty
slots of a dense source are found with SIMD (AVX2, SSE2 without it), and types are looked up in a per-thread index of
the destination. When the destination must grow, the game doubles its array as often as needed; the patch grows it
once, to the capacity that doubling would end with, with the game's own `operator new[]` and the array's own free, so
the array ends up the same: the same elements, size and capacity. Anything unusual (a modifier added to itself, a
negative type, a full list of added sources, a small sparse case with nothing to gain) is left to the game's code.

`CCountryCachedData::GetModifiers` - called whenever anything reads a country's modifiers, on every thread - first
looks up a TBB thread-local ("which country's modifiers is this thread calculating") and only then checks whether the
modifiers are being calculated at all. When they are not, the answer is the same whatever the lookup says, so the patch
checks that first (~0.75% of the main thread was the lookup).

Measured (i5-9400F, observer 1444–1448, `days_per_frame=1`): the monthly tick 403 → 383 ms and the longest day of the month 440 → 415 ms.

More parts (the ideas of all but the last come from [Bellows](https://github.com/happy-dwarf-team/bellows), MIT; the code here is EU4Perf's own):

- **`CModifier::GetValue`** scans a sparse modifier 8 (type, value) pairs a step with AVX2 (SSE2 without it) instead of
  one at a time; the same first match. Most reads go through the game's own index, so in 1444 this is ~0.1 ms a day; it
  grows with longer modifier lists.
- **A province's tolerance** (`CCountry::GetTolerance…`, called for every own province from the daily knowledge pass)
  copied the province's whole modifier list, with allocations, to read one value; it is read in place.
- **Army path searches.** The AI's daily target search, path search and listing of a unit's moves ask, for every
  province they consider, whether forts block the army (it builds the army's modifier list for one flag), its movement
  speed modifier and `CArmy::HaveAccess`. Within one search these do not change, so each is worked out once per unit
  (access once per province): in a 1444–1450 test with wars, 94%, 76% and 73% of these calls were answered from the
  search's memory, with no difference in 54 million compared answers.
- **The trade-node "downstream" test** (`CTradeNode::FindNodeDownStream`, AI merchants and colonisation, the best trade
  capital) walked the trade graph depth first without remembering visited nodes, so a node reachable along several
  paths was walked once per path (~1500 recursive calls per call in 1444). It walks each node once: the same answer
  (a node whose walk ended holds neither the target nor a way to it), 11–18 µs → 0.9 µs a call, ~0.6 ms of CPU a day.
- **Fleet cannons** (`CUnit::GetTotalNumOfCannons`). Every month the great power ranking counts the cannons of every
  ship, and for each ship the game builds its whole modifier list - drill, regiment category, mercenary company,
  admiral, then the country's ~650-slot modifiers and the flagship's merged in - only for `CShip::GetCannons` to read
  8 values. The patch builds the ship's own small part with the game's calls, adds to those 8 values what the merges
  would have added, and does `GetCannons`' arithmetic (32-bit, with its rounding): 44.6 → 1.8 µs per fleet, −0.8 ms
  per game day in 1444.
- **Monthly country × country passes.** Every month each of ~660 living countries walks all ~1380 tags - war
  reparations, casus belli and ~20 kinds of treaty expirations - and then its own relation rows (truces, spy networks,
  timed opinions). Of ~920 thousand pairs a month about **ten** change anything. The patch walks only the pairs where
  something can happen (the target is in one of the country's relation lists, has a casus belli or a spy network with
  it, or a "diplomacy descriptions are stale" flag that the UI may have cleared) and the rows where a truce, a spy
  network or an opinion can change, and calls the game's own functions for them in the game's order: 47 → 8 ms per
  month (−1.3 ms per game day), the month-change stutter 395 → 357 ms.
- **Province modifiers reset in place.** Every month each of the 3925 provinces rebuilds its modifiers: a fresh 9 KB
  object is built, moved into the province (which frees the ~53 strings and lists the province's modifiers held) and
  refilled from the database (which allocates them again). The patch resets the province's own members to the same
  empty state in their own buffers, so the refill mostly fits there; the calculation itself is the game's. 13.8 → 11.1
  µs per province (allocations 62 → 41, frees 62 → 3), −0.35 ms per game day.

With `tick_verify=1` (not written to the ini; add it by hand) every call also runs the game's code and compares the
results: no difference in observer games of 2–6 years (for the last three, on GOG + Steam: 18.7 + 27.3 thousand fleets,
112 + 90 million left-out country pairs, 206 + 202 thousand province recalculations compared member by member). The idea of a faster `operator+=` for dense modifiers comes from
[EU4 Performance Accelerator](https://github.com/nsYW/EU4-Perf-Accelerator) by [nsYW](https://github.com/nsYW); the
code here is EU4Perf's own.

## `knowledge_index`

*−1.8 ms per game day.*

**The game.** `CCountry::RefreshKnowledge` runs for a country whenever its "needs refresh" flag is up (wars, owner
changes, the monthly tick; ~16 times a game day in 1444). For every other living country (~660) it runs a pair body
(about twenty checks) and walks **all of that country's provinces** to set four bits of the relation row: does the other
country own provinces of my culture group, my cores, my claims, and provinces I could claim as colonies. 99% of these
pairs change nothing.

**The patch** is the code of [Bellows](https://github.com/happy-dwarf-team/bellows)' `knowledge_index` module (MIT,
`third_party/bellows/`, adapted): the four bits come from indexes (the country's own core and claim lists, checked
against the provinces; a list of provinces per culture group; the neighbours of the country's and its subjects'
provinces), kept up to date by hooks on the functions that change their inputs (owner, culture, tag changes, a game
start or load); a pair body whose branches are all shut is not run, only what it does in that case. A country the
indexes cannot answer for goes to the game. Measured on the i5: the pass 0.258 → 0.147 ms, −1.8 ms per game day; with
`tick_verify=1` no difference in 15.8 million pairs.

## `parfor_pool`

*−1.6 ms per game day.*

**The game.** Every parallel loop (`ParallelFor` over countries, provinces, decisions, the AI) starts the same way:
it allocates the loop's shared data, and for each of the machine's threads − 1 — whatever the number of items — a task
with its own heap objects, a lock of the task queue and a signal; then the tasks and the calling thread take one index
at a time from one atomic counter, and the caller spins until the last item ends. For small loops (a few thousand items
of a fraction of a microsecond) that costs as much as the work.

**The patch** runs the loops of the day's main thread (only those of the template's usual kind: no end callback, the
caller helps) on EU4Perf's own worker threads (the CPUs − 1): no allocation per loop, indices taken in chunks sized by
the measured cost of that call site (~3 µs of work a claim), a loop cheaper than waking the workers runs on the caller.
The caller returns when every item has finished. **Every item runs exactly once**, with the game's function, index and
abort flag, inside the game's "no random numbers here" guard; which thread runs which item already depends on the
machine in the game. Measured on the i5 (A/B by game day in one game): the loop over provinces 412 → 182 µs, the
opinion cache 177 → 146 µs, in all −1.6 ms per game day; with `tick_verify=1` every item ran exactly once. Idea and
claim protocol: [Bellows](https://github.com/happy-dwarf-team/bellows)' `parfor_pool`.

## `work_spread`

*The longest day of a month 354 → 80 ms (median; i5, against 1.0.6), 16.4 → 17.0–17.4 days/s.*

One key for six parts that do the game's own work on other days or on more cores. They are a departure from vanilla: the
same calculations, partly on another day or in another order, so a game goes its own way. All stand aside in multiplayer
and while a save loads.

- **The month by days.** On the 1st the game brings every country and province up to date in one go (319 ms in 1.0.6). Now
  the countries and provinces of human players are updated on the 1st as before, an AI country and its provinces each on a
  day of its own between the 2nd and the 28th, with the game's own functions in the game's order. Trade, ranks, wars and
  the papacy stay on the 1st. The day follows from the country's or province's number, so a save needs nothing extra; each
  one is updated exactly once a month, also when it changes hands. *What changes:* an AI country's income, manpower or
  prestige arrives on its day; war reparations may arrive up to a month later. A save made in the middle of a month
  and continued without the DLL (or the other way round) loses (or repeats) one monthly update for some AI countries, once.
- **Province modifiers on all cores.** The day's provinces go through the game's monthly function in three steps: its
  first part one by one, `CalculateModifier` of all of them in parallel, the rest one by one. 72 → 45 ms per month. Great
  projects, which provinces share, are brought up to date before the parallel step.
- **Country modifiers on all cores**, the same way: 194 → 135 ms per month. An overlord is worked out after its subjects,
  since they read each other's modifiers. Needs `modifiers_fast`.
- **Armies.** Attrition and the AI's threat map are worked out for all armies at once, in parallel, right after the
  countries' daily update: −1.5 ms per game day.
- **Army power weekly.** The strength of an AI country at peace, which only the AI's judgement of others, two triggers and
  the diplomacy windows read, is worked out every 7 days instead of daily: on average 0.1% off. Daily at war and for
  players. −0.95 ms per game day.
- **Wars start without a stutter.** When hundreds of countries must refresh on one day, their casus belli and opinion
  caches are spread over the next days (20 at most); what the event itself changed is updated at once by the game. The
  longest day of a 4-year game 300 → 170 ms.

With `tick_verify=1` the parallel parts are worked out again one by one and compared: no difference in 145 thousand
province, 34 thousand country and 407 thousand army calculations (GOG). `measure=1` logs a line per part and month. The
ideas of the armies' parallel pass and of parts of the spread month are from Pannoniae's EU4EX; the code is EU4Perf's own.

## `trade_range_cache`

*Small in 1444, grows in the late game.*

`CCountry::IsInTradeRange(country, province, threshold)` answers yes at once for the capital's area, otherwise walks
the provinces of the country and of the countries it is linked with, measuring each one's distance to the province.
In a late game this is a large share of the main thread ([Bellows](https://github.com/happy-dwarf-team/bellows) measured
17–25% in 1720); in 1444 it is small. The patch remembers the yes/no per (country, province, threshold) and asks the
game again when the country's number of provinces changes, a save is loaded, or 30 game days have passed. **A small
departure:** a change of range without a change of provinces (a range modifier, a new subject) can reach the answer up
to 30 days late — in a 5-year test 94% of the answers came from memory and 17 of 2.1 million were stale.
`trade_range_cache=0` turns it off. Not in multiplayer.

## `pops_pacing`

*Up to ~2 ms per game day while Paradox's online services are connected.*

The main loop pumps Paradox's online services (`pops_api.dll`: account, friends and chat, news, telemetry) twice a
frame. While the library has a connection up, each pump ends in a 1 ms wait for its sockets (`select`, or `Sleep(1)`
with none), and at speed 5 a frame follows every game day. The patch replaces `eu4.exe`'s import of
`POPS_RunCallbacks` and skips a call while the game runs at speed 5 in single player and that context was pumped less
than 0.5 s ago; menus, pauses, slower speeds and multiplayer keep the game's rate. Online callbacks can come up to 0.5 s
later. Measured: without a Paradox account connection the pump does not wait at all (nothing to gain); with one,
Bellows measured a few percent of a year. Rule: [Bellows](https://github.com/happy-dwarf-team/bellows)' `pops_pacing`.

## `saves`

*Autosave stutter 0.97 → 0.46 s.*

An autosave (ironman: every three months) runs entirely on the main thread, inside one frame: the game
serialises its state into memory (~40 MB, binary), compresses it into a zip in memory and writes the file. Measured
(i5-9400F, ironman 1444): ~590 ms serialising, ~335 ms compressing, ~4 ms writing, backing up and renaming.

- **Compression on all cores.** The game compresses with its built-in zlib 1.2.3 (level 3) on one thread. The patch
  cuts the data into 1 MB chunks and compresses them in parallel with zlib-ng, each chunk primed with the 32 KB before
  it (as pigz does), into one ordinary deflate stream: 335 → ~45 ms. **The compressed bytes of the save differ from
  vanilla's; what they decompress to is the same.** Checked: the stream decompresses to exactly the game's data and its
  CRC is the game's, and a save written with the patch loads in the game without the DLL. Idea (parallel deflate of the
  save): [EU4 Performance Accelerator](https://github.com/nsYW/EU4-Perf-Accelerator) by [nsYW](https://github.com/nsYW).
- **Numbers without text.** For ~1.9 million small numbers (1382 arrays, mostly countries') and ~0.5 million
  fixed-point values per save the game prints each number to text and parses it back before writing 6 binary bytes,
  with two virtual calls (the binary ironman format is an encoding layered on the text writer). The patch writes the
  same 6 bytes per number in one go: serialising ~590 → ~363 ms. Same bytes.
- **Loading: decompression by libdeflate** (the 40 MB gamestate: 124 → 30 ms). Same bytes.

- **No sleep at the end.** While the main thread saves, loads, rebuilds its caches or makes a random New World, a
  helper thread keeps the loading screen alive and sleeps 50 ms between updates; when the work is done the main thread
  waits for it to finish — the rest of its sleep, 25 ms on average. The patch wakes it instead: those waits took
  0.2 ms. Idea: [Bellows](https://github.com/happy-dwarf-team/bellows)' `save_wake`.

With `saves_verify=1` (not written to the ini; add it by hand) the game writes and reads saves itself and every part
is also run and compared with it; on GOG there were no differences. `saves=0` brings back the game's own saving.

## What was tried and dropped

- Lock-free reads in `CFocalPoint::IsInactive` and a silent debug logger: they looked hot in a profiler mode that
  inflates the cost of locks; measured properly, no effect.
- Prefetching the monthly country loop: no effect.
- Updating small, peaceful countries less often ("LOD" approach): would give ~6% by delaying their AI; AI is left untouched.
- Skipping the monthly recalculation of provinces whose modifiers do not change: 56% of them change nothing in a
  month, but which ones depends on the date (winter, monsoon), armies and scripted conditions, so it cannot be known
  without doing the work, which is diminishing returns at this point.

## Finding the game's code: signatures

The patches need 183 values from `eu4.exe`: functions to hook or call, the return addresses by which a hook recognises
its caller, a few places inside functions (for `knowledge_index`, the monthly country passes and the province modifiers), a few globals (the game state pointer, the
frame-interval table, string literals), and two field offsets.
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
builds every result must equal the value checked there. If any check fails, no game patch is installed.
On a build that is neither of the two, the 31 addresses of `work_spread` and of the crash fix may be missing: then only the
patch that needs them stays off. The other field
offsets are constants; every one of them was checked in both builds, in the same instructions of the same functions.

`tools/make_sigs.py` makes the signatures from the GOG `eu4.exe` (capstone) and checks them against the Steam one: the
window around each place grows instruction by instruction until it matches exactly once in both builds and gives the
expected value in both, then by up to two instructions of margin while it still does, never past the end of the
function. The Epic Games build is found by the signatures alone; a player confirmed that 1.0.6 works
there (EU4 1.37.5.0, all its 150 signatures found, issue #5); 1.1 has not been tried there yet.

## Code layout

`src/Game.h` holds every address and field offset of `eu4.exe` (each with how sure it is), `src/Sig.cpp` finds the
addresses by the signatures in `src/SigTable.inc`, `src/patches/` has one file per patch (`startup` has several),
`src/MidHook.cpp` hooks in the middle of a function, `src/measure/` is the optional measurement, `src/proxy/` forwards
the real `version.dll` exports, `third_party/nsyw/` is code from EU4 Performance Accelerator and `third_party/bellows/`
code from Bellows (`knowledge_index`). `tools/make_sigs.py` regenerates `SigTable.inc` from the GOG and Steam
`eu4.exe` (Python with capstone).

## Measurement

How the numbers in the README were taken, and how to measure your own machine: [MEASURING.md](MEASURING.md).
