-- The DucielReplay addon's poll garbage (1.0), run by tests/test_replaystatus.cpp after
-- wow_mock.lua, replay_mock.lua and the addon: DucielReplay_Status is the DLL's own code
-- (src/modules/netrec_status.h) over real 32-bit Lua 5.0 with an allocation counter; the
-- rest of the DLL's functions are stubs here. Bytes allocated and polls per second of game
-- time at 60 frames a second, in each state (a 0.1 s poll comes every 6 or 7 frames: 8.6 a
-- second). ReplayTest_Report(): numbers only (an older addon), else the limits are checked.

local rt = 0
function DucielReplay_RealTime() return rt end
function DucielReplay_List() return {} end
function DucielReplay_Record(cmd) return 1, "ok" end
function DucielReplay_Control() return 1, "ok" end
function DucielReplay_Events(since) return {}, since end
function DucielReplay_Play() return 1, "ok" end
function DucielReplay_Bench() return 1, "ok" end
function DucielReplay_Delete() return 1, "ok" end
DEFAULT_CHAT_FRAME = {AddMessage = function() end}
function log() end

local raid = 0
function GetNumRaidMembers() return raid end
function IsInInstance() if raid > 0 then return 1, "raid" end return nil, "none" end
function UnitIsDeadOrGhost() return false end

local FPS = 60
local frame = REPLAY_POLL_FRAME
local everyFrame -- the DLL's state moving with the time (a recording's length, a replay's time)
local function run(seconds)
    collectgarbage()
    collectgarbage(1000000) -- KB: no collection while counting
    local a0, c0 = ReplayTest_Allocated(), ReplayTest_Calls()
    for i = 1, seconds * FPS do
        rt = rt + 1 / FPS
        if everyFrame then everyFrame() end
        frame:_fire("OnUpdate", 0)
    end
    local bytes, polls = ReplayTest_Allocated() - a0, ReplayTest_Calls() - c0
    collectgarbage()
    return bytes / seconds, polls / seconds
end

local report = ReplayTest_Report()
local function scenario(name, maxBytes, maxPolls, minPolls)
    run(5) -- the state settles (notes written, texts built once)
    local b, p = run(60)
    print(string.format("  %-44s %8.1f bytes/s %6.1f polls/s", name, b, p))
    if report then return end
    ReplayTest_Check(b <= maxBytes, string.format("%s: at most %d bytes/s", name, maxBytes))
    ReplayTest_Check(p <= maxPolls and p >= minPolls, string.format("%s: %g to %g polls/s", name, minPolls, maxPolls))
end

-- Nothing going on, window hidden.
scenario("idle, window hidden", 16, 1.1, 0.9)

-- Recording in a 40-player raid, window hidden: notes, boss marks (each second), raid check.
ReplayTest_Set("rec", "on"); ReplayTest_Set("recFile", "2026-12-05_101010.bin"); ReplayTest_Set("recSerial", 1)
raid = 40
scenario("recording in a raid of 40, window hidden", 16, 10.1, 8)
raid = 0

-- The window shown while recording (its texts built again as the time and size move).
DucielReplayFrame:Show()
everyFrame = function() ReplayTest_Set("recSecs", rt); ReplayTest_Set("recMB", rt / 20) end
scenario("recording, window shown", 1500, 10.1, 8)
everyFrame = nil
DucielReplayFrame:Hide()
ReplayTest_Set("rec", "off")

-- Watching a replay: the bar (its time text again each second), no new event.
ReplayTest_Set("replaying", true); ReplayTest_Set("watch", true); ReplayTest_Set("play", "playing")
ReplayTest_Set("playFile", "2026-11-26_133406.bin")
ReplayTest_Set("plan", true); ReplayTest_Set("t", 12); ReplayTest_Set("len", 100); ReplayTest_Set("marks", 3)
everyFrame = function() ReplayTest_Set("t", rt) end
scenario("watching a replay (bar shown)", 1500, 10.1, 8)

-- A benchmark replay: polled once a second.
ReplayTest_Set("watch", false)
scenario("benchmark replay", 400, 1.1, 0.9)
