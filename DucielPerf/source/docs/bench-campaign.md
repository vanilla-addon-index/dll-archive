# Benchmark campaigns (1.0)

A night of replay benchmarks without anyone at the computer: a list of experiments on
one or several recordings, run in a balanced order, that keeps going when a game fails,
and one report at the end with a part per recording. Built for the v1.0 defaults: which
features to turn on, and the gain of each, on the fights where each one matters.

Pieces:

| Piece | What it does |
|---|---|
| `Replays\bench.txt` second line `@start-end` (DLL) | a window by time instead of a marked fight |
| `Replays\bench.txt` third line `variants: ...` (DLL) | several sets of live settings in one game session, in balanced order |
| new `bench_runs.csv` columns (DLL) | CPU per frame, other programs' load, focus, run number in the game, tag, world load time, window start |
| `tools\bench-campaign.ps1` | the queue: starts the games, watches the results, kills and retries, keeps state |
| `tools\campaign-night.json` | a night on five recordings (BWL 3 Dec: Razorgore, Vael, Nefarian; BWL 26 Nov: Firemaw; ZG 26 Nov: Hakkar), about 7 h |
| `tools\campaign-v1.json` | the v1.0 campaign on one recording (the first form, still read) |
| `tools\bench-analyze.py` | the report: every variant against base, with a 95% interval, a part per segment |

## Running one

```powershell
# the plan and how long it takes (starts nothing)
powershell -ExecutionPolicy Bypass -File tools\bench-campaign.ps1 -Campaign tools\campaign-night.json -DryRun
# the night: stops starting games after 8 h
powershell -ExecutionPolicy Bypass -File tools\bench-campaign.ps1 -Campaign tools\campaign-night.json -Hours 8
# the report again, by hand
python tools\bench-analyze.py --dir D:\OctoWoW\Replays\Results\campaign_night-5rec
```

