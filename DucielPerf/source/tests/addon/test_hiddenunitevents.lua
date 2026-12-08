-- hiddenunitevents: unit events of hidden built-in unit frames are unregistered,
-- registered again when the frame (or a hidden parent) is shown, and all of
-- them when the setting is switched off. Stub frames with real visibility and
-- event registration. Runs after wow_mock.lua and DucielPerf.lua.

local Stub = {}
Stub.__index = Stub
local function stub(name, parent, shown, unit)
    local f = setmetatable({ _name = name, _parent = parent, _shown = shown, _events = {}, _scripts = {},
        unit = unit, _got = {} }, Stub)
    if name then setglobal(name, f) end
    return f
end
function Stub.RegisterEvent(self, e) self._events[e] = true end
function Stub.UnregisterEvent(self, e) self._events[e] = nil end
-- ClassicAPI's method (0.9.69: the power events are muted only where it says so)
function Stub.IsEventRegistered(self, e) return self._events[e] and 1 or nil end
function Stub.IsShown(self) return self._shown and 1 or nil end
function Stub.IsVisible(self)
    if not self._shown then return nil end
    local p = self._parent
    if p and p.IsVisible and p ~= UIParent then return p:IsVisible() end
    return 1
end
function Stub.GetParent(self) return self._parent end
function Stub.SetScript(self, k, f) self._scripts[k] = f end
function Stub.GetScript(self, k) return self._scripts[k] end
-- Like the client: OnShow runs when Show() is called on a hidden frame. Not
-- passed on to children here, so the test also checks the parent hooks.
function Stub.Show(self)
    if self._shown then return end
    self._shown = true
    local f = self._scripts.OnShow
    if f then
        local old = this
        this = self
        f()
        this = old
    end
end
function Stub.Hide(self) self._shown = false end

local function onEventRecorder()
    return function()
        table.insert(this._got, event .. ":" .. tostring(arg1))
    end
end

local function check(cond, text) assert(cond, "test_hiddenunitevents: " .. text) end
local function count(t) local n = 0; for _ in pairs(t) do n = n + 1 end; return n end

-- --- Frames -----------------------------------------------------------------------
local playerOnShowCalls = 0
local PlayerFrame = stub("PlayerFrame", UIParent, false)
local playerOrigOnShow = function() playerOnShowCalls = playerOnShowCalls + 1 end
PlayerFrame:SetScript("OnShow", playerOrigOnShow)
local pbar = stub("PlayerFrameHealthBar", PlayerFrame, true, "player")
pbar:RegisterEvent("UNIT_HEALTH"); pbar:RegisterEvent("UNIT_MAXHEALTH"); pbar:RegisterEvent("CVAR_UPDATE")
pbar:SetScript("OnEvent", onEventRecorder())

local TargetFrame = stub("TargetFrame", UIParent, true)
local tbar = stub("TargetFrameHealthBar", TargetFrame, true, "target")
tbar:RegisterEvent("UNIT_HEALTH"); tbar:RegisterEvent("UNIT_MAXHEALTH")
tbar:SetScript("OnEvent", onEventRecorder())

local cluster = stub("GroupClusterFrame1", UIParent, false)
local members = {}
for m = 1, 5 do
    local f = stub("GroupClusterFrame1MemberFrame" .. m, cluster, true)
    f:RegisterEvent("UNIT_HEALTH"); f:RegisterEvent("UNIT_AURA")
    f:SetScript("OnEvent", onEventRecorder())
    members[m] = f
end

-- Hidden, but no OnEvent script: left alone.
local party = stub("PartyMemberFrame1", UIParent, false)
local partyBar = stub("PartyMemberFrame1HealthBar", party, true, "party1")
partyBar:RegisterEvent("UNIT_HEALTH")
-- Not a frame at all: no error.
PetFrameHealthBar = "not a frame"
RaidFrame = nil
-- Hidden, UNIT_AURA only, no .unit on it or its parent: refreshed with the
-- target's unit override ("pet").
local petBar = stub("PetActionBarFrame", UIParent, false)
petBar:RegisterEvent("UNIT_AURA"); petBar:RegisterEvent("PET_BAR_UPDATE")
petBar:SetScript("OnEvent", onEventRecorder())

local hf = DucielPerfHiddenUnitFrame
check(hf, "no driver frame")
local function tick(dt) hf:_fire("OnUpdate", dt) end

