-- DucielReplay addon (0.9.64) on the mock API: window, list, record, notes, watch bar,
-- controls, input feed, benchmark. Runs after wow_mock.lua, replay_mock.lua and
-- assets/addons/DucielReplay/DucielReplay.lua.

local function check(ok, what)
    if not ok then error("test_replay: " .. what, 2) end
end

local function hasText(s)
    for _, w in ipairs(ALL_WIDGETS) do
        if type(w._text) == "string" and string.find(w._text, s, 1, true) then return true end
    end
    return false
end

-- The DLL side, as a state table.
local cmds = {}
local S = {
    rec = "off", recFile = "", recSecs = 0, recMB = 0, recInputs = 0, recSerial = 0, recFailed = false,
    markOpen = false, recEvery = false, play = "idle", replaying = false, watch = false, msg = "",
    playFile = "", paused = false, speed = 1, seeking = false, loadingMap = false, moveFlags = 0, fed = 0,
    bench = 0, benchRuns = 0, eventSeq = 0,
}
local EVENTS = {}
-- As the DLL (1.0): DucielReplay_Status(t) fills t (keys S lacks set to nil) and returns it.
STATUS_CALLS = 0
function DucielReplay_Status(t)
    STATUS_CALLS = STATUS_CALLS + 1
    if type(t) ~= "table" then t = {} end
    for k in pairs(t) do if S[k] == nil then t[k] = nil end end
    for k, v in pairs(S) do t[k] = v end
    return t
end
function DucielReplay_List()
    return {
        {file = "2026-11-26_133406.bin", size = 1738325, secs = 95, marks = 2, inputs = 12, entries = 1,
         playable = true, character = "Duciel - Nordanaar", zone = "Stormwind City", recording = false,
         fights = {{t = 10, len = 60, name = "Lucifron"}, {t = 100, len = 90, name = "Magmadar"}}},
        {file = "2026-11-26_130430.bin", size = 800000, secs = 0, marks = 0, inputs = 0, entries = 0,
         playable = false, character = "", zone = "", recording = false},
    }
end
function DucielReplay_Record(cmd, a, b)
    table.insert(cmds, "record " .. cmd .. (a and (" " .. tostring(a)) or "") .. (b and (" " .. tostring(b)) or ""))
    if cmd == "start" then S.rec = "armed" end
    if cmd == "mark" and a == "start" then S.markOpen = true end
    if cmd == "mark" and a == "stop" then S.markOpen = false end
    return 1, "ok " .. cmd
end
function DucielReplay_Play(file)
    table.insert(cmds, "play " .. file)
    S.replaying, S.watch, S.play, S.playFile = true, true, "playing", file
    S.t, S.len, S.marks = 12, 100, {30, 70}
    return 1, "watching " .. file
end
function DucielReplay_Control(cmd, arg, arg2)
    local a = ""
    if type(arg) == "number" then a = string.format(" %.1f", arg) elseif arg ~= nil then a = " " .. tostring(arg) end
    if arg2 then a = a .. " " .. tostring(arg2) end
    table.insert(cmds, "control " .. cmd .. a)
    if cmd == "pause" then S.paused = true end
    if cmd == "resume" then S.paused = false end
    if cmd == "speed" then S.speed = arg end
    return 1, cmd
end
function DucielReplay_Delete(file)
    table.insert(cmds, "delete " .. file)
    return 1, "moved to the Recycle Bin"
end
function DucielReplay_Bench(file, runs, fight, now)
    table.insert(cmds, "bench " .. tostring(file) .. " " .. runs .. (fight and (" " .. fight) or "") ..
        (now and " now" or ""))
    return 1, "benchmark set"
end
function DucielReplay_Events(since)
    local out = {}
    for i = 1, table.getn(EVENTS) do
        if EVENTS[i].seq > since then table.insert(out, EVENTS[i]) end
    end
    return out, table.getn(EVENTS)
end

local rt = 0
function DucielReplay_RealTime() return rt end -- the DLL's clock: the polls below move it
local function poll(n)
    for i = 1, (n or 1) do
        rt = rt + 0.2
        REPLAY_POLL_FRAME:_fire("OnUpdate", 0) -- the game's elapsed stands still while paused
    end
