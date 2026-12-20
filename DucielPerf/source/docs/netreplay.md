# World replays: packet record and replay (netrec / netplay, DucielReplay), 0.9.65

Goal (docs/wow-1.12-performance-horizons.md §5.1): a raid fight that can be
replayed on demand, so a change gets an A/B frame-time number in minutes.
Code: `src/modules/netrec.cpp` (game side), `src/modules/netrec_core.h`
(file format, replay plan, pure logic, `tests/test_netrec.cpp`), and the
DucielReplay addon (`assets/addons/DucielReplay`, served by the DLL, `/replay`,
`tests/addon/test_replay.lua`).

**Status:** recording, the benchmark replay on the recording character and on
another one were checked in the game (city recordings, 26 Nov 2026). Run to run,
world render varied by 0.4 % and 3 of 4 runs were within 0.6 % on average frame
time (fps uncapped). The DucielReplay addon, watch mode (pause, seek forward,
speed, world changes), input recording and the replayed walk / jump animations
are unit-tested but not yet checked in the game; a raid recording is still to come.

## Where the stream is taken and fed

- `NetClient::ProcessMessage` 0x537AA0 `__thiscall(client, tick, CDataStore*)`:
  reads the u16 opcode and calls `client+0x74[op](client+0xD64[op], op, tick, msg)`.
  It has two callers: NetClient's receive method 0x537C50, which wraps the decrypted
  message in a stack `CDataStore` (vtable 0x7FF9E4, buffer = message, base 0,
  alloc -1 = not owned, size, read 0), and 0x603DA6 (messages packed inside
  another message, so always nested).
- Recording is done at the entry of 0x537AA0, outermost calls only: the bytes
  from the read position (opcode first, already decrypted: 1.12 encrypts only
  the header), `tick`, and `OsGetAsyncTimeMs` (0x42C010) at receipt.
- Replay builds the same stack `CDataStore` around a copy of the recorded
  bytes and calls the same detour, so framestats' `packet` counter and the
  per-opcode tally include replayed messages exactly as live ones.
- `NetClient::Send` 0x5379A0 is the world socket's only way out (its one call of
  the socket send 0x5B5630). During a replay every send is dropped except
  `CMSG_PING`, which keeps the live connection from timing out (one every 30 s of
  the PC's clock since 1.3.1; up to 1.3 of the replay's, so one per +30 s skip, which
  can get the connection closed: `docs/item-queue.md`). **Nothing recorded,
  and nothing the replayed world makes the client say, reaches the server.**

Netrec owns the detours of 0x537AA0 and 0x5379A0 from the start (setting
`replay`, on by default; MinHook: one detour per address); framestats then
times packets through it (`fstats::timedPacket`) instead of hooking that
address itself. Until a recording or a replay starts they only pass messages on.

## What breaks if you just feed the packets

