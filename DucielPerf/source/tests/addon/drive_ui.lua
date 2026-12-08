-- Drives the settings window: open, tabs, checkbox, number field, minimap
-- button drag/hide, slash commands. Fails on any Lua error.
-- Drive the UI: open, switch tabs, click, edit, drag, slash
local f = DucielPerfFrame
assert(f, "no frame")
SlashCmdList["DUCIELPERF"]("")
assert(f:IsShown(), "not shown")
for i = 1, 5 do DucielPerfTab1:_fire("OnClick"); getglobal("DucielPerfTab" .. i):_fire("OnClick") end
f:_fire("OnUpdate", 1.5)
-- Rows by setting key (1.0: rows are made in the window's order, simple and expert alike).
local function widgetFor(key)
    for _, w in ipairs(ALL_WIDGETS) do
        if w.settingKey == key then return w end
    end
end
local cInflate, eGcMb, cLayout = widgetFor("inflate"), widgetFor("gcdefer_mb"), widgetFor("layoutqueue")
assert(cInflate and eGcMb and cLayout, "no rows for inflate / gcdefer_mb / layoutqueue")
assert(not widgetFor("minimap") and not widgetFor("ui_expert"), "hidden settings got a row")
cInflate:SetChecked(nil); cInflate:_fire("OnClick")
eGcMb:SetText("200"); eGcMb:_fire("OnEnterPressed")
cLayout:SetChecked(nil); cLayout:_fire("OnClick")
-- minimap
DucielPerfMinimapButton:_fire("OnDragStart"); DucielPerfMinimapButton:_fire("OnUpdate"); DucielPerfMinimapButton:_fire("OnDragStop")
DucielPerfMinimapButton:_fire("OnClick", "RightButton")
DucielPerfMinimapCheck:SetChecked(nil); DucielPerfMinimapCheck:_fire("OnClick")
SlashCmdList["DUCIELPERF"]("minimap")
-- 0.9.29: the world models and nested addons lines of /dperf status (1.0: Expert mode).
SlashCmdList["DUCIELPERF"]("expert")
SlashCmdList["DUCIELPERF"]("status") -- opens the Status tab
local st = ""
for _, w in ipairs(ALL_WIDGETS) do st = st .. (w._text or "") .. "\n" end
assert(string.find(st, "World models: 12 (10 drawn, 40 ground shapes); update 0.3 ms, worst 24.5 ms, 1 slow", 1, true),
    "status: no world models line")
assert(string.find(st, "14 packs added (383 folders read in 13.4 ms)", 1, true), "status: no nested addons line")
SlashCmdList["DUCIELPERF"]("help")
-- 0.9.26: /dperf report lists the files, and says when the info log is off.
local before = table.getn(calls)
SlashCmdList["DUCIELPERF"]("report")
local said = ""
for i = before + 1, table.getn(calls) do said = said .. calls[i] .. "\n" end
assert(string.find(said, "ducielperf_info.log", 1, true), "report: no info log file named")
assert(string.find(said, "Session info log", 1, true), "report: info log off not mentioned")
DucielPerfCheck1:_fire("OnEnter"); DucielPerfCheck1:_fire("OnLeave")
local want = { "set inflate=0", "set gcdefer_mb=200", "set layoutqueue=0", "set minimap_angle=315", "set minimap=0",
    "set minimap=1", "set ui_expert=1" }
for i, w in ipairs(want) do assert(calls[i] == w, "expected " .. w .. ", got " .. tostring(calls[i])) end

-- 1.0: switch groups, Expert mode, /dperf group, damage number styles.
local function callsSince(n)
    local out = {}
    for i = n + 1, table.getn(calls) do table.insert(out, calls[i]) end
    return table.concat(out, "|")
end
-- Expert mode is on (above): group members and the Diagnostics tab are shown.
assert(cLayout.holder:IsShown() and DucielPerfTab5:IsShown(), "expert: members or Diagnostics tab hidden")
SlashCmdList["DUCIELPERF"]("expert")
assert(calls[table.getn(calls) - 1] == "set ui_expert=0", "expert off: " .. tostring(calls[table.getn(calls) - 1]))
assert(not cLayout.holder:IsShown() and not DucielPerfTab5:IsShown(), "simple: members or Diagnostics tab shown")
assert(widgetFor("infolog").holder:IsShown(), "simple: the session info log row is hidden")
assert(not widgetFor("watchdog").holder:IsShown(), "simple: a diagnostics row is shown")
-- Smoother interface: layoutqueue off, hiddenunitevents on -> custom; a click turns all on, the next all off.
local gi = DucielPerfGroup_interface
assert(gi, "no Smoother interface group row")
local tagText = ""
for _, w in ipairs(ALL_WIDGETS) do
    if string.find(w._text or "", "custom (1 of 2 on)", 1, true) then tagText = w._text end
end
assert(tagText ~= "", "no custom (1 of 2 on) tag on the interface group")
local n = table.getn(calls)
gi:_fire("OnClick")
assert(callsSince(n) == "set layoutqueue=1", "group on: " .. callsSince(n))
n = table.getn(calls)
gi:_fire("OnClick")
assert(callsSince(n) == "set layoutqueue=0|set hiddenunitevents=0", "group off: " .. callsSince(n))
gi:_fire("OnEnter"); gi:_fire("OnLeave")
-- /dperf group
n = table.getn(calls)
SlashCmdList["DUCIELPERF"]("group addons off")
assert(string.find(callsSince(n), "^set strbuf=0|chat: .*Faster addons %(addons%)"), "/dperf group: " .. callsSince(n))
n = table.getn(calls)
SlashCmdList["DUCIELPERF"]("group nope")
assert(string.find(callsSince(n), "no group nope", 1, true) and string.find(callsSince(n), "interface (Smoother", 1, true),
    "/dperf group list: " .. callsSince(n))
-- Damage number styles
n = table.getn(calls)
DucielPerfFtPreset3:_fire("OnClick")
assert(callsSince(n) == "set ft_life_ms=700|set ft_cap=60|set ft_merge=8|set ft_projcache=1", "Minimal: " .. callsSince(n))
n = table.getn(calls)
DucielPerfFtPreset1:_fire("OnClick")
assert(callsSince(n) == "set ft_life_ms=0|set ft_cap=0|set ft_merge=0|set ft_projcache=0", "Game: " .. callsSince(n))
-- 0.9.29: /dperf facing prints the target's facing and the direction toward its target.
function DP_UnitWorldPosition(u)
    if u == "target" then return 0, 0, 0, 0, 1 end
    if u == "0xBOSSTARGET" then return 0, 10, 0, 0, 1 end -- straight north of the mob: +y, pi/2
end
function DP_UnitTarget(u) if u == "target" then return "0xBOSSTARGET" end end
local nWidgets = table.getn(ALL_WIDGETS)
SlashCmdList["DUCIELPERF"]("facing")
local ff = ALL_WIDGETS[nWidgets + 1]
assert(ff, "facing: no frame")
local beforeFacing = table.getn(calls)
ff:_fire("OnUpdate", 1.1)
local fl = calls[table.getn(calls)] or ""
assert(table.getn(calls) == beforeFacing + 1 and string.find(fl, "target 0.00 rad (0 deg), toward its target 1.57 rad (90 deg)", 1, true),
    "facing: unexpected line " .. fl)
SlashCmdList["DUCIELPERF"]("facing")
assert(string.find(calls[table.getn(calls)], "facing: off", 1, true), "facing: not turned off")
-- 0.9.30: /dperf ground compares unit and spell-area heights with the ground.
function DP_UnitWorldPosition(u)
    if u == "player" then return 10, 0, 100.0, 0, 1 end
end
function DP_GroundHeight(x, y, z) return 99.5 end
function DP_GetAreaEffects() return { { spellId = 19717, radius = 10, x = 13, y = 4, z = 102.0 } } end
local beforeGround = table.getn(calls)
SlashCmdList["DUCIELPERF"]("ground")
local gs = ""
for i = beforeGround + 1, table.getn(calls) do gs = gs .. calls[i] .. "\n" end
assert(string.find(gs, "player z 100.00, ground under it 99.50 (+0.50)", 1, true), "ground: no player line: " .. gs)
assert(string.find(gs, "spell area 19717 (5 yd away, radius 10.0) z 102.00, ground under it 99.50 (+2.50)", 1, true),
    "ground: no spell area line: " .. gs)
-- 0.9.31: /dperf shapetest draws n shapes, keeps 20 alive, removes them all at the end.
do
    local alive, maxAlive, nextId, spots = {}, 0, 1, {}
    function DP_UnitWorldPosition(u) if u == "player" then return 100, 200, 50, 0, 1 end end
    function DP_SpawnGroundShape(spec, x, y, z)
        local id = nextId
        nextId = nextId + 1
        alive[id] = true
        spots[string.format("%.1f,%.1f", x, y)] = true
        local n = 0
        for _ in pairs(alive) do n = n + 1 end
        if n > maxAlive then maxAlive = n end
        return id
    end
    function DP_RemoveModel(id) alive[id] = nil end
    function DP_GetModelStats()
        return { groundShapes = 20, groundShapesWaiting = 5, groundShapesMade = 300, groundShapesFreed = 275,
                 groundShapeKB = 1200, addressSpaceMB = 2100 }
    end
    local n0 = table.getn(ALL_WIDGETS)
    local before = table.getn(calls)
    SlashCmdList["DUCIELPERF"]("shapetest 300")
    local f = ALL_WIDGETS[n0 + 1]
    assert(f, "shapetest: no frame")
    for i = 1, 400 do f:_fire("OnUpdate", 0.06) end -- 300 spawns, then the end
    for i = 1, 300 do f:_fire("OnUpdate", 0.06) end -- grace time
    local out = ""
    for i = before + 1, table.getn(calls) do out = out .. calls[i] .. "\n" end
    local left = 0
    for _ in pairs(alive) do left = left + 1 end
    local nspots = 0
    for _ in pairs(spots) do nspots = nspots + 1 end
    assert(nextId - 1 == 300, "shapetest: drew " .. (nextId - 1))
    assert(maxAlive == 21 or maxAlive == 20, "shapetest: up to " .. maxAlive .. " alive")
    assert(left == 0, "shapetest: " .. left .. " left after the end")
    assert(nspots > 250, "shapetest: only " .. nspots .. " different spots")
    assert(string.find(out, "shapetest progress: 250 drawn, 0 failed", 1, true), "shapetest: no progress line: " .. out)
    assert(string.find(out, "shapetest end (after the grace time): 300 drawn", 1, true), "shapetest: no end line")
end
print("test_addon: all passed")
