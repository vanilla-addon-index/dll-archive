-- /dperf wr: world render parts over one second (0.9.16), from totals deltas and
-- per-frame samples of DucielPerf_GetFrameStats. Runs after wow_mock.lua and DucielPerf.lua.

local function check(ok, what)
    if not ok then error("test_wr: " .. what, 2) end
end

-- Totals grow by one 25 ms frame per OnUpdate: worldRender 13 ms, scene 11 ms of
-- which models 4, animate 2.5, terrain 1, other 0.5; 300 models in the scene.
local frame = 0
local function fill(t, f)
    t.frames = f
    t.frameMs = f * 25
    t.worldRenderMs = f * 13; t.worldRenderCalls = f
    t.worldUpdateMs = f * 1.5; t.worldUpdateCalls = f
    t.wrSceneMs = f * 11; t.wrSceneCalls = f
    t.wrModelsMs = f * 4; t.wrModelsCalls = f * 4
    t.wrM2AnimateMs = f * 2.5; t.wrM2AnimateCalls = f * 2; t.wrM2AnimateBytes = f * 300
    t.wrTerrainMs = f * 1; t.wrTerrainCalls = f
    t.wrDoodadsBytes = f * 120; t.wrDoodadsWmoBytes = f * 45; t.wmWmoGroupsMs = f * 0.75
    t.wrOtherMs = f * 0.5; t.wrOtherCalls = f
end
function DucielPerf_GetFrameStats(last, worst, total)
    if last then
        local slow = frame == 10
        last.frameMs = slow and 60 or 25
        last.worldRenderMs = slow and 40 or 13
        last.wrSceneMs = slow and 37 or 11
        last.wrModelsMs = slow and 20 or 4
        last.wrM2AnimateMs = slow and 9 or 2.5
        last.wrTerrainMs = 1
        last.wrSkyMs = 0.01
        last.wrM2AnimateBytes = slow and 420 or 300
    end
    if total then fill(total, frame) end
    return frame
end
function DucielPerf_FrameStats() return 1 end

local made
local oldCreate = CreateFrame
function CreateFrame(kind, name, parent, template)
    local w = oldCreate(kind, name, parent, template)
    made = w
    return w
end

local n0 = table.getn(calls)
SlashCmdList["DUCIELPERF"]("wr")
check(made and made._scripts.OnUpdate, "no OnUpdate frame")
for i = 1, 70 do
    if not made._shown then break end
    frame = frame + 1
    made:_fire("OnUpdate", 0.025)
end
check(not made._shown, "frame still shown after 1 s")
local out = {}
for i = n0 + 1, table.getn(calls) do table.insert(out, calls[i]) end
local text = table.concat(out, "\n")
check(string.find(text, "wr: 40 frames in 1000 ms (40.0 fps, 25.00 ms/frame); M2 models in scene avg 300 max 420", 1, true),
    "header: " .. text)
check(string.find(text, "wrScene: 11.00 ms/frame, 1.0 calls/frame", 1, true), "scene line: " .. text)
check(string.find(text, "wrModels: 4.00 ms/frame, 4.0 calls/frame", 1, true), "models line: " .. text)
check(string.find(text, "wrM2Animate: 2.50 ms/frame, 2.0 calls/frame", 1, true), "animate line: " .. text)
check(string.find(text, "wrOther: 0.50 ms/frame", 1, true), "other line: " .. text)
check(string.find(text, "wrWmo: 0.00 ms/frame", 1, true), "missing counter prints 0: " .. text)
-- 0.9.18 lines
check(string.find(text, "wuUnits: 0.00 ms/frame", 1, true), "wuUnits line: " .. text)
check(string.find(text, "wrWorldPrep: 0.00 ms/frame", 1, true), "wrWorldPrep line: " .. text)
check(string.find(text, "chatBubbles: 0.00 ms/frame", 1, true), "chatBubbles line: " .. text)
-- 0.9.19 lines
check(string.find(text, "doodads per frame: terrain 120, WMO 45", 1, true), "doodad line: " .. text)
check(string.find(text, "wmWmoGroups: 0.75 ms/frame", 1, true), "wmWmoGroups line: " .. text)
check(string.find(text, "wrDoodadsWmo: 0.00 ms/frame", 1, true), "wrDoodadsWmo line: " .. text)
check(string.find(text, "slowest worldRender frame: 60.0 ms frame, worldRender 40.0: wrScene 37.00 wrModels 20.00 "
    .. "wrM2Animate 9.00 wrTerrain 1.00 (420 models)", 1, true), "slowest line: " .. text)
