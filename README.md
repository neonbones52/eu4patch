# EU4Perf

A `version.dll` that makes **Europa Universalis IV 1.37.5** faster: the game tick, start-up, autosaves. Put it with `EU4Perf.ini` next to
`eu4.exe`; delete it to get vanilla back. No game files are changed. Tested on GOG and Steam; confirmed working on Epic Games by a player (1.0.6).

**1.1 ships with everything on**; every patch has its own switch in `EU4Perf.ini`.

## Speed

Game days per second, observer mode, new game 1444, speed 5, averaged over 1445–1448:

| CPU | vanilla | EU4Perf 1.0.5 | EU4Perf 1.0.6 | EU4Perf 1.1 |
|---|---|---|---|---|
| Intel i5-9400F | 8.8 | 15.8 (1.79×, +7.0) | 16.4 (1.87×, +7.6) | **17.0–17.4** (1.9–2.0×, +8.2…8.6) |
| AMD Ryzen 7 9800X3D | 21.6 | 35.0 (1.62×, +13.4) | TBA | TBA |

Default settings; on the i5 vanilla, 1.0.5 and 1.0.6 were run back to back in one session, 1.1 in later ones.
**The monthly freeze is nearly gone:** the longest day of a month is 80 ms instead of 354 (1.0.6, median), the longest
day of a 4-year game 115–170 ms instead of 378.
Also: start-up old SATA SSD 26 → 13 s, old HDD 33 → 18 s;
autosave stutter 0.97 → 0.46 s.
Speeds 1–4 are capped by the game's timer, yet still feel much smoother. Method and how
to measure your machine: [docs/MEASURING.md][measuring].

## New in 1.1

