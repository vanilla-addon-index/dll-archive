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
| `tools\campaign-night.json` | a night on five recordings (BWL 3 Dec: Razorgore, Vael, Nefarian; BWL 26 Nov: Firemaw; ZG 26 Nov: Hakkar), about 7.3 h (15 min warm-up a game on Razorgore and Firemaw) |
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
kill and wait), `state.json` (what is done, and `_since`: the campaign's first start),
`variants_<segment>.<experiment>.json`, `games.csv` (one line a game: start, end, tag, game
number, the variants' order, warm-up runs, addon profile, rows, result; and the pauses after
kicks), `fail_*.log` (`ducielperf.log` of each failed game), `report.md` / `report.json`.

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
  "warmup_s": 900, "game_order": "rotate", "kick_pause_min": [30, 60, 60],
  "addons": { "character": "DUCIELED/N'Zoth/Haptorozoide",
              "reference": "C:\\Users\\me\\bench\\addons-profile.json", "on_mismatch": "refuse" },
  "cfg": { "framestats": 1, "scripttime": 0, "uimerge": 1, "fxcache": 0, "...": 0 },
  "segments": [
    { "name": "ref_hakkar", "recording": "2026-11-26_225040.bin", "fight": 9, "run_s": 135, "reference": true,
      "experiments": [
        { "name": "base", "mode": "session", "runs": 6, "sessions": 2, "warmup_runs": 1, "variants": ["base"] } ] },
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
- **`session`** experiments: `sessions` games of `runs` measured runs each, plus the
  warm-up runs of each game (left out, below). The variants are switched live by the DLL
  before each run, in an order that changes from game to game (`game_order`, below). The game starts with every key at a non-zero value some variant gives it, so its
  code is installed (a hook that was not installed at startup cannot be switched on live:
  such a run says `variant_ok=0` and is left out). So "off" here is "installed but off".
  Use a multiple of 2 x the variant count for `runs` (balanced order, below; the script
  warns otherwise). Up to 16 variants of up to 16 keys.
- **`login`** experiments: one run per game, `runs` measured runs plus one warm-up first.
  The script writes each run's variant into `ducielperf.cfg` before starting the game.
  For settings read only at startup (`m2anim_threads`, `mousepick_ms`, `gcdefer_group`,
  `strbuf`, `os_*`) and for load times (`load_ms`). About 100 s a run on a short fight.
  `sessions` spreads its games over that many turns (below).
- **Warm-up** (session mode; campaign, segment or experiment, the nearest wins):
  `warmup_s`, seconds of runs at the start of each game left out, made into a number of
  runs (`ceil(warmup_s / spacing)`: the runs that start in the first `warmup_s` seconds) from
  the spacing of the segment's runs in earlier rows of `bench_runs.csv` (else `run_s`); or
  `warmup_runs`, a number of runs. Default 1 run. The plan shows it (`warm-up 9 run(s) a
  game (warmup_s 900); a run every 109 s (32 earlier runs)`); `variants_*.json` keeps the
  number, which the progress and the report both use.
- `game_order` (session mode): `rotate` (the default: game *g* of *S* starts its variants
  line at variant *g·k/S*, a Latin square when *S* = *k*; games beyond `sessions`, after a
  failure, one further), `reverse` (every other game backward), `shuffle` (seeded by the
  tag and the game number) or `same` (0.9.70's: the file's order every game). Each game's
  order is in `campaign.log` and `games.csv`.
- One variant only (`"variants": ["base"]`): a measurement without comparison, for a
  reference segment (no variants line in `bench.txt`).
- A segment with `"reference": true`: the report adds a table of its base runs night by
  night (every row with its tag in `bench_runs.csv`, nights from noon to noon). Keep its
  name, recording, window and runs the same every night.
- `addons` (below): the bench character's addon profile, checked before each game.
- `kick_pause_min`: the pauses of the whole campaign after a game logged out at each world
  entry (default `[30, 60, 60]` minutes; `[]`: no pause, the old behaviour).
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

### Warm-up and order, measured (5 Dec)

The night of 5 Dec (`campaign_n2-night`) gave each session game 1 warm-up run and the
same order of variants in both games. On Firemaw (`firemaw.ui`, 8 variants, 17 runs a game,
109 s apart) the two games read, run after run:

```
game 1  8.10 8.24 9.64 7.94 7.48 7.01 6.48 6.09 5.88 | 5.75 5.74 5.90 5.97 5.92 6.21 8.42 6.64
game 2  8.16 8.21 9.62 7.94 7.52 7.01 6.43 6.10 5.91 | 5.78 5.78 5.94 5.94 5.94 6.19 8.42 6.67
```

The frame time falls for about 15 minutes (the same variant reads 1.6 ms less in the second
cycle than in the first when they are 15 runs apart, 0.35 ms when 3 runs apart) and is flat
from the 10th run (900-980 s). The variants in the middle of the order (`gcdefer=0`,
`weakfix=0`, `uifixes=0`) always ran at the bottom of the fall, base at the top: the report
said they were 17-22% faster. Against its variant's median over the measured runs, warm-up
run 1 is +22%, run 8 +5.8%, run 9 +2.3%. Razorgore (`razorgore.lua`, 183 s apart) goes the
other way: runs 2-4 are 7-10% faster than the rest, run 5 +4.5%. With the first 900 s left
out (9 runs on Firemaw, 5 on Razorgore), the position effect left in both is 0.0%. Hakkar
and Nefarian were flat (late runs +0.5% and -0.5% against early ones). So `warmup_s: 900`
on Firemaw and Razorgore; even then the 5 Dec data cannot tell the variants apart, since
every variant kept its place in the game: hence `game_order`.

### The per-run cycle in session mode (8-9 Dec), and 1.0.1

The 8-9 Dec night (n3, 25 runs a game) showed that Firemaw's "warm-up" was not one: the
frame time follows the run's number in the game, a cycle of about 24 runs (+-1.4 ms around
7.2 ms, R² 0.96), the same phase in every game and the same in n2 (its 17 runs saw only the
falling half). Hakkar and Razorgore have the same per-run pattern with a short period
(it looks like noise). It is in what is drawn (M2 models, doodad shadows, nameplates), not
in the UI: the camera is the world frame's and was carried from one run to the next. Since
1.0.1 the DLL puts it back to the same state at every run's catch-up end (`netplay_camera`,
docs/netreplay.md "Same camera and effect lists every run") and releases the client's
finished effects that piled up in `wuModelLists` (`netplay_fxflush`). With an older DLL,
compare session-mode variants only after fitting `avg_ms` against `run_in_proc`.

