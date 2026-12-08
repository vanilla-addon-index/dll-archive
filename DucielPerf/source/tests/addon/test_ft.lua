-- /dperf ft: floating combat text counters over one second, from totals
-- deltas and per-frame samples of DucielPerf_GetFrameStats. Runs after
-- wow_mock.lua and DucielPerf.lua.

local function check(ok, what)
    if not ok then error("test_ft: " .. what, 2) end
end

-- Totals grow by one 16 ms frame per OnUpdate: ftPass 5 ms, 100 numbers alive.
local frame = 0
local function fill(t, f)
    t.frames = f
    t.frameMs = f * 16
    t.ftPassMs = f * 5; t.ftPassCalls = f
    t.ftUpdateMs = f * 3; t.ftUpdateCalls = f * 40
    t.ftRenderMs = f * 1.5; t.ftRenderCalls = f
    t.ftSpawnMs = f * 0.01; t.ftSpawnCalls = f * 2; t.ftSpawnBytes = f
    t.ftRebuildMs = f * 0.2; t.ftRebuildCalls = f
    t.ftLiveCalls = f * 100; t.ftLiveBytes = f * 40
    t.worldRenderMs = f * 8; t.worldRenderCalls = f
end
function DucielPerf_GetFrameStats(last, worst, total)
    if last then
        last.ftLiveCalls = 100 + math.mod(frame, 3); last.ftLiveBytes = 40
        last.worldRenderMs = frame == 10 and 20 or 8; last.frameMs = frame == 10 and 30 or 16
        last.ftPassMs = frame == 10 and 4 or 0.5; last.ftUpdateMs = 0.4; last.ftRenderMs = 0.1; last.ftSpawnBytes = 0
    end
    if total then fill(total, frame) end
    return frame
end

local made
local oldCreate = CreateFrame
function CreateFrame(kind, name, parent, template)
    local w = oldCreate(kind, name, parent, template)
    made = w
    return w
end

local n0 = table.getn(calls)
SlashCmdList["DUCIELPERF"]("ft")
check(made and made._scripts.OnUpdate, "no OnUpdate frame")
for i = 1, 70 do
    if not made._shown then break end
    frame = frame + 1
    made:_fire("OnUpdate", 0.016)
end
check(not made._shown, "frame still shown after 1 s")
local out = {}
for i = n0 + 1, table.getn(calls) do table.insert(out, calls[i]) end
local text = table.concat(out, "\n")
check(string.find(text, "ftLive avg 100 max 102 (units in list max 40)", 1, true), "live line: " .. text)
check(string.find(text, "ftPass: 312.5 ms/s (5.00 ms/frame), 62 calls/s", 1, true), "ftPass line: " .. text)
check(string.find(text, "ftSpawn:", 1, true) and string.find(text, "62 created/s", 1, true), "spawn line: " .. text)
check(string.find(text, "ftRebuild:", 1, true), "rebuild line: " .. text)
check(string.find(text, "worldRender: 500.0 ms/s", 1, true), "worldRender line: " .. text)
check(string.find(text, "slowest worldRender frame: 30.0 ms frame, worldRender 20.0, ftPass 4.00", 1, true), "slowest line: " .. text)

-- /dperf ft 3: three seconds.
local f0 = frame
SlashCmdList["DUCIELPERF"]("ft 3")
for i = 1, 300 do
    if not made._shown then break end
    frame = frame + 1
    made:_fire("OnUpdate", 0.016)
end
check(frame - f0 >= 187 and frame - f0 <= 189, "ft 3 ran " .. (frame - f0) .. " frames")

-- 0.9.12 settings: edit boxes on the Features page, /dperf ftlife and ftcap.
-- (0.9.20: one more row before them, report_chat on the Diagnostics page; rows are numbered in order)
-- Edit boxes by setting key (row numbers change when settings are added).
local function editFor(key)
    for i = 1, 300 do
        local e = getglobal("DucielPerfEdit" .. i)
        if e and e.settingKey == key then return e end
    end