- **Fixed: a crash on loading a save while a game is running** ([#4](https://github.com/neonbones52/eu4patch/issues/4)).
  It happened when an overlord subsidised its own subject: a bug of the game that mimalloc brings to light. Always on.
  [Why](https://github.com/neonbones52/eu4patch/blob/main/docs/PATCHES.md#the-crash-when-a-session-ends).
- **`work_spread`**: the monthly update of countries and provinces is spread over the month instead of freezing the game
  on the 1st; their modifiers and the armies' attrition and threat map are worked out on all cores; big wars start
  without a stutter. A departure from vanilla, see [Settings](#settings).

Earlier versions: [releases](https://github.com/neonbones52/eu4patch/releases).

## Install

1. Unpack `version.dll` and `EU4Perf.ini` next to `eu4.exe` (Steam: `…\steamapps\common\Europa Universalis IV\`).
2. Start the game. `EU4Perf.log` next to `eu4.exe` should say `EU4Perf: … installed`.
3. **Recommended, +12%: large pages.** In PowerShell **as administrator**, as the user who plays, in the script's
   folder:

   ```
   powershell -ExecutionPolicy Bypass -File grant_lock_pages.ps1 -Grant
   ```

   Restart the PC. The log then says `LARGE (2 MB) pages` (otherwise normal pages are used). No arguments: show the
   state; `-Revoke`: take the right back.

**Upgrade:** replace both files (an old ini keeps its values; missing keys get defaults). **Uninstall:** delete
`version.dll`, `EU4Perf.ini`, `EU4Perf.log`.

## Settings

`EU4Perf.ini`, section `[patches]`. **Exact** = the same game, only faster. How each patch works and why it is safe:
[docs/PATCHES.md][patches].

| Key | Patch default (vanilla game in brackets) | What it does | Gain (i5, 1444) | Effect on the game |
|---|---|---|---|---|
| [`tradition_refresh`][p-tr] | `1` (`0`) | A tradition change recalculates only what reads tradition | +19% | some cached values (loan size, average unrest) refresh when the country changes, not on a monthly timer; not noticed in play |
| [`speed5_frame_interval`][p-sfi] | `0.5` (`0`) | Speed 5: a frame every 0.5 s during the monthly tick, game draws frames every 0.05s, which prolongs the monthly freeze| +10% | fewer frames at month tick, which is negligible |
| [`days_per_frame`][p-dpf] | `1` (`1`) | Speed 5: up to N days computed (not skipped) per frame | +15% at `3` | the map moves in N-day steps |
| [`diplomacy_change_monthly`][p-dcm] | `1` (`0`) | A daily relations walk that only clears a flag runs monthly | +3…8% | none visible |
| [`estates_monthly_validity`][p-est] | `1` (`0`) | Estates' appear/vanish check runs monthly | +5…7% with the next | up to a month later |
| [`monthly_skip_dead_tags`][p-est] | `1` (`0`) | The monthly update skips tags without provinces | | a dead tag is frozen until released |
| [`trade_range_cache`][p-trc] | `1` (`0`) | Trade range answers kept up to 30 days | grows late | rarely an answer up to 30 days late |
| [`pops_pacing`][p-pops] | `1` (`0`) | Speed 5: Paradox's online services polled every 0.5 s | up to 2 ms/day | notifications up to 0.5 s later |
| [`modifiers_fast`][p-mf] | `1` (`0`) | Faster modifiers, army searches, trade nodes, fleet cannons, country pairs, province modifiers | −2.5 ms/day (cannons, pairs, provinces) | exact |
| [`knowledge_index`][p-ki] | `1` (`0`) | The daily "what do I know about others" pass reads indexes | −1.8 ms/day | exact |
| [`parfor_pool`][p-pp] | `1` (`0`) | The day's parallel loops on EU4Perf's own threads | −1.6 ms/day | exact |
| [`work_spread`][p-ws] | `1` (`0`) | The monthly update spread over the month, more of it and the army pass on all cores | longest day of a month 354 → 80 ms, +0.6…0.9 days/s | AI countries and provinces get their monthly update on a day of their own, yours on the 1st; details in the link |
| [`prefetch`][p-pre] | `1` (`0`) | A helper thread prefetches the next countries | ~1% | exact |
| [`startup`][p-st] | `1` (`0`) | The same loading with less work | menu 26 → 13 s | missing modifier pictures not logged |
| [`saves`][p-sv] | `1` (`0`) | Parallel save compression, faster loading | autosave 0.97 → 0.46 s | .eu4 bytes differ, content the same |
| [`heap`][p-heap] | `mimalloc_large` (`game`) | mimalloc on 2 MB pages; also `mimalloc`, `mimalloc_fixed` | +7%, +12% more | exact; ~3–4 GB locked in RAM |
| `measure` | `0` | A line per game month in `EU4Perf.log` and `EU4Perf.csv` for measuring the time ticks take | | — |

## Multiplayer

Single player only. Most patches switch off in multiplayer, but `tradition_refresh` does not and would desync you:
**remove the DLL for multiplayer** (or at least set `tradition_refresh=0`). Multiplayer is untested.

## Troubleshooting

- **A crash on loading a save while another game is running:** fixed in 1.1 for games with a subsidised subject, update.
- **Any other crash:** try `heap=mimalloc_fixed`, if it doesn't help set it to `heap=game` (game's default). Crashes with `heap=game` too are not the heap's: open an issue with the folder from
  `Documents\Paradox Interactive\Europa Universalis IV\crashes\`. [Why](https://github.com/neonbones52/eu4patch/blob/main/docs/PATCHES.md#heap).
- **Not installed?** `EU4Perf.log` says why. Only 1.37.5: the DLL finds 183 places in `eu4.exe` by byte signatures;
  if one is missing, the game runs as vanilla (on other builds than GOG and Steam the new ones of 1.1 may be missing:
  then only their patch stays off).
- With `days_per_frame` > 1, take screenshots while paused.

## Tested

Observer games and campaigns (Muscovy, Kazan to 1482, Crimea to 1577, ironman on GOG and Steam) play like vanilla. **Ironman and achievements
work.** Saves load in vanilla and [pdx.tools](https://pdx.tools). Exact patches were checked call by call against the
game's own code on GOG and Steam: no difference.

`work_spread` was played on GOG only so far. For Steam, the functions it touches and the ~1900 they call were compared
with GOG's instruction by instruction: the same, but for message windows and a few shifted interface fields. If something
looks wrong, set `work_spread=0` and open an issue.

## Building from source

Visual Studio 2022 or Build Tools (x64 MSVC), CMake ≥ 3.25, Ninja, [vcpkg](https://vcpkg.io) with `VCPKG_ROOT` set
(MinHook, mimalloc, libdeflate, zlib-ng; static). `build.bat` → `build\version.dll`; add
`-DEU4PERF_GAME_DIR="<game folder>"` on the first run to copy it next to `eu4.exe`. Code layout: [docs/PATCHES.md][code].

## License and thanks

GPL-3.0 since 1.0.4 ([LICENSE](LICENSE)); 1.0.0–1.0.3 stay under MIT. Third-party code and licenses:
[THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt).

Thanks to [nsYW](https://github.com/nsYW)'s [EU4 Performance Accelerator](https://github.com/nsYW/EU4-Perf-Accelerator)
(start-up, save and tick ideas; its script expander and PhysFS lookup cache in `third_party/nsyw/`) and to the Happy
Dwarf Team's [Bellows](https://github.com/happy-dwarf-team/bellows) (`knowledge_index` in `third_party/bellows/`, and
the ideas of several other patches). Some ideas of `work_spread` come from Pannoniae's EU4EX; the code is EU4Perf's own.
What comes from where: [docs/PATCHES.md][patches].

Not affiliated with or endorsed by Paradox Interactive. Europa Universalis is a trademark of Paradox Interactive AB.

[patches]: https://github.com/neonbones52/eu4patch/blob/main/docs/PATCHES.md
[measuring]: https://github.com/neonbones52/eu4patch/blob/main/docs/MEASURING.md
[code]: https://github.com/neonbones52/eu4patch/blob/main/docs/PATCHES.md#code-layout
[p-tr]: https://github.com/neonbones52/eu4patch/blob/main/docs/PATCHES.md#tradition_refresh
[p-sfi]: https://github.com/neonbones52/eu4patch/blob/main/docs/PATCHES.md#speed5_frame_interval
[p-dpf]: https://github.com/neonbones52/eu4patch/blob/main/docs/PATCHES.md#days_per_frame
[p-dcm]: https://github.com/neonbones52/eu4patch/blob/main/docs/PATCHES.md#diplomacy_change_monthly
[p-est]: https://github.com/neonbones52/eu4patch/blob/main/docs/PATCHES.md#estates_monthly_validity-and-monthly_skip_dead_tags
[p-trc]: https://github.com/neonbones52/eu4patch/blob/main/docs/PATCHES.md#trade_range_cache
[p-pops]: https://github.com/neonbones52/eu4patch/blob/main/docs/PATCHES.md#pops_pacing
[p-mf]: https://github.com/neonbones52/eu4patch/blob/main/docs/PATCHES.md#modifiers_fast
[p-ki]: https://github.com/neonbones52/eu4patch/blob/main/docs/PATCHES.md#knowledge_index
[p-pp]: https://github.com/neonbones52/eu4patch/blob/main/docs/PATCHES.md#parfor_pool
[p-ws]: https://github.com/neonbones52/eu4patch/blob/main/docs/PATCHES.md#work_spread
[p-pre]: https://github.com/neonbones52/eu4patch/blob/main/docs/PATCHES.md#prefetch
[p-st]: https://github.com/neonbones52/eu4patch/blob/main/docs/PATCHES.md#startup
[p-sv]: https://github.com/neonbones52/eu4patch/blob/main/docs/PATCHES.md#saves
[p-heap]: https://github.com/neonbones52/eu4patch/blob/main/docs/PATCHES.md#heap