The game's `Logs\ducielperf.log` is overwritten by the next game (the campaign keeps only
`fail_*.log`): the camera and effect lines of each run that last are in its summary
(`Replays\Results\bench_*.txt`) and the new `bench_runs.csv` columns.

### Progress and resume

Progress is counted from `bench_runs.csv`: the measured rows with the experiment's tag,
made since the campaign's first start (`state.json` `_since`; a segment and experiment
named as on an earlier night start from zero, the earlier rows only give the run spacing
for `warmup_s`; session mode: after the warm-up runs of a game). A game cut short (crash, kill) leaves its
rows; the experiment's next game makes only the runs still missing. Started again after
a reboot or a closed window, the campaign carries on: `state.json` skips what is done
and skipped, and the rows already in the CSV since its start count. `-Restart` starts from
zero (new backups, state cleared, rows counted from now). `-Only nef,ony.ui` runs some segments or experiments only.

### Addon profile

The frame time depends on the addons the bench character loads (the autologin enters the
world with the last character played). `"addons"` freezes them:

- `character`: `<account>/<realm>/<character>` (its `WTF\Account\...\AddOns.txt`);
- `reference`: a profile written by `-SaveAddonProfile` (names, `## Version` and a hash of
  each loaded addon's `.toc`, `.lua` and `.xml` files), or an `AddOns.txt` (which addons are
  enabled only);
- `on_mismatch`: `refuse` (the default: no game starts, the campaign ends with exit code 2
  and the differences in `campaign.log`) or `warn` (logged, the games go on).