Everything goes to `Replays\Results\campaign_<name>\`: `campaign.log` (every game, run,
kill and wait), `state.json` (what is done), `variants_<segment>.<experiment>.json`,
`fail_*.log` (`ducielperf.log` of each failed game), `report.md` / `report.json`.

Before a night: the game closed, the account saved on the login screen with a login
addon (`netplay_autologin` presses Enter, it never types a password), `d3d9.presentInterval
= 0` in `dxvk.conf` and `scriptProfile 0` (the script warns about both), Windows Update
paused, nothing scheduled that restarts the computer, and **the other programs closed**:
Discord, NVIDIA Broadcast, browsers, video players (the script lists the ones it sees in
its log). Measured 2 Dec with them open and the computer in use: three runs of one fight
read 8.8, 12.3 and 10.2 ms (`gpuFrame` 3.3 to 6.4 ms for the same replay), against
6.73-6.76 ms for 13 runs of the same fight with the computer idle (1-2 am, 2 Dec). The script keeps the display and
the computer awake while it runs (a locked or sleeping screen changes how frames are
presented). Do not touch the mouse: runs where the cursor moved, the game window lost the
front or other programs used 5% or more of the cores are flagged and left out of the report.

## Campaign file

```json
{
  "name": "night-5rec", "game": "D:\\OctoWoW", "order": "interleave",
  "run_s": 130, "login_run_s": 100, "stall_min": 8,
  "cfg": { "framestats": 1, "scripttime": 0, "uimerge": 1, "fxcache": 0, "...": 0 },
  "segments": [
    { "name": "nef", "recording": "2026-12-03_195606.bin", "fight": 10, "run_s": 205,
      "note": "render, damage numbers",
      "experiments": [
        { "name": "render", "mode": "session", "runs": 12, "sessions": 2,
          "variants": ["base", "m2animlod=0", "fxcache=1", "ft_merge=1"] } ] },
    { "name": "ony", "recording": "2026-11-26_195731.bin", "start": "131:15", "end": "135:51",
      "cfg": { "uimerge": 1 },
      "experiments": [
        { "name": "ui", "mode": "session", "runs": 8, "sessions": 2, "variants": ["base", "uimerge=0"] },
        { "name": "threads", "mode": "login", "runs": 6, "sessions": 2, "variants": ["base", "m2anim_threads=0"] } ] }
  ]
}
```

- **Segments**: a recording (`recording`, a file in `Replays`) and the part of it to
  measure, with its own experiments, `run_s` and `cfg`. `name`: letters, digits, `_`
  and `-`; the rows' tag is `<segment>.<experiment>`.
  - `fight`: the marked fight, from 1, in the recording's order: the n-th fight of
    DucielReplay's *Fight* button (`Fight 10/10: Nefarian at 65:27`).
  - or `start` and `end` (or `start` and `length`): a time window, in seconds (`550`) or
    `m:ss` / `h:mm:ss` (`"9:10"`), on **DucielReplay's clock**: the fight list's "at
    65:27" and the watch bar's time count from the first frame in the world after the
    recording's first world entry. Marks are not used. The window must lie after a
    world entry and before the recording's end; a world change inside it ends it there.
    For a part of a fight (Nefarian's phase 2), a stretch with no boss (the walk between
    two bosses), or a recording without marks.
  - `note`: a word on what the segment is for, in the plan and the report.
- `run_s`: about how long a run takes, for the plan and the time without a new row
  before a game counts as stuck (twice `run_s` plus 2 minutes, at least `stall_min`).
  About the window plus 30 s: 205 for the 175 s Nefarian fight, 130 for the 103 s
  Firemaw.
- `cfg` goes into `ducielperf.cfg` for every game of the campaign (over the player's own
  file), then the segment's `cfg`, then the experiment's. It pins the baseline: the
  defaults being judged, and the diagnostics that cost time switched off (`scripttime`,
  `alloctrack`, `watchdog`); `framestats` stays on for the `/dperf wr` parts. Every key a
  variant sets must have a value there or in the player's file: each variant is written
  out in full (`base` gets those values), so the result does not depend on the value the
  game started with. Checked at the start (a missing key stops the script then, not at
  3 am).
- **`session`** experiments: `sessions` games of `runs` measured runs each, plus one
  warm-up run per game (left out). The variants are switched live by the DLL before each
  run. The game starts with every key at a non-zero value some variant gives it, so its
  code is installed (a hook that was not installed at startup cannot be switched on live:
  such a run says `variant_ok=0` and is left out). So "off" here is "installed but off".
  Use a multiple of 2 x the variant count for `runs` (balanced order, below; the script
  warns otherwise). Up to 16 variants of up to 16 keys.
- **`login`** experiments: one run per game, `runs` measured runs plus one warm-up first.
  The script writes each run's variant into `ducielperf.cfg` before starting the game.
  For settings read only at startup (`m2anim_threads`, `mousepick_ms`, `gcdefer_group`,
  `strbuf`, `os_*`) and for load times (`load_ms`). About 100 s a run on a short fight.
  `sessions` spreads its games over that many turns (below).
- `order`: `interleave` (the default) or `sequential`.
- The first form, one `recording` and `fight` with `experiments` at the top (0.9.70,
  `tools\campaign-v1.json`), is still read: one segment without a name, tags are the
  experiment names as before.

### Order

`interleave`: the campaign goes in turns. Each turn gives every experiment not done one
game (a login experiment `(runs + 1) / sessions` games), segment after segment in the
file's order, then the next turn goes backward (A B C, C B A, A B C...), as the variants
inside a game (below). With `sessions: 2`, each experiment has a game early in the night
and one late, so what drifts through the night (the computer's temperature, Windows'
background work, the server) is spread over every segment and every experiment; and if
the night ends early, every segment has some results instead of the last ones none.
`sequential`: each experiment to its end, in the file's order (0.9.70's order).

### Progress and resume

Progress is counted from `bench_runs.csv`: the measured rows with the experiment's tag
(session mode: not the warm-up of a game). A game cut short (crash, kill) leaves its
rows; the experiment's next game makes only the runs still missing. Started again after
a reboot or a closed window, the campaign carries on: `state.json` skips what is done
and skipped, and the rows already in the CSV count. `-Restart` starts from zero (new
backups, state cleared; the old rows still count: give the campaign a new `name` for a
clean set). `-Only nef,ony.ui` runs some segments or experiments only.

## What survives what

| Event | What happens |
|---|---|
| Logged out to the character screen right after each world entry (the night of 4 Dec: from 05:10, every game of three recordings; cause unknown, server side) | the DLL's autologin gives up after 3 world entries and logs it; the script sees that line in `ducielperf.log` within 15 s and kills the game (it used to wait 15 min for a row), keeps the log, and goes to the next experiment |
| The DLL refuses the window (`benchmark not started: ...`: no such fight, window after the recording's end or before its first world entry) | the game is killed at once and the segment's experiments are skipped: the same refusal would come every time |
| A time window and a DLL older than this one (it reads `@...` as fight 1) | its rows have no `window_start_s`: the segment is skipped with an error in the log; the report leaves such rows out |
| Login refused, server restarting, game crash, a dialog that never closes | no new row for twice `run_s` + 2 min (at least `stall_min`; the first row of a game gets 7 more for the start and login): the game (and its WerFault dialog) is killed and `ducielperf.log` kept |
| A failed game | the next experiment starts at once; from the second failed game in a row (any experiment) the script waits 2, 5, 10, 20, then 30 min before each game. An experiment is skipped after `-MaxFailures` (5) failed games of its own in a row |
| A game that ends after some of its runs | the runs it made count; the experiment's next game makes the rest |
| Autologin, logged out to the character screen once | the DLL enters the world again while the benchmark has not started (at most 3 world entries a game) |
| An error in the script itself (a file held by another program...) | logged, counted as a failed game; the campaign goes on |
| The script itself stopped (reboot, closed window) | start it again: what is done stays done, what is missing is made |
| Addons logging the replayed fights (ChronicleCompanion's raid log, PerfLog, MessageBox, the combat log) | 1.0: every game of a campaign is a benchmark game (`netplay=1`), so all it writes into `CustomData\`, `Imports\` and the combat / chat logs goes to `Replays\Sandbox\` instead, emptied at the start of the next game: the real raid logs are not touched and the sandbox holds one game's files at most (`replay_sandbox`, [netreplay.md](netreplay.md) "Files the addons write") |
| End, Ctrl+C, time up | `ducielperf.cfg` and `bench.txt` are put back from the copies taken at the start (`ducielperf.cfg.before`); the report is written |

## The DLL side

### Which part of the recording (bench.txt second line)

```
2026-12-03_195606.bin
@3927-4102
variants: m2animlod=1 fxcache=0 | m2animlod=0 fxcache=0 | m2animlod=1 fxcache=1
tag=nef.render
```

The second line is the marked fight, from 0 (`9`: the 10th; what the *Benchmark* button
writes), or `@start-end` / `@start+length` in seconds on DucielReplay's clock
(`parseBenchWindow`, `netrec_core.h`; `makePlan`'s `at_us` / `until_us`). A line it does
not understand is logged (`bench.txt second line not understood`) and read as a number,
as before. When the benchmark cannot start, the DLL logs `netplay: benchmark not
started: <why>` (the campaign script looks for that).

### Variants (bench.txt third line)

```
2026-11-26_195731.bin
3
variants: uimerge=1 chunkcull=1 | uimerge=0 chunkcull=1 | uimerge=1 chunkcull=0
tag=loo-a
```

Up to 16 variants of up to 16 keys each (`base` alone: nothing changed), up to 4 KB.
Before each run, every key any variant set goes back to its value from before the first
run, then the run's variant is applied. The 0.9.68 form `key=a,b` still works (two
variants).

Order: the runs are numbered by the runs left after them (0 = the last), and
`variantForRun` (`netrec_core.h`) goes through the variants forward, then backward, from
the last run: with two variants `a b b a a b b a`. The 0.9.68 order `a b a b` always put
`b` after `a`, so any steady drift through the session (warmer caches, a growing heap:
measured +0.1-0.3% from first to last run) counted against `a`. Over each 2 x K runs a
linear drift now adds the same to every variant.

The fourth line, `tag=<name>`, goes into the CSV's `tag` column (the campaign script uses
it to find its rows: `<segment>.<experiment>`; login-mode runs are tagged
`<segment>.<experiment>#<variant>`, up to 255 characters).

