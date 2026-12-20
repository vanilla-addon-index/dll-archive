# Spell areas told as they come and go (`DP_SetAreaCallback`)

For addon authors: the wiki's
[Area drawings](https://git.duciel.dev/duciel/DucielPerf/wiki/Area-drawings). This is how it
works. Code: `src/modules/areacb.cpp` (client side), `src/modules/areacb_core.h` (who is told
what), `tests/test_areacb.cpp`.

## Why

BigWigs draws dangerous areas from `DP_ScanAreaEffects`, 4 times a second: an area shows up to
0.25 s late, and the scan runs all the time.

## The client's side (build 5875)

| Address | What |
|---|---|
| 0x5D5420 | `CGDynamicObject_C`'s init, `__thiscall(object, 3 args)`, `ret 0xC`; one caller, 0x465E37, in the create block reader 0x465C50 |
| 0x464920 | Object manager: destroy by GUID, `__stdcall(low, high)`. Called for a destroy packet (0x4674CF), an out of range block (0x465F4F, 0x465FA6) and an object whose last reference goes (0x46844A) |
| object + 0xE8, + 0xE4 bit 0x10 | References, and "destroyed by the server, kept while referenced": still in the object list, so the scan leaves it out |
| 0x465D8E | `call 0x465330`, in 0x465C50: a create block for an object the client still has (+0xE4 bit 4). 0x4645B2 has taken its "destroyed" bit back, it is refreshed in place, no init |
| 0x467820 | Object manager torn down (map change, logout): no call of 0x464920 |
| 0x764340 | `call 0x765650`, CSimpleTop's update: once a frame, before any `OnUpdate` |

## How

1. **Noting.** A detour on 0x5D5420 and the redirected call at 0x465D8E set a flag; a detour on
   0x464920 drops the GUID from the list of known areas. None calls Lua: the client is in the
   middle of a packet.
2. **Reading.** At 0x764340, if something was noted, the object list is read again and compared.
   Also once a second with a subscriber, in case a way in or out was missed. If one of the three
   is not the client's any more, the list is read every frame.
3. **Telling.** Each subscriber has the list of the areas it was told about. What it is told is
   the difference with the areas there now, removals first. First areas, changed filters, map
   changes and reused GUIDs (each area has a serial of its own) all come from that one rule.

0x764340 is after the frame's packets and before the addons' `OnUpdate` and the drawing: a shape
drawn from the function shows in the same frame as the area. It is in the main loop, outside any
Lua call and any walk of the frames. An area that came and went between two frames is not told.

The subscriber's list changes just before each call, and each planned call is checked again
then: a function may subscribe, change a filter or leave, itself or another, during the
delivery. What it changes is told in the next frame.

The functions are kept in the Lua registry, so they go with the Lua state. The list of
subscribers is emptied when a new state is made (game or login screen) and when the state is not
the one they came from. They run in `lua_pcall` with the taint they were given with, as the client
runs a frame's script (0x702710). The first error of each goes to `geterrorhandler()` from
`lua_pcall`'s error function (the stack can still be read) and to the log.

**Cost.** Nothing is hooked before the first subscription. After it, a test per frame and per
object destroyed, plus the reading of the object list described above. The local player is
looked up only before a reading: by unit name, every frame, it was 6 us of the 6.5.

## Measured

Private test client, 19 Dec 2026, Undercity, 260 objects, 60 frames per second.

| What | Result |
|---|---|
| Frame of the call against the first frame a scan sees the change (40 Flamestrikes) | the same, 40 of 40, for the add and for the remove |
| A scan 4 times a second, later than the call | add: 127 ms on average, 234 at worst; remove: 114 ms, 234 at worst |
| Shape drawn from the function | in that frame's picture (`Screenshot()` from the function, frame number on screen) |
| Back in range | the same frame, 5 of 5; up to 1 s late before 0x465D8E was redirected |
| Frame with a subscriber, nothing to read | 0.38 us (time stamp counter around the added work, throwaway build) |
| Frame with a reading | 25 to 31 us |
| Frame once everyone has left | 0.05 us |

Not checked: a raid, the areas of a monster or another player (all were the player's own, cast
by GM command, with a facing of 0), the reading every frame used when another DLL has changed
the client's functions.