-- --- Mute -------------------------------------------------------------------------
tick(1.0)
check(not pbar._events.UNIT_HEALTH and not pbar._events.UNIT_MAXHEALTH, "player bar not muted")
check(pbar._events.CVAR_UPDATE, "player bar lost an event it was not meant to lose")
check(tbar._events.UNIT_HEALTH and tbar._events.UNIT_MAXHEALTH, "visible target bar was touched")
for m = 1, 5 do
    check(not members[m]._events.UNIT_HEALTH, "member " .. m .. " not muted")
    check(not members[m]._events.UNIT_AURA, "member " .. m .. " UNIT_AURA not muted")
end
check(partyBar._events.UNIT_HEALTH, "frame without OnEvent was muted")
local on, frames, events, found = DucielPerf_GetHiddenUnitEventsStats({})
check(on == 1 and frames == 7 and events == 13, string.format("stats %s %s %s", on, frames, events))
check(found == 9, "found " .. tostring(found)) -- 5 members, player, target, party bars, pet bar
local t = {}
DucielPerf_GetHiddenUnitEventsStats(t)
check(t.PlayerFrameHealthBar == "UNIT_HEALTH,UNIT_MAXHEALTH", "record " .. tostring(t.PlayerFrameHealthBar))
check(t.GroupClusterFrame1MemberFrame3 == "UNIT_HEALTH,UNIT_AURA", "record member")
check(t.PetActionBarFrame == "UNIT_AURA", "record pet bar")
check(t.TargetFrameHealthBar == nil, "visible frame recorded")
local wrapped = PlayerFrame:GetScript("OnShow")
check(wrapped ~= playerOrigOnShow, "PlayerFrame OnShow not wrapped")
check(cluster:GetScript("OnShow"), "cluster OnShow not wrapped")
check(TargetFrame:GetScript("OnShow") == nil, "visible TargetFrame got an OnShow")

-- --- Shown again: events back, original OnShow called, bar refreshed ----------------
this, event, arg1 = "THIS", "EVENT", "ARG1"
PlayerFrame:Show()
check(playerOnShowCalls == 1, "original OnShow not called")
check(pbar._events.UNIT_HEALTH and pbar._events.UNIT_MAXHEALTH, "player bar not restored on show")
check(pbar._got[1] == "UNIT_MAXHEALTH:player" and pbar._got[2] == "UNIT_HEALTH:player",
    "player bar not refreshed: " .. tostring(pbar._got[1]) .. " " .. tostring(pbar._got[2]))
check(this == "THIS" and event == "EVENT" and arg1 == "ARG1", "globals not restored after refresh")
this, event, arg1 = nil, nil, nil
check(not members[1]._events.UNIT_HEALTH, "showing PlayerFrame restored the cluster")
_, frames = DucielPerf_GetHiddenUnitEventsStats({})
check(frames == 6, "frames after show " .. frames)

-- Hidden again: muted at the next check, OnShow not wrapped twice.
PlayerFrame:Hide()
tick(1.0)
check(not pbar._events.UNIT_HEALTH, "player bar not muted again")
check(PlayerFrame:GetScript("OnShow") == wrapped, "OnShow wrapped twice")
PlayerFrame:Show()
check(playerOnShowCalls == 2 and pbar._events.UNIT_HEALTH, "second show")
PlayerFrame:Hide()

-- Shown by a parent whose OnShow is not ours (replaced by another addon):
-- the 1 s check brings it back.
cluster:SetScript("OnShow", function() end)
cluster._shown = true
tick(0.4)
check(not members[2]._events.UNIT_HEALTH, "checked before 1 s")
tick(0.6)
for m = 1, 5 do check(members[m]._events.UNIT_HEALTH, "member " .. m .. " not restored by the check") end
cluster:Hide()

-- Roster events: applied after 0.5 s, not at once.
tick(1.0) -- mutes the cluster and player bar again
check(not members[1]._events.UNIT_HEALTH, "cluster not muted again")
cluster._shown = true
hf:_fire("OnEvent")
tick(0.3)
check(not members[1]._events.UNIT_HEALTH, "throttle")
tick(0.3)
check(members[1]._events.UNIT_HEALTH, "roster event not applied after 0.5 s")
cluster:Hide()
tick(1.0)

-- --- Setting off from the window: everything back, OnShow unwrapped ----------------
local cb
for i = 1, 30 do
    local c = getglobal("DucielPerfCheck" .. i)
    local text = getglobal("DucielPerfCheck" .. i .. "Text")
    if c and text and text:GetText() == "Mute hidden unit frames" then cb = c end
