# pfUI: five small changes, measured (Duciel fork, 1 Dec 2026)

Measured on a recording of a 37-player Blackwing Lair raid (176 s of its first
fight; 103 s of its fourth fight for item 3), replayed by DucielPerf on the
OctoWoW client (ClassicAPI loaded), with the camera and cursor held still.
Every change could be turned on or off without editing files, through a
DucielPerf setting (`pfui_ab`, one bit per change), so each pair of numbers
below comes from the same build and the same replay. Each side ran at least
5 times; ranges are the lowest and highest run. All changes are marked
`(Duciel)` in the code.

## 1. Animation groups owned by frames, not by textures or font strings

ClassicAPI's `OnLayerUpdate` hook walks every region of every shown frame as
soon as any region (texture or font string) owns an animation group. pfUI had
several: the combat feedback text on unit frames, the action button press
animation, the tracking icon pulse, the `/pfui` search flash and the unlock
mode readout. Each now sits on a small Frame that owns the group instead.

The hit indicator's group is also made at a unit frame's first hit instead
of when the frame is created.

| per frame | before | after |
|---|---|---|
| region lookups by ClassicAPI | 3,552-3,934 | **0** |
| animation groups owned by regions | 90 | 0 |
| `OnUpdate` time of all frames | 0.680-0.694 ms | 0.428-0.431 ms |
| UI update | 1.036-1.059 ms | 0.783-0.790 ms |
| **average frame** | **7.041-7.144 ms** (mean 7.100) | **6.754-6.786 ms** (mean 6.766) |
| 95th / 99th percentile | 12.52-12.70 / 16.84-17.15 ms | 12.19-12.27 / 16.52-16.72 ms |

**-0.33 ms per frame (-4.7%)**, 5 runs each way, each run a new login; the
ranges do not overlap. "Before" restores pfUI's original unit frame and action
button code (groups made at frame creation, owned by the text); the tracking,
search and unlock changes are on in both columns.

## 2. Boss frames built when entering an instance, not at the pull

The five boss frames were built by the first `INSTANCE_ENCOUNTER_ENGAGE_UNIT`,
in the frame of the pull. They are now built at `PLAYER_ENTERING_WORLD` when
it is a raid or a dungeon, behind the loading screen (still on demand
elsewhere, so a `/reload` in town does not pay for them).

| `INSTANCE_ENCOUNTER_ENGAGE_UNIT` callback (`boss.lua`), per fight | at the pull | at instance entry |
|---|---|---|
| total | 11.51-11.84 ms | 0.81-0.85 ms |

**About -11 ms in the pull's frame**, 5 runs each way, each a new login
(timed by wrapping pfUI's event callbacks). The average frame does not move
(6.705-6.750 against 6.736-6.757 ms).

## 3. Inspect and talent skins applied when the frame first shows

On this server, a FrameXML script loads `Blizzard_InspectUI` and
`Blizzard_TalentUI` with `LoadAddOn` when an addon whisper arrives, in the
middle of a fight. pfUI skinned both frames in that same frame (`HookAddon`).
A new helper, `pfUI.api.SkinOnFirstShow`, runs the skin in the frame's first
`OnShow` instead (or at once if the frame is already shown).

| frame of the mid-fight load (1258.42 s of the recording) | skin at load | skin at first show |
|---|---|---|
| `ADDON_LOADED` callbacks (ClassicAPI `EventUtil`) | 3.03-3.22 ms | 0.06 ms |
| the whole frame | 37.38-40.61 ms (mean 38.55) | 32.79-36.80 ms (mean 34.77) |

**About -3.8 ms in that frame**, 5 runs each way, each a new login. The skin
now costs the same when the player first opens the inspect or talent window,
outside combat in most cases.

One catch: by the time `InspectFrame`'s first `OnShow` runs, Blizzard has
already filled the item slots, and the skin's `StripTextures` clears their
icons too (the first inspect showed empty slots until a tab change). The skin
now calls `InspectPaperDollItemSlotButton_Update` on each slot after
skinning. Any other skin moved to first show needs the same care.

## 4. updatenotify listens to `CHAT_MSG_ADDON` on its own frame

In a raid, `CHAT_MSG_ADDON` fires many times per second. Going through the
event registry ran the callback machinery for every message; a plain frame
with an `OnEvent` script calls the check directly.

| | registry | plain frame |
|---|---|---|
| callback registry cost | 0.019-0.020 ms/frame | 0.007 ms/frame |
| ClassicAPI total | 0.228-0.231 ms/frame | 0.197-0.198 ms/frame |

About 2 ms saved per second of raid. The average frame time moved within the
run-to-run noise.

## 5. A time budget for the unit frame flusher

The flusher now stops after 2 ms in one frame (`debugprofilestop`) and
continues with the remaining unit frames in the next frame.

| | no budget | 2 ms budget |
|---|---|---|
| flusher's worst frame | 6.45-12.00 ms | 2.01-2.08 ms |
| frames over 16 ms (mean per run) | 310 | 293 |
| 99th percentile frame | 16.96 ms | 16.83 ms |
| average frame | 6.559 ms | 6.548 ms |

The total work is the same; it is spread so a large burst of unit events no
longer makes one long frame.
