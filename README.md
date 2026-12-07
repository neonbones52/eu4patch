# EU4Perf

A `version.dll` for **Europa Universalis IV 1.37.5** (tested on the GOG and Steam builds; Epic Games builds are **NOT**
tested) that makes the game tick faster. Drop it next to `eu4.exe`; delete it to go back to the vanilla game. No game
files are changed.

**1.0.5 ships with everything on.** Every patch has its own switch in `EU4Perf.ini`; if you want the game as close to
vanilla as possible, turn the ones marked below down yourself.

Game days per second in observer mode, new game 1444, speed 5, averaged over 1445–1448:

| CPU | vanilla | EU4Perf 1.0.4, `days_per_frame=1` (default, recommended) | EU4Perf 1.0.3, `days_per_frame=3` (max simulation speed at the expense of frame rate) |
|---|---|---|---|
| Intel i5-9400F | 7.9 | **16.0** (2.02×, +8.1) | 17.3 (2.18×, +9.4) |
| AMD Ryzen 7 9800X3D | 21.6 | not measured yet | 38.7 (1.80×, +17.1) |

1.0.4 was measured with the settings that are 1.0.5's defaults (`tradition_refresh=1`, `heap=mimalloc_large`,
`speed5_frame_interval=0.5`, `days_per_frame=1`). **1.0.5 has not been timed as a whole yet**; its new patches were
measured one by one in the same scenario on the i5: −1.8 ms per game day (`knowledge_index`), −1.6 ms (`parfor_pool`),
−0.6 ms of CPU (trade nodes), together roughly another 5–7% on a ~47 ms day — and more later in the game, where trade
ranges, trade nodes and army searches cost much more than in 1444.

Measured at speed 5 because only speed 5 has no cap. Speeds 1–4 wait for the game's own timer (2, 1, 0.5 and 0.2
seconds per day), so there the patches show as speeds that hold their pace when the machine would otherwise fall
behind (late game, big wars, slower CPUs), and at every speed as a shorter freeze at the start of each month: the
monthly tick took 688 → 383 ms on the i5 (1.0.4) and 295 → 184 ms on the 9800X3D. Only `speed5_frame_interval` and
`days_per_frame` are specific to speed 5.

Observer games drift apart, so runs differ by about ±5%. With `tradition_refresh=0` and `days_per_frame=1` the i5
made 13.5 (1.71×) on 1.0.3.

**New in 1.0.5:**
- **Everything on by default**, `tradition_refresh` (+19%) included, `heap=mimalloc_large` and
  `speed5_frame_interval=0.5`; `days_per_frame=1` stays the default (one day per frame, as in vanilla).