end
check(cb, "no settings checkbox")
check(not pbar._events.UNIT_HEALTH, "not muted before switching off")
cb:SetChecked(nil); cb:_fire("OnClick")
check(pbar._events.UNIT_HEALTH and pbar._events.UNIT_MAXHEALTH, "player bar not restored when off")
for m = 1, 5 do
    check(members[m]._events.UNIT_HEALTH and members[m]._events.UNIT_AURA, "member " .. m .. " not restored when off")
end
check(table.getn(pbar._got) == 4, "hidden bar refreshed when off: " .. table.getn(pbar._got))
check(PlayerFrame:GetScript("OnShow") == playerOrigOnShow, "PlayerFrame OnShow not unwrapped")
on, frames, events = DucielPerf_GetHiddenUnitEventsStats({})
check(on == 0 and frames == 0 and events == 0, "stats when off")
tick(1.0)
check(pbar._events.UNIT_HEALTH, "muted while off")

-- On again (e.g. from PerfLog): next check mutes.
DucielPerf_SetSetting("hiddenunitevents", 1)
tick(1.0)
check(not pbar._events.UNIT_HEALTH and not members[4]._events.UNIT_HEALTH, "not muted after switching on")
check(tbar._events.UNIT_HEALTH, "visible target bar touched")

-- Status line and slash command run without errors.
SlashCmdList["DUCIELPERF"]("status")
SlashCmdList["DUCIELPERF"]("hidden")
local printed
for _, c in ipairs(calls) do
    if string.find(c, "hidden unit frames: on, 7 of 9 known frames muted, 13 events", 1, true) then printed = true end
end
check(printed, "/dperf hidden output")
check(not petBar._events.UNIT_AURA and petBar._events.PET_BAR_UPDATE, "pet bar not muted as expected")
petBar:Show()
check(petBar._events.UNIT_AURA, "pet bar not restored on show")
check(petBar._got[table.getn(petBar._got)] == "UNIT_AURA:pet", "pet bar not refreshed for pet: " .. tostring(petBar._got[table.getn(petBar._got)]))
-- QuestLogFrame (0.9.22): PARTY_MEMBERS_CHANGED muted while hidden, back on show;
-- QUEST_LOG_UPDATE untouched; its own OnShow does the refresh.
local qlUpdates = 0
local QuestLogFrame = stub("QuestLogFrame", UIParent, false)
QuestLogFrame:RegisterEvent("PARTY_MEMBERS_CHANGED"); QuestLogFrame:RegisterEvent("QUEST_LOG_UPDATE")
QuestLogFrame:SetScript("OnEvent", function() qlUpdates = qlUpdates + 1 end)
QuestLogFrame:SetScript("OnShow", function() qlUpdates = qlUpdates + 1 end)
tick(1.0)
check(not QuestLogFrame._events.PARTY_MEMBERS_CHANGED, "hidden quest log still gets PARTY_MEMBERS_CHANGED")
check(QuestLogFrame._events.QUEST_LOG_UPDATE, "quest log lost QUEST_LOG_UPDATE")
t = {}
DucielPerf_GetHiddenUnitEventsStats(t)
check(t.QuestLogFrame == "PARTY_MEMBERS_CHANGED", "quest log record " .. tostring(t.QuestLogFrame))
QuestLogFrame:Show()
check(QuestLogFrame._events.PARTY_MEMBERS_CHANGED, "quest log not restored on show")
check(qlUpdates == 1, "quest log: own OnShow should be the only refresh, got " .. qlUpdates)
QuestLogFrame:Hide()
tick(1.0)
check(not QuestLogFrame._events.PARTY_MEMBERS_CHANGED, "quest log not muted again")

-- 0.9.69: power events, muted only where IsEventRegistered says the frame has them.
local cluster2 = stub("GroupClusterFrame2", UIParent, false)
local m2 = stub("GroupClusterFrame2MemberFrame1", cluster2, true, "raid6")
for _, e in ipairs({ "UNIT_HEALTH", "UNIT_AURA", "UNIT_MANA", "UNIT_MAXMANA", "UNIT_DISPLAYPOWER", "PLAYER_LOGIN" }) do
    m2:RegisterEvent(e)