### New columns of bench_runs.csv

After `variant` (older rows leave them empty; the header is rewritten in place):

| Column | Meaning |
|---|---|
| `version` | DucielPerf version |
| `tag` | bench.txt's fourth line |
| `run_in_proc` | benchmark run number in this game process: 1 = the first (cold, the warm-up in session mode) |
| `runs_left` | runs left after this one |
| `variant_ok` | 0 when a key of the variant could not be set live |
| `main_cpu_ms` | main thread CPU per frame: `QueryThreadCycleTime` over the window, at the TSC rate measured over the same window. Not the time spent waiting for the GPU or preempted by another program: steadier than the frame time for CPU-side changes |
| `proc_cpu_ms` | the whole process's CPU per frame (`GetProcessTimes`): worker threads too, so `m2anim_threads` shows its real cost here and its wall-time gain in `avg_ms` |
| `other_cpu_pct` | other programs' share of all cores over the window (`GetSystemTimes` minus the game): a run at 5% or more was disturbed |
| `bg_frames` | frames in the window with another window in front |
| `cursor_fixes` | frames where the held cursor had to be put back (the mouse was touched) |
| `lua_hook` | 1: a Lua call/return hook (script profiling) was set |
| `gc_ms` | Lua GC per frame (needs `framestats`) |
| `load_ms` | the last world load of this process: from the UI load's start to the first frame drawn in the world (`fstats::lastWorldLoadMs`, timed whatever `gcload` says). In login mode, the load before the run |
| `window_start_s` | where the window started, in seconds on DucielReplay's clock (the same for a fight and a time window) |