The loaded addons: the folders of `Interface\AddOns` with a `<name>.toc`, not
`Blizzard_*`, less those the character's `AddOns.txt` disables. Checked before the night
(the dry run shows it) and before each game (about 2 s for 3000 files); each game's
fingerprint (10 hex digits) goes to `games.csv` and the report (`addon profile: ...
(every game)`, or a warning when the games of an experiment had several). The script never
changes the addons.

```powershell
# the reference: the addons enabled as in a snapshot of AddOns.txt, with today's files
powershell -ExecutionPolicy Bypass -File tools\bench-campaign.ps1 -Campaign night.json `
  -SaveAddonProfile C:\Users\me\bench\addons-profile.json -AddonsTxt C:\Users\me\bench\AddOns-snapshot.txt
```

## What survives what

| Event | What happens |
|---|---|
| Logged out to the character screen right after each world entry (the night of 4 Dec: from 05:10 to 09:14, every game of three recordings; cause unknown, server side) | the DLL's autologin gives up after 3 world entries and logs it; the script sees that line in `ducielperf.log` within 15 s and kills the game, keeps the log, and **pauses the whole campaign** (`KICKED: ... pauses 30 min (pause 1 of 3)` in `campaign.log`; `kick_pause_min`, 30, 60, 60 min by default, never past `-Hours`), then starts the same experiment again. Only when the kicks go on after the last pause is it a failed game of that experiment (the usual waits and `-MaxFailures` then); a game that makes runs sets the pauses back to the first. The report lists the kicked games and the pauses. On 4 Dec the script went from experiment to experiment and burnt them all |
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
| `cam_yaw_deg`, `cam_pitch_deg`, `cam_dist` | (1.0.1) the camera at the window's start, relative to the followed player: yaw and pitch with their offsets (degrees), distance (yards); empty without a camera. In a session with `netplay_camera=1` they are the same in every run |
| `cam_moved` | (1.0.1) how far the camera was from the session's reference at this run's catch-up end, before it was put back (largest field difference, yards or radians): what the run before left |
| `cam_reset` | (1.0.1) 1: the camera was put back to the reference (`netplay_camera=1`) |
| `fx_finished` | (1.0.1) the client's finished effects list (`0xC4DEE4`) at the window's end: flat from run to run since `netplay_fxflush=1` |
| `fx_released` | (1.0.1) finished effects released when this run's world was cleared |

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
experiment to the second. Then, per experiment:

- `position in the game`: each measured run against its variant's median, the late half
  of each game against the early half (and the slope per run). From 1% it is flagged:
  what is left of a warm-up or a drift inside the game; with the same order every game it
  would land on the variants.
- `warm-up runs against the plateau`: the left-out runs, by place, against the same
  medians: whether the warm-up was long enough.
- each variant's mean place in the games (balanced: about the same for all);
- `addon profile`: the fingerprint of the games (games.csv).

At the top, the games logged out at each world entry and the pauses; under a reference
segment, its table night by night. Compare variants within a segment: each segment is another
fight, with other costs.

## Tests

`tests/test_bench_campaign.py` (in `tests/run_tests.sh`): the analysis on its own, then
whole campaigns in a temporary folder with `tests/bench_fake_game.ps1` standing in for
the game (`bench-campaign.ps1 -FakeGame`: it reads `bench.txt` and `ducielperf.cfg` as the
DLL does and writes the rows; no game is started or killed). The order of the turns,
`bench.txt`'s lines per segment, resume, cut games, failed, kicked and refused games, an
older DLL with a time window, the first campaign form; the warm-up from `warmup_s` and from
earlier rows, the order rotated in game 2, earlier nights' rows not counted, a one-variant
reference segment, the pauses after kicks (and the failure after the last one), the addon
profile (saved, matched, refused on a changed file, `warn`, an `AddOns.txt` reference); in
the analysis, the warm-up and position effect, the reference night by night. The DLL side (`parseBenchWindow`,
time windows in `makePlan`) is in `tests/test_netrec.cpp`.