check(not string.find(text, "wrSky 0.01", 1, true), "tiny parts left out of the slowest line: " .. text)

-- /dperf wr 3: three seconds.
local f0 = frame
SlashCmdList["DUCIELPERF"]("wr 3")
for i = 1, 200 do
    if not made._shown then break end
    frame = frame + 1
    made:_fire("OnUpdate", 0.025)
end
check(frame - f0 == 120 or frame - f0 == 121, "wr 3 ran " .. (frame - f0) .. " frames")

-- 0.9.20: report written to the reports file (DLL function), one summary line in the chat.
local written
function DucielPerf_WriteReport(t) written = t; return 1 end
function DucielPerf_ReportInfo() return 1, 2, 3, 2200, 139, 139 end
function UnitName() return "Duciel" end
function GetRealZoneText() return "Stormwind City" end
function GetSubZoneText() return "Trade District" end
local function run(cmd)
    n0 = table.getn(calls)
    SlashCmdList["DUCIELPERF"](cmd)
    for i = 1, 200 do
        if not made._shown then break end
        frame = frame + 1
        made:_fire("OnUpdate", 0.025)
    end
    local o = {}
    for i = n0 + 1, table.getn(calls) do table.insert(o, calls[i]) end
    return o
end
local o = run("wr")
check(table.getn(o) == 1 and string.find(o[1],
    "wr: 40.0 fps, worldRender 13.00 ms/frame; full report written to Logs\ducielperf_reports.log", 1, true),
    "one summary line: " .. table.concat(o, " | "))
check(written and string.find(written,
    "  /dperf wr 1  1 s  Duciel  Stormwind City / Trade District  x 1.0 y 2.0 z 3.0  40.0 fps\n", 1, true),
    "file header: " .. tostring(written))
check(string.find(written, "\n  wrScene: 11.00 ms/frame, 1.0 calls/frame\n", 1, true), "file counter line: " .. written)
check(string.find(written, "far clip 2200, map chunk rectangle 139 x 139 (19321 chunks)", 1, true),
    "far clip line: " .. written)
check(string.find(written, "wmChunks: 0.00 ms/frame", 1, true) and string.find(written, "wrDoodadShadow: 0.00", 1, true)
    and string.find(written, "wmTailParticles: 0.00", 1, true), "0.9.20 lines: " .. written)
check(string.find(written, "slowest worldRender frame", 1, true), "slowest line in the file")
-- "chat" after the command: the full report in the chat, nothing written.
written = nil
o = run("wr 1 chat")
check(not written and table.getn(o) > 40 and string.find(table.concat(o, "\n"), "wrScene: 11.00 ms/frame", 1, true),
    "wr chat: " .. table.getn(o) .. " lines")
-- report_chat 1: same.
DucielPerf_SetSetting("report_chat", 1)
o = run("wr")
check(not written and table.getn(o) > 40, "report_chat 1")
DucielPerf_SetSetting("report_chat", 0)
-- The file cannot be written: says so, prints it all in the chat.
function DucielPerf_WriteReport() return nil, "cannot write Logs\ducielperf_reports.log" end
o = run("wr")
check(string.find(o[1], "wr: cannot write Logs\ducielperf_reports.log, printed here instead", 1, true)
    and table.getn(o) > 40, "write failure: " .. (o[1] or ""))
DucielPerf_WriteReport = nil


-- Counting off: message, no frame.
function DucielPerf_FrameStats() return nil end
n0 = table.getn(calls)
SlashCmdList["DUCIELPERF"]("wr")
check(string.find(calls[table.getn(calls)] or "", "turn the frame counters", 1, true), "off message")
print("test_wr: ok")