All read at the window's start and end only: nothing added per frame except one
`GetForegroundWindow` call.

## Precision, measured

The BWL fight (103 s), in one game session, 2 Dec, `pfui_ab` 27 / 31: the average frame
varies by about 0.3% from run to run (sd ~0.025 ms on 9.18 ms). With 4 runs a variant
against 4 of base, the 95% interval of a difference is about +-0.04 ms (+-0.4%): enough
for the 0.05-0.3 ms the features under test are expected to give, not for smaller ones.
More games per experiment (`sessions`) narrow it and also average out what differs from
one game to the next.

## Reading the report

`report.md`: a part per segment (its recording, fight or window, note), one line per
variant: its median minus base's median (negative: faster; for `feature=0`, a positive
difference is the feature's gain), the 95% bootstrap interval of the mean difference, the
same for main-thread CPU, process CPU and p99, and for login mode the world load. "no
difference seen" means the interval holds 0. Under each table: the rows left out per
experiment and why (warm-up, variant not applied, cursor, background, busy, another
recording or another window), and the drift of base from the first half of the
experiment to the second. Compare variants within a segment: each segment is another
fight, with other costs.

## Tests

`tests/test_bench_campaign.py` (in `tests/run_tests.sh`): the analysis on its own, then
whole campaigns in a temporary folder with `tests/bench_fake_game.ps1` standing in for
the game (`bench-campaign.ps1 -FakeGame`: it reads `bench.txt` and `ducielperf.cfg` as the
DLL does and writes the rows; no game is started or killed). The order of the turns,
`bench.txt`'s lines per segment, resume, cut games, failed, kicked and refused games, an
older DLL with a time window, the first campaign form. The DLL side (`parseBenchWindow`,
time windows in `makePlan`) is in `tests/test_netrec.cpp`.
