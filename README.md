# EU4Perf

A `version.dll` for **Europa Universalis IV 1.37.5** (tested on GOG and Steam dist of EU4, Epic Games dists are **NOT** tested) that makes the game tick faster. Drop it next to
`eu4.exe`; delete it to go back to the vanilla game. No game files are changed.

Game days per second in observer mode, new game 1444, speed 5, averaged over 1445–1448, every patch on
(`tradition_refresh=1`, `days_per_frame=3`, `heap=mimalloc_large`):

| CPU | vanilla | EU4Perf |
|---|---|---|
| Intel i5-9400F | 7.9 | **17.3** (2.18× +9.4) |
| AMD Ryzen 7 9800X3D | 21.6 | **38.7** (1.80× +17.1) |

Measured at speed 5 because only speed 5 has no cap. Speeds 1–4 wait for the game's own timer (2, 1, 0.5 and 0.2
seconds per day), so there the patches show as speeds that hold their pace when the machine would otherwise fall
behind (late game, big wars, slower CPUs), and at every speed as a shorter freeze at the start of each month: the
monthly tick took 688 → 404 ms on the i5 and 295 → 184 ms on the 9800X3D. Only `speed5_frame_interval` and
`days_per_frame` are specific to speed 5.

Observer games drift apart, so runs differ by about ±5%. With the
defaults (`tradition_refresh=0`) expect a little less; with `days_per_frame=1` too, the i5 made 13.5 (1.71×).

## What it does

Each patch has its own switch in `EU4Perf.ini`. What the game does, what the patch changes and why it is safe:
[docs/PATCHES.md](docs/PATCHES.md).

| Patch | What it changes | Gain | What you may notice |
|---|---|---|---|
| `tradition_refresh` (**off by default**) | A change of army/navy tradition no longer rebuilds the whole country (knowledge, opinions, casus belli…), only the modifiers that read the tradition | +19% | the monthly tradition decay was also an incidental monthly refresh of every country; without it some cached values update when something changes instead of monthly: loan size, average unrest and autonomy (scripted triggers, reform progress), ships on trade/privateer missions, and AI countries' cached opinions of others ([details](docs/PATCHES.md#tradition_refresh-19-off-by-default)) |
| `speed5_frame_interval` | During the long monthly tick at speed 5 an intermediate frame is drawn every 0.25 s instead of every 0.05 s | +10% | the map refreshes less often during the month-change stutter |
| `days_per_frame` | At speed 5 up to 3 game days are computed (**NOT SKIPPED**) per drawn frame instead of exactly one | +15% | at speed 5 the map moves in steps (set `2` or `1` if you dislike it) |
| `diplomacy_change_monthly` | A daily walk over every country's relations that only clears a "changed" flag runs once a month | +3…8% | nothing (a save records the flag per month instead of per day) |
| `estates_monthly_validity` | Whether an estate may appear or must go is checked on the country's own day of the month, not daily | +5…7% together with the next | an estate can appear or vanish up to a month later; reform and tag changes still update at once |
| `monthly_skip_dead_tags` | The monthly update skips tags without provinces (~700 of ~1360) | | a dead tag's state is frozen; a released country is updated at once |
| `heap` | The game's memory comes from mimalloc instead of the Windows heap; `mimalloc_large` puts it on 2 MB pages | +7%, then +12% more | `mimalloc_large` needs a Windows right (below) and keeps ~3–4 GB of the game's memory locked in RAM |
| `prefetch` | A helper thread pulls the next countries of the daily loop into the CPU cache ahead of the main thread | ~1% | one core a bit busier |

Single player only. In multiplayer most patches switch themselves off, but `tradition_refresh` changes the game's
calculation and would desync you from players without it (it is off by default): **remove the DLL before playing multiplayer.**

## Install

1. Download the release zip and unpack `version.dll` and `EU4Perf.ini` next to `eu4.exe`
   (GOG: e.g. `C:\GOG Games\Europa Universalis IV\`; Steam: `…\steamapps\common\Europa Universalis IV\`).
2. Start the game as usual. `EU4Perf.log` appears next to `eu4.exe`: it should say `EU4Perf: … installed`.
3. **Highly recommended**: for the extra +12% - large pages. Run PowerShell **as administrator**, signed in as the user who plays, and switch (`cd`) to the folder containing the script:

   ```
   cd "C:\path\to\script\folder"
   powershell -ExecutionPolicy Bypass -File grant_lock_pages.ps1 -Grant
   ```

   Restart your PC. The `EU4Perf.ini` of the release already asks for large pages (`heap=mimalloc_large`); without
   the right the game simply stays on normal pages, exactly as `heap=mimalloc`. The log line `patch heap: …` says which pages the game got
   (`LARGE (2 MB) pages` when it worked). `grant_lock_pages.ps1` without arguments shows the state, `-Revoke` takes the right back.

**Uninstall:** delete `version.dll` (and `EU4Perf.ini`, `EU4Perf.log`).

## Settings

`EU4Perf.ini`, section `[patches]`; read when the game starts. Missing keys are added with their defaults.

| Key | Default | Vanilla behaviour |
|---|---|---|
| `tradition_refresh` | `0` | `0` |
| `speed5_frame_interval` | `0.25` (seconds) | `0` |
| `days_per_frame` | `3` | `1` |
| `diplomacy_change_monthly` | `1` | `0` |
| `estates_monthly_validity` | `1` | `0` |
| `monthly_skip_dead_tags` | `1` | `0` |
| `prefetch` | `1` | `0` |
| `heap` | `game` (the `EU4Perf.ini` in the release sets `mimalloc_large`) | `game` |
| `measure` | `0` | — |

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
   heap=game
   measure=1
   ```

   Play, quit, and copy `EU4Perf.log` somewhere: the next start of the game overwrites it.
2. Patched: put back the release `EU4Perf.ini` (or your own settings), keep `measure=1`, same scenario.

The log has a line per game month and a summary per year (`== 1445: 365 days in 33.5 s = 10.90 d/s, …`). Observer games
drift apart, so compare whole years, not single months: differences of about ±5% are noise.

## Known limitations

- Tested in observer mode (1444–1453) and in one normal campaign with every patch on (Muscovy, 1444–1450: wars,
  annexations, sieges). It felt like vanilla, and "popup and pause" messages pause the game on the very day they
  happen, also inside a `days_per_frame` step.
- With `days_per_frame>1` the screenshot key does not work at speed 5: press it while paused.
- **Ironman and achievements fully compatible.**
- Only 1.37.5. At start the DLL looks for 30 places in `eu4.exe` by their byte signatures (made from the GOG build).
  If any one is missing or ambiguous, no game patch is installed and the game runs as vanilla; the log says which.
  The `heap` patch needs no address of the game and works either way.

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
every build, unless the game is running. Dependencies: MinHook and mimalloc (vcpkg, static).

Code layout: `src/Game.h` holds every address and field offset of `eu4.exe` (each with how sure it is), `src/Sig.cpp`
finds the addresses by the signatures in `src/SigTable.inc`, `src/patches/` one file per patch, `src/measure/` the
optional measurement, `src/proxy/` forwards the real `version.dll` exports. `tools/make_sigs.py` regenerates
`SigTable.inc` from the GOG `eu4.exe` (Python with capstone).

## License

MIT, see [LICENSE](LICENSE). Third-party licenses: [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt).

Not affiliated with or endorsed by Paradox Interactive. Europa Universalis is a trademark of Paradox Interactive AB.
