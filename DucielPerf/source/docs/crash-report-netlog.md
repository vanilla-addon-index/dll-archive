# Crash report and network message journal (1.0.1)

Two diagnostics for bug reports, both on by default, both in the settings window's
Expert mode (Features, Bug reports). Code: `src/modules/crashlog.cpp`,
`crashlog_core.h`, `netlog.cpp`, `netlog_core.h`, `crashsafe_text.h`. Tests:
`tests/test_netlog.cpp`, `tests/test_crashlog.cpp`.

## Network message journal (`netlog`)

**Why.** In the benchmark night of 4 Dec 2026, every game of Nefarian, Firemaw and ZG
was sent back to the character screen ~2.7 s after `CMSG_PLAYER_LOGIN`
(`SMSG_LOGOUT_COMPLETE`, 0x04D). framestats only keeps the 10 slowest opcodes, so we
could not tell whether `SMSG_LOGOUT_RESPONSE` (0x04C) came first, or whether this
client had sent `CMSG_LOGOUT_REQUEST` (0x04B). The sign of such a kick in
`ducielperf_info.log`: "UI load" twice, 4-5 s apart, in the same process.

**What.** A ring of the last 1024 messages, both ways: QueryPerformanceCounter time,
opcode, size, the first 8 payload bytes and flags (inside another message's handler;
a live message dropped or a send blocked while a replay runs). Kept apart from the ring,
the times of the last `CMSG_PLAYER_LOGIN`, `CMSG_LOGOUT_REQUEST`, `CMSG_LOGOUT_CANCEL`
(0x04E; one sent after the `SMSG_LOGOUT_COMPLETE` that answered the request is kept apart,
see below), `SMSG_LOGOUT_CANCEL_ACK` (0x04F), `SMSG_LOGOUT_RESPONSE` (with its reason and
"instant" byte), `SMSG_LOGOUT_COMPLETE` and `SMSG_NEW_WORLD`, so a long logout wait in a
raid still has them.

**Where it is fed.** netrec's detours, installed by default (setting `replay`):
`NetClient::ProcessMessage` 0x537AA0 (received; the replay's own fed messages are
not logged) and `NetClient::Send` 0x5379A0 (sent; the client's opcode is the first 4
bytes of the store). Per message: one QPC read, one atomic increment, a 32-byte slot.
No file, no lock. With `replay=0` there is no journal (the log says so).

**When it is written.**
- `World_HandleLogoutCleanup` 0x491180 (the hook scripts.cpp already had: logout,
  logout by the server, disconnect; not `/reload` or loading screens): the messages
  since the previous write go to `Logs\ducielperf_net.log` (`.old.log` past 4 MB),
  under a header with what the logout messages say:

  ```
  ===== 2026-12-09 18:34:00.126  world left (logout, logout by the server or disconnect) (process 7484, ducielperf 1.0)
    CMSG_PLAYER_LOGIN: 2.7 s ago
    CMSG_LOGOUT_REQUEST (0x04B) sent: no, not since the login
    SMSG_LOGOUT_RESPONSE (0x04C) received: no
    SMSG_LOGOUT_COMPLETE (0x04D) received: 0.0 s ago
    so: logged out by the server: this client did not ask (no CMSG_LOGOUT_REQUEST since the login); 2.7 s after CMSG_PLAYER_LOGIN
    messages: 412 since the last write; times relative to now, <- received, -> sent
    18:33:57.426     -2700.0 ms  -> CMSG_PLAYER_LOGIN (0x03D)  12 B
    18:33:57.501     -2625.1 ms  <- SMSG_UPDATE_OBJECT (0x0A9)  x37 in 120.4 ms, 23456 B
    ...
  ```

  Runs of the same message are folded into one line; world changes and the login and
  logout answers show their first payload bytes. When both 0x04C and 0x04D came, an
  `order:` line says which came first. `ducielperf_info.log` gets one line:
  `world left: <the "so:" text> (network journal: Logs\ducielperf_net.log)`.
- `/dperf netlog` (`DucielPerf_NetLog()`): the same at once, without the verdict.
- The crash report: the logout lines and the last 64 messages.

**The verdict** (`so:`), only counting messages since the last `CMSG_PLAYER_LOGIN`:

| Messages | `so:` |
|---|---|
| no request, no `SMSG_LOGOUT_COMPLETE`, last message sent `CMSG_CANCEL_TRADE` (0x11C) < 1 s before the end (1.2: the client closing) | `game closed by this client (no logout)` |
| no `SMSG_LOGOUT_COMPLETE` otherwise | `left the world without SMSG_LOGOUT_COMPLETE (disconnect?)` |
| 0x04D, no `CMSG_LOGOUT_REQUEST` | `logged out by the server: this client did not ask (...)` |
| request, `CMSG_LOGOUT_CANCEL` before 0x04D, `SMSG_LOGOUT_CANCEL_ACK` after the cancel, then 0x04D | `logged out by the server: it acknowledged this client's CMSG_LOGOUT_CANCEL, then logged out anyway` |
| the same without 0x04F | `unclear: this client asked, then cancelled before 0x04D; the server did not acknowledge the cancel` |
| request refused (0x04C reason not 0), then 0x04D | `unclear: the server refused this client's logout request, then logged out anyway` |
| request, then 0x04D (a cancel after 0x04D does not count) | `logout asked by this client` |

The request line says `(then CMSG_LOGOUT_CANCEL x s ago, acknowledged by
SMSG_LOGOUT_CANCEL_ACK)` or `(..., no SMSG_LOGOUT_CANCEL_ACK)` for a cancel before 0x04D,
and `(CMSG_LOGOUT_CANCEL after 0x04D: the client closing its logout popup, too late to
count)` for one after it.

