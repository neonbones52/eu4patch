# Measuring

## How the README's numbers were taken

Observer mode, new game 1444, speed 5, 4 game years without pausing; days per second averaged over whole years
(1445–1448), on an Intel i5-9400F and, partially, an AMD Ryzen 7 9800X3D. The i5 row of the README is one quick sequence: vanilla (every
patch off, `startup=0`, `saves=0`, `heap=game`), 1.0.5 and 1.0.6 with the default settings, back to back, the camera, map zoom, even mouse position untouched. Drawing a frame costs differently from one session to another (10–25 ms per game day here), so numbers from different sessions are not compared closely: 1.1 (17.0–17.4 in later sessions) is given as a range.

- **Why speed 5.** Only speed 5 has no cap. Speeds 1–4 wait for the game's own timer (2, 1, 0.5 and 0.2 seconds per
  day), so there the patches show as speeds that hold their pace when the machine would otherwise fall behind (late
  game, big wars, slower CPUs), and at every speed as a shorter freeze at the start of each month: the monthly tick
  took 644 → 319 ms on the i5 (1.0.6; 1.1 spreads it over the month) and 295 → 184 ms on the 9800X3D (as of 1.0.3). Only `speed5_frame_interval` and
  `days_per_frame` are specific to speed 5.
- **Noise.** Observer games drift apart, so whole runs differ by about ±5% and single months by ±15%: compare whole
  years, or milliseconds per game day over many months.
- **Settings.** The release defaults: everything on, `heap=mimalloc_large` on large pages (if the right is granted, otherwise fallback to `mimalloc`),
  `speed5_frame_interval=0.5`, `days_per_frame=1`.
- **Patches measured one by one** in the same scenario on the i5, milliseconds per game day: `knowledge_index` −1.8,
  `parfor_pool` −1.6, trade nodes −0.6 of CPU, monthly country × country passes −1.3, fleet cannons −0.8, province
  modifiers −0.35; in the 1.0.5 → 1.0.6 runs above the tick went 48.1 → 45.5 ms per game day
  (+0.67 days/s). More later in the game, where trade ranges, trade nodes and army searches cost much more than in
  1444. For example, in my Crimea -> Golden Horde campaign, I've played all the way to 1577 in one session and didn't feel any lag spike during the league war.

`measure=1` times the day and its phases: a line per game month and a summary per year in `EU4Perf.log`, a row per
month in `EU4Perf.csv`.

## Measuring on your machine

`measure=1` measures the game with whatever `EU4Perf.ini` switches on, so a comparison takes two runs of the same
scenario: new game 1444, observer mode, speed 5, 3–4 game years without pausing, preferably with the same variables (the same map position and zoom level, mouse position, as little difference as possible between two runs)

1. Vanilla game: set in `EU4Perf.ini`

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
   work_spread=0
   heap=game
   measure=1
   ```

   Play, quit, and copy `EU4Perf.log` somewhere: the next start of the game overwrites it.
2. Patched: put back the release `EU4Perf.ini` (or your own settings), keep `measure=1`, same scenario.

The log has a line per game month and a summary per year (`== 1445: 365 days in 33.5 s = 10.90 d/s, …`). Compare whole
years, not single months. If you want to share your numbers, please say what CPU, RAM and which settings you ran it.