end
local function click(name) local b = getglobal(name); check(b, "no " .. name); b:_fire("OnClick") end
local function sent(s)
    for i = 1, table.getn(cmds) do if cmds[i] == s then return true end end
    return false
end

check(SlashCmdList["DUCIELREPLAY"], "no /replay")
check(DucielReplayMinimapButton, "no minimap button")
getglobal("DucielReplayMinimapButton"):_fire("OnEnter")
check(REPLAY_POLL_FRAME, "no polling frame")

-- The window and its list.
SlashCmdList["DUCIELREPLAY"]("")
check(DucielReplayFrame:IsShown(), "window not shown")
check(hasText("26 Nov 13:34   Duciel - Nordanaar"), "list row text")
check(hasText("1:35   1.7 MB   2 fights"), "list row details")
check(hasText("no world entry"), "unplayable row")
poll()
check(hasText("Not recording."), "recording status")

-- Recording (here from the minimap button's right-click), and the notes once it is on.
arg1 = "RightButton"
DucielReplayMinimapButton:_fire("OnClick", "RightButton")
check(sent("record start"), "record start not sent")
poll()
check(hasText("Waiting for a loading screen"), "armed status")
S.rec, S.recSerial, S.recSecs, S.recMB, S.recFile = "on", 1, 65, 3.5, "2026-11-26_140000.bin"
poll()
check(sent("record note 1 Duciel - Nordanaar"), "character note")
check(sent("record note 2 Stormwind City"), "zone note")
check(hasText("1:05"), "recording time")
click("DucielReplayMark")
check(sent("record mark"), "mark not sent")
-- A boss mod's marks: the name keeps its case.
SlashCmdList["DUCIELREPLAY"]("mark start Golemagg the Incinerator")
check(sent("record mark start Golemagg the Incinerator"), "/replay mark start <name>")
SlashCmdList["DUCIELREPLAY"]("mark stop")
check(sent("record mark stop"), "/replay mark stop")
-- Automatic boss marks: a boss in combat starts a fight, 3 s without combat ends it.
MOCK_UNITS["target"] = {name = "Ragnaros", class = "worldboss", combat = true}
MOCK_UNITS["player"] = {combat = true}
poll(6)
check(sent("record mark start Ragnaros"), "automatic mark at the boss pull")
MOCK_UNITS["target"] = nil
MOCK_UNITS["player"] = nil
local before = table.getn(cmds)
poll(20) -- 4 s: 3 quiet checks, one per second
check(sent("record mark stop") and table.getn(cmds) > before, "automatic mark at the end of combat")
local n = table.getn(cmds)
poll(3)
check(table.getn(cmds) == n, "notes written again")
S.rec = "off"

-- A recording started in a raid and ended outside: every zone is noted in order (the DLL
-- lists the one it started in), never an empty one (not known yet).
local zoneText = GetRealZoneText
local zoneNow = ""
function GetRealZoneText() return zoneNow end
local mark = table.getn(cmds)
S.rec, S.recSerial = "on", 2
poll(3)
zoneNow = "Blackwing Lair"; poll(3)
zoneNow = ""; poll(3) -- a loading screen
zoneNow = "Blackrock Mountain"; poll(3)
local zones = {}
for i = mark + 1, table.getn(cmds) do
    local _, _, z = string.find(cmds[i], "^record note 2 ?(.*)")
    if z then table.insert(zones, z) end
end
check(table.concat(zones, "|") == "Blackwing Lair|Blackrock Mountain", "zones noted: " .. table.concat(zones, "|"))
GetRealZoneText = zoneText
S.rec = "off"

-- Raids and dungeons recorded by themselves; kept while dead or a ghost outside.
local where, dead = nil, false
function IsInInstance() if where then return 1, where end return nil, "none" end
function UnitIsDeadOrGhost(u) return u == "player" and dead end
local function count(s)
    local k = 0
    for i = 1, table.getn(cmds) do if cmds[i] == s then k = k + 1 end end
    return k
end
local starts, stops = count("record start"), count("record stop")
where = "raid"
poll(10)
check(count("record start") == starts, "raid recorded with the option off")
DucielReplayAutoRaid:SetChecked(1); click("DucielReplayAutoRaid") -- a click checks it first
check(DucielReplayDB.autoRaid, "raid option not saved")
poll(10)
check(count("record start") == starts + 1, "raid not recorded on entry")
S.rec = "on"
poll(10)
check(count("record start") == starts + 1, "recording started twice")
dead = true; where = nil -- released: at the graveyard, a ghost
poll(30)
dead = false; where = "raid" -- ran back in
poll(10)
check(count("record stop") == stops, "recording stopped by the release")
where = nil -- walked out alive
poll(30)
check(count("record stop") == stops, "stopped before 10 s outside")
poll(30)
check(count("record stop") == stops + 1, "not stopped 10 s after leaving")
S.rec = "off"
-- A spirit healer's resurrection outside: 5 minutes to get back in.
where = "raid"; poll(10); S.rec = "on"
dead = true; where = nil; poll(10)
dead = false; poll(60 * 5 * 4)
check(count("record stop") == stops + 1, "stopped while running back after the spirit healer")
where = "raid"; poll(10)
check(count("record stop") == stops + 1 and count("record start") == starts + 2, "rerecorded after returning")
-- Stopped by hand inside: not started again in that instance.
S.rec = "off"; poll(20)
check(count("record start") == starts + 2, "started again after a stop by hand")
-- Dungeons follow their own option; a recording started by hand is never stopped.
where = nil; poll(20)
where = "party"; poll(10)
check(count("record start") == starts + 2, "dungeon recorded with the option off")
S.rec = "on"; where = nil; poll(100)
check(count("record stop") == stops + 1, "a recording started by hand was stopped")
DucielReplayDB.autoRaid = nil
S.rec = "off"

-- Delete the selected recording (after the confirmation).
click("DucielReplayDelete")
check(sent("delete 2026-11-26_133406.bin"), "delete not sent")
check(POPUP_TEXT and string.find(POPUP_TEXT, "26 Nov 13:34", 1, true), "confirmation text")

-- Benchmark of the selected (first playable) recording.
check(string.find(DucielReplayFight._text, "Fight 1/2: Lucifron", 1, true), "fight selector")
click("DucielReplayFight")
check(string.find(DucielReplayFight._text, "Fight 2/2: Magmadar at 1:40 (1:30)", 1, true), "second fight")
click("DucielReplayBenchBtn")
check(sent("bench 2026-11-26_133406.bin 6 2 now"), "benchmark of the second fight not set")
S.bench, S.benchRuns, S.benchFile = 1, 6, "2026-11-26_133406.bin"
poll()
check(hasText("Benchmark 6 runs left"), "benchmark status")

-- Watching: the bar, controls and the input feed.
click("DucielReplayWatchBtn")
check(sent("play 2026-11-26_133406.bin"), "play not sent")
check(not DucielReplayFrame:IsShown(), "window still shown during the replay")
EVENTS = {
    {seq = 1, t = 10.5, kind = "cast", id = 10181},
    {seq = 2, t = 11, kind = "target", id = 0, guid = "0xF130002D2B0012AA"},
    {seq = 3, t = 11.2, kind = "item", id = 0, bag = 255, slot = 12},
    {seq = 4, t = 30, kind = "markstart", id = 1},
}
S.eventSeq = 4 -- the addon asks for the events only when this moved (1.0)
S.moveFlags = 8193 -- forward + jumping
poll()
check(DucielReplayBar:IsShown(), "bar not shown")
check(hasText("0:12 / 1:40"), "time text")
check(hasText("Cast|r spell 10181"), "cast in the feed")
check(hasText("Target|r Ragnaros"), "target in the feed")
check(hasText("Mark: window start"), "mark in the feed")
click("DucielReplayPause")
check(sent("control pause"), "pause not sent")
poll()
check(DucielReplayPause._text == "Play", "pause button text")
click("DucielReplayPause")
check(sent("control resume"), "resume not sent")
click("DucielReplayFwd30")
check(sent("control seek 42.0"), "+30 s")
click("DucielReplayNextMark")
check(sent("control seek 30.0"), "next mark")
click("DucielReplaySpeed")
check(sent("control speed 2.0"), "speed")
DucielReplayProgress:_fire("OnMouseDown")
check(sent("control seek 96.0"), "click on the time bar")
click("DucielReplayBack10")
check(sent("control seek 2.0"), "-10 s")
click("DucielReplayPrevMark")
local said = false
for i = 1, table.getn(calls) do if string.find(calls[i], "no mark before", 1, true) then said = true end end
check(said, "no mark before 0:12")
click("DucielReplayFreecam")
check(sent("control freecam true F:Z,UP;B:S;L:A,Q;R:E,D;U:SPACE"), "freecam on with the player's keys")
S.freecam = true
poll()
check(sent("control freecamkeys true"), "freecam keys not given to the camera")
check(string.find(DucielReplayFreecam._text, "Freecam", 1, true), "freecam button text")
click("DucielReplayCloseGame")
check(sent("control close"), "close game")
-- 0.9.68: leave the replay (a logout), shown only while watching.
local loggedOut = false
local oldLogout = Logout
Logout = function() loggedOut = true end
check(DucielReplayLeave._shown, "leave button hidden while watching")
click("DucielReplayLeave")
check(sent("control leave") and loggedOut, "leave: control then Logout()")
Logout = oldLogout
S.leaving = true
poll()
check(hasText("logging out"), "leaving shown on the bar")
S.leaving = nil

-- A benchmark replay: no controls, slow polling.
S.watch = false
poll(10)
check(not DucielReplayFwd10._shown, "controls shown in a benchmark")
check(not DucielReplayLeave._shown, "leave shown in a benchmark")

-- 1.0: polling once a second when nothing needs more (window and bar hidden, nothing recorded
-- or played); any command, the window or a recording brings the fast poll back at once.
S.replaying, S.watch, S.play, S.rec, S.bench = false, false, "idle", "off", 0
DucielReplayBar:Hide()
DucielReplayFrame:Hide()
poll(2)
local c0 = STATUS_CALLS
poll(50) -- 10 s
check(STATUS_CALLS - c0 <= 11, "idle and hidden: " .. (STATUS_CALLS - c0) .. " polls in 10 s, not about 10")
check(STATUS_CALLS - c0 >= 9, "idle and hidden: only " .. (STATUS_CALLS - c0) .. " polls in 10 s")
SlashCmdList["DUCIELREPLAY"]("") -- the window
check(DucielReplayFrame:IsShown(), "window not shown again")
c0 = STATUS_CALLS
poll(5)
check(STATUS_CALLS - c0 == 5, "window shown: not polled at every frame")
DucielReplayFrame:Hide()
poll(1)
c0 = STATUS_CALLS
poll(2)
check(STATUS_CALLS - c0 <= 1, "slow poll not back after the window closed")
arg1 = "RightButton"
DucielReplayMinimapButton:_fire("OnClick", "RightButton") -- record: armed
c0 = STATUS_CALLS
poll(1)
check(STATUS_CALLS - c0 == 1, "a recording started: not polled at the next frame")
c0 = STATUS_CALLS
poll(5)
check(STATUS_CALLS - c0 == 5, "armed: not the fast poll")
S.rec = "off"
poll(2)
-- The DLL reads recordings in the background: listed "reading..." until then, the list asked
-- again when listSeq moves (only while the window is shown).
local listCalls, pendingList = 0, true
local baseList = DucielReplay_List
function DucielReplay_List()
    listCalls = listCalls + 1
    local l = baseList()
    if pendingList then
        l[1].pending, l[1].playable, l[1].secs, l[1].fights, l[1].character, l[1].zone = true, false, 0, {}, "", ""
    end
    return l
end
SlashCmdList["DUCIELREPLAY"]("")
check(listCalls == 1, "list not asked when the window opened")
check(hasText("reading..."), "a recording being read is not shown as such")
poll(3)
check(listCalls == 1, "list asked again with nothing new")
pendingList = false
S.listSeq = 1
poll(1)
check(listCalls == 2, "list not asked again when listSeq moved")
check(hasText("1:35   1.7 MB   2 fights"), "the read recording not shown")
DucielReplayFrame:Hide()
S.listSeq = 2
poll(5)
check(listCalls == 2, "list asked while the window is hidden")

log("test_replay: all passed")
print("test_replay: all passed")
