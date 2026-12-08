# Terrain loading around loading screens

Measured with a temporary terrain load diagnostic (`terraindiag`, commit
ca736df, removed in the next commit; `git show ca736df` has its code) on
2026-11-23: a dungeon entered and left, a
boat to the other continent, a teleport on the same continent, a
hearthstone back. WoW.exe 1.12.1 build 5875.

## Question

The freeze log showed frames of 250-700 ms right after most loading screens,
with `wmAreaWait` 105-163 ms (16-25 synchronous ADT area waits, 0x698689 ->
0x443BD0) and `wmChunkCreate` 130-170 ms (3,528-3,969 map chunks created).
benilla caps the same wait; would a cap help here?

## How a load streams the terrain

- Loading screen: 0x66FBE0 computes the streaming rectangle from a position
  (0x672730), then the map load 0x6941F0 runs the map update 0x698390 with
  synchronous reads (0x86A2D0 = 1) and waits for every file (0x443D30).
- Teleport on the same map, no loading screen: 0x66FC80 does the same with
  0x694920 ("reload in place").
- Rectangles: outer 0xC63274.. (67x67 chunks at far clip 1000), inner
  0xC7B2A8.. (63x63). Every area touching the inner rectangle is waited for
  and all its chunks are created in the same update.

## Results

| Event | Load | Areas / inner chunks after the load | First frame's map update |
|---|---|---|---|
| Dungeon left (Stormwind) | 656 ms (map update 562 ms) | 25 / 3969 of 3969 | 77 ms (outer ring chunks), then 17, 6, 7... |
| Dungeon entered (WMO-only map) | 67 ms | no terrain | 0.2 ms |
| Hearthstone | 571 ms | 25 / 3969 | 51 ms, then 8, 6... |
| Teleport, same continent (reload in place) | 291 ms, **no loading screen** | 25 / 3969 | 12 ms |
| **Boat to the other continent** | 446 ms: rectangle r479-545 c478-544, **around map coordinates (0, 0)** | 36 / 3969, at the wrong place | **289 ms: rectangle r540-606 c622-688, 0 of 20 inner areas loaded, all 20 waited for, 3969 chunks created** |

So:

1. **A normal loading screen already loads everything the first frame
   needs.** The first frame after it only creates the outer ring's chunks
   (50-77 ms), then a few milliseconds per frame. Nothing is waited for.
   The long "freeze" frames logged at loading screens are mostly the loading
   screen's own frame (the load runs inside one frame while the loading
   screen image is shown), not a hitch in the world.
2. **Transport arrivals (boat, zeppelin) stream the wrong place.** The load
   is given a position near (0, 0): the player's position relative to the
   transport, read as a map position (the server sends transport-relative
   coordinates; the transport itself is only created by a later object
   update). The loading screen spends ~330 ms loading 36 areas around the
   map's centre, then the first frame at the real position waits for all 20
   inner areas and creates every chunk: the 250-300 ms hitch with ~20 area
   waits and 3969 chunk creations seen in the freeze log.
3. **A teleport on the same continent** has no loading screen: its
   synchronous reload (291 ms) is a visible hitch, but it is the work itself
   (25 areas), not a wait that could be skipped.

## Transport arrivals: what the player sees

When the player arrives aboard a transport, the client does not end the
loading screen at the player's arrival: 0x5DEA50 tests whether the player
rides a game object (0x5DEB93-0x5DEBB2) and then calls 0x4083C0(1) (the
world is drawn under the screen) instead of 0x407E80 (end the screen). The
screen is ended later by 0x60A920, a per-frame check on the player: while
the screen is up (0x407E70) and the player is on a transport (0x5FA6D0), it
ends it once the transport's model is loaded (0x670910: WMO flag 8 ->
0x6A2550, M2 flag 0x40 -> 0x710450). A third site, 0x5F54DE, shows a
transport's route screen (0x407DE0), reloads the map in place at the
transport's position (0x66FC80 -> 0x694920) and ends the screen.

So the 289 ms first frame of a boat arrival runs while the loading screen is
still up: it makes the loading screen longer, it is not a freeze in the
world. The whole cost of a transport arrival is the wasted load around
(0, 0), about 330 ms of loading screen per boat or zeppelin trip.

## Conclusion

- **No cap on the area wait.** In every case it either never runs (normal
  loading screens) or guards areas the next frame needs at once (transport
  arrival). Skipping it would also crash: 0x69868E reads the area object
  without a null check (`mov ecx,[esi+eax*4+0x278]`).
- **Transports: not worth a fix for now.** Skipping the wasted load around
  (0, 0) would need the transport transfer detected at load time
  (`SMSG_TRANSFER_PENDING`'s transport block) and the load's own map update
  (0x69446E -> 0x698390) skipped, which also runs other passes (0x6A6710
  and the WMO / chunk passes). Loading at the real arrival position is not
  possible: the transport only exists after the next object update. The gain
  would be ~330 ms of loading screen per boat or zeppelin trip, with no
  visible freeze removed.