end
m2:SetScript("OnEvent", onEventRecorder())
local pmana = stub("PlayerFrameManaBar", PlayerFrame, true, "player")
pmana:RegisterEvent("UNIT_RAGE"); pmana:RegisterEvent("UNIT_DISPLAYPOWER")
pmana:SetScript("OnEvent", onEventRecorder())
-- A mana bar whose power events another addon unregistered: nothing to mute, not recorded.
local TargetofTargetFrame = stub("TargetofTargetFrame", UIParent, false)
local totmana = stub("TargetofTargetManaBar", TargetofTargetFrame, true, "targettarget")
totmana:RegisterEvent("CVAR_UPDATE")
totmana:SetScript("OnEvent", onEventRecorder())
PlayerFrame:Hide()
tick(1.0)
for _, e in ipairs({ "UNIT_HEALTH", "UNIT_AURA", "UNIT_MANA", "UNIT_MAXMANA", "UNIT_DISPLAYPOWER" }) do
    check(not m2._events[e], "member 2/1: " .. e .. " not muted")
end
check(m2._events.PLAYER_LOGIN and not m2._events.UNIT_RAGE, "member 2/1: other events touched")
check(not pmana._events.UNIT_RAGE and not pmana._events.UNIT_DISPLAYPOWER and not pmana._events.UNIT_MANA,
    "player mana bar not muted")
check(totmana._events.CVAR_UPDATE, "tot mana bar touched")
t = {}
DucielPerf_GetHiddenUnitEventsStats(t)
check(t.GroupClusterFrame2MemberFrame1 == "UNIT_HEALTH,UNIT_AURA,UNIT_MANA,UNIT_MAXMANA,UNIT_DISPLAYPOWER",
    "member 2/1 record " .. tostring(t.GroupClusterFrame2MemberFrame1))
check(t.PlayerFrameManaBar == "UNIT_RAGE,UNIT_DISPLAYPOWER", "mana bar record " .. tostring(t.PlayerFrameManaBar))
check(t.TargetofTargetManaBar == nil, "a frame with nothing to mute was recorded")
pmana._got = {}
PlayerFrame:Show()
check(pmana._events.UNIT_RAGE and pmana._events.UNIT_DISPLAYPOWER and not pmana._events.UNIT_MANA,
    "mana bar not restored exactly")
check(pmana._got[1] == "UNIT_DISPLAYPOWER:player" and pmana._got[2] == "UNIT_RAGE:player",
    "mana bar refresh order: " .. table.concat(pmana._got, " "))
m2._got = {}
cluster2:Show()
check(m2._got[1] == "UNIT_DISPLAYPOWER:raid6" and m2._got[table.getn(m2._got)] == "UNIT_HEALTH:raid6",
    "member refresh order: " .. table.concat(m2._got, " "))
for _, e in ipairs({ "UNIT_HEALTH", "UNIT_AURA", "UNIT_MANA", "UNIT_MAXMANA", "UNIT_DISPLAYPOWER" }) do
    check(m2._events[e], "member 2/1: " .. e .. " not restored")
end
check(not m2._events.UNIT_RAGE, "member 2/1: an event it never had was registered")

-- Status page with the rostercoalesce stats function present: builds without errors.
local rcAsked
DucielPerf_GetRosterCoalesceStats = function(r) rcAsked = true; r.on = 1; r.dropped = 316; r.trailing = 4; return r end
-- 0.9.23: and the map chunk stats.
local mcAsked
DucielPerf_GetMapChunkStats = function(t) mcAsked = true; t.wmosort = 1; t.chunkthrottle = 0; t.wmoRecorded = 58703
    t.wmoReplayed = 300; t.chunksUpdated = 9292; t.chunksSkipped = 7500; t.chunksCaughtUp = 2500;
    t.chunkcull = 1; t.cullPasses = 10; t.cullVisited = 60000; t.cullInView = 50000; t.cullLifetime = 7000
    t.cullSkipped = 3000; t.areasWalked = 250; t.areasSwept = 70; t.areasSkipped = 490; t.wmoMoved = 3000
    t.wmoStamped = 120000; t.gridReady = 1; t.gridBroken = 0; t.verifyPasses = 10; t.wmoMissed = 0
    t.wmoChecked = 900; t.cornerMismatch = 0; t.culledInBox = 40000; return t end
DucielPerfFrame:Hide()
SlashCmdList["DUCIELPERF"]("status")
check(rcAsked, "status page did not read the rostercoalesce stats")
check(mcAsked, "status page did not read the map chunk stats")
print("test_hiddenunitevents: all passed")