end
local eLife, eCap, eProj, eMerge = editFor("ft_life_ms"), editFor("ft_cap"), editFor("ft_projcache"), editFor("ft_merge")
check(eLife and eCap, "no edit boxes for ft_life_ms / ft_cap")
local n2 = table.getn(calls)
eLife:SetText("900"); eLife:_fire("OnEnterPressed")
check(calls[n2 + 1] == "set ft_life_ms=900", "panel ft_life_ms: " .. tostring(calls[n2 + 1]))
eCap:SetText("30"); eCap:_fire("OnEnterPressed")
check(calls[n2 + 2] == "set ft_cap=30", "panel ft_cap: " .. tostring(calls[n2 + 2]))
SlashCmdList["DUCIELPERF"]("ftlife 1200")
check(calls[n2 + 3] == "set ft_life_ms=1200", "/dperf ftlife: " .. tostring(calls[n2 + 3]))
check(string.find(calls[n2 + 4], "ft_life_ms = 1200", 1, true), "/dperf ftlife reply: " .. tostring(calls[n2 + 4]))
SlashCmdList["DUCIELPERF"]("ftcap 0")
check(calls[n2 + 5] == "set ft_cap=0" and string.find(calls[n2 + 6], "ft_cap = 0", 1, true), "/dperf ftcap 0")
SlashCmdList["DUCIELPERF"]("ftcap")
check(string.find(calls[n2 + 7], "ft_cap = 0", 1, true), "/dperf ftcap query: " .. tostring(calls[n2 + 7]))
SlashCmdList["DUCIELPERF"]("ft")
for i = 1, 70 do
    if not made._shown then break end
    frame = frame + 1
    made:_fire("OnUpdate", 0.016)
end
local out2 = {}
for i = n2 + 8, table.getn(calls) do table.insert(out2, calls[i]) end
local text2 = table.concat(out2, "\n")
check(string.find(text2, "ft_life_ms 1200 (0 = 1500), ft_cap 0 (0 = off)", 1, true), "settings line: " .. text2)
check(string.find(text2, "ftProject:", 1, true) and string.find(text2, "ftMove:", 1, true)
    and string.find(text2, "ftLookup:", 1, true) and string.find(text2, "capped/s", 1, true), "0.9.12 lines: " .. text2)

-- 0.9.13: ft_projcache and ft_merge edit boxes, /dperf ftproj and ftmerge, ftPlace line.
check(eProj and eMerge, "no edit boxes for ft_projcache / ft_merge")
local n3 = table.getn(calls)
eProj:SetText("1"); eProj:_fire("OnEnterPressed")
check(calls[n3 + 1] == "set ft_projcache=1", "panel ft_projcache: " .. tostring(calls[n3 + 1]))
eMerge:SetText("10"); eMerge:_fire("OnEnterPressed")
check(calls[n3 + 2] == "set ft_merge=10", "panel ft_merge: " .. tostring(calls[n3 + 2]))
SlashCmdList["DUCIELPERF"]("ftproj 2")
check(calls[n3 + 3] == "set ft_projcache=2" and string.find(calls[n3 + 4], "ft_projcache = 2", 1, true), "/dperf ftproj 2")
SlashCmdList["DUCIELPERF"]("ftmerge 25")
check(calls[n3 + 5] == "set ft_merge=25" and string.find(calls[n3 + 6], "ft_merge = 25", 1, true), "/dperf ftmerge 25")
SlashCmdList["DUCIELPERF"]("ftmerge")
check(string.find(calls[n3 + 7], "ft_merge = 25", 1, true), "/dperf ftmerge query: " .. tostring(calls[n3 + 7]))
SlashCmdList["DUCIELPERF"]("ft")
for i = 1, 70 do
    if not made._shown then break end
    frame = frame + 1
    made:_fire("OnUpdate", 0.016)
end
local out3 = {}
for i = n3 + 8, table.getn(calls) do table.insert(out3, calls[i]) end
local text3 = table.concat(out3, "\n")
check(string.find(text3, "ft_projcache 2, ft_merge 25", 1, true), "0.9.13 settings line: " .. text3)
check(string.find(text3, "ftPlace:", 1, true) and string.find(text3, "merged/s", 1, true), "0.9.13 lines: " .. text3)

-- Counters off: says so, no frame started.
function DucielPerf_FrameStats() return nil end
local n1 = table.getn(calls)
SlashCmdList["DUCIELPERF"]("ft")
check(string.find(calls[table.getn(calls)], "turn the frame counters", 1, true), "off message")
check(not made._shown, "frame shown while off")
print("test_ft: all passed")
