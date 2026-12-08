# Queued instance reset and PvP menu entry (1.0, `reset_queue`, `pvp_menu`)

Two entries of the player's own right-click menu. Code: the "Queued instance reset" and
"PvP toggle in the player's menu" sections of `assets/addons/DucielPerf/DucielPerf.lua`
(one `do` block); tested by `tests/addon/test_resetpvp.lua` over stand-ins of OctoWoW's
FrameXML (`tests/addon/unitpopup_stock.lua`). Both settings are on the Features page, on
by default, live.

## What the game does

- `UnitPopupMenus["SELF"]` (patch-4.mpq `UnitPopup.lua`) is the player's menu:
  `LOOT_METHOD, LOOT_THRESHOLD, LOOT_PROMOTE, LEAVE, RESET_INSTANCES, RAID_TARGET_ICON, XP,
  MOVE, MOVE_RESET, CANCEL`. "Reset all instances" opens `StaticPopup_Show
  ("CONFIRM_RESET_INSTANCES")`, whose `OnAccept` calls `ResetInstances()`.
- pfUI's player frame opens the same entries through `ClassicAPI_ToggleUnitMenu`
  (ClassicAPI's embedded `Util/SecureUnitMenu.lua`), but under another name: it copies
  SELF without `CANCEL` into `UnitPopupMenus["CLASSICAPI_UNITMENU"]` and calls
  `UnitPopup_ShowMenu(dd, "CLASSICAPI_UNITMENU", unit)` on its own dropdown
  (`ClassicAPIUnitMenuDropDown`), then adds its Cancel. pfUI swaps
  `RESET_INSTANCES` for its own `RESET_INSTANCES_FIX` (`modules/player.lua`), which opens
  the same confirmation.
- The server answers a reset with one system message per instance, from GlobalStrings
  (patch-5.mpq): `INSTANCE_RESET_SUCCESS` ("%s has been reset."), `INSTANCE_RESET_FAILED`
  ("Cannot reset %s.  There are players still inside the instance."),
  `INSTANCE_RESET_FAILED_OFFLINE` and `INSTANCE_RESET_FAILED_ZONING`. The addon matches
  them through these globals, not English text.
- `TogglePVP()` is what `/pvp` calls (patch-4.mpq `ChatFrame.lua`). It flips the
  player's PvP *wanted* flag (`PLAYER_FLAGS_PVP_DESIRED`, 0x200), which the server sets at
  once. `UnitIsPVP` is another thing, the PvP state (`UNIT_FLAG_PVP`): it can stay off
  (sanctuary) and stays on 5 more minutes after the wanted flag is cleared. WoW.exe has no
  Lua function for the wanted flag (no `GetPVPDesired`, `IsPVPTimerRunning`); ClassicAPI.dll
  adds `GetPVPDesired`. When the flag changes the client itself prints
  `PVP_TOGGLE_ON_VERBOSE` ("You are now flagged for PvP combat and will remain so until
  toggled off.") or `PVP_TOGGLE_OFF_VERBOSE` (WoW.exe 0x5EEAFF tests bit 0x200 of the
  player flags), as a system message.

## Who refuses an offline member

The server. `ResetInstances()` (WoW.exe 0x48A6B0) only builds and sends
`CMSG_RESET_INSTANCES` (opcode 0x31D), with no check of the group. The refusal comes back
as `SMSG_INSTANCE_RESET_FAILED` (0x31F, handler 0x49E540): a reason (uint32) and a map id;
reason 0 shows `INSTANCE_RESET_FAILED` (players inside), 1 `INSTANCE_RESET_FAILED_OFFLINE`,
2 `INSTANCE_RESET_FAILED_ZONING`. Nothing in the client or in DucielPerf produces it, so it
cannot be avoided from here: the server refuses for as long as an offline member is in the
group.

## Queued reset

The confirmation's `OnAccept` is wrapped (so the stock and pfUI entries both go through
it), and `/dperf reset` does the same. A group member who is not the leader gets the plain
call. Otherwise the first attempt is sent; if any of its answers within 3 s is a refusal,
the reset is queued and one line says so. Then:

- a new attempt every 5 s, or right after a group change (`PARTY_MEMBERS_CHANGED`,
  `RAID_ROSTER_UPDATE`, `PARTY_LEADER_CHANGED`) or a loading screen
  (`PLAYER_ENTERING_WORLD`), once the last attempt's answers are in (3 s);
- if the refusals are only "players offline", there is no 5 s retry: one line names the
  offline members (`UnitIsConnected` over party/raid units) and says the server refuses
  while they are in the group; an attempt is made only when the set of offline members
  changes (one comes back or leaves; group events, `PARTY_MEMBER_ENABLE` / `_DISABLE`, and
  a look every 5 s in case an event is missed), within the same 10 minutes. A refusal for
  players inside or zoning keeps the 5 s retries;
- it ends when an attempt gets no refusal ("queued reset done", or "no instance left to
  reset" with no answer at all), when the player is no longer the leader, enters an
  instance (asked from inside, leaving is fine), cancels (the menu entry, then "Cancel
  queued reset", whose confirmation then asks to cancel; or `/dperf reset cancel`), the
  setting is switched off, or after 10 minutes.

The first attempt's messages are shown as the game shows them; the retries' refusals are
dropped in a thin `ChatFrame_OnEvent` wrapper (the chat frames call it by name from their
XML), only while a reset is queued. The success messages are always shown. Calls of
`ResetInstances()` by other addons are not touched. The frame and its events only exist
while a reset is in progress: nothing runs otherwise.

Server side: the "too many instances" limit (5 per hour) counts instances entered, not
resets (vmangos-style cores); a refused reset changes nothing, so retrying costs one small
packet every 5 s at most, 120 in the 10 minutes.

## PvP entry

`DUCIELPERF_PVP` is put in `UnitPopupMenus["SELF"]` right after the reset entry (or before
`CANCEL`). `UnitPopup_ShowMenu` is wrapped to set its text (and the reset entry's) each
time any menu opens, whatever its name: 1.0 first did it only for `which == "SELF"`, so
in pfUI's menu (`CLASSICAPI_UNITMENU`) the entry kept its first text, "Enable PvP" (and
the reset entry never read "Cancel queued reset"); fixed on 6 Dec.

The text follows the wanted flag: "Disable PvP" when wanted, "PvP: turning off..." when
not wanted but `UnitIsPVP` still true, "Enable PvP" otherwise. The wanted flag is
ClassicAPI's `GetPVPDesired()` when it exists; else the last `PVP_TOGGLE_ON/OFF_VERBOSE`
message or `TogglePVP()` call (menu or `/pvp`, the global is wrapped); before any of them,
`UnitIsPVP`. So in a sanctuary, where `UnitIsPVP` stays false, it still reads "Disable
PvP" once PvP is turned on. `UnitPopup_OnClick` is wrapped to handle the entry and pass
every other one on; `UnitPopup_HideButtons` hides it while `pvp_menu` is 0.