| Problem | Why | What the replay does |
|---|---|---|
| Objects the stream never created | A recording started mid-session updates objects the server sent before it began. Their updates hit unknown GUIDs. | The replay starts only at a **world entry** (login `SMSG_LOGIN_VERIFY_WORLD`, or `SMSG_TRANSFER_PENDING` + `SMSG_NEW_WORLD` after a loading screen). From there the server sent a create for everything in range, so the stream is self-contained. |
| Live objects mixed with recorded ones | The replaying client stands somewhere with its own players, NPCs and objects. | At start, a synthetic `SMSG_DESTROY_OBJECT` goes to the handler for every unit, player, game object, dynamic object and corpse except the active player (items and bags are kept). Then the recorded entry is fed. A `LOGIN_VERIFY_WORLD` entry is fed as `SMSG_NEW_WORLD` (same body: map, x, y, z, facing), which makes the client load the recorded map. |
| Live server messages | They keep arriving and would change the replayed world. | While replaying, every live outermost message is dropped at 0x537AA0. |
| GUID collision (recorded player R, live player L) | The stream's updates for "self" name R. | Nothing is rewritten. With another character, R arrives as an ordinary remote player (its create block), its updates apply to it, and L stays the active player. With the same character, R = L and the self updates apply to L, as in a real world entry. Checked in the game: replaying on another character works. |
| The recorded player does not move | The server never sends a client its own movement. | `netrec` records the player's position, facing, map, target and movement flags every frame. The replay writes the interpolated position, and the flags (walk, strafe, jump, swim: the animations), into L's movement block every frame, so the camera follows it (and into R's, so its model is where it was). |
| Packets the client answers | Teleport acks, speed-change acks, name, creature and item queries, the world port ack after `NEW_WORLD`... | All are blocked at Send. The world port ack is still watched: after a fed `NEW_WORLD` the client loads the map and answers `MSG_MOVE_WORLDPORT_ACK`, and only then does a server send the player's create block. The replay waits for that ack (not for "in world", which comes only with the create block: waiting for it deadlocked the first version), then feeds on. Queries still get answered: the recorded responses (`SMSG_NAME_QUERY_RESPONSE` etc.) are in the stream, because the recording client asked the same questions. Creature and item data come from WDB, so replay on the install that recorded. |
| Local files written from server data | `SMSG_UPDATE_ACCOUNT_DATA` and `SMSG_ACCOUNT_DATA_TIMES` (macros, bindings cache), logout messages | Not fed (`skipInReplay`). |
| Files the addons write about the replayed fight (1.0) | ChronicleCompanion, PerfLog, MessageBox write `CustomData\` through nampower, others `Imports\` through ExportFile, the game its combat log: each run appended the fight again to the real raid log. | Redirected to `Replays\Sandbox\` while a replay runs, emptied at the next one (`replay_sandbox`, section "Files the addons write" below). |
| Clocks | Handlers get `tick`, and `MSG_MOVE_*` carry a movement time on the receiving client's clock. Both come from the recording session's clock. | Each message is fed with `tick + d` and its movement time `+ d`, where `d = OsGetAsyncTimeMs() now - OsGetAsyncTimeMs() at receipt`, so the "received now" relation is kept (`netplay_movetime=0` turns the move-time part off). |
| State left after the replay | Object manager, addon state and SavedVariables now describe the recorded raid. | The game is ended, never logged out: a benchmark ends the process right after the summary (`netplay_exit=1`), a watch replay with DucielReplay's "Close game". Nothing is saved, and the server sees a disconnect. |
| World changes inside the recording | A raid recording can start in a city and zone into the instance. | The benchmark window stops at the next world entry. A watch replay plays through it: the clock stops at the `NEW_WORLD`, waits for the world port ack, then plays fast to where the recording was in the world again. The client loads the new map in a callback its `SMSG_NEW_WORLD` handler schedules (0x401B00 -> 0x4200A0 -> 0x401BC0), which draws loading-screen frames itself: the replay does nothing in a frame drawn from inside that load or from inside a message it is feeding, and does not move the player while a map loads. (A zone change in a watch replay ended in a stack overflow before; a stack overflow on the main thread now writes the repeated code addresses on its stack to `Logs\ducielperf_crash.txt`.) |
| Getting to the fight | The fight can be 20+ minutes after the last zone-in. | **Catch-up:** from the entry to (window start - 5 s), messages are fed as fast as `netplay_budget_ms` (30 ms of handler time per frame) allows. Then recorded times are used from there, and the window is measured after the 5 s preroll (spline moves started during catch-up have settled by then). |

### Save state and rewind crashes (fixed 27 Nov 2026)

Rewinds and benchmark runs from a save state crashed in the game's object
create (0x613889: object type 63; 0x614E90: a create that made no object).
Three causes, all fixed in `netrec.cpp` / `netrec_core.h`:

- **Extra player fields.** The server (Turtle) sends other players three
  fields past 0x1E6 (0x2CA...) in one-block values updates. The game skips them
  harmlessly at a message's end, but merged into a create in the middle of a
  save state they shifted every block after it. A save state's create now
  writes only the fields the game reads for that object type (0x465A80: 0x1E6
  for another player, 0x502 for the game's own player, `clientFields`).
- **The logged-in character.** Once the replay's own player create made the
  recorded player the active one, the logged-in character's object became an
  ordinary player; destroyed, it went to the game's reuse list without being
  from the pool, and a later player create reusing it read a null object. It is
  never destroyed now.
- **Destroy then create.** Clearing the live world before a rewind or save
  state destroyed hundreds of objects the replay created again a moment later,
  all through the game's object reuse at once. Objects the replay creates again
  (from the entry up to the target, or in the save state and its catch-up:
  `WorldTracker::created`) are kept; their create refreshes them in place, as
  the server's creates do.

Measured: 11 benchmark runs from a save state on a 40-man raid recording
without a crash (it crashed on the first run before the fix).

The smallest design that gives a stable replay is therefore: entry-aligned
start, clear the world, drop all live input, block all output, drive the camera
from recorded positions, and end the process after the run. There is no GUID
rewriting and no packet parsing beyond the opcode and `MSG_MOVE_*` times.

### Names, target and clock (0.9.65)

Found on the 26 Nov raid recording: in a replay the raid frames were empty
except for one guild member online at the time.

- **Names.** The client asks the server for a player's name the first time it
  meets the GUID (`CMSG_NAME_QUERY`) and keeps it for the rest of the process.
  The raid recording was made after an earlier login of the same game: it has
  1,312 name answers, none for the 36 raid members, whose names the recording
  client already knew. In the replay the client asked, the question was blocked,
  and the units stayed nameless (pfUI shows no frame for them); only the guild
  member the replaying client had already met had a name. Now
  (`netplay_names=1`) the recording is indexed at the replay's start; a blocked
  name question is answered the next frame from any answer in the recording,
  else one is built from the group list's name and the player's object (race,
  class, gender in `UNIT_FIELD_BYTES_0`); and before a group list is fed, its
  members' names go first.
- **Target** (`netplay_target=1`): the recorded target is set on the client
  (0x493540, the client's own target function; what it sends is blocked) when
  it changes and its unit exists: target frame, target of target, portrait,
  PLAYER_TARGET_CHANGED and the addons' work on it are in the replay now.
- **Clock** (`netplay_clock=1`). The game clock (`GetGameTime`, the minimap)
  comes from `SMSG_LOGIN_SETTIMESPEED`, sent at login only: a recording started
  later has none until the next loading screen (the raid recording: first at
  3154 s, the benchmark window is at 1226 s). After each catch-up or seek the
  replay sends it, from the nearest one in the recording moved to the replayed
  moment. Lua `date()` and `time()` (pfUI's clock by default, chat timestamps)
  read the Windows clock: during a replay both globals are replaced and give
  the recording's start (from its file name) plus the replay position (they
  stop with a pause, follow a seek), with Lua 5.0's formats.

Not done (follow-ups if the numbers need them):

- **Camera angle.** Only the position and facing are followed. The camera
  orbits at whatever pitch and zoom the replaying client has. In a benchmark
  it is put back to the same state at every run's catch-up end since 1.0.1
  (`netplay_camera`, "Same camera and effect lists every run" below); a watch
  replay leaves it to the viewer.

### Leaving, in-session runs, loot, controlled units (0.9.68)

The world-replay to-do list of 0.9.67. Unit-tested (`tests/test_netrec.cpp`,
`tests/addon/test_replay.lua`). Checked in the game on 30 Nov, after two fixes
(below): *Leave*, *Benchmark* starting at once, 7 runs in one session with
`uimerge=0,1` and loot windows. Controlled units are not checked yet (no recording
made with 0.9.68 has one).

- **Leaving a watch replay** (*Leave* on the bar, `DucielReplay_Control("leave")`,
  then the addon calls `Logout()`). The replay stops where it is (freecam off, the
  client's clock at real speed again; it never goes back), and the client logs out
  as for any logout: while it does, only `CMSG_LOGOUT_REQUEST`,
  `CMSG_LOGOUT_CANCEL` and `CMSG_PING` are sent, and only `SMSG_LOGOUT_RESPONSE`,
  `SMSG_LOGOUT_COMPLETE`, `SMSG_LOGOUT_CANCEL_ACK` and `SMSG_PONG` are received
  (`leaveSend`, `leaveReceive`); every other live message is still dropped. The
  logout's SavedVariables save is skipped once: `0x51F650` (every addon's
  SavedVariables, called only from the leave-world function 0x490BD0, which the
  logout cleanup 0x491180 calls) is detoured, prologue checked. That save also
  marks each addon unloaded (byte +0x18 of its entry, cleared at 0x51FA03): the
  skipped save still clears it for every entry (`clearAddonLoadedFlags`, the
  client's list walk from 0xBE1B6C). The first in-game test (30 Nov) skipped the
  whole function: the next login loaded no addon, and its logout wrote `X = nil`
  to every loaded addon's SavedVariables (`.bak` included): the config was lost.
  The leave ends *before* `SMSG_LOGOUT_COMPLETE` is handled, since its handler asks
  for the character list at once; ending it after blocked `CMSG_CHAR_ENUM` and the
  character screen stayed on "Retrieving character list". After
  `SMSG_LOGOUT_COMPLETE` the replay state is reset and the live world tracker
  waits for the next world entry; entering the world again is an ordinary login,
  and another replay can run in the same game. What addons changed earlier in that
  game is not saved either (as with *Close game*). The server decides the logout as
  usual: at once in a city or an inn, else after 20 s; refused in combat (the live
  character's, not the replayed one's), then *Leave* can be pressed again.
- **Connection lost during a watch replay** (1.3.1, `worldLeftInReplay`). The client's
  logout cleanup (0x491180) runs without *Leave*: the replay ends the same way
  (`finishLeave`, no SavedVariables written). Up to 1.3 it went on behind the login
  screen and dropped the server's messages.
- **All benchmark runs in one session** (`netplay_session=1`). After a run's
  summary, the next run starts in the same game: the counters are reset, the world
  is cleared but for the objects the replay creates again, and the run starts like
  the first (the entry, the same save state, the preroll, the cursor parked). The
  game closes after the last run (`netplay_exit`). Runs after the first are warm
  (models, textures, shaders loaded; a bigger Lua heap): compare settings that switch
  live, not DLL builds or first-time spikes (docs/bench-spikes.md).
- **A/B of a live setting.** A third line in `Replays\bench.txt`, `key=a,b`
  (`tools\bench-loop.ps1 -AB key=a,b`; *Benchmark* keeps that line): before each
  run the setting is applied without being saved (`settings_applyLive`; only the
  settings that apply at once in the DucielPerf settings window), b when the runs
  left after this one are odd, a otherwise. With an odd number of runs the warm-up
  is a and the measured runs are half a, half b, alternated. The run's value is in
  the summary's first line and in the new `variant` column of `bench_runs.csv` (an
  older file gets the new header; its old rows have it empty). In-session runs put
  the setting back at the end. It works with one run per login too (each session
  applies its own run's value).
- ***Benchmark* starts at once.** The button now arms the benchmark and, when the
  game is in the world and nothing is recorded, starts the first run right there
  (`DucielReplay_Bench(file, runs, fight, true)`; the run is counted only when it
  started). It is the warm-up run, discarded anyway, so the live play before it
  does not matter. **Escape** during a benchmark (game window in front) turns it
  off (`netplay=0`, the runs left dropped) and ends the game: the held cursor
  leaves no other way to stop it (`benchEscape`). Then the game closes (or goes on with the next run,
  `netplay_session=1`); `/dperf netplay` and the per-login runs are unchanged.
- **Loot windows.** `SMSG_LOOT_RESPONSE`'s handler (0x5EB900, from the dispatcher
  0x5E6010) opens the window only when the response's GUID is the one the client
  asked for with `CMSG_LOOT`, kept in the active player at **+0x1D28** (0xB71B48 is
  the loot frame's own copy, written after); otherwise, except pickpocket, fishing
  and disenchant loot (types 2-4), it answers `CMSG_LOOT_RELEASE` and shows nothing.
  The replay writes the recorded response's GUID there before feeding it. To check
  in the game: that the window closes with the recorded `SMSG_LOOT_RELEASE_RESPONSE`
  (the client's own release is blocked).
- **Units the player controls** (mind control, Razorgore's orb, possessed units).
  The recording client follows `SMSG_CLIENT_CONTROL_UPDATE` (packed GUID, allow;
  handler 0x603EA0): a unit given with allow 1 is the one it moves, until it is
  taken back, the player is given back, or a world entry (`ControlTracker`). While
  there is one, each frame writes a **MOVER** record (u64 GUID, x, y, z, facing,
  movement flags) just before its FRAME record. The replay reads it with that frame
  and writes the unit's position (interpolated between two frames of the same unit)
  into its movement block, as for the player. Older readers skip the new record
  type; recordings made before have none.

### Trades (1.0)

Reported 4 Dec 2026: in a replay the trade window opened, then stayed empty, never
showed "accepted", and the user saw no "Trade complete".

- **What the recordings hold.** Every `SMSG_TRADE_STATUS` (0x120, handler 0x5D47C0)
  is there: BEGIN_TRADE (1, the trader's GUID), OPEN_WINDOW (2), BACK_TO_TRADE (7),
  TRADE_ACCEPT (4: the *other* player accepted), TRADE_COMPLETE (8), CANCELED (3).
  `SMSG_TRADE_STATUS_EXTENDED` (0x121, handler 0x5D4990) is rare: 10 in all the
  recordings of 26 Nov - 3 Dec, every one with first byte 1, the other player's side
  (the server sends it only when that player changes something). Nothing is filtered:
  the replay feeds them all, and their handlers check no state the replay lacks.
- **The cause.** The window's own side is not server data in 1.12. The client fills
  it itself when the player acts and only tells the server: an item (0x4BFA70 writes
  the slot's item GUID at 0xB716D0 + 8 x slot, fires TRADE_PLAYER_ITEM_CHANGED, sends
  `CMSG_SET_TRADE_ITEM`), money (0x5D4500: 0xC4BE70, `CMSG_SET_TRADE_GOLD`),
  "accepted" (0x4BF230: 0xB71730, TRADE_ACCEPT_UPDATE, `CMSG_ACCEPT_TRADE`).
  `GetTradePlayerItemInfo` and `GetPlayerTradeMoney` read those. The handler of 0x121
  would take an own side from the server (first byte 0, with a sequence number checked
  against 0xC4BEA8), but this server never sends one. A recording holds no client
  message but `recordInput`'s, so a replay had an empty own side that was never
  accepted. In the 3 Dec raid recording (2026-12-03_195606) every trade was the
  recorded player giving Hourglass Sand: the other side was empty too (its only 0x121,
  at 3506 s, has no item), and TRADE_ACCEPT came 2-3 ms before TRADE_COMPLETE, so the
  other player's "accepted" showed for a frame at most before the window closed.
- **The fix: a TRADE record** (`netrec_core.h` "Trades"). While a window is open
  (0xB71728, the trader, is set by OPEN_WINDOW, which also empties the own side), each
  frame of a recording compares the own side (7 item GUIDs, money, accepted) with the
  last one written for that window and writes a TRADE record when it changed
  (`TradeRecorder`). The replay meets it right after the message before it (so after
  the OPEN_WINDOW, before the server's answers) and, if the client has that trader's
  window open, writes what differs back and fires the events the client's own
  functions fire (`tradeChanges`): TRADE_PLAYER_ITEM_CHANGED per slot,
  PLAYER_TRADE_MONEY and PLAYER_MONEY, TRADE_ACCEPT_UPDATE. Nothing is sent (sends are
  blocked anyway), no cursor or bag check is made: the items are the recorded
  player's, whose objects the stream created, so this works on another character
  too. The addresses are checked at start (`tradeLayoutOk`, six code sites); if the
  code differs, trades replay the other side only. Older readers skip the record.
- **Old recordings** have no TRADE records: their own side stays empty. The other
  side, both "accepted" states sent by the server, and the end of the trade (window
  closed, ERR_TRADE_COMPLETE) replay from the messages already there.
- Each record applied logs `netplay: trade with <GUID>, own side at <s>: n change(s)`.
  Not checked in the game yet.

### Files the addons write: the replay sandbox (1.0)

Reported 5 Dec 2026: the addons log a replayed fight as if it were played, into the
user's real files. ChronicleCompanion appended the fight again to the raid log of
the recording's date at every benchmark run
(`CustomData\Chronicle_Haptorozoide_ZulGurub_2026-11-26.txt` written at 06:31 on
5 Dec by the Hakkar benchmark; `BlackwingLair_2026-11-26`, `_2026-12-03` too), past
1 GB of repeated lines, trimmed by hand. PerfLog started a new
`CustomData\PerfLog_*.log` per benchmark game (1330 PerfLog files there on 5 Dec), MessageBox rewrote its
whisper journal and crash save.

- **Who writes.** nampower's Lua functions `WriteCustomFile(name, text, "w"|"a"|"b")`,
  `ReadCustomFile`, `CustomFileExists` (ChronicleCompanion's `file.lua`, PerfLog,
  MessageBox), confined to `<WoW>\CustomData\`; nampower and SuperWoW's
  `ExportFile` / `ImportFile` in `<WoW>\Imports\` (AutoMarker's packs, DifficultBulletinBoard's
  diagnostics); the game's combat and chat logs (`LoggingCombat`, `LoggingChat`) in
  `Logs\WoWCombatLog.txt` / `WoWChatLog.txt`. nampower writes with `std::ofstream`
  (MSVCP140 `_Fiopen` -> the CRT -> `CreateFileW`) and also imports `CreateFileA`,
  `GetFileAttributes*`, `DeleteFileW`, `MoveFileExW`, `CreateDirectoryW`. Nothing of
  ours wrote there. SavedVariables were already safe: a benchmark ends the process,
  *Leave* skips the logout's save (above), *Close game* ends the process.
- **Where it is caught.** The Win32 file functions themselves (`replaysandbox.cpp`):
  `CreateFileW/A`, `GetFileAttributesW/A`, `GetFileAttributesExW/A`,
  `DeleteFileW/A`, `MoveFileExW/A`, `MoveFileW/A`, `CreateDirectoryW/A`, detoured in
  KernelBase, where kernel32's exports and the CRT's calls both end, so every DLL and
  the game itself go through them, whatever Lua function an addon calls. The path is
  made absolute (`GetFullPathNameW`: relative paths, `/`, `..`, `\\?\` forms) and
  compared with the game folder (rules and tests: `replaysandbox_core.h`).
- **When.** While a replay runs (`netrec::replaying()`, watch or benchmark, from the
  replay's start to *Leave*'s logout complete) and for the whole of a benchmark game
  (`netplay=1` at startup: the live login before the first run, the runs, until the
  process ends). Live play: each call tests one flag and goes on.
- **What goes where.** `CustomData\...`, `Imports\...`, `Logs\WoWCombatLog.txt` and
  `Logs\WoWChatLog.txt` are mapped to `<WoW>\Replays\Sandbox\` + the same relative
  path (`Replays\Sandbox\CustomData\Chronicle_..._2026-11-26.txt`). Nothing else
  (`WTF\`, `Logs\ducielperf*.log`, `Replays\`, screenshots stay where they are).
  - An open that can change the file (write, append, create, truncate, delete,
    attributes) goes to the sandbox; its folders are made there.
  - **Append mode starts a new file in the sandbox: nothing is copied.** An addon that
    appends to its 1 GB raid log writes only the replay's lines, into the sandbox.
  - A read-only open or an attributes query takes the sandbox's file when there is
    one, else the real file, read only: an addon still finds its own config
    (AutoMarker's pack, MessageBox's crash save, ChronicleCompanion's sidekick files)
    and nothing is written back.
  - A read-write open of a file only the real folder has (`"r+"`) copies it to the
    sandbox first (the program reads it back). nampower has no such mode; no addon
    here does it.
  - Delete removes the sandbox's copy; a file only the real folder has is reported
    deleted and kept (it reads again from the real folder afterwards). Move and
    create-folder stay inside the sandbox; a real file moved is copied, the real one
    kept.
  - Not mapped: folder listings (`FindFirstFile`): no addon API lists files. A file
    handle opened before the replay started (a combat log already open in live play)
    keeps writing where it was opened.
- **Reading at load, then writing back (the reverse case).** The sandbox only grows
  with what is written during the replay. ChronicleCompanion never reads its raid logs
  (it appends to them; it reads only its small `ChronicleRPC.*` files, and a sidekick
  upload request, which a replay does not make, would read the active log and archive
  it: into the sandbox, once). MessageBox reads its real journal and crash save at
  login (read only), then writes its new ones in the sandbox and reads those back.
  PerfLog appends to a file named after the game's start, new each game. An addon that
  read a real file and wrote all of it back with `"w"` would put one copy in the
  sandbox per write, overwritten each time, and the sandbox is emptied before the next
  replay: it cannot grow from run to run.
- **Cleanup.** The sandbox is emptied when it turns on, at the first redirected call
  after it: once per benchmark game (each game of a campaign or of `bench-loop.ps1`,
  every run of a `netplay_session=1` game together), at the start of each watch replay.
  It holds the last replay's files, to look at; at most what one game wrote. Links and
  junctions inside it are removed, never followed.
- **Log** (`ducielperf.log`): `replay sandbox: installed; ...`, `on (replay started)`,
  each file redirected named once (`replay sandbox: write CustomData\X -> Replays\Sandbox\CustomData\X`,
  the first 64), `emptied (n files, x MB of the previous replay)`, `off (live play
  again); n file(s) of the replay in Replays\Sandbox\`.
- **Off switch:** `replay_sandbox=0` in `ducielperf.cfg` (at the next start): nothing
  detoured, replays write into the real folders as before.
- **Tests:** `tests/test_replaysandbox.cpp` checks the rules, then installs the real
  detours in the test process on a fake WoW folder in `%TEMP%`: CRT `fopen` append and
  `std::ofstream` (nampower's way), `CreateFileA` (the combat log), relative and
  `\\?\` paths, attributes, read-write copy, delete, move, folders, `WTF` and other logs
  untouched, live play untouched, the sandbox emptied (and a junction in it not
  followed) when the next replay starts. Not checked in the game yet.

### Same camera and effect lists every run (1.0.1)

The nights of 5 and 8-9 Dec: in one game session (`netplay_session=1`) the frame time
followed the run's number, not the clock. Firemaw: a cycle of about 24 runs, +-1.4 ms
around 7.2 ms (R² 0.96), the same phase in every game and in both nights; Hakkar and
Razorgore the same with a short period. It sat in what is drawn (M2 models and their
animation, doodad shadows, nameplates, the mouse pick), the UI flat. And `wuModelLists`
grew by a little every run (+0.0035 ms a run on Firemaw, +0.010 on Razorgore).

**The camera.** The client's camera (`CGCamera`, Camera.cpp) is the world frame's:
`[[0xB4B2BC]+0x65B8]`, built with it (0x481B4E -> 0x50C0E0) and freed only when the
world frame goes (logout). A run's world entry rebuilds the objects, not the camera.
0x511BC0 -> 0x50E8D0 updates it each frame from the followed unit; 0x50F710 gives the
view as **yaw = unit facing + `+0xF0` + `+0x100`**, **pitch = `+0xF4` + `+0x108`**
(clamped), at **`+0xEC` yards** (distance), `+0xFC` above the unit; `+0xF8`, `+0x104`
and `+0x10C` are more offsets. Seven of these ease towards a target (0x50F200..0x50F6D5):
a block {u32 start ms, f32 duration, f32 target, f32 from} and a bit of `+0x90` while it
runs (`+0xEC`: 0x190 / 0x04000000, `+0xF0`: 0x208 / 0x01000000, `+0xF4`: 0x1D8 /
0x02000000, `+0xFC`: 0x1C0 / 0x20000000, `+0x104`: 0x1F0 / 0x08000000, `+0x108`: 0x1A8 /
0x10000000, `+0x10C`: 0x220 / 0x40000000); once at its target the client zeroes the
times and clears the bit. The replay writes the unit's position and facing every frame,
so these fields are all a run inherits from the one before.

- `netplay_camera=1` (default): at the catch-up's end of every benchmark run (before
  the preroll and the cursor park), the first run included, the camera's 9 fields go
  back to what they were at that moment in the session's first run, every easing
  settled there (`camstate::restore`, `netrec_core.h`). With one run per login it only
  stops the easing (the reference is that run's own). Watch replays are not touched.
- Logged every run (`ducielperf.log`, "netplay: camera ..."): at the catch-up's end
  (before the reset, with how far it was from the reference), at the window's start and
  at its end: distance, yaw and its offset, pitch and its offsets, height, the other
  offsets, the camera's position, the easing bits, and the player's facing. The
  summary (`Replays\Results\bench_*.txt`) has the start and end lines and whether it
  was put back; `bench_runs.csv` gets `cam_yaw_deg`, `cam_pitch_deg`, `cam_dist` (at
  the window start) and `cam_moved`, `cam_reset` (docs/bench-campaign.md).

**The effect lists.** `wuModelLists` (0x48324E -> 0x61F680, 0x483253 -> 0x61E930)
walks four client lists each frame. Effect_C.cpp's effects are refcounted (+0x84) and
linked {+0x88 back, +0x8C next}:

| List | What | Freed |
|---|---|---|
| `0xC4DEC8` | timed effects | each frame once their end time (+0x54) passed |
| `0xC4DEE4` | finished effects (0x6203E0 moves them here, flags 0x900, off their unit) | each frame once their model has no live particle left (CM2Model `+0x3D8`, set by the model's animation, 0x717D6F): unlink 0x6203A0, release 0x6210E0 |
| `0xC4DE28`, `0xC4DE2C` | spell visuals (link at +0x80 / +0x84) | each frame when done, and all at every world load (0x401BC0 -> 0x61E8F0) |

Only the world teardown at logout (0x4036C0 -> 0x61F640) empties the first two. A
finished effect whose model is no longer animated (its unit and its world gone with the
run's rebuild) keeps `+0x3D8` set: it stays in `0xC4DEE4` for good, and each run added
its own. `netplay_fxflush=1` (default): when a benchmark run's world is cleared (the
first run's start and every `restartBench`), every effect of `0xC4DEE4` is unlinked and
released as the client's own frame update does when a model is done (an effect still
held elsewhere is only unlinked; its holder frees it). The four lengths are logged
("netplay: effect lists ...") before that and at the window's end; the summary and
`bench_runs.csv` (`fx_finished` at the window end, `fx_released` at the start) have them.

Unit-tested (`tests/test_netrec.cpp`: the same camera state at the start of 30 runs that
each swing it and start easings, the easings settled, other bits kept; the finished list
over 40 simulated runs, 240 left without the release, at most one run's 6 with it).
**Not yet checked in the game**: the next benchmark night shows it (below).

How the next night confirms it: in session mode, `cam_yaw_deg` and `cam_dist` must be
the same in every run of a game, and `cam_moved` (how far the camera had gone from the
reference by the next catch-up) shows the per-run shift the reset now cancels: it should
be about the same every run if the shift is a fixed angle. Then `avg_ms` against
`run_in_proc` (after the warm-up) should lose the Firemaw cycle; if it does not, the
camera was not the cause (the log's window start lines tell whether the view was the
same). `fx_finished` at the window end should stay flat from run to run, and
`wuModelLists` in the summary's counters should no longer grow.

## Using it: the DucielReplay addon

`/replay` or the minimap button (spyglass; right-click records / stops, a red dot
while recording) opens the window. The addon is served by the DLL while the
`replay` setting is on, like the DucielPerf one. `/replay minimap` hides or shows
the button, `/replay freecam` and `/replay pause` work during a replay.

**Recording.** Press *Record*: it starts at once. A replay must start from a
world the stream describes completely, so the DLL follows the world while you
play (`WorldTracker` fed with every server message, setting `replay_live`) and a
recording's first records are a world entry at your map and position, then that
world (`recordingStart`: the same messages as a save state), then the recording
goes on. Before the first world entry of the session (or with `replay_live=0`)
it waits for the next loading screen instead. *Record every login* sets
`netrec=1`: from the next game start every session is recorded from the login. *Mark start* / *Mark
end* set a fight (the pull and the kill). Fights are named: *Mark boss fights by
themselves* (on by default) starts one when the group is in combat with a boss
(`UnitClassification` "worldboss" among the player's and the group's targets),
named after it, and ends it when nobody in the group has been in combat for 3 s;
boss mods can mark too (`/replay mark start <name>`, `/replay mark stop`, or
`DucielReplay_Record("mark", "start", name)` / `("mark", "stop")`). A start while
a fight is open ends that one first. The MARK record carries the name after its
id. *Stop* closes the file. *Delete* sends the selected recording to the Recycle
Bin (after a confirmation).
Files: `WoW\Replays\<date>_<time>.bin`. The addon writes the character and the
zone into the file for the list. What the player does is recorded too: spell
casts, cancels, target changes, auto attack, item and object use, pet actions
(only these client messages, never chat, mail or anything typed). Cost: one
memcpy per message into 1 MB chunks, written by a background thread (1.6 MB
for 2 minutes in a city; a 40-man raid is several times that).

**The zone of a recording** is the one it started in. The addon notes the zone
at each change (`NOTE_ZONE`, all kept in the file); the list takes the first one
(empty notes skipped) that was not replaced within 5 s (`ZONE_SETTLE_US`).
In the first polls after a loading screen `GetRealZoneText()` still gives the zone
left: in the recordings of 26 Nov - 16 Dec, five raid files start with "Blackrock
Mountain" or "Deadwind Pass" and have the raid 0.1 s later. Up to 1.1 the list
showed the last note, mostly where the player went after the raid. Recordings
already made are listed right too: `list.cache` changes version, so they are read
once more. A recording started by hand outside the instance keeps the outside zone.

**The list and the addon's polling (1.0).** What the list shows of a recording
(length, fights, character, zone) is only known by reading the whole file. Up to
0.9.68 `DucielReplay_List` read every recording on the game's thread the first time
the window opened in a game (10 recordings, 636 MB: 265 ms with the files in the
OS cache, up to 622 ms seen in game). Now (`netrec_list.h`) it only lists the
folder (names, sizes, write times) and answers from what is known; a recording
not known yet or changed is listed `pending` ("reading...") and read by a
background thread at low CPU and I/O priority, and `DucielReplay_Status().listSeq`
moves after each read, which makes an open window ask for the list again. What is
known is kept in `Replays\list.cache` (written after the reads, replaced whole),
so the next game knows every recording at once and reads only new or changed
files; a recording just stopped is read at once. A file that changes again within
30 s of its last reading (another game recording into the same folder) keeps that
reading until then. List on the copy of those 10 recordings: 0.26 ms without
`list.cache`, 0.05 to 6 ms with it (`test_replaylist.exe --bench <folder>` copies a
folder and times it).

`DucielReplay_Status(t)` fills the table `t` and returns it (keys of absent values
set to nil, the `marks` list refilled), so the addon's poll allocates nothing;
`DucielReplay_Status()` still returns a new table (5 KB each call: 44 KB/s at the
old ten polls a second, the second-largest garbage source in the PerfLog
tracking of 26 Nov - 4 Dec). The addon polls ten times a second while recording
(or waiting to), watching, or with the window shown; once a second otherwise (and
during a benchmark, as before). Its own commands (record, stop, watch, benchmark,
`/replay`, the minimap button) and the window bring the fast poll back at the next
frame; a recording started by the DLL at login is seen within a second. Its texts
are built again only when what they show changed, the group's unit names are made
once, and `DucielReplay_Events` is asked only when `eventSeq` moved.
`tests/test_replaystatus.cpp` counts the bytes in real 32-bit Lua 5.0: idle with
the window hidden 44 467 B/s before, 0 now; recording in a 40-player raid, window
hidden, 44 816 B/s before, 0 now; window shown while recording 51 217 -> 126 B/s;
watching 53 433 -> 49 B/s; benchmark 5 323 -> 49 B/s.

**Watching.** Choose a recording and press *Watch* (or double-click it). The
game becomes the recording's world from its first world entry to its end, with
a bar at the bottom: time and marks, *-30 s*, *-10 s*, *Pause*, *+10 s*,
*+30 s*, *< Mark*, *Mark >*, speed (x1, x2, x4, x0.5), *Freecam*, a click
anywhere on the time bar, the movement keys the recorded player held, and the
last actions it took (spell names and icons come from SuperWoW's `SpellInfo`;
without it, spell ids). *Close game* ends the game; the replayed world cannot
go back to live play.

- **The game's clock follows the replay.** `OsGetAsyncTimeMs` (0x42B790) is
  detoured: during a watch replay it returns the replay time (+ an offset that
  only grows), so a pause stops cooldowns, buff and debuff timers, cast bars,
  animations and moving units; x2 runs them at x2; after a seek they are where
  they were at that time. While a map loads it runs at real speed. The camera
  update has its own clock (below); the connection's ping (0x537FF0, 0x537D60) keeps
  the PC's (1.3.1, `docs/item-queue.md`); other threads get the main
  thread's last value; a busy wait on the clock (300 000 calls in a frame) makes
  it move one ms per call. Logic: `replayclock_core.h` (`test_netrec`).
  **It must not go back from one replay to the next either** (1.2). The client's
  main loop (0x420C00) puts its next event at (context +0x3C) the time read at the
  start of the frame + the delay, and at the top sleeps `[+0x3C] - now()` in
  `WaitForSingleObject` (0x420C8F-0x420CC8), without handling window messages. Up to
  1.1 each replay put the clock back to the PC's in the click's frame: the next sleep
  lasted as long as the clock had been ahead after the previous replay (seeks, x2).
  Reproduced on 18 Dec 2026 in the test client: seek +100 s, *Leave*, enter the world,
  play again: 99.667 s ahead, frozen from 23:38:09.6 to 23:39:49.2; with the fix,
  98.724 s ahead, playing 0.9 s after the click. The info log has
  `replay: the client's clock is N ms ahead of the PC's (kept)` at each start. The addon polls with `DucielReplay_RealTime`, since
  `GetTime` and `OnUpdate`'s elapsed stand still while paused.
- **The camera's clock** (1.2, `camclock_core.h`). The client's camera moves by
  elapsed time: a wheel notch (`CameraZoomIn` 0x50FC60, `CameraZoomOut` 0x50FCD0)
  notes the input event's time (0xCF0BC8, client clock) as its start, and the camera
  update (0x511BC0 -> 0x50E8D0 -> 0x5112D0) moves the distance by (now - start) x
  `cameraDistanceMoveSpeed`. Up to 1.1 the update alone got the PC's time, so that the
  camera moves while the replay is paused, and it still did after the replay, where the
  client's clock keeps its offset until the game is closed. After pauses (client clock
  behind) one notch moved the camera by the pauses' length x 8.33 yd/s: to first person
  or to the maximum distance. After seeks or x2 (ahead) it did nothing until the PC's
  clock had caught up. The freecam had no part in it. Now the camera's clock goes on
  from the client's at the end of the last update, at the PC's speed, and the times the
  update leaves in the camera (movements +0x12C/+0x144/+0x15C, the easings' starts, mouse
  turn +0x238, cinematic model +0x4C) are moved to the client's clock: outside the update the
  camera only holds client times, however the replay ends. At x1 and in live play
  nothing is moved. `tests/test_camclock.cpp` runs the client's own zoom and easing code
  from WoW.exe through pauses, speeds, seeks and rewinds, with the old behaviour too.
- **Going ahead** plays fast (`netplay_seek_budget_ms`, 100 ms of handlers per
  frame), and skips what only shows something (combat log, chat, emotes, cast
  visuals, heartbeats; `skipWhenSeeking`) up to the last 5 s before the target.
- **Going back** (and jumps of more than 2 minutes ahead) cannot undo packets,
  so the world is rebuilt: every object removed, the last world entry before the
  target fed again (a loading screen), then a **save state** of the world 3 s
  before the target, then those 3 s played fast. Near the recording's start (no
  save state) everything from the entry is played fast.
- **Freecam** (first person). After the client's camera update (0x511BC0) the
  camera is put at its own point, moved with the player's own movement keys
  (bindings MOVEFORWARD, MOVEBACKWARD, STRAFE/TURN LEFT/RIGHT; JUMP and Space =
  up, Ctrl = down, Shift faster), along the view. The view has its own yaw and
  pitch, written into the camera's 3x3 matrix (+0x14, `setViewMatrix`: the
  layout, row or column, axis order and signs, is read from the client's matrix
  each frame; nothing is written if it does not match). They turn by the client
  camera's own turn while a mouse button is held, so the client's swing back on
  release or behind a moving character does not move the freecam. The client's
  view is read from its own matrix (its forward axis, row or column, found once
  against the camera-to-player line), not from that line: when the client's
  camera hits the ground it comes close to the player and the line swings, which
  flipped the freecam (a right-button look up turned it to the ceiling). A turn
  of more than 0.6 rad in one frame is skipped. The replay
  also stops writing the active player's facing while it is on. The wheel does nothing (the client's zoom only
  moves the orbit point, which is replaced). The map loads around the camera,
  and only what the recording had around the player is there. Those keys are
  kept from the game (the game window is subclassed) unless something is typed.

**Save states.** `WorldTracker` (netrec_core.h) follows the recorded packets,
with no client involved, and gives the world at any moment as messages to feed
after a world entry:

1. one create per object alive then: its create block as the server sent it
   (type, movement block), with its fields as they are at that moment
   (`SMSG_UPDATE_OBJECT` values merged; `SMSG_COMPRESSED_UPDATE_OBJECT` inflated
   with libdeflate; destroys and out-of-range removed), in creation order, in
   messages of at most 250 KB;
2. the client state the objects do not hold: the latest aura duration per slot,
   party member stats per member, group list, raid target icons, pet spells,
   and every spell cooldown of the last 10 minutes;
3. each unit's last movement message of each kind (`MSG_MOVE_*`,
   `SMSG_MONSTER_MOVE`, and those inside `SMSG_COMPRESSED_MOVES`).

Two rules make the rebuilt creates acceptable to the client (both found when
watching a recording started with Record crashed it in its update reader,
0x4651xx):

- **Server-sized updates.** The server's largest update in a city recording had
  44 blocks, 7 KB. Save states are written in updates of at most 32 blocks and
  16 KB (`UPDATE_MAX_BLOCKS`, `UPDATE_MAX_BYTES`), and the replay splits any
  larger update before feeding it (`splitUpdate`).
- **The server's mask width.** The server pads a player create's values mask to
  41 words (PLAYER_END), even when the last words are zero. The client reads a
  shorter one wrongly: the following bytes become other blocks, until a values
  block with more than 41 mask words overruns the reader's 41-word stack array
  (0x4665C9 / 0x465BE0). Creates keep at least the server's mask word count
  (`WorldObject::create_words`). Checked on a real recording: every rebuilt
  create is byte-identical to the server's.

They are fed with one clock offset (the state's moment = now), so a message
recorded a minute before it is received a minute ago: a path in flight goes on
where it was, a finished one leaves the unit at its end. Save states are built
on demand at the exact moment asked for, not at intervals: following the packets
costs about 2 ms per minute of a city recording (a few hundred ms for an hour),
the result is 30-150 KB. Checked against a real recording: states at six points
parse back to the same objects, fields and movement blocks; the formats parsed
every update, compressed update and monster move of it to the last byte.
Not in a save state: what the client keeps outside these messages and objects
(the cooldowns of spells cast after the target stay on after a rewind; chat and
combat log lines are not replayed).

The same tracker runs live while playing (not in a replay or a benchmark
session), so a recording can start anywhere, after a `/reload` too: following the
world costs about 2 ms per 45 s of city play, the `recording from now` log line
gives the live total.

**Benchmark.** Choose a recording and the fight to measure (the *Fight* button
cycles through its marked fights; `makePlan`'s `fight`, the second line of
`Replays\bench.txt`), set the number of runs (6: the first one warms the caches)
and press *Benchmark*. This sets `netplay=1` and
`netplay_runs`, and writes the file name to `Replays\bench.txt`. Then each
login (on any character, anywhere quiet, uncapped fps) replays the marked window
once, measures it and closes the game; the last run sets `netplay=0`. The
world at the catch-up's end (window start minus the 5 s preroll) comes from a
save state when it is more than 20 s after the entry: the same state every run,
and a few seconds whatever the fight's place in the recording, instead of
everything from the entry played fast. Before the window the benchmark waits for
the entry's loading screen to end; a loading screen inside the window still
fails the run. *Turn off*
stops early. Results: `Replays\Results\bench_<date>.txt` and one line per run in
`Replays\Results\bench_runs.csv`.

Without the addon: `/dperf netrec [mark]`, `/dperf netplay [file|status]`
(benchmark replay of a file now), and the settings below.

Settings (`ducielperf.cfg`): `replay` (1), `replay_live` (1), `netrec` (0), `netplay` (0),
`netplay_runs` (0), `netplay_s` (180, window length without marks),
`netplay_skip_s` (10, window start after the entry without marks),
`netplay_preroll_s` (5), `netplay_wait_s` (5), `netplay_budget_ms` (30, catch-up
and seek in a benchmark), `netplay_seek_budget_ms` (100, seek and rewind in a
watch replay), `netplay_exit` (1), `netplay_movetime` (1), `netplay_anim` (1).
0.9.65 (docs/bench-spikes.md): `netplay_slow_n` (12), `netplay_spike_ms` (16),
`netplay_wd_ms` (45), `netplay_wd_sample_ms` (2), `netplay_names` (1),
`netplay_target` (1), `netplay_clock` (1), `netplay_cursor` (1: the
cursor is put at the top centre of the game window before the preroll, so
world mouseover is the same in every run).
0.9.68: `netplay_session` (0: one run per login; 1: every run in one game session).
1.0: `replay_sandbox` (1: during replays the addons' `CustomData` / `Imports` files and the
combat and chat logs go to `Replays\Sandbox\`, see "Files the addons write" above).
1.0.1: `netplay_camera` (1: the camera put back to the session's first run's state at every
benchmark run's catch-up end), `netplay_fxflush` (1: the client's finished effects released
when a benchmark run's world is cleared); see "Same camera and effect lists every run".

The summary contains avg / sd / p50 / p95 / p99 / max frame time over the
window. With `framestats=1` it also has every counter as ms/frame and
calls/frame over the same frames, i.e. the `/dperf wr` table for the whole
window instead of 30 s.

## Measuring run-to-run variance (target < 3 % on average frame time)

Uncap the frame rate first (`d3d9.presentInterval = 0` in `dxvk.conf`): with
vsync every run averages exactly 16.666 ms. Run the benchmark 6 times, then:

```powershell
$r = Import-Csv D:\OctoWoW\Replays\Results\bench_runs.csv | Select-Object -Last 5
$a = $r | ForEach-Object { [double]$_.avg_ms }
$m = ($a | Measure-Object -Average).Average
$sd = [math]::Sqrt(($a | ForEach-Object { ($_ - $m) * ($_ - $m) } | Measure-Object -Sum).Sum / ($a.Count - 1))
"avg {0:N3} ms, sd {1:N3} ms, cv {2:P2}, range {3:P2}" -f $m, $sd, ($sd / $m), ((($a | Measure-Object -Max).Maximum - ($a | Measure-Object -Min).Minimum) / $m)
```

Noise sources seen or expected, and how to keep them out:

- **First run after boot** reads the MPQs from disk: discard run 1.
- **The mouse cursor** (27 Nov, docs/bench-spikes.md): the raid series' bimodal
  `uiUpdate` is outside the OnUpdate scripts and most likely mouseover work
  under a cursor left in a different place each run; `netplay_cursor=1` fixes it.
- **Addons.** In the city series, one run in four had 0.5 ms/frame less
  `uiUpdate` (outside `uiOnUpdate`) while every world counter matched: an addon
  doing less work that session. `ui_update_ms` is in the CSV to spot it.
- **Where the replaying character stands and the camera zoom/pitch:** same
  character, same spot. In one session the camera is put back every run
  (`netplay_camera=1`, 1.0.1); with one run per login it starts from the login's view.
- **Other clients and background programs:** the summary's frames include
  them. `gputimer` already logs other WoW processes.
- **Lua GC** timing depends on the heap at the start: the same character and
  addons give the same start; `gcdefer` is unchanged by the replay.

## Still to check in the game

1. DucielReplay: record (with the walk / jump animations), watch with pause
   (do cooldowns and buff timers stop?), seek both ways, speed, freecam and the
   actions feed; does the player model still disappear at times (it did with the
   position written alone)? Rewinds and long jumps with save states: units where
   they were and moving on, auras and their timers, the log's "save state" lines
   (objects, time to build and to feed).
2. A raid recording with marks: a 6-run benchmark and the variance above.