**The cancel after 0x04D (fixed 10 Dec 2026).** Until then the verdict took any cancel
sent after the request as "no request", and 41 of the 58 world exits in the user's
`ducielperf_net.log` (9 Dec 19:45 to 10 Dec 13:43, multibox) read "logged out by the
server: this client did not ask", while their own lines showed the request accepted and
0x04D ~19.5 s later. In all 41 the 1.12 client sends `CMSG_LOGOUT_CANCEL` 0.1-0.5 ms
*after* receiving 0x04D, never before it: the 20 s "logging out" popup (FrameXML's
`CAMP` dialog, whose `OnHide` calls `CancelLogout()`) closes when the world is left. The
instant logouts (rested, no popup) never send one, and no addon in `Interface\AddOns`
calls `CancelLogout`. The server is already done: none of the 41 gets a
`SMSG_LOGOUT_CANCEL_ACK`, while a cancel made in the popup (10 Dec 11:01:14) got its 0x04F
78 ms later. The opcode is right (0x04E in the vMaNGOS 1.12 list, next to 0x04F). Since
`Ring::add` files a cancel sent after the 0x04D that answered the last request apart
(`Keys::cancel_late`), it no longer counts. Replaying the 58 blocks through the new
`formatVerdict` (their logout messages re-fed to a `Ring`): 41 "logged out by the
server" become "logout asked by this client" (50 in all), the 8 disconnects stay; the
same replay through the old code gives the file's counts exactly (8 / 41 / 9).

Opcode names: the vMaNGOS 1.12 list, for the messages most likely to show up
(`netlog_core.h`); others are written in hex.

## Crash report (`crashlog`)

**Why.** 39 ERROR #132 since October, several at addresses inside other DLLs, and the
game's `Errors\*.txt` does not say which module. Until now: parse the minidump by hand.

**Where it hooks.** The game's top-level exception filter, 0x64DF80, set once at startup
(`SetUnhandledExceptionFilter` at 0x64DF70, called from 0x40212C; 0x64DF80 has no other
reference). It writes the ERROR #132 report and the minidump. A MinHook detour (prologue
checked: `55 8B EC 6A FF 68 20 E6 80 00`) writes ducielperf's report, then calls the
game's filter, so the game's own report and minidump come as before. No vectored handler
and no `SetUnhandledExceptionFilter` of our own: exceptions that someone handles (other
DLLs' handlers, `__try` blocks, `IsBadReadPtr`) never reach it, so nothing is written for
them, and the other DLLs' handlers are left alone. One report per process; the stack
overflow report of 0.9.64 (`Logs\ducielperf_crash.txt`, netrec.cpp) is unchanged.

**Crash-safe.** Static buffers only (160 KB of text, the module table), no heap, no C
library in the report (its own text writer, `crashsafe_text.h`), no lock: the module list
is read from the PEB's loader list, not through the loader (whose lock the crashing thread
may hold), and every read of memory that may be bad goes through `ReadProcessMemory`, which
returns an error instead of faulting again. The file is opened with `CreateFileW` and
appended to (`.old.log` past 1 MB).

**What it contains.**
- ducielperf version, the DLL's link time (PE time stamp) and base;
- exception code and name, address, for an access violation the kind and the address;
- `in:` the faulting module + offset (WoW.exe addresses as virtual addresses, base
  0x400000, as in the game's report and the docs; other modules as `name+offset`);
- the thread (main thread or not), registers (each with its module when it points into one),
  16 code bytes at EIP;
- the frame pointer chain (WoW.exe is built with frame pointers) and the return addresses
  found on the stack from ESP (values just after a call instruction in a module: the frames
  the chain misses, and leftovers of calls that already returned), each as module+offset;
- the running Lua functions, innermost first, read as the freeze watchdog does
  (`lua_State*` at 0xCEEF74): `file:line (function at line N)`, C functions as
  module+offset;
- the network journal's logout lines and last 64 messages;
- every loaded module: range, PE time stamp, link time when it is one (system DLLs carry a
  hash).

## Tests

- `test_netlog`: the text writer, dates, the 4 Dec kick (no request, 2.7 s after the login),
  a normal logout, 0x04D before 0x04C, a relogin, a disconnect, the 10 Dec logout (request
  accepted, 0x04D 19.6 s later, cancel 0.5 ms after it), a cancel in the popup then a new
  request, a cancel acknowledged by 0x04F then 0x04D, the same without 0x04F, an old 0x04F,
  a refused request then 0x04D, a cancel then no 0x04D, a kick then a cancel, replay flags,
  folded lines, the ring wrapping.
- `test_crashlog`: the module list from the test's own PEB, the call test, addresses,
  the Lua call stack from a fake `lua_State`, a whole report. Then end to end: the real
  `build/ducielperf.dll` is loaded in a copy of the test (ASLR off) in a temporary game
  folder, with WoW.exe's file mapped at 0x400000 (not run) and small bodies written over
  ProcessMessage, Send, World_HandleLogoutCleanup and the crash filter after its prologue
  (`ExitProcess(0x132)`). It sends `CMSG_PLAYER_LOGIN`, receives messages and
  `SMSG_LOGOUT_COMPLETE` through the hooked functions, leaves the world, sets 0x64DF80 as
  the top-level filter as the game does, and writes to address 4. Checked: exit code 0x132
  (the game's filter ran after ours), `ducielperf_net.log` and its verdict, the info log
  line, and the crash report's sections.

In the game since 9 Dec: the journal is written at every world exit (58 on 9-10 Dec:
logouts with and without the 20 s wait, 8 without 0x04D). Not yet checked in the game: a
real kick, and a real crash with the game's ERROR #132 and minidump after our report.