- **Steam gets every patch.** All 119 places the DLL looks for are found in both the GOG and the Steam builds.
- New tick patches (several of them ideas of [Bellows](https://github.com/happy-dwarf-team/bellows), thanks!):
  `knowledge_index` (a country's daily "what do I know about the others" pass from indexes), `parfor_pool` (the game's
  parallel loops of the day on EU4Perf's own threads), `trade_range_cache`, and in `modifiers_fast` faster modifier
  reads, army path searches that work out an army's modifiers once per search, and the trade-node "downstream" test
  without walking the same nodes again and again. `pops_pacing` paces Paradox's online services at speed 5.
- Saves and loads end ~25 ms sooner each (`saves`: the loading-screen thread is woken instead of finishing its sleep).

## What it does

Each patch has its own switch in `EU4Perf.ini`. What the game does, what the patch changes and why it is safe:
[docs/PATCHES.md](docs/PATCHES.md).

| Patch | What it changes | Gain | What you may notice |
|---|---|---|---|
| `tradition_refresh` | A change of army/navy tradition no longer rebuilds the whole country (knowledge, opinions, casus belli…), only the modifiers that read the tradition | +19% | the monthly tradition decay was also an incidental monthly refresh of every country; without it some cached values update when something changes instead of monthly: loan size, average unrest and autonomy (scripted triggers, reform progress), ships on trade/privateer missions, and AI countries' cached opinions of others ([details](docs/PATCHES.md#tradition_refresh-19)) |
| `speed5_frame_interval` | During the long monthly tick at speed 5 an intermediate frame is drawn every 0.5 s instead of every 0.05 s | +10% | the map refreshes less often during the month-change stutter |
| `days_per_frame` (**1 = off**) | At speed 5 up to N game days are computed (**NOT SKIPPED**) per drawn frame instead of exactly one | +15% with `3` | at speed 5 the map moves in steps of N days |
| `diplomacy_change_monthly` | A daily walk over every country's relations that only clears a "changed" flag runs once a month | +3…8% | nothing (a save records the flag per month instead of per day) |
| `estates_monthly_validity` | Whether an estate may appear or must go is checked on the country's own day of the month, not daily | +5…7% together with the next | an estate can appear or vanish up to a month later; reform and tag changes still update at once |
| `monthly_skip_dead_tags` | The monthly update skips tags without provinces (~700 of ~1360) | | a dead tag's state is frozen; a released country is updated at once |
| `heap` | The game's memory comes from mimalloc instead of the Windows heap; `mimalloc_large` puts it on 2 MB pages | +7%, then +12% more | `mimalloc_large` needs a Windows right (below) for its extra 12% and then keeps ~3–4 GB of the game's memory locked in RAM |
| `prefetch` | A helper thread pulls the next countries of the daily loop into the CPU cache ahead of the main thread | ~1% | one core a bit busier |
| `startup` | Start-up to the main menu: the same loading with less work - file lookups from folder listings, one-pass script expansion, libdeflate for zip files, trigger ranks without rebuilding trees, music length on worker threads, the file checksum after the databases | GOG: 26 → 13 s to the menu (with `heap`), Steam: 33 → 18 s | modders: missing modifier pictures are no longer reported in error.log (`startup=0` brings it back) |
| `modifiers_fast` | Modifiers are added, read and searched faster: `CModifier::operator+=` skips the empty slots of the ~650-slot arrays, a sparse modifier is scanned 8 pairs a step, a province's tolerance is read without copying its modifier list, an army path search works out each army's modifiers and access once per search, the trade-node "downstream" test walks each node once | 1.0.4: +8% at the same settings; 1.0.5 adds more, mostly later in the game | nothing: the same result, bit for bit |
| `knowledge_index` | A country's daily pass over every other living country ("cores, claims, culture group, colonial claims there") reads them from indexes instead of walking all of each country's provinces | −1.8 ms per game day on the i5 (the pass 0.26 → 0.15 ms) | nothing: the same result (checked on 15.8 million pairs) |
| `parfor_pool` | The game's parallel loops of the day (AI, opinions, provinces…) run on EU4Perf's own threads in chunks sized by measured cost, without the game's per-loop task allocations and signals | −1.6 ms per game day on the i5 | nothing: every item runs exactly once, as with the game's pool |
| `trade_range_cache` | "Is this province in this country's trade range?" (a walk over all of the country's provinces) is remembered for up to 30 game days or until the country gains or loses a province | small in 1444, grows in the late game | a trade range change without a province change (e.g. a range modifier) can reach the answer up to 30 days late: 17 of 2.1 million answers in a 5-year test |
| `pops_pacing` | At speed 5 in single player, Paradox's online-service pump (account, friends, news, telemetry) runs at most every 0.5 s instead of twice a frame | ~0 when not signed in; up to ~2 ms per day when its connection is up | online notifications can come up to 0.5 s later |
| `saves` | Saving: the save is compressed on all cores (zlib-ng) and numbers are written without a round trip through text; loading: the save is decompressed by libdeflate; the loading-screen thread is woken at the end instead of finishing its 50 ms sleep | autosave stutter 0.97 → 0.46 s; −25 ms per save and load | the compressed bytes of the .eu4 differ from vanilla's (the content is the same; vanilla loads such saves) |

Single player only. In multiplayer most patches switch themselves off, but `tradition_refresh` changes the game's
calculation and would desync you from players without it: **remove the DLL before playing multiplayer** (or at least
set `tradition_refresh=0`).

## Install

1. Download the release zip and unpack `version.dll` and `EU4Perf.ini` next to `eu4.exe`
   (GOG: e.g. `C:\GOG Games\Europa Universalis IV\`; Steam: `…\steamapps\common\Europa Universalis IV\`).
2. Start the game as usual. `EU4Perf.log` appears next to `eu4.exe`: it should say `EU4Perf: … installed`.
3. **Highly recommended**: for the extra +12% - large pages. Run PowerShell **as administrator**, signed in as the user who plays, and switch (`cd`) to the folder containing the script:

   ```
   cd "C:\path\to\script\folder"
   powershell -ExecutionPolicy Bypass -File grant_lock_pages.ps1 -Grant
   ```

   Restart your PC. `heap=mimalloc_large` (the default) asks for large pages; without the right the game simply stays
   on normal pages, exactly as `heap=mimalloc`. The log line `patch heap: …` says which pages the game got
   (`LARGE (2 MB) pages` when it worked). `grant_lock_pages.ps1` without arguments shows the state, `-Revoke` takes the right back.

**Upgrading:** replace `version.dll` and `EU4Perf.ini`. An old `EU4Perf.ini` still works, but it keeps its own values
(e.g. `tradition_refresh=0`); missing keys are added with the new defaults.

**Uninstall:** delete `version.dll` (and `EU4Perf.ini`, `EU4Perf.log`).

## Settings

`EU4Perf.ini`, section `[patches]`; read when the game starts. Missing keys are added with their defaults.

| Key | Default | Vanilla behaviour |
|---|---|---|
| `tradition_refresh` | `1` | `0` |
| `speed5_frame_interval` | `0.5` (seconds) | `0` |
| `days_per_frame` | `1` | `1` |
| `diplomacy_change_monthly` | `1` | `0` |
| `estates_monthly_validity` | `1` | `0` |
| `monthly_skip_dead_tags` | `1` | `0` |
| `prefetch` | `1` | `0` |
| `startup` | `1` | `0` |
| `saves` | `1` | `0` |
| `modifiers_fast` | `1` | `0` |
| `knowledge_index` | `1` | `0` |
| `trade_range_cache` | `1` | `0` |
| `pops_pacing` | `1` | `0` |
| `parfor_pool` | `1` | `0` |
| `heap` | `mimalloc_large` | `game` |
| `measure` | `0` | — |

Strictly vanilla results: `tradition_refresh`, `diplomacy_change_monthly`, `estates_monthly_validity`,
`monthly_skip_dead_tags`, `trade_range_cache` and `pops_pacing` are the switches that change something you could in
principle notice (see the table above); the others give the same game, faster.

`measure=1` writes a line per game month to `EU4Perf.log` (days per second, milliseconds per game day by phase) and a
row per month to `EU4Perf.csv`. Useful when you report your numbers: play a few years as observer at speed 5 without pausing.

## Measuring on your machine

`measure=1` measures the game with whatever `EU4Perf.ini` switches on, so a comparison takes two runs of the same
scenario: new game 1444, observer mode, speed 5, 3–4 game years without pausing.

1. Vanilla: set in `EU4Perf.ini`

   ```
   tradition_refresh=0
   speed5_frame_interval=0
   days_per_frame=1
   diplomacy_change_monthly=0
   estates_monthly_validity=0
   monthly_skip_dead_tags=0
   prefetch=0
   modifiers_fast=0
   knowledge_index=0
   trade_range_cache=0
   pops_pacing=0
   parfor_pool=0
   heap=game
   measure=1
   ```

   Play, quit, and copy `EU4Perf.log` somewhere: the next start of the game overwrites it.
2. Patched: put back the release `EU4Perf.ini` (or your own settings), keep `measure=1`, same scenario.

The log has a line per game month and a summary per year (`== 1445: 365 days in 33.5 s = 10.90 d/s, …`). Observer games
drift apart, so compare whole years, not single months: differences of about ±5% are noise.

## Known limitations

- Tested in observer mode (1444–1453) and in normal campaigns with every patch on: Muscovy 1444–1450 (1.0.3; wars,
  annexations, sieges), Kazan 1444–1482 on GOG and one ironman year on Steam (1.0.4). It felt like vanilla, and
  "popup and pause" messages pause the game on the very day they happen, also inside a `days_per_frame` step. Saves
  written with the DLL (GOG and Steam) load in vanilla and open in [pdx.tools](https://pdx.tools). The new patches of
  1.0.5 were checked against the game's own code in observer games of 2–5 years (every answer, or every item, compared:
  no difference), on GOG and Steam.
- With `days_per_frame>1` the screenshot key does not work at speed 5: press it while paused.
- **Ironman and achievements fully compatible.**
- Only 1.37.5. At start the DLL looks for 119 places in `eu4.exe` by their byte signatures (made from the GOG build,
  checked against the Steam build). If any one is missing or ambiguous, no game patch is installed and the game runs as
  vanilla; the log says which. The `heap` patch needs no address of the game and works either way.

## Epic Games EU4 builds

Tested on the GOG and Steam builds only. To check yours:

1. Install as above, start the game, load or start a game and let it run a little at speed 5, quit.
2. Open `EU4Perf.log`. The lines that matter: `eu4.exe: TimeDateStamp …`, `signatures: …`, and the last one,
   `EU4Perf: … installed` (or why not).
3. If not installed, post these lines in a comment to a reddit post or as a GitHub issue, with your store. If it says `installed`, a few years at speed 5 with `measure=1` and
   the resulting `EU4Perf.log` tell how much faster your machine runs.

## Building from source

Visual Studio 2022 (or Build Tools) with the x64 MSVC toolset, CMake ≥ 3.25, Ninja, and [vcpkg](https://vcpkg.io)
(`VCPKG_ROOT` set). Then:

```
build.bat
build.bat -DEU4PERF_GAME_DIR="C:/GOG Games/Europa Universalis IV"
```

The first form builds `build\version.dll`; the second (first configure only) also copies it next to `eu4.exe` after
every build, unless the game is running. Dependencies: MinHook, mimalloc, libdeflate and zlib-ng (vcpkg, static).

Code layout: `src/Game.h` holds every address and field offset of `eu4.exe` (each with how sure it is), `src/Sig.cpp`
finds the addresses by the signatures in `src/SigTable.inc`, `src/patches/` one file per patch (`startup` has several),
`src/MidHook.cpp` hooks in the middle of a function, `third_party/nsyw/` code from EU4 Performance Accelerator,
`third_party/bellows/` code from Bellows (`knowledge_index`), `src/measure/` the optional measurement, `src/proxy/`
forwards the real `version.dll` exports. `tools/make_sigs.py` regenerates `SigTable.inc` from the GOG and Steam
`eu4.exe` (Python with capstone).

## License

GPL-3.0 since 1.0.4, see [LICENSE](LICENSE). Versions 1.0.0–1.0.3 were released under the MIT license and stay
under it. Third-party licenses: [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt).

Thanks to [nsYW](https://github.com/nsYW) and [EU4 Performance Accelerator](https://github.com/nsYW/EU4-Perf-Accelerator),
an independent project of the same kind: several start-up, save and tick ideas here come from it (the file checksum
after the databases, parallel save compression, the faster `CModifier::operator+=`), and from 1.0.4 on some of its
code is used, with attribution, in `third_party/nsyw/` (its SDK under GPL-3.0, its thin layer under MIT): the
one-pass script expander and the PhysFS lookup cache.

Thanks to the Happy Dwarf Team and [Bellows](https://github.com/happy-dwarf-team/bellows) (MIT), another independent
project of the same kind: `knowledge_index` is its code (in `third_party/bellows/`, adapted), and the ideas behind the
faster modifier reads, the army search memo, the trade range and trade-node patches, `parfor_pool`, `pops_pacing` and
the save wake-up come from it (the code here is EU4Perf's own). Which part comes from where:
[docs/PATCHES.md](docs/PATCHES.md) and [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt).

Not affiliated with or endorsed by Paradox Interactive. Europa Universalis is a trademark of Paradox Interactive AB.
