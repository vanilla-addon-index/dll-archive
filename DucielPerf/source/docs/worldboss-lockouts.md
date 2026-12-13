# World boss lockouts (1.0, `worldboss`)

What the server sends, where the weekly reset comes from, and why the locks are shown
the way they are. Code: `src/modules/worldboss_core.h` (rules, tested by
`tests/test_worldboss.cpp`), `src/modules/worldboss.cpp` (Lua functions, file), the
"World boss lockouts" section of `assets/addons/DucielPerf/DucielPerf.lua` (chat event,
Raid Info window, `/dperf wb`; tested by `tests/addon/test_worldboss.lua`). Player page:
wiki [World boss lockouts](https://git.duciel.dev/duciel/DucielPerf/wiki/World-boss-lockouts).

## What the server sends

OctoWoW locks a character out of a world boss's loot for the week but never puts it in
`SMSG_RAID_INSTANCE_INFO` (`GetNumSavedInstances` / `GetSavedInstanceInfo`): only a
system message (`CHAT_MSG_SYSTEM`, yellow):

    You are now locked out of Emeriss until the next weekly reset.
    You are already locked out of Lord Kazzak until the next weekly reset.

Not a client string: neither "locked out" nor "weekly reset" is in the client's
`GlobalStrings.lua` (patch-5.mpq, the newest copy), so it is the
server's own English text, the same for every client language. The parser matches the
two fixed parts and takes the name between them, so any boss works (the known ones:
Azuregos, Lord Kazzak, Lethon, Emeriss, Ysondre, Taerar, Dark Reaver of Karazhan,
Concavius). No recording made so far contains either message (no world boss was killed
while recording), so the text is the one players reported.

## The weekly reset

From the packet recordings in `Replays\` (26 Nov - 4 Dec 2026), every
`SMSG_RAID_INSTANCE_INFO` (map, seconds left, instance) and `SMSG_LOGIN_SETTIMESPEED`
(server clock), with the recording's start time (its file name, French time):

| Save | Length | Ends (UTC) |
|---|---|---|
| Molten Core (409), Blackwing Lair (469) | 7 days | Wed 2 Dec 02:00, Wed 9 Dec 02:00 |
| Onyxia's Lair (249), Ruins of Ahn'Qiraj (532) | 5 days here | Sun 29 Nov 02:00, Fri 4 Dec 02:00 |
| Zul'Gurub (309) | | Sun 29 Nov 02:00 |

(The client's seconds left are truncated: the ends computed are 02:59:58-59 French
time, i.e. 03:00:00.) The server's clock is UTC (19:50 when it was 20:50 in France).
A player whispered "azu lockout resetted today" on Wednesday 21 October 2026 (23:13
French time, `MessageBox` SavedVariables), the day of a raid reset. So the weekly reset,
for raids and world bosses, is **Wednesday 02:00 UTC** (the night from Tuesday to
Wednesday), the same moment as the raids' (confirmed by the user): this is the default
(`DEFAULT_RESET`).

The DLL also learns it from the server (`DucielPerf_WorldBossSave`, at every
`UPDATE_INSTANCE_INFO`): a save with more than 5 days 1 hour left can only be a 7-day
one, and its end (rounded to the minute) is a weekly reset; a shorter one moves the hour
only, by up to 2 hours (a summer time change if the server follows one). Per realm,
kept in the file. A lock ends at the first reset after it was recorded (kill or first
"already" message): whatever the kill time, the lock runs until the next reset.

Times are the PC's clock (`time()`); a learned reset is the PC's time plus the seconds
left, so a PC clock a few minutes off moves both alike.

## Storage

`WTF\ducielperf_worldboss.txt`, every character (realm and name) in one file, tab
separated, written (temporary file then rename) at each change. Not the addon's
SavedVariables: those are written only at logout or /reload, and a crash after a kill
would lose the lock. Ended locks are dropped when the file is read and at each change.

## The Raid Info window

OctoWoW's `RaidInfoFrame_Update` (patch-4.mpq) fills `MAX_RAID_INFOS` (10) rows from
`GetNumSavedInstances` / `GetSavedInstanceInfo`. The addon wraps it: during the call
only, the two functions also return the world boss locks after the server's saves
(name, `-` for the ID, seconds left), `MAX_RAID_INFOS` covers the rows, and rows 11+ are
made from `RaidInfoInstanceTemplate` (RaidFrame.xml anchors row 10 under row 1, over row
2: it is moved under row 9 when ten rows are used). Everything is given back after the
call, even on an error. Changing the two global functions for good would show world
bosses as raid saves to every addon (DifficultBulletinBoard matches saves to its raid
categories, others count them).

`RaidFrame_OnEvent` enables the Raid Info button only when the server has saves: the
wrapper also enables it when there are world boss locks, and so does a new lock.

During a replay (`netrec::replaying()`) the DLL ignores both the messages and the saves:
they are the recording's, not today's.
