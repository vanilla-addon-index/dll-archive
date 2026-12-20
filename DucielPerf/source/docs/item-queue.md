# Crash when the world is left: the game's deferred item queue (1.3.1)

On 19 Dec 2026 the game crashed during a replay, while the user was skipping forward 30 s at a
time, less than a second apart:

```
ERROR #132 (0x85100084) Fatal Exception
The instruction at "0x004648AC" referenced memory at "0x00000024".
004648AC <- 00464886 <- 00468473 <- 00D0814E <- 00420BF1 <- 0040411E
```

Two things had to meet: a bug of OctoWoW's `WoW.exe` of 18 Dec 2026, and a disconnection that our
replay caused. Both are fixed on our side.

Code: `src/modules/itemqueue.cpp`, `itemqueue_core.h` (the guard), `src/modules/netrec.cpp`,
`replayclock_core.h` (the ping, the end of the replay). Tests: `tests/test_itemqueue.cpp`,
`tests/test_netrec.cpp`.

## 1. The game's bug: a queue read without a world

That `WoW.exe` (13,316,096 bytes; the one before had 7,024,640) has a section of its own code at
0xD06000, which puts off the rebuild of a player's look when an item others see changes:

| Address | What |
|---|---|
| 0xD08000 | Enqueue, called at 0x5E283D instead of the rebuild 0x5DEE30. Keeps the GUID, the field and the 12 dwords the item had before, one entry per player and item, 0x40 bytes each at 0xD09000. 1024 entries at most: after that it rebuilds at once, as before (counter 0xD08814): a full queue is harmless |
| 0xD08100 | Wrapper, called at 0x42101D (the main loop's poll, once a turn) instead of 0x4245B0: that function, then the flush inside pushad / popad |
| 0xD08115 | Flush: for each entry the player's object (0x468460), and the rebuild if the item is still another one than before |
| 0xD08200 | Called at 0x5ED952: leaves out the first set-up of an item already in the queue |
| 0xD08800, 0xD08804 | Entries in the queue; 1 during a flush (the changes it makes are applied at once) |

0x468460 reads the object manager [0xB41414] and does not check it. The manager is destroyed by
0x467700 when the world is left (0x401EE0: logout, or connection lost) or changed (0x401BC0);
nothing empties the queue there. One turn of the main loop: the events and the messages waiting,
among them the end of the world, then the flush, then the frame. Entries queued after the last
flush (a replay feeds its messages at the end of the frame; live ones come in the same turn) are
looked up without a manager: 0x4648AC reads address 0x24.

In the crash's dump the queue held one entry, the first (the counter and the entry's address are
still on the stack), for a player of the recording's raid.

**A normal logout can crash the same way**, without ducielperf.dll: it takes someone in sight whose
equipment changes in the very turn of the main loop that ends the world. On a world change the
queue is kept too, and its entries are applied in the next world.

### The guard

- The wrapper's call at 0xD0810C goes to `flushDetour`: with a manager, the client's flush, as
  before; without one, the queue and the flag are cleared.
- 0x467700 is detoured: after it, the queue is emptied (not during a flush, which clears it itself).
  No entry of one world reaches the next.

The bytes of the three functions, the call at 0x42101D and the start of 0x467700 are compared
first. On a `WoW.exe` without the queue, or with another one, nothing is written and the log says
which:

```
itemqueue: guard of the game's deferred item queue on (ok)
itemqueue: this WoW.exe has no deferred item queue: nothing to guard
itemqueue: the code at 0xD08115 is not the expected one: the guard of the game's item queue stays inactive
```

When entries are dropped: `itemqueue: world left or changed with 1 item change(s) not applied yet:
dropped`. There is no setting.

## 2. Why the world was left: the pings followed the replay's clock

The client sends `CMSG_PING` when its clock is 30 s past the last one (0x537FF0, on the network
thread; the last one's time is at connection +0x1A64). A replay lets that message out, the only
one, to keep the real connection. But it read `OsGetAsyncTimeMs`, which follows the replay
(`docs/netreplay.md`): each +30 s skip was worth a ping. The journal of the crash has one ping
every 30 s, then 12 in 10.3 s, and the world is left 235 ms after the last one, without
`SMSG_LOGOUT_COMPLETE`.

MaNGOS (`WorldSocket::HandlePing`) counts the pings under 27 s after the previous one and closes
the connection of a player above `MaxOverspeedPings`. Eleven such pings fit a limit of 10. **That
is the likely reason, not a proven one**: OctoWoW's setting is not known, and the rule spares game
master accounts, which our test account is.

Now the ping timer and the answer's handler (0x537D60, which notes the latency) get the PC's clock;
everything else keeps the replay's. Pings are 30 s apart whatever the replay does: skips, x2
(one every 15 s before), pause (none before). A ping time noted on a clock ahead of the PC's (a
connection made after a replay) is put back, or the next pings would wait as long.

## 3. A replay whose connection is lost

The server's messages are dropped during a replay, and nothing but pings is sent. When the
connection was lost, the replay went on behind the login screen and kept doing so. Now it ends when
the client leaves the world (`replay ended: the connection to the server was lost`), as after
*Leave*: the client's clock at real speed, nothing of the replay saved, live play again.

## 4. Checked

In a test client with the same `WoW.exe`, on a private server (19 Dec 2026). "Entry kept in the
queue": a test build adds an entry for an unknown player whenever the queue is empty.

| Case | 1.3 | With the fix |
|---|---|---|
| Ordinary logout, entry kept in the queue | crash, the same stack | no crash |
| Replay, +30 s skips, connection cut by the server, entry kept in the queue | crash, the same stack | no crash, the replay ends |
| Rewinds, *Leave*, a second replay, logout after a replay, entry kept in the queue | the entry goes from one world to the next (seen on a rewind; the others were not run) | no crash, entries dropped |
| Replay, skips, connection cut, queue left alone | no crash in three tries (the queue was empty at that moment; up to 32 entries during the skips) | - |
| Pings during +30 s skips | 12 in 8 s | 1 in 11 s |
| The `WoW.exe` of before, 14 skips of +30 s, 29 s of pause, *Leave* | - | guard inactive, the log says so; no ping during the last 8 s of skips, one during the pause |

Not reproduced: the disconnection by the server itself after quick skips, and the crash without an
entry added by the test. Not tried: logging in again in the same game after the connection was lost
during a replay.

`test_itemqueue` runs the queue's own code at its addresses, with and without the guard: normal
changes, an item put back, a change made by a rebuild, a full queue, the world left and changed.

## 5. Side effect on `visibleitem_skipui`

With that `WoW.exe`, 0x5E2810 only adds to the queue, and the rebuild comes later from the flush:
the setting no longer saves anything for the other players' items (`docs/appearance.md`). Not
changed here.
