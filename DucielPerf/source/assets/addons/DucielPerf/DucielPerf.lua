-- DucielPerf: settings window and minimap button for ducielperf.dll
-- (embedded in the DLL, loaded from memory). Settings are stored by the DLL
-- in <WoW>\ducielperf.cfg, shared by every character.
--
-- Open with the minimap button, /ducielperf or /dperf.

if not DucielPerf_SettingInfo then return end -- DLL too old or not loaded

local VERSION = (GetWeirdUtilsVersion and GetWeirdUtilsVersion("ducielperf")) or "?"
local WIDTH, HEIGHT = 680, 580
local ROW_H = 26 -- one setting row

local GRAY = "|cff808080"
local ORANGE = "|cffff8000"
local GREEN = "|cff40ff40"

local function msg(text)
    DEFAULT_CHAT_FRAME:AddMessage("|cff33ccffDucielPerf|r: " .. text)
end

-- DLL setup warnings, once per login (the DLL checks the process, by file name):
--   ClassicAPI.dll missing (not just the !!!ClassicAPI addon): ground drawings
--     show solid green and the client can crash on some textures.
--   weirdperformance.dll loaded: its own Lua garbage collector works against
--     ducielperf's (deferred garbage never freed) and the game can crash.
if DucielPerf_IsDllLoaded then
    local warnings = {}
    if not DucielPerf_IsDllLoaded("ClassicAPI.dll") then
        table.insert(warnings, "ClassicAPI.dll is not loaded. BigWigs ground drawings will show as solid green and "
            .. "the game can crash on some textures. Add ClassicAPI.dll to your dlls.txt and restart the game.")
    end
    if DucielPerf_IsDllLoaded("weirdperformance.dll") then
        table.insert(warnings, "weirdperformance.dll is loaded. It conflicts with ducielperf (Lua memory is not "
            .. "freed) and can crash the game, so garbage collection postponing is off. Remove weirdperformance.dll "
            .. "from your dlls.txt and restart the game.")
    end
    -- Script profiling (ClassicAPI's scriptProfile CVar, saved in WTF\Config.wtf) puts a hook on
    -- every Lua call and return: about 220 ns per call instead of 10-40 (docs/luavm-callpath.md).
    local ok, prof = pcall(GetCVar, "scriptProfile")
    if ok and prof == "1" then
        table.insert(warnings, "Script profiling is on (scriptProfile 1): every Lua function call costs about 10 "
            .. "times more, for all addons. Unless you are using a CPU profiler, type /console scriptProfile 0 "
            .. "and then /reload.")
    end
    if table.getn(warnings) > 0 then
        local f = CreateFrame("Frame")
        f:RegisterEvent("PLAYER_ENTERING_WORLD")
        f:SetScript("OnEvent", function()
            f:UnregisterEvent("PLAYER_ENTERING_WORLD")
            for _, w in ipairs(warnings) do msg(ORANGE .. w .. "|r") end
        end)
    end
end

-- =============================================================================
-- Settings from the DLL
-- =============================================================================

-- Settings[i] = { index, key, label, group, isBool, help, min, max, live, section, tier, driven, pos },
-- in the window's order (pos). 1.0: section = the window group (DucielPerf_GroupInfo), tier =
-- "basic" (simple view), "expert" (Expert mode only) or "hidden"; driven = switched by its group.
local Settings, ByKey = {}, {}
do
    local i = 1
    while true do
        local key, label, group, isBool, _, _, _, min, max, live, _, _, help, section, tier, driven, pos =
            DucielPerf_SettingInfo(i)
        if not key then break end
        local s = { index = i, key = key, label = label, group = group, isBool = isBool, min = min, max = max,
            live = live, help = help, section = section, tier = tier or "expert", driven = driven,
            pos = pos or (1000 + i) }
        table.insert(Settings, s)
        ByKey[key] = s
        i = i + 1
    end
    table.sort(Settings, function(a, b) return a.pos < b.pos end)
end

-- Groups[i] = { id, page, label, help, kind ("switch" / "list"), expertOnly, members }, in order.
local Groups, GroupById = {}, {}
do
    local i = 1
    while DucielPerf_GroupInfo do
        local id, page, label, help, kind, expertOnly = DucielPerf_GroupInfo(i)
        if not id then break end
        local g = { id = id, page = page, label = label, help = help, kind = kind, expertOnly = expertOnly,
            members = {} }
        table.insert(Groups, g)
        GroupById[id] = g
        i = i + 1
    end
    for _, s in ipairs(Settings) do
        local g = GroupById[s.section or ""]
        if g then table.insert(g.members, s) end
    end
end

local function settingState(s)
    local _, _, _, _, value, saved, default, _, _, live, available, pending = DucielPerf_SettingInfo(s.index)
    return value, saved, available, pending, live, default
end

local function getSetting(key)
    local value = DucielPerf_GetSetting(key)
    return value
end

-- =============================================================================
-- Hidden unit frames (setting hiddenunitevents)
-- =============================================================================
-- Built-in unit frames that another UI hides (pfUI replaces them) still get
-- every UNIT_HEALTH and UNIT_AURA: in a 100-mob pull that is ~40 Turtle raid
-- frames plus the Blizzard player/target/party bars, thousands of Lua calls per
-- frame (PerfLog: ~4,600 UNIT_AURA dispatches per debuff tick). While
-- such a frame is not visible its unit events are unregistered; they are
-- registered again (and the frame refreshed) as soon as it or a hidden parent
-- is shown, and all of them when the setting is switched off. Frames that are
-- visible are never touched.

-- Events each frame is known to register (no IsEventRegistered in 1.12, so
-- only these are unregistered and later registered again):
--   Blizzard health bars: UnitFrameHealthBar_Initialize registers both.
--   Turtle_GroupUI member frames: UNIT_HEALTH and UNIT_AURA; RaidFrame:
--   UNIT_HEALTH (seen in PerfLog; their code is not readable here, so nothing
--   else).
--   QuestLogFrame (0.9.22): PARTY_MEMBERS_CHANGED only. Its handler runs
--   QuestLog_Update (the party-member count per quest, 1.6 ms a call in a
--   big pull, PerfLog), and QuestLog_OnShow runs QuestLog_Update itself, so
--   the list is current as soon as it opens. QUEST_LOG_UPDATE stays.
--   PetFrame, TargetofTargetFrame, PetActionBarFrame: UNIT_AURA (seen in
--   PerfLog). TargetFrame, PlayerFrame and PartyMemberFrame1-4 are left out:
--   they got no UNIT_AURA in PerfLog (pfUI most likely unregistered it), and
--   registering it again on restore would wake an event pfUI switched off.
-- A target is { frame name, events [, unit [, optional]] }: the unit is for frames with
-- no .unit (nor a parent with one), so they can still be refreshed on restore.
-- `optional` (1.0): events muted only where frame:IsEventRegistered (ClassicAPI)
-- says the frame has them; without that method they are left alone. Used for
-- the power events: /dperf events saw UNIT_MANA reach ~54 Blizzard UI frames
-- per signal, every one running its handler (the Turtle_GroupUI members, whose
-- code is not readable, and the Blizzard mana bars; pfUI may have unregistered
-- some of them, which is why they are checked one by one).
-- Each frame is listed once.
local HUE_BAR = { "UNIT_HEALTH", "UNIT_MAXHEALTH" }
local HUE_HEALTH = { "UNIT_HEALTH" }
local HUE_HEALTH_AURA = { "UNIT_HEALTH", "UNIT_AURA" }
local HUE_AURA = { "UNIT_AURA" }
local HUE_PARTY = { "PARTY_MEMBERS_CHANGED" }
local HUE_NONE = {}
-- Restored in reverse: UNIT_DISPLAYPOWER first, then the maxima, then the values.
local HUE_POWER = { "UNIT_MANA", "UNIT_RAGE", "UNIT_ENERGY", "UNIT_FOCUS", "UNIT_HAPPINESS", "UNIT_MAXMANA",
    "UNIT_MAXRAGE", "UNIT_MAXENERGY", "UNIT_MAXFOCUS", "UNIT_MAXHAPPINESS", "UNIT_DISPLAYPOWER" }
local HUE_TARGETS = {}
do
    for g = 1, 8 do
        for m = 1, 5 do
            table.insert(HUE_TARGETS, { "GroupClusterFrame" .. g .. "MemberFrame" .. m, HUE_HEALTH_AURA, nil, HUE_POWER })
        end
    end
    for _, n in ipairs({ "PlayerFrameHealthBar", "TargetFrameHealthBar", "TargetofTargetHealthBar",
        "PetFrameHealthBar" }) do
        table.insert(HUE_TARGETS, { n, HUE_BAR })
    end
    for i = 1, 4 do
        table.insert(HUE_TARGETS, { "PartyMemberFrame" .. i .. "HealthBar", HUE_BAR })
        table.insert(HUE_TARGETS, { "PartyMemberFrame" .. i .. "PetFrameHealthBar", HUE_BAR })
    end
    table.insert(HUE_TARGETS, { "RaidFrame", HUE_HEALTH })
    table.insert(HUE_TARGETS, { "PetFrame", HUE_AURA })
    table.insert(HUE_TARGETS, { "TargetofTargetFrame", HUE_AURA })
    table.insert(HUE_TARGETS, { "PetActionBarFrame", HUE_AURA, "pet" })
    table.insert(HUE_TARGETS, { "QuestLogFrame", HUE_PARTY })
    -- 1.0: Blizzard mana bars (UnitFrameManaBar_Initialize registers HUE_POWER), checked one by one.
    for _, n in ipairs({ "PlayerFrameManaBar", "TargetFrameManaBar", "TargetofTargetManaBar", "PetFrameManaBar",
        "PartyMemberFrame1ManaBar", "PartyMemberFrame2ManaBar", "PartyMemberFrame3ManaBar",
        "PartyMemberFrame4ManaBar" }) do
        table.insert(HUE_TARGETS, { n, HUE_NONE, nil, HUE_POWER })
    end
end

-- frame -> { name = ..., events = { what was unregistered }, unit = target's unit override or nil }
local hueMuted = {}
local hueHooks = {} -- frame -> { orig = OnShow before, wrapper = our OnShow }
local hueOn = false
local hueRestoreVisible -- defined below (used by the OnShow wrappers)

local function hueWanted()
    local v = DucielPerf_GetSetting("hiddenunitevents")
    return v == nil or v ~= 0
end

local function isFrame(f)
    return type(f) == "table" and f.RegisterEvent and f.UnregisterEvent and f.IsVisible and f.GetScript
end

-- Fire the frame's OnEvent once per restored event for its unit, so its bar
-- is current at once. Frames without a known unit are refreshed by their own
-- OnShow (called by the wrapper before this).
local function hueRefresh(f, events, override)
    local unit = f.unit or override
    if not unit and f.GetParent then
        local p = f:GetParent()
        if type(p) == "table" then unit = p.unit end
    end
    local handler = f:GetScript("OnEvent")
    if not unit or type(unit) ~= "string" or not handler then return end
    local oThis, oEvent, oArg1 = this, event, arg1
    for i = table.getn(events), 1, -1 do -- UNIT_MAXHEALTH before UNIT_HEALTH; UNIT_AURA first
        this, event, arg1 = f, events[i], unit
        pcall(handler)
    end
    this, event, arg1 = oThis, oEvent, oArg1
end

local function hueRestore(f, refresh)
    local m = hueMuted[f]
    if not m then return end
    hueMuted[f] = nil
    for _, ev in ipairs(m.events) do f:RegisterEvent(ev) end
    if refresh then hueRefresh(f, m.events, m.unit) end
end

hueRestoreVisible = function()
    for f in pairs(hueMuted) do
        if f:IsVisible() then hueRestore(f, true) end
    end
end

-- Wrap OnShow (no HookScript in 1.12): the original runs first, then every
-- muted frame that became visible gets its events back.
local function hueWrapOnShow(f)
    local h = hueHooks[f]
    local cur = f:GetScript("OnShow")
    if h and cur == h.wrapper then return end
    local orig = cur
    local wrapper = function()
        if orig then orig() end
        hueRestoreVisible()
    end
    hueHooks[f] = { orig = orig, wrapper = wrapper }
    f:SetScript("OnShow", wrapper)
end

local function hueMute(name, events, unit, optional)
    local f = getglobal(name)
    if not isFrame(f) or hueMuted[f] or f:IsVisible() or not f:GetScript("OnEvent") then return end
    if optional and f.IsEventRegistered then
        local all = {}
        for _, ev in ipairs(events) do table.insert(all, ev) end
        for _, ev in ipairs(optional) do
            if f:IsEventRegistered(ev) then table.insert(all, ev) end
        end
        events = all
    end
    if table.getn(events) == 0 then return end
    for _, ev in ipairs(events) do f:UnregisterEvent(ev) end
    hueMuted[f] = { name = name, events = events, unit = unit }
    -- The frame and each hidden parent: whichever is shown brings it back.
    local cur, depth = f, 0
    while isFrame(cur) and cur ~= UIParent and depth < 8 do
        if not cur.IsShown or not cur:IsShown() then hueWrapOnShow(cur) end
        cur = cur.GetParent and cur:GetParent()
        depth = depth + 1
    end
end

local function hueRestoreAll()
    for f in pairs(hueMuted) do hueRestore(f, f:IsVisible()) end
    for f, h in pairs(hueHooks) do
        if f:GetScript("OnShow") == h.wrapper then f:SetScript("OnShow", h.orig) end
        hueHooks[f] = nil
    end
end

-- Re-check everything: restore frames shown meanwhile, mute newly hidden ones.
local function hueSweep()
    hueOn = hueWanted()
    if not hueOn then
        if next(hueMuted) or next(hueHooks) then hueRestoreAll() end
        return
    end
    hueRestoreVisible()
    for _, t in ipairs(HUE_TARGETS) do hueMute(t[1], t[2], t[3], t[4]) end
end

local function hueCounts()
    local frames, events = 0, 0
    for _, m in pairs(hueMuted) do
        frames = frames + 1
        events = events + table.getn(m.events)
    end
    local found = 0
    for _, t in ipairs(HUE_TARGETS) do
        if isFrame(getglobal(t[1])) then found = found + 1 end
    end
    return frames, events, found
end

-- DucielPerf_GetHiddenUnitEventsStats([t]) -> on, mutedFrames, mutedEvents, knownFramesFound
-- With a table, t[frameName] = "EVENT,EVENT" for each muted frame. Without
-- one (/run DucielPerf_GetHiddenUnitEventsStats()) it also prints them.
function DucielPerf_GetHiddenUnitEventsStats(t)
    local frames, events, found = hueCounts()
    local list = {}
    for _, m in pairs(hueMuted) do
        local evs = table.concat(m.events, ",")
        if type(t) == "table" then t[m.name] = evs end
        table.insert(list, m.name .. " (" .. evs .. ")")
    end
    if type(t) ~= "table" then
        table.sort(list)
        msg(string.format("hidden unit frames: %s, %d of %d known frames muted, %d events",
            hueOn and "on" or "off", frames, found, events))
        local line = {}
        for i, s in ipairs(list) do
            table.insert(line, s)
            if table.getn(line) == 5 or i == table.getn(list) then
                msg("  " .. table.concat(line, ", "))
                line = {}
            end
        end
    end
    return hueOn and 1 or 0, frames, events, found
end

do
    local f = CreateFrame("Frame", "DucielPerfHiddenUnitFrame")
    f:RegisterEvent("PLAYER_ENTERING_WORLD")
    f:RegisterEvent("RAID_ROSTER_UPDATE")
    f:RegisterEvent("PARTY_MEMBERS_CHANGED")
    local clock, last, pending = 0, -10, true
    f:SetScript("OnEvent", function() pending = true end)
    -- Events: at most once per 0.5 s; otherwise a check every second (frames
    -- can be shown or hidden by other addons at any time).
    f:SetScript("OnUpdate", function()
        clock = clock + (arg1 or 0)
        local since = clock - last
        if (pending and since >= 0.5) or since >= 1 then
            pending = false
            last = clock
            hueSweep()
        end
    end)
end

-- =============================================================================
-- Default UI fixes (setting uifixes, 0.9.43)
-- =============================================================================
-- Two bugs in the game's own interface code, as OctoWoW ships it
-- (Interface\FrameXML in patch-4.mpq), found through benilla's list of 1.12.1
-- client bugs (github.com/samwhosung/benilla, FrameXMLFixes.xml). Each wraps
-- the function in place when this addon loads (after FrameXML); the game's
-- code runs unchanged first. Off: the wrappers only call it.
--
-- 1. Chat stops fading in. When the mouse leaves a chat frame, its tab fades
--    out and FCF_ChatTabFadeFinished then clears chatFrame.oldAlpha. Coming
--    back over the frame before that fade ends starts a new hover with the
--    old value, which the fade's end clears: FCF_OnUpdate then neither fades
--    the background in (it needs oldAlpha) nor ends the hover on leaving (the
--    same test), so the frame stays faded for the rest of the session. Here
--    oldAlpha is kept while a hover is in progress.
-- 2. Stale key label. ActionButton_UpdateHotkeys writes no text for a button
--    with no key bound that holds an action without range (a stance, a self
--    buff): after unbinding its key, the old key's label stays. Here it is
--    cleared, as the game does for an empty button.

local function uiFixesOn()
    local v = DucielPerf_GetSetting("uifixes")
    return v == nil or v ~= 0
end

if type(FCF_ChatTabFadeFinished) == "function" then
    local orig = FCF_ChatTabFadeFinished
    FCF_ChatTabFadeFinished = function(chatTab, chatFrame)
        if chatFrame and chatFrame.hover and uiFixesOn() then
            local keep = chatFrame.oldAlpha
            orig(chatTab, chatFrame)
            chatFrame.oldAlpha = keep
        else
            orig(chatTab, chatFrame)
        end
    end
end

if type(ActionButton_UpdateHotkeys) == "function" then
    local orig = ActionButton_UpdateHotkeys
    ActionButton_UpdateHotkeys = function(actionButtonType)
        orig(actionButtonType)
        local button = this
        if not button or not button.GetName or not button.action then return end
        local binding = (actionButtonType or "ACTIONBUTTON") .. button:GetID()
        if GetBindingText(GetBindingKey(binding), "KEY_", 1) == "" and HasAction(button.action)
            and not ActionHasRange(button.action) and uiFixesOn() then
            local hotkey = getglobal(button:GetName() .. "HotKey")
            if hotkey then hotkey:SetText("") end
        end
    end
end

-- =============================================================================
-- Escape keeps resurrections and summons (setting esc_requests, 1.2)
-- =============================================================================
-- The Escape key (ToggleGameMenu) first calls StaticPopup_EscapePressed, which
-- cancels every shown popup with hideOnEscape: a resurrection is declined, and a
-- summon's window is gone with no way to accept it. Here the popups below look
-- as if they had no hideOnEscape while the game's function runs, and it answers
-- for the others only: with nothing else to close, Escape goes on to the
-- menus, the cast, the windows, the target and the game menu.
-- The shared StaticPopupDialogs entries are never changed, and each frame gets
-- its flag back at once, so the buttons, the time limit, addons that change
-- these popups and switching the setting are not affected.
-- Not covered: an addon with its own window for these requests, or one that
-- replaces StaticPopup_EscapePressed after this one without calling it.

do -- a block: the file is near Lua's 200 local variables
    local escKept = {
        -- The three resurrection requests of UIParent.lua (RESURRECT_REQUEST).
        RESURRECT = true,
        RESURRECT_NO_SICKNESS = true,
        RESURRECT_NO_TIMER = true,
        -- Battleground spirit healer: Escape does not refuse it, but closes the
        -- countdown with its Cancel button.
        AREA_SPIRIT_HEAL = true,
        CONFIRM_SUMMON = true,
    }

    if type(StaticPopup_EscapePressed) == "function" then
        local orig = StaticPopup_EscapePressed
        StaticPopup_EscapePressed = function()
            local kept
            local v = DucielPerf_GetSetting("esc_requests")
            if v == nil or v ~= 0 then
                for i = 1, STATICPOPUP_NUMDIALOGS or 4 do
                    local frame = getglobal("StaticPopup" .. i)
                    if frame and frame.hideOnEscape and escKept[frame.which or ""] and frame:IsShown() then
                        kept = kept or {}
                        kept[frame] = frame.hideOnEscape
                        frame.hideOnEscape = nil
                    end
                end
            end
            local closed = orig()
            if kept then
                for frame, flag in pairs(kept) do frame.hideOnEscape = flag end
            end
            return closed
        end
    end
end

-- =============================================================================
-- World boss lockouts (setting worldboss, 1.0)
-- =============================================================================
-- OctoWoW locks a character out of a world boss until the weekly reset but only
-- says so in a system message ("You are now locked out of Emeriss until the
-- next weekly reset.", "You are already locked out of ..."): SMSG_RAID_INSTANCE_INFO,
-- and so the Raid Info window, never has them. The DLL parses the message and
-- keeps the locks per character in WTF\ducielperf_worldboss.txt (rules in
-- src/modules/worldboss_core.h); the server's raid saves teach it the weekly
-- reset (DucielPerf_WorldBossSave).
--
-- The Raid Info window (RaidInfoFrame_Update) lists the server's saves after
-- these locks: only while it fills its rows, GetNumSavedInstances and
-- GetSavedInstanceInfo also count them ("-" as the ID), so other addons reading
-- the two functions still see only the server's saves. Rows past the 10 of
-- RaidFrame.xml are made from its template (and its row 10, anchored under row 1,
-- is moved under row 9). The Raid Info button is enabled when only world boss
-- locks are there. The DLL answers nothing while the setting is off.

local wbRows = 10 -- RaidInfoInstance1..10 (RaidFrame.xml)

local function wbWho()
    local realm = GetRealmName and GetRealmName()
    if not realm or realm == "" then
        local ok, r = pcall(GetCVar, "realmName")
        realm = ok and r or nil
    end
    local name = UnitName("player")
    if not realm or realm == "" or not name or name == "" or name == UNKNOWNOBJECT or name == UKNOWNBEING then
        return nil
    end
    return realm, name
end

local function wbCount()
    local realm, name = wbWho()
    if not realm then return 0 end
    return DucielPerf_GetNumWorldBossLocks(realm, name) or 0
end

-- Rows 1..n exist (RaidInfoInstance<i>); false if they cannot be made.
local function wbEnsureRows(n)
    local r9, r10 = getglobal("RaidInfoInstance9"), getglobal("RaidInfoInstance10")
    if n >= 10 and r9 and r10 and not r10.dpMoved then
        r10:ClearAllPoints()
        r10:SetPoint("TOPLEFT", r9, "BOTTOMLEFT", 0, 5)
        r10.dpMoved = true
    end
    while wbRows < n do
        local prev = getglobal("RaidInfoInstance" .. wbRows)
        if not prev or not RaidInfoScrollChildFrame then return false end
        local i = wbRows + 1
        local ok, row = pcall(CreateFrame, "Frame", "RaidInfoInstance" .. i, RaidInfoScrollChildFrame,
            "RaidInfoInstanceTemplate")
        if not ok or not row or not getglobal("RaidInfoInstance" .. i .. "Name") then return false end
        row:SetPoint("TOPLEFT", prev, "BOTTOMLEFT", 0, 5)
        -- A skin may have moved row 1's name (pfUI: TOPLEFT 2, -2): the new rows follow it.
        local name1 = getglobal("RaidInfoInstance1Name")
        local okp, p, _, rp, x, y = false
        if name1 and name1.GetPoint then okp, p, _, rp, x, y = pcall(name1.GetPoint, name1, 1) end
        if okp and p then getglobal("RaidInfoInstance" .. i .. "Name"):SetPoint(p, row, rp, x, y) end
        wbRows = i
    end
    return true
end

if type(RaidInfoFrame_Update) == "function" and type(GetNumSavedInstances) == "function"
    and type(GetSavedInstanceInfo) == "function" then
    local origUpdate = RaidInfoFrame_Update
    RaidInfoFrame_Update = function()
        local realm, name = wbWho()
        local n = realm and DucielPerf_GetNumWorldBossLocks(realm, name) or 0
        if n == 0 and wbRows <= (MAX_RAID_INFOS or 10) then return origUpdate() end
        local origNum, origInfo, origMax = GetNumSavedInstances, GetSavedInstanceInfo, MAX_RAID_INFOS
        local real = origNum() or 0
        if not wbEnsureRows(real + n) then n = math.max(0, wbRows - real) end
        GetNumSavedInstances = function() return real + n end
        GetSavedInstanceInfo = function(i)
            if i <= real then return origInfo(i) end
            local boss, left = DucielPerf_GetWorldBossLockInfo(realm, name, i - real)
            if boss then return boss, "-", left end
        end
        MAX_RAID_INFOS = math.max(origMax or 10, wbRows)
        local ok, err = pcall(origUpdate)
        GetNumSavedInstances, GetSavedInstanceInfo, MAX_RAID_INFOS = origNum, origInfo, origMax
        if real + n == 0 then -- the game's code leaves the rows as they were when nothing is saved
            for i = 1, wbRows do getglobal("RaidInfoInstance" .. i):Hide() end
        elseif n > 0 and RaidInfoScrollChildFrame then
            RaidInfoScrollChildFrame:SetHeight(math.max(40, (real + n) * 35 + 10))
            if RaidInfoScrollFrame then RaidInfoScrollFrame:UpdateScrollChildRect() end
        end
        if not ok then error(err, 0) end
    end
end

if type(RaidFrame_OnEvent) == "function" then
    local origEvent = RaidFrame_OnEvent
    RaidFrame_OnEvent = function()
        origEvent()
        if event == "UPDATE_INSTANCE_INFO" and RaidFrameRaidInfoButton and wbCount() > 0 then
            RaidFrameRaidInfoButton:Enable()
        end
    end
end

do
    local f = CreateFrame("Frame")
    f:RegisterEvent("CHAT_MSG_SYSTEM")
    f:RegisterEvent("UPDATE_INSTANCE_INFO")
    f:SetScript("OnEvent", function()
        if event == "CHAT_MSG_SYSTEM" and not (arg1 and string.find(arg1, "locked out of", 1, true)) then return end
        if event ~= "CHAT_MSG_SYSTEM" and event ~= "UPDATE_INSTANCE_INFO" then return end
        local realm, name = wbWho()
        if not realm then return end
        if event == "CHAT_MSG_SYSTEM" then
            local boss, _, result = DucielPerf_WorldBossMessage(arg1, realm, name)
            if boss and (result == "added" or result == "updated") then
                if RaidFrameRaidInfoButton then RaidFrameRaidInfoButton:Enable() end
                if RaidInfoFrame and RaidInfoFrame:IsVisible() then RaidInfoFrame_Update() end
            end
        else -- UPDATE_INSTANCE_INFO: the server's saves teach the DLL the weekly reset
            for i = 1, GetNumSavedInstances() or 0 do
                local _, _, left = GetSavedInstanceInfo(i)
                if type(left) == "number" then DucielPerf_WorldBossSave(realm, left) end
            end
        end
    end)
end

-- /dperf wb [remove <boss> | clear]
local function wbSlash(text)
    local realm, name = wbWho()
    if not realm then return end
    local _, _, cmd, arg = string.find(text, "^wb%s*(%a*)%s*(.-)%s*$")
    if cmd == "clear" or (cmd == "remove" and arg ~= "") then
        local removed = DucielPerf_WorldBossRemove(realm, name, cmd == "remove" and arg or nil)
        msg(removed and "world boss lock(s) removed" or "no such world boss lock")
        if RaidInfoFrame and RaidInfoFrame:IsVisible() then RaidInfoFrame_Update() end
        return
    end
    if getSetting("worldboss") == 0 then
        msg("world boss lockouts are off (Features page, \"World boss lockouts in Raid Info\")")
        return
    end
    local n = DucielPerf_GetNumWorldBossLocks(realm, name) or 0
    msg(n == 0 and "no world boss lock for " .. name or ("world boss locks of " .. name .. ":"))
    for i = 1, n do
        local boss, left, killed, since, ends = DucielPerf_GetWorldBossLockInfo(realm, name, i)
        if boss then
            msg("  " .. boss .. ": resets in " .. SecondsToTime(left) .. " (" .. date("%a %d %b %H:%M", ends) .. "), "
                .. (killed and "killed " or "seen locked ") .. date("%a %d %b %H:%M", since))
        end
    end
    local left, source, nextReset = DucielPerf_WorldBossReset(realm)
    msg("next weekly reset: " .. date("%a %d %b %H:%M", nextReset) .. " (in " .. SecondsToTime(left) .. "; "
        .. (source == "raid" and "learned from a 7-day raid save" or source == "hour"
            and "Wednesday, hour learned from a raid save" or "Wednesday 02:00 UTC, the default") .. ")")
end

-- =============================================================================
-- Queued instance reset (setting reset_queue, 1.0)
-- =============================================================================
-- "Reset all instances" fails while someone of the group is still inside, offline
-- or zoning in (INSTANCE_RESET_FAILED, _OFFLINE, _ZONING, one per instance): the
-- leader has to click again and again until everyone is out. Here a reset the user
-- asks for (the confirmation of the portrait menu's "Reset all instances", stock or
-- pfUI's, and /dperf reset) stays queued after such a failure: ResetInstances() is
-- sent again every 5 s, and at once after a group change or a loading screen, until
-- an attempt gets no failure (INSTANCE_RESET_SUCCESS shown by the game), the player
-- is no longer the group's leader, enters an instance, cancels (/dperf reset cancel,
-- or the menu entry again: "Cancel queued reset"), or 10 minutes have passed.
-- An offline member: the server refuses (SMSG_INSTANCE_RESET_FAILED, reason 1; the
-- client's ResetInstances() only sends CMSG_RESET_INSTANCES, it checks nothing) for
-- as long as they are in the group, so the 5 s retries would be pointless: one line
-- names them, and a new attempt is made only when the offline members change (one
-- comes back or leaves the group), within the same 10 minutes. The
-- first attempt's failures are shown; the retries' are hidden from the chat (ChatFrame_OnEvent)
-- while queued. ResetInstances() called by other addons is left alone.
-- The server's "too many instances" limit counts instances entered, not resets: a
-- refused reset changes nothing on the server.

local resetSlash -- /dperf reset
do -- both sections in one block: the main chunk is near its 200 locals

local RQ_RETRY, RQ_WINDOW, RQ_LIMIT, RQ_TICK = 5, 3, 600, 0.25
local RQ_CANCEL_TEXT = "Cancel queued reset"
local RQ_CANCEL_POPUP = "A reset of your instances is queued: it is retried until everyone is out. Cancel it?"

local function settingOn(key)
    local v = DucielPerf_GetSetting(key)
    return v == nil or v ~= 0
end

-- "Cannot reset %s.  There are ..." -> "^Cannot reset (.+)%.  There are %.%.%.$"
local function formatPattern(fmt)
    if type(fmt) ~= "string" then return nil end
    local p = string.gsub(fmt, "([%^%$%(%)%.%[%]%*%+%-%?])", "%%%1")
    p = string.gsub(p, "%%s", "(.+)")
    return "^" .. p .. "$"
end

local rqFail, rqOfflinePattern, rqSuccess -- patterns, made on first use (GlobalStrings)
local function rqPatterns()
    if rqFail then return end
    rqFail = {}
    for _, g in ipairs({ "INSTANCE_RESET_FAILED", "INSTANCE_RESET_FAILED_OFFLINE", "INSTANCE_RESET_FAILED_ZONING" }) do
        local p = formatPattern(getglobal(g))
        if p then table.insert(rqFail, p) end
    end
    rqOfflinePattern = formatPattern(INSTANCE_RESET_FAILED_OFFLINE)
    rqSuccess = formatPattern(INSTANCE_RESET_SUCCESS)
end

local function rqIsFailure(text)
    if type(text) ~= "string" then return nil end
    rqPatterns()
    for _, p in ipairs(rqFail) do
        local _, _, inst = string.find(text, p)
        if inst then return inst, p == rqOfflinePattern end
    end
end

-- state: nil, "try" (first attempt, waiting for the server) or "queued"
local rq = {}
local rqFrame = CreateFrame("Frame", "DucielPerfResetQueue")
rqFrame:Hide()
local rqEvents = { "CHAT_MSG_SYSTEM", "PARTY_MEMBERS_CHANGED", "RAID_ROSTER_UPDATE", "PARTY_LEADER_CHANGED",
    "PLAYER_ENTERING_WORLD", "PARTY_MEMBER_ENABLE", "PARTY_MEMBER_DISABLE" }

-- The group's offline members: their names, and the names joined (to see a change).
local function rqOffline()
    local names, prefix, n = {}, "party", GetNumPartyMembers() or 0
    if (GetNumRaidMembers() or 0) > 0 then prefix, n = "raid", GetNumRaidMembers() end
    for i = 1, n do
        local u = prefix .. i
        local name = UnitName(u)
        if name and not UnitIsConnected(u) then table.insert(names, name) end
    end
    table.sort(names)
    return names, table.concat(names, ", ")
end

local function rqAllowed()
    local grouped = (GetNumPartyMembers() or 0) + (GetNumRaidMembers() or 0) > 0
    return not grouped or IsPartyLeader() or (IsRaidLeader and IsRaidLeader())
end

local function rqInside()
    return IsInInstance and IsInInstance() and true or false
end

local function rqAttempt(first)
    rq.lastTry, rq.failed, rq.evaluated, rq.soon = GetTime(), nil, nil, nil
    rq.failedInside, rq.failedOffline = nil, nil
    rq.tries = (rq.tries or 0) + 1
    if first then first() else ResetInstances() end
end

local rqPopup = StaticPopupDialogs and StaticPopupDialogs["CONFIRM_RESET_INSTANCES"]
local rqPopupText = rqPopup and rqPopup.text

local function rqStop(text)
    if not rq.state then return end
    rq.state = nil
    for _, e in ipairs(rqEvents) do rqFrame:UnregisterEvent(e) end
    rqFrame:Hide()
    if rqPopup then rqPopup.text = rqPopupText end
    if text then msg(text) end
end

local function rqStart(first)
    if not rqAllowed() then -- the server answers a group member who is not the leader itself
        if first then first() else ResetInstances() end
        return
    end
    rq.state, rq.started, rq.tries, rq.done = "try", GetTime(), 0, nil
    rq.wasInside, rq.clock, rq.mode, rq.toldInside, rq.toldOffline = rqInside(), 0, nil, nil, nil
    for _, e in ipairs(rqEvents) do rqFrame:RegisterEvent(e) end
    rqFrame:Show()
    rqAttempt(first)
end

-- What the user asked: a reset (or, while one is queued, an attempt now).
local function rqReset(first)
    if not settingOn("reset_queue") then
        if first then first() else ResetInstances() end
    elseif rq.state then
        rqAttempt()
    else
        rqStart(first)
    end
end

rqFrame:SetScript("OnEvent", function()
    if not rq.state then return end
    if event == "CHAT_MSG_SYSTEM" then
        local inst, offline = rqIsFailure(arg1)
        if inst then
            rq.failed = true
            if rq.state == "try" then
                rq.state = "queued"
                if rqPopup then rqPopup.text = RQ_CANCEL_POPUP end
            end
            if offline then
                rq.failedOffline = true
                local names, joined = rqOffline()
                rq.offlineSig = joined
                if not rq.toldOffline then
                    rq.toldOffline = true
                    msg(ORANGE .. "reset refused by the server|r: " .. (joined ~= "" and joined or "a member")
                        .. (table.getn(names) > 1 and " are" or " is") .. " offline in your group, and the server "
                        .. "refuses to reset while they are in it. Tried again when they come back or leave the "
                        .. "group, for up to " .. (RQ_LIMIT / 60) .. " minutes. /dperf reset cancel stops it.")
                end
            else
                rq.failedInside = true
                if not rq.toldInside then
                    rq.toldInside = true
                    msg("reset queued: retrying every " .. RQ_RETRY .. " s until everyone is out (" .. inst
                        .. "), for up to " .. (RQ_LIMIT / 60) .. " minutes. /dperf reset cancel stops it.")
                end
            end
        elseif rqSuccess and type(arg1) == "string" and string.find(arg1, rqSuccess) then
            rq.done = true
        end
    elseif event == "PLAYER_ENTERING_WORLD" then
        local inside = rqInside()
        if inside and not rq.wasInside then
            rqStop("queued reset stopped: you entered an instance")
            return
        end
        rq.wasInside = inside
        rq.soon = true
    else -- group changes
        if not rqAllowed() then
            rqStop("queued reset stopped: you are no longer the group's leader")
            return
        end
        if rq.mode ~= "roster" then
            rq.soon = true
        else -- waiting for offline members: only a change of them is worth an attempt
            local _, joined = rqOffline()
            if joined ~= rq.offlineSig then rq.offlineSig, rq.soon = joined, true end
        end
    end
end)

rqFrame:SetScript("OnUpdate", function()
    rq.clock = (rq.clock or 0) + (arg1 or 0)
    if rq.clock < RQ_TICK then return end
    rq.clock = 0
    local now = GetTime()
    if not settingOn("reset_queue") then
        rqStop(rq.state == "queued" and "queued reset cancelled (setting off)" or nil)
        return
    end
    if not rq.evaluated and now - rq.lastTry >= RQ_WINDOW then
        rq.evaluated = true
        if not rq.failed then -- this attempt was not refused: every instance was reset (or none is left)
            if rq.state == "queued" then
                rqStop(rq.done and GREEN .. "queued reset done|r: your instances were reset ("
                    .. rq.tries .. " tries)" or "queued reset ended: no instance left to reset")
            else
                rqStop()
            end
            return
        end
    end
    if rq.state ~= "queued" or not rq.evaluated then return end
    -- Players inside (or zoning): every 5 s. Only offline members: when they change.
    rq.mode = rq.failedInside and "timer" or "roster"
    if now - rq.started >= RQ_LIMIT then
        local _, joined = rqOffline()
        rqStop(ORANGE .. "queued reset given up|r after " .. (RQ_LIMIT / 60) .. " minutes: "
            .. (rq.mode == "roster" and (joined ~= "" and joined or "a member") .. " still offline in your group"
                or "someone is still inside"))
    elseif not rqAllowed() then
        rqStop("queued reset stopped: you are no longer the group's leader")
    elseif rq.soon or (rq.mode == "timer" and now - rq.lastTry >= RQ_RETRY) then
        rqAttempt()
    elseif rq.mode == "roster" and now - (rq.polled or 0) >= RQ_RETRY then
        rq.polled = now -- in case a group event was missed
        local _, joined = rqOffline()
        if joined ~= rq.offlineSig then
            rq.offlineSig = joined
            rqAttempt()
        end
    end
end)

-- The retries' refusals stay out of the chat (the first attempt's were shown).
if type(ChatFrame_OnEvent) == "function" then
    local origChat = ChatFrame_OnEvent
    ChatFrame_OnEvent = function(ev)
        if ev == "CHAT_MSG_SYSTEM" and rq.state == "queued" and rq.tries > 1 and rqIsFailure(arg1) then return end
        return origChat(ev)
    end
end

-- The menu's "Reset all instances" (stock RESET_INSTANCES, pfUI's RESET_INSTANCES_FIX) opens
-- this confirmation; while a reset is queued it asks to cancel it instead.
if rqPopup and type(rqPopup.OnAccept) == "function" then
    local origAccept = rqPopup.OnAccept
    rqPopup.OnAccept = function(a1, a2)
        if rq.state == "queued" and settingOn("reset_queue") then
            rqStop("queued reset cancelled")
            return
        end
        rqReset(function() origAccept(a1, a2) end)
    end
end

-- /dperf reset [cancel]
function resetSlash(text)
    local _, _, arg = string.find(text, "^reset%s*(%a*)")
    if arg == "cancel" or arg == "stop" then
        if rq.state then rqStop("queued reset cancelled") else msg("no reset queued") end
        return
    end
    if not settingOn("reset_queue") then
        msg("queued resets are off (Features page, \"Queued instance reset\"): one attempt only")
    end
    rqReset()
end

-- =============================================================================
-- PvP toggle in the player's menu (setting pvp_menu, 1.0)
-- =============================================================================
-- An entry of the player's own right-click menu (UnitPopupMenus.SELF: the player
-- frame's; pfUI's goes through ClassicAPI_ToggleUnitMenu, which shows a copy of SELF
-- named CLASSICAPI_UNITMENU): it calls TogglePVP() as /pvp does. Its text follows
-- the PvP *wanted* flag (PLAYER_FLAGS_PVP_DESIRED, 0x200), not UnitIsPVP: the server
-- sets that flag at once, while the PvP state itself can lag or stay off (a
-- sanctuary), and stays on 5 more minutes after PvP is turned off. The wanted flag
-- comes from ClassicAPI's GetPVPDesired() when there is one; else from the message
-- the client prints itself when the flag changes (WoW.exe 0x5EEAFF:
-- PVP_TOGGLE_ON_VERBOSE / PVP_TOGGLE_OFF_VERBOSE, a CHAT_MSG_SYSTEM) and from
-- TogglePVP() calls; before either, UnitIsPVP. "Enable PvP" (not wanted, not
-- flagged), "Disable PvP" (wanted), "PvP: turning off..." (not wanted, still
-- flagged). The text is set each time a menu holding the entry opens, whatever its
-- name. Hidden while the setting is off.

local PVP_ID = "DUCIELPERF_PVP"
local pvpWanted -- the wanted flag as last seen (messages, TogglePVP); nil: not known
local pvpFrame = CreateFrame("Frame", "DucielPerfPvpWatch")
pvpFrame:RegisterEvent("CHAT_MSG_SYSTEM")

local function pvpFlagged() return UnitIsPVP("player") and true or false end

local function pvpDesired()
    if type(GetPVPDesired) == "function" then
        local ok, d = pcall(GetPVPDesired)
        if ok then return (d and d ~= 0) and true or false end
    end
    if pvpWanted ~= nil then return pvpWanted end
    return pvpFlagged()
end

local function pvpText()
    if pvpDesired() then
        return "Disable PvP", "You stay flagged for five more minutes without PvP action, as with /pvp."
    end
    if pvpFlagged() then
        return "PvP: turning off...", "You are unflagged after five minutes without PvP action in friendly "
            .. "territory. Click to stay flagged."
    end
    return "Enable PvP", "Flags you for PvP combat (as /pvp)."
end

pvpFrame:SetScript("OnEvent", function()
    if arg1 == PVP_TOGGLE_ON_VERBOSE then pvpWanted = true
    elseif arg1 == PVP_TOGGLE_OFF_VERBOSE then pvpWanted = false end
end)

if type(TogglePVP) == "function" then
    local origToggle = TogglePVP
    TogglePVP = function()
        pvpWanted = not pvpDesired()
        return origToggle()
    end
end

local function popupAddPvp()
    local menu = UnitPopupMenus["SELF"]
    if not menu then return end
    for _, v in ipairs(menu) do if v == PVP_ID then return end end
    local at
    for i, v in ipairs(menu) do
        if v == "RESET_INSTANCES" or v == "RESET_INSTANCES_FIX" then at = i + 1 end
    end
    if not at then
        for i, v in ipairs(menu) do if v == "CANCEL" then at = i; break end end
    end
    table.insert(menu, at or (table.getn(menu) + 1), PVP_ID)
end

if type(UnitPopupButtons) == "table" and type(UnitPopupMenus) == "table" and UnitPopupMenus["SELF"]
    and type(UnitPopup_ShowMenu) == "function" and type(UnitPopup_OnClick) == "function"
    and type(UnitPopup_HideButtons) == "function" then
    UnitPopupButtons[PVP_ID] = { text = "Enable PvP", dist = 0 }
    popupAddPvp()

    local origShow = UnitPopup_ShowMenu
    UnitPopup_ShowMenu = function(dropdownMenu, which, unit, name, userData)
        -- Any menu: pfUI's is ClassicAPI's copy of SELF (CLASSICAPI_UNITMENU), level 2 is a submenu.
        if which == "SELF" then popupAddPvp() end
        do
            local b = UnitPopupButtons[PVP_ID]
            b.text, b.tooltipText = pvpText()
            local resetText = (rq.state == "queued" and settingOn("reset_queue")) and RQ_CANCEL_TEXT
                or RESET_INSTANCES
            for _, id in ipairs({ "RESET_INSTANCES", "RESET_INSTANCES_FIX" }) do
                if UnitPopupButtons[id] and resetText then UnitPopupButtons[id].text = resetText end
            end
        end
        return origShow(dropdownMenu, which, unit, name, userData)
    end

    local origHide = UnitPopup_HideButtons
    UnitPopup_HideButtons = function()
        origHide()
        if settingOn("pvp_menu") then return end
        local dd = UIDROPDOWNMENU_INIT_MENU and getglobal(UIDROPDOWNMENU_INIT_MENU)
        local menu = dd and dd.which and UnitPopupMenus[dd.which]
        local shown = UnitPopupShown and UnitPopupShown[UIDROPDOWNMENU_MENU_LEVEL or 1]
        if not menu or not shown then return end
        for i, v in ipairs(menu) do
            if v == PVP_ID then shown[i] = 0 end
        end
    end

    local origClick = UnitPopup_OnClick
    UnitPopup_OnClick = function(a1, a2, a3)
        if this and this.value == PVP_ID then
            TogglePVP()
            return
        end
        return origClick(a1, a2, a3)
    end
end

end -- reset queue and PvP entry

-- =============================================================================
-- Main frame
-- =============================================================================

local frame = CreateFrame("Frame", "DucielPerfFrame", UIParent)
frame:SetWidth(WIDTH)
frame:SetHeight(HEIGHT)
frame:SetPoint("CENTER", UIParent, "CENTER", 0, 40)
frame:SetFrameStrata("DIALOG")
frame:SetToplevel(true)
frame:EnableMouse(true)
frame:SetMovable(true)
frame:SetClampedToScreen(true)
frame:RegisterForDrag("LeftButton")
frame:SetScript("OnDragStart", function() this:StartMoving() end)
frame:SetScript("OnDragStop", function() this:StopMovingOrSizing() end)
frame:SetBackdrop({
    bgFile = "Interface\\DialogFrame\\UI-DialogBox-Background",
    edgeFile = "Interface\\DialogFrame\\UI-DialogBox-Border",
    tile = true, tileSize = 32, edgeSize = 32,
    insets = { left = 11, right = 12, top = 12, bottom = 11 },
})
frame:Hide()
tinsert(UISpecialFrames, "DucielPerfFrame") -- Escape closes it

local header = frame:CreateTexture(nil, "ARTWORK")
header:SetTexture("Interface\\DialogFrame\\UI-DialogBox-Header")
header:SetWidth(300)
header:SetHeight(64)
header:SetPoint("TOP", frame, "TOP", 0, 12)
local title = frame:CreateFontString(nil, "OVERLAY", "GameFontNormal")
title:SetPoint("TOP", header, "TOP", 0, -14)
title:SetText("DucielPerf " .. VERSION)

local close = CreateFrame("Button", "DucielPerfFrameClose", frame, "UIPanelCloseButton")
close:SetPoint("TOPRIGHT", frame, "TOPRIGHT", -6, -6)

-- Tooltip helper
local function setTooltip(widget, titleText, body)
    widget:SetScript("OnEnter", function()
        GameTooltip:SetOwner(this, "ANCHOR_RIGHT")
        GameTooltip:SetText(titleText, 1, 1, 1)
        if body and body ~= "" then GameTooltip:AddLine(body, 1, 0.82, 0, 1) end
        GameTooltip:Show()
    end)
    widget:SetScript("OnLeave", function() GameTooltip:Hide() end)
end

local function sectionTitle(parent, text, y)
    local fs = parent:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    fs:SetPoint("TOPLEFT", parent, "TOPLEFT", 4, y)
    fs:SetText(text)
    return fs
end

local function note(parent, text, y, x)
    local fs = parent:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    fs:SetPoint("TOPLEFT", parent, "TOPLEFT", x or 8, y)
    fs:SetWidth(WIDTH - 60)
    fs:SetJustifyH("LEFT")
    fs:SetText(text)
    return fs
end

-- =============================================================================
-- Setting rows, groups and pages (1.0)
-- =============================================================================
-- The simple view shows one checkbox per switch group (Faster loading, Game bug
-- fixes...) and the feature settings; Expert mode (ui_expert) shows every
-- setting, the members of each switch group indented under it. The layout comes
-- from the DLL (settings.cpp, k_groups / k_layout). Rows of both views are made
-- once; a mode change shows, hides and moves them (relayout).

local CONTENT_W = WIDTH - 40 - 28 -- page width minus the scroll bar
local INDENT = 24
-- Settings shown under another one (an option of a feature), indented once more.
local SUB = { solo_markers = 1, raid_icons_walls = 1, hitbox_circle = 1, circle_facing = 1, models_addon_cap = 1,
    info_names = 1, info_pc = 1, ft_mergeheals = 1, gcload_mb = 1, gcdefer_mb = 1, os_wsmin_mb = 1, wr_deep = 1,
    wr_m2 = 1, watchdog_ms = 1 }
local GOLD = "|cffffd100"

local expert = false -- Expert mode as last read (ui_expert)
local rows = {}      -- setting rows of every page, refreshed together
local groupRows = {} -- switch group rows
local presetRefresh  -- damage number styles (Features page), set below
local settingPages = {}

-- The value the window shows: what the next start uses when it differs.
local function shownValue(s)
    local value, saved, available, pending = settingState(s)
    return (pending and saved or value) or 0, available, pending
end

-- A switch group's driven members that can be switched: how many are on, of how many; any
-- waiting for a restart; any applied at once.
local function groupState(g)
    local on, total, pend, anyLive = 0, 0, false, false
    for _, s in ipairs(g.members) do
        if s.driven then
            local v, available, pending = shownValue(s)
            if available then
                total = total + 1
                if v ~= 0 then on = on + 1 end
                if pending then pend = true end
                if s.live then anyLive = true end
            end
        end
    end
    return on, total, pend, anyLive
end

local function groupTag(g)
    local on, total, pend, anyLive = groupState(g)
    if total == 0 then return GRAY .. "unavailable|r" end
    local t
    if on == total then t = GREEN .. "on|r"
    elseif on == 0 then t = GRAY .. "off|r"
    else t = GOLD .. string.format("custom (%d of %d on)", on, total) .. "|r" end
    if pend then t = t .. "  " .. ORANGE .. "restart needed|r"
    elseif not anyLive then t = t .. "  " .. GRAY .. "next start|r" end
    return t
end

-- Switch every driven member on (a number to its default, or 1) or off; members already
-- on stay as they are (os_timer 2 stays 2).
local function setGroup(g, on)
    for _, s in ipairs(g.members) do
        if s.driven then
            local v, available = shownValue(s)
            if available and (v ~= 0) ~= on then
                local want = 0
                if on then
                    local _, _, _, _, _, def = settingState(s)
                    want = (not s.isBool and def and def ~= 0) and def or 1
                end
                DucielPerf_SetSetting(s.key, want)
            end
        end
    end
    hueSweep()
end

local function refreshRows()
    for _, row in ipairs(rows) do
        local value, _, available, pending, live = settingState(row.setting)
        local tag = ""
        if not available then
            tag = GRAY .. "unavailable|r"
        elseif pending then
            tag = ORANGE .. "restart needed|r"
        elseif not live then
            tag = GRAY .. "next start|r"
        end
        row.tag:SetText(tag)
        if row.check then
            -- Show what is saved (what the next start will use) when it differs.
            local _, saved = settingState(row.setting)
            row.check:SetChecked((pending and saved or value) ~= 0)
            if available then row.check:Enable() else row.check:Disable() end
        elseif row.edit and not row.edit.focused then
            local _, saved = settingState(row.setting)
            row.edit:SetText(tostring(pending and saved or value))
        end
    end
    for _, gr in ipairs(groupRows) do
        local on, total = groupState(gr.group)
        gr.tag:SetText(groupTag(gr.group))
        gr.check:SetChecked(on > 0)
        -- Some on: a grey check mark.
        gr.check:SetCheckedTexture(on < total and "Interface\\Buttons\\UI-CheckBox-Check-Disabled"
            or "Interface\\Buttons\\UI-CheckBox-Check")
        if total > 0 then gr.check:Enable() else gr.check:Disable() end
    end
    if presetRefresh then presetRefresh() end
end

local function apply(key, value)
    DucielPerf_SetSetting(key, value)
    if key == "hiddenunitevents" then hueSweep() end
    refreshRows()
end

-- Height of a wrapped text: the client's, or an estimate when it has none yet.
local function textHeight(fs, width)
    local h = fs.GetHeight and fs:GetHeight() or 0
    local est = math.ceil(string.len(fs:GetText() or "") * 5.4 / width) * 12
    if est > h then h = est end
    return h
end

-- A page whose rows scroll: page.items are laid out from the top by relayout.
local function settingsPage(p, name)
    local scroll = CreateFrame("ScrollFrame", name .. "Scroll", p, "UIPanelScrollFrameTemplate")
    scroll:SetPoint("TOPLEFT", p, "TOPLEFT", 0, 0)
    scroll:SetPoint("BOTTOMRIGHT", p, "BOTTOMRIGHT", -26, 0)
    local content = CreateFrame("Frame", name .. "Content", scroll)
    content:SetWidth(CONTENT_W)
    content:SetHeight(1)
    scroll:SetScrollChild(content)
    p.scroll, p.content, p.items = scroll, content, {}
    table.insert(settingPages, p)
    return p
end

-- One item of a page: a frame holding its widgets, its height (number or function) and
-- when it is shown.
local function newItem(p, x, height, visible)
    local holder = CreateFrame("Frame", nil, p.content)
    holder:SetWidth(CONTENT_W - x)
    holder:SetHeight(type(height) == "number" and height or ROW_H)
    table.insert(p.items, { holder = holder, x = x, h = height, visible = visible })
    return holder
end

local function relayout(p)
    local y = 0
    for _, it in ipairs(p.items) do
        if it.visible() then
            local h = type(it.h) == "function" and it.h() or it.h
            it.holder:ClearAllPoints()
            it.holder:SetPoint("TOPLEFT", p.content, "TOPLEFT", it.x, -y)
            it.holder:SetHeight(h)
            it.holder:Show()
            y = y + h
        else
            it.holder:Hide()
        end
    end
    p.content:SetHeight(y > 0 and y or 1)
    if p.scroll.SetVerticalScroll then p.scroll:SetVerticalScroll(0) end
    if p.scroll.UpdateScrollChildRect then p.scroll:UpdateScrollChildRect() end
end

local function always() return true end

local rowCount = 0
-- One setting; its state tag ("restart needed"...) follows its label.
local function settingRow(p, s, x, visible)
    local holder = newItem(p, x, ROW_H, visible)
    rowCount = rowCount + 1
    local after -- the widget the tag goes after
    local row = { setting = s }
    if s.isBool then
        local name = "DucielPerfCheck" .. rowCount
        local cb = CreateFrame("CheckButton", name, holder, "UICheckButtonTemplate")
        cb:SetWidth(24)
        cb:SetHeight(24)
        cb:SetPoint("TOPLEFT", holder, "TOPLEFT", 0, 0)
        getglobal(name .. "Text"):SetText(s.label)
        after = getglobal(name .. "Text")
        cb:SetScript("OnClick", function()
            apply(s.key, this:GetChecked() and 1 or 0)
        end)
        setTooltip(cb, s.label, s.help)
        row.check = cb
        cb.settingKey = s.key -- for tests: find a widget by its setting
        cb.holder = holder
    else
        local label = holder:CreateFontString(nil, "OVERLAY", "GameFontHighlight")
        label:SetPoint("TOPLEFT", holder, "TOPLEFT", 6, -5)
        label:SetText(s.label)
        local name = "DucielPerfEdit" .. rowCount
        local eb = CreateFrame("EditBox", name, holder, "InputBoxTemplate")
        eb:SetWidth(56)
        eb:SetHeight(20)
        eb:SetPoint("LEFT", label, "RIGHT", 12, 0)
        eb:SetAutoFocus(false)
        eb:SetNumeric(true)
        eb:SetMaxLetters(5)
        eb:SetScript("OnEditFocusGained", function() this.focused = true end)
        eb:SetScript("OnEditFocusLost", function() this.focused = false; refreshRows() end)
        eb:SetScript("OnEnterPressed", function()
            local v = tonumber(this:GetText())
            this:ClearFocus()
            if v then apply(s.key, v) end
        end)
        eb:SetScript("OnEscapePressed", function() this:ClearFocus() end)
        setTooltip(eb, s.label, (s.help or "") .. "\nPress Enter to apply.")
        row.edit = eb
        eb.settingKey = s.key
        eb.holder = holder
        after = eb
    end
    local tag = holder:CreateFontString(nil, "OVERLAY", "GameFontNormalSmall")
    tag:SetPoint("LEFT", after, "RIGHT", 6, 0)
    row.tag = tag
    table.insert(rows, row)
end

-- A wrapped grey note at x.
local function noteItem(p, text, x, visible)
    local holder = newItem(p, x, ROW_H, visible)
    local fs = holder:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    fs:SetPoint("TOPLEFT", holder, "TOPLEFT", 4, -2)
    fs:SetWidth(CONTENT_W - x - 12)
    fs:SetJustifyH("LEFT")
    fs:SetText(text)
    p.items[table.getn(p.items)].h = function() return textHeight(fs, CONTENT_W - x - 12) + 8 end
    return fs
end

local function headerItem(p, text, visible)
    local holder = newItem(p, 0, 24, visible)
    local fs = holder:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    fs:SetPoint("TOPLEFT", holder, "TOPLEFT", 4, -6)
    fs:SetText(text)
end

-- A switch group: its checkbox, state, and what it does in small print.
local function groupRow(p, g, visible)
    local holder = newItem(p, 0, ROW_H, visible)
    local name = "DucielPerfGroup_" .. g.id
    local cb = CreateFrame("CheckButton", name, holder, "UICheckButtonTemplate")
    cb:SetWidth(24)
    cb:SetHeight(24)
    cb:SetPoint("TOPLEFT", holder, "TOPLEFT", 0, 0)
    local text = getglobal(name .. "Text")
    if text.SetFontObject and GameFontNormal then text:SetFontObject(GameFontNormal) end
    text:SetText(g.label)
    local tag = holder:CreateFontString(nil, "OVERLAY", "GameFontNormalSmall")
    tag:SetPoint("LEFT", text, "RIGHT", 8, 0)
    local desc = holder:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    desc:SetPoint("TOPLEFT", holder, "TOPLEFT", 28, -24)
    desc:SetWidth(CONTENT_W - 40)
    desc:SetJustifyH("LEFT")
    desc:SetTextColor(0.75, 0.75, 0.75)
    desc:SetText(g.help)
    p.items[table.getn(p.items)].h = function() return 24 + textHeight(desc, CONTENT_W - 40) + 8 end
    cb:SetScript("OnClick", function()
        local on, total = groupState(g)
        if total > 0 then setGroup(g, on < total) end -- all on: off; otherwise all on
        refreshRows()
    end)
    cb:SetScript("OnEnter", function()
        GameTooltip:SetOwner(this, "ANCHOR_RIGHT")
        GameTooltip:SetText(g.label, 1, 1, 1)
        GameTooltip:AddLine(g.help, 1, 0.82, 0, 1)
        for _, s in ipairs(g.members) do
            if s.driven then
                local v, available = shownValue(s)
                GameTooltip:AddLine("  " .. s.label .. ": " .. (not available and "unavailable"
                    or (v ~= 0 and "on" or "off")), 0.8, 0.8, 0.8)
            end
        end
        GameTooltip:AddLine("Expert mode shows each one.", 0.5, 0.5, 0.5)
        GameTooltip:Show()
    end)
    cb:SetScript("OnLeave", function() GameTooltip:Hide() end)
    cb.groupId = g.id -- for tests
    table.insert(groupRows, { group = g, check = cb, tag = tag })
end

-- Damage number styles: each sets the four ft_* values; "custom" when none matches.
local FT_PRESETS = {
    { name = "Game", tip = "The game's damage numbers.",
      v = { { "ft_life_ms", 0 }, { "ft_cap", 0 }, { "ft_merge", 0 }, { "ft_projcache", 0 } } },
    { name = "Lighter", tip = "Numbers float for 1 s instead of 1.5 s, are placed faster, and DoT ticks stop "
        .. "showing while 150 numbers are on screen.",
      v = { { "ft_life_ms", 1000 }, { "ft_cap", 150 }, { "ft_merge", 0 }, { "ft_projcache", 1 } } },
    { name = "Minimal", tip = "Numbers float for 0.7 s, DoT ticks stop showing while 60 are on screen, and more "
        .. "than 8 hits of one spell within 0.1 s become one number with the total.",
      v = { { "ft_life_ms", 700 }, { "ft_cap", 60 }, { "ft_merge", 8 }, { "ft_projcache", 1 } } },
}
local function presetItem(p, visible)
    if not ByKey.ft_life_ms then return end
    local holder = newItem(p, INDENT, ROW_H + 2, visible)
    local label = holder:CreateFontString(nil, "OVERLAY", "GameFontHighlight")
    label:SetPoint("TOPLEFT", holder, "TOPLEFT", 6, -5)
    label:SetText("Style")
    local buttons = {}
    for i, preset in ipairs(FT_PRESETS) do
        local pr = preset
        local b = CreateFrame("Button", "DucielPerfFtPreset" .. i, holder, "UIPanelButtonTemplate")
        b:SetWidth(76)
        b:SetHeight(20)
        b:SetPoint("TOPLEFT", holder, "TOPLEFT", 50 + (i - 1) * 80, -1)
        b:SetText(pr.name)
        b:SetScript("OnClick", function()
            for _, kv in ipairs(pr.v) do
                if ByKey[kv[1]] then DucielPerf_SetSetting(kv[1], kv[2]) end
            end
            refreshRows()
        end)
        setTooltip(b, pr.name, pr.tip)
        buttons[i] = b
    end
    local state = holder:CreateFontString(nil, "OVERLAY", "GameFontNormalSmall")
    state:SetPoint("LEFT", buttons[table.getn(buttons)], "RIGHT", 10, 0)
    presetRefresh = function()
        local match, usable = nil, true
        for i, pr in ipairs(FT_PRESETS) do
            local all = true
            for _, kv in ipairs(pr.v) do
                local s = ByKey[kv[1]]
                if s then
                    local v, available = shownValue(s)
                    if not available then usable = false end
                    if v ~= kv[2] then all = false end
                end
            end
            if all and not match then match = i end
        end
        for i, b in ipairs(buttons) do
            if i == match then b:LockHighlight() else b:UnlockHighlight() end
            if usable then b:Enable() else b:Disable() end
        end
        if not usable then state:SetText(GRAY .. "unavailable|r")
        elseif match then state:SetText(GREEN .. FT_PRESETS[match].name .. "|r")
        else state:SetText(GOLD .. "custom|r" .. (expert and "" or GRAY .. " (Expert mode shows each value)|r")) end
    end
end

-- Every group of a page, in the DLL's order.
local function fillPage(p, pageId)
    for _, g in ipairs(Groups) do
        if g.page == pageId then
            local grp = g
            local function groupVisible() return not grp.expertOnly or expert end
            local function memberX(s) return (SUB[s.key] and INDENT or 0) end
            if grp.kind == "switch" then
                groupRow(p, grp, groupVisible)
                for _, s in ipairs(grp.members) do
                    local st = s
                    if st.tier ~= "hidden" then
                        settingRow(p, st, INDENT + memberX(st), function() return expert and groupVisible() end)
                    end
                end
            else
                local function memberVisible(s)
                    return groupVisible() and (s.tier == "basic" or (s.tier == "expert" and expert))
                end
                headerItem(p, grp.label, function()
                    if not groupVisible() then return false end
                    for _, s in ipairs(grp.members) do
                        if memberVisible(s) then return true end
                    end
                    return grp.id == "combattext" and ByKey.ft_life_ms ~= nil
                end)
                if grp.help and grp.help ~= "" then noteItem(p, grp.help, 4, groupVisible) end
                if grp.id == "combattext" then presetItem(p, groupVisible) end
                for _, s in ipairs(grp.members) do
                    local st = s
                    if st.tier ~= "hidden" then
                        settingRow(p, st, memberX(st), function() return memberVisible(st) end)
                    end
                end
            end
        end
    end
end

-- =============================================================================
-- Pages and tabs
-- =============================================================================

local pages, tabs = {}, {}
local current

local function newPage()
    local p = CreateFrame("Frame", nil, frame)
    p:SetPoint("TOPLEFT", frame, "TOPLEFT", 20, -72)
    p:SetPoint("BOTTOMRIGHT", frame, "BOTTOMRIGHT", -20, 44)
    p:Hide()
    table.insert(pages, p)
    return p
end

local function showPage(i)
    if pages[i].expertOnly == true and not expert then i = 1 end
    current = i
    for j, p in ipairs(pages) do
        if j == i then p:Show() else p:Hide() end
        if j == i then tabs[j]:LockHighlight() else tabs[j]:UnlockHighlight() end
    end
    if pages[i].onShow then pages[i].onShow() end
end

local function addTab(text, page)
    local i = table.getn(tabs) + 1
    local b = CreateFrame("Button", "DucielPerfTab" .. i, frame, "UIPanelButtonTemplate")
    b:SetWidth(88)
    b:SetHeight(22)
    b:SetPoint("TOPLEFT", frame, "TOPLEFT", 20 + (i - 1) * 92, -36)
    b:SetText(text)
    b:SetScript("OnClick", function() showPage(i) end)
    tabs[i] = b
    return i
end

-- --- Performance ----------------------------------------------------------------
local perfPage = settingsPage(newPage(), "DucielPerfPerf")
noteItem(perfPage, "Each checkbox switches a group of settings; point at it to see which. " .. GOLD .. "Expert mode|r "
    .. "(at the bottom) shows every setting one by one.", 0, function() return not expert end)
fillPage(perfPage, "perf")
noteItem(perfPage, "Changes apply at once unless marked " .. GRAY .. "next start|r. Settings are saved in "
    .. "ducielperf.cfg in the WoW folder and shared by every character.", 0, always)
addTab("Performance", perfPage)

-- --- Features -------------------------------------------------------------------
local featPage = settingsPage(newPage(), "DucielPerfFeat")
fillPage(featPage, "features")
addTab("Features", featPage)

-- --- World: markers, interact and loot ------------------------------------------
local worldPage = newPage()
local markerRows = {}
local bindingLines = {}
do
    local y = 0
    -- World markers
    sectionTitle(worldPage, "World markers", y)
    y = y - 20
    if WorldMarkers and GetWorldMarker then
        local names = { "Blue Square", "Green Triangle", "Purple Diamond", "Red Cross", "Yellow Star" }
        local icons = { 6, 4, 3, 7, 1 } -- raid target icon index of each marker
        for i = 1, 5 do
            local idx = i
            local icon = worldPage:CreateTexture(nil, "ARTWORK")
            icon:SetTexture("Interface\\TargetingFrame\\UI-RaidTargetingIcons")
            local n = icons[i] - 1
            local col, rowi = math.mod(n, 4), math.floor(n / 4)
            icon:SetTexCoord(col * 0.25, (col + 1) * 0.25, rowi * 0.25, (rowi + 1) * 0.25)
            icon:SetWidth(16)
            icon:SetHeight(16)
            icon:SetPoint("TOPLEFT", worldPage, "TOPLEFT", 10, y - 2)
            local label = worldPage:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
            label:SetPoint("LEFT", icon, "RIGHT", 6, 0)
            label:SetWidth(150)
            label:SetJustifyH("LEFT")
            local function button(text, x, onClick, tip)
                local b = CreateFrame("Button", nil, worldPage, "UIPanelButtonTemplate")
                b:SetWidth(62)
                b:SetHeight(18)
                b:SetPoint("TOPLEFT", worldPage, "TOPLEFT", x, y)
                b:SetText(text)
                b:SetScript("OnClick", onClick)
                setTooltip(b, text, tip)
                return b
            end
            button("On me", 200, function() WorldMarkers.UI_WorldMarker(idx, "player") end,
                "Place " .. names[i] .. " under you.")
            button("Target", 264, function() WorldMarkers.UI_WorldMarker(idx, "target") end,
                "Place " .. names[i] .. " under your target.")
            button("Clear", 328, function() WorldMarkers.UI_ClearWorldMarker(idx) end, "Remove " .. names[i] .. ".")
            markerRows[i] = { label = label, name = names[i] }
            y = y - 20
        end
        local clearAll = CreateFrame("Button", nil, worldPage, "UIPanelButtonTemplate")
        clearAll:SetWidth(90)
        clearAll:SetHeight(20)
        clearAll:SetPoint("TOPLEFT", worldPage, "TOPLEFT", 10, y - 4)
        clearAll:SetText("Clear all")
        clearAll:SetScript("OnClick", function() WorldMarkers.UI_ClearWorldMarker() end)
        note(worldPage, "At the cursor: /wm 1-5 or key bindings. Needs raid leader or assist.", y - 9, 110)
        y = y - 30
    else
        note(worldPage, GRAY .. "World markers are off (enable on the Features tab, then restart the game).|r", y)
        y = y - 20
    end

    -- Interact
    y = y - 4
    sectionTitle(worldPage, "Interact and loot", y)
    y = y - 20
    if InteractNearest then
        local binds = { { "Interact", "Interact with the nearest NPC/object" },
            { "Interact (auto-loot)", "Same, with auto-loot" },
            { "Loot Corpse", "Loot the nearest corpse" },
            { "Loot All Corpses", "Loot every corpse nearby" } }
        for _, b in ipairs(binds) do
            local fs = worldPage:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
            fs:SetPoint("TOPLEFT", worldPage, "TOPLEFT", 10, y)
            fs:SetWidth(280)
            fs:SetJustifyH("LEFT")
            table.insert(bindingLines, { fs = fs, binding = b[1], text = b[2] })
            y = y - 14
        end
        local loot = CreateFrame("Button", nil, worldPage, "UIPanelButtonTemplate")
        loot:SetWidth(120)
        loot:SetHeight(20)
        loot:SetPoint("TOPRIGHT", worldPage, "TOPRIGHT", -4, y + 52)
        loot:SetText("Loot all corpses")
        loot:SetScript("OnClick", function() LootAllCorpses() end)
    else
        note(worldPage, GRAY .. "Interact is off (enable on the Features tab, then restart the game).|r", y)
        y = y - 14
    end
    local keys = CreateFrame("Button", nil, worldPage, "UIPanelButtonTemplate")
    keys:SetWidth(120)
    keys:SetHeight(20)
    keys:SetPoint("TOPRIGHT", worldPage, "TOPRIGHT", -4, y + 28)
    keys:SetText("Key bindings")
    keys:SetScript("OnClick", function()
        if not KeyBindingFrame then
            if KeyBindingFrame_LoadUI then KeyBindingFrame_LoadUI() else LoadAddOn("Blizzard_BindingUI") end
        end
        if KeyBindingFrame then
            frame:Hide()
            ShowUIPanel(KeyBindingFrame)
        end
    end)
    setTooltip(keys, "Key bindings", "Bindings are under \"World Markers\" and \"Interact\".")

    worldPage.onShow = function()
        for i, r in ipairs(markerRows) do
            local x = GetWorldMarker(i)
            r.label:SetText(r.name .. ": " .. (x and (GREEN .. "placed|r") or (GRAY .. "-|r")))
        end
        for _, l in ipairs(bindingLines) do
            local key = GetBindingKey(l.binding)
            l.fs:SetText(l.text .. ": " .. (key and (GREEN .. key .. "|r") or (GRAY .. "not bound|r")))
        end
    end
end
addTab("World", worldPage)

-- --- Status ---------------------------------------------------------------------
local statusPage = newPage()
local statusText
do
    sectionTitle(statusPage, "Status (updated every second)", 0)
    statusText = statusPage:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    statusText:SetPoint("TOPLEFT", statusPage, "TOPLEFT", 8, -22)
    statusText:SetWidth(WIDTH - 60)
    statusText:SetJustifyH("LEFT")
end
local statusTab = addTab("Status", statusPage)

-- --- Diagnostics (Expert mode) ---------------------------------------------------
local diagPage = settingsPage(newPage(), "DucielPerfDiag")
diagPage.expertOnly = true
fillPage(diagPage, "diag")
noteItem(diagPage, "Freeze reports go to Logs\\ducielperf_freezes.log.", 0, always)
local diagTab = addTab("Diagnostics", diagPage)

-- Expert mode on or off: rows and the Diagnostics tab shown or hidden.
local function relayoutAll()
    expert = getSetting("ui_expert") == 1
    for _, p in ipairs(settingPages) do relayout(p) end
    if expert then tabs[diagTab]:Show() else tabs[diagTab]:Hide() end
    if current and pages[current].expertOnly == true and not expert then showPage(1) end
    refreshRows()
end

local gcT, lqT, rcT, mcT, mlT, stT, lgT = {}, {}, {}, {}, {}, {}, {}
local ecT = {} -- 1.0: unit / bag event coalescing
local function fmtMs(v) return string.format("%.1f ms", v or 0) end
local function onOff(v) return (v and v ~= 0) and (GREEN .. "on|r") or (GRAY .. "off|r") end

local function updateStatus()
    -- 1.0: the simple view shows the lines marked basic; Expert mode shows them all.
    local lines = {}
    local function add(s, basic) if basic or expert then table.insert(lines, s) end end
    add("ducielperf " .. VERSION, true)
    local kb = gcinfo()
    add(string.format("Lua memory: %.1f MB", (kb or 0) / 1024), true)
    if DucielPerf_GetGCStats then
        DucielPerf_GetGCStats(gcT)
        add(string.format("Garbage collections: %d, %s total, last %s, worst %s",
            gcT.cycles or 0, fmtMs(gcT.totalMs), fmtMs(gcT.lastMs), fmtMs(gcT.maxMs)), true)
        add(string.format("Combat GC postponing: %s%s, %d collections postponed in %d fights, cap reached %d times",
            onOff(gcT.deferOn), gcT.deferring == 1 and (" " .. ORANGE .. "(postponing now)|r") or "",
            gcT.deferred or 0, gcT.deferredFights or 0, gcT.deferCapHits or 0), true)
    end
    if DucielPerf_Watchdog then
        local on, thr, reports = DucielPerf_Watchdog()
        add(string.format("Freezes reported: %d this session (watchdog %s)", reports or 0, on and "on" or "off"),
            not expert)
    end
    if not expert then
        add(" ", true)
        for _, g in ipairs(Groups) do
            if g.kind == "switch" and not g.expertOnly then add(g.label .. ": " .. groupTag(g), true) end
        end
        add(" ", true)
        add(GRAY .. "Expert mode shows every counter.|r", true)
    end
    if DucielPerf_GetFrameLevelStats then
        local calls, fallbacks, moved, total, worst, frames = DucielPerf_GetFrameLevelStats()
        add(string.format("Frame raising: %d raises, worst %s, %d frames moved, %d fallbacks, %d frames in the UI",
            calls, fmtMs(worst), moved, fallbacks, frames))
    end
    if DucielPerf_GetLayoutQueueStats then
        DucielPerf_GetLayoutQueueStats(lqT)
        if lqT.installed == 1 then
            local fast = lqT.none + lqT.one + lqT.walk
            add(string.format("Layout queue: %s, %d calls, %d fast, %d fallbacks%s", onOff(lqT.on), lqT.calls,
                fast, lqT.fallback, lqT.verify == 1 and string.format(", verify: %d checked, %d mismatches",
                lqT.verified, lqT.mismatches) or ""))
        else
            add("Layout queue: " .. GRAY .. "not installed|r")
        end
    end
    if DucielPerf_GetMethodCacheStats then
        DucielPerf_GetMethodCacheStats(mlT)
        if mlT.installed == 1 then
            local hits = mlT.hits + mlT.nilHits
            local total = hits + mlT.misses
            add(string.format("Frame method lookups: %s, %d cached (%d%%), %d searched, %d stored, %d not stored "
                .. "(%d table not built, %d other DLL)%s", onOff(mlT.on),
                hits, total > 0 and math.floor(hits * 100 / total) or 0, mlT.misses, mlT.stored, mlT.notStored,
                mlT.nsUnbuilt or 0, (mlT.nsNotWalked or 0) + (mlT.nsOtherValue or 0),
                mlT.check == 1 and string.format(", check: %d checked, %d mismatches", mlT.checked,
                mlT.mismatches) or ""))
        else
            add("Frame method lookups: " .. GRAY .. "not installed|r")
        end
    end
    if DucielPerf_GetLuaGcStats then
        DucielPerf_GetLuaGcStats(lgT)
        if lgT.weakfixInstalled == 1 then
            add(string.format("Weak-table leak fix: %s, %d objects swept, %d once-weak tables freed (kept forever "
                .. "without the fix)", onOff(lgT.weakfixOn), lgT.freed or 0, lgT.zombies or 0))
        else
            add("Weak-table leak fix: " .. GRAY .. "not installed|r")
        end
        if lgT.allocidxInstalled == 1 then
            add(string.format("Fast Lua memory frees: %s, %d frees, %d resizes (%d in place), %d chunks indexed%s",
                onOff(lgT.allocidxOn), lgT.frees or 0, lgT.resizes or 0, lgT.inPlace or 0, lgT.chunks or 0,
                lgT.allocCheck == 1 and string.format(", check: %d checked, %d mismatches, the game's scan probed "
                .. "%d chunks per call", lgT.checked, lgT.mismatches, lgT.checked > 0 and
                math.floor(lgT.probes / lgT.checked) or 0) or ""))
        else
            add("Fast Lua memory frees: " .. GRAY .. "not installed|r")
        end
    end
    if DucielPerf_GetStringStats then
        DucielPerf_GetStringStats(stT)
        add(string.format("Lua strings: %d plain-text gsub, %d plain-text gfind steps, %d searches skipped (no match "
            .. "possible)", stT.plainGsub or 0, stT.plainGfind or 0, stT.rejected or 0))
    end
    do
        local frames, events, found = hueCounts()
        add(string.format("Hidden unit frames: %s, %d of %d known frames muted (%d events)", onOff(hueOn and 1),
            frames, found, events))
    end
    if DucielPerf_GetRosterCoalesceStats then
        DucielPerf_GetRosterCoalesceStats(rcT)
        add(string.format("Group updates merged: %s, %d repeats dropped, %d sent at frame end", onOff(rcT.on),
            rcT.dropped or 0, rcT.trailing or 0))
    end
    if DucielPerf_GetEventCoalesceStats then
        DucielPerf_GetEventCoalesceStats(ecT)
        local parts = {}
        for _, c in ipairs({"aura", "health", "power", "bags"}) do
            table.insert(parts, string.format("%s %s %d/%d", c, onOff(ecT[c]), ecT[c .. "Dropped"] or 0,
                ecT[c .. "Trailing"] or 0))
        end
        add("Unit / bag events merged (repeats dropped / sent at frame end): " .. table.concat(parts, ", "))
    end
    if DucielPerf_GetMapChunkStats then
        DucielPerf_GetMapChunkStats(mcT)
        add(string.format("City buildings sorted once: %s, %d placements merged into %d", onOff(mcT.wmosort),
            mcT.wmoRecorded or 0, mcT.wmoReplayed or 0))
        add(string.format("Far map chunks: %s, %d updated, %d skipped, %d caught up", onOff(mcT.chunkthrottle),
            mcT.chunksUpdated or 0, mcT.chunksSkipped or 0, mcT.chunksCaughtUp or 0))
        -- 0.9.65: chunkcull, per frame since start
        local p = mcT.cullPasses or 0
        if p > 0 then
            add(string.format("Map chunks in view only: %s, per frame %.0f visited, %.0f in view, %.0f lifetime, "
                .. "%.0f skipped; tiles %.1f walked, %.1f swept, %.1f skipped; object moves %.0f, %.0f repeats "
                .. "dropped; edge band %.0f yd, %.0f chunks, %.1f objects%s",
                onOff(mcT.chunkcull), mcT.cullVisited / p, mcT.cullInView / p, mcT.cullLifetime / p,
                mcT.cullSkipped / p, mcT.areasWalked / p, mcT.areasSwept / p, mcT.areasSkipped / p,
                mcT.wmoMoved / p, mcT.wmoStamped / p, mcT.band or 0, (mcT.bandChunks or 0) / p,
                (mcT.bandMoves or 0) / p,
                (mcT.gridBroken == 1 and " (tile grid not usable)") or (mcT.gridReady == 1 and "" or " (learning tiles)")))
        else
            add(string.format("Map chunks in view only: %s", onOff(mcT.chunkcull)))
        end
        if (mcT.verifyPasses or 0) > 0 then
            add(string.format("  check: %d frames, %d objects missing a slot (of %d checked, largest radius %.0f), "
                .. "%d chunks cut by depth that the game would draw, %d view box mismatches, %.0f chunks per frame "
                .. "culled inside the old view box", mcT.verifyPasses, mcT.wmoMissed or 0, mcT.wmoChecked or 0,
                mcT.missedMaxR or 0, mcT.chunkMissed or 0, mcT.cornerMismatch or 0,
                (mcT.culledInBox or 0) / mcT.verifyPasses))
            if (mcT.dryPasses or 0) > 0 then
                add(string.format("  3D check (dry run, %d frames): %d chunks and %d objects drawn that the 3D cull "
                    .. "would skip (of %d chunks and %d objects drawn); %.0f chunks per frame it would skip",
                    mcT.dryPasses, mcT.chunk3dMissed or 0, mcT.obj3dMissed or 0, mcT.drawChunks or 0,
                    mcT.drawObjects or 0, (mcT.cull3d or 0) / math.max(1, mcT.cullPasses or 1)))
                add(string.format("  3D check, game's frustum: %d of %d chunks the cull would skip are inside it; "
                    .. "sample of chunks it keeps: %d of %d inside", mcT.frustumMissed or 0, mcT.frustumChecked or 0,
                    mcT.keptInside or 0, mcT.keptChecked or 0))
            elseif mcT.drawCheck == 0 then
                add("  3D check: draw check not installed (see the log)")
            end
        end
    end
    if DucielPerf_GetM2AnimStats then
        local t = DucielPerf_GetM2AnimStats()
        add(string.format("Model animation LOD: %s, %d animated, %d far skipped, %d off-screen skipped, %d protected, "
            .. "%d fallbacks", onOff(t.on), t.animated or 0, t.skippedLod or 0, t.skippedOffscreen or 0,
            t.protected or 0, t.fallback or 0))
    end
    if DP_GetModelStats then
        local m = DP_GetModelStats()
        add(string.format("World models: %d (%d drawn, %d ground shapes); update %.1f ms, worst %.1f ms, %d slow; "
            .. "%d created, %d culled by the game, %d waiting frames", m.models, m.drawn, m.groundShapes,
            m.lastUpdateMs, m.maxUpdateMs, m.slowUpdates, m.created, m.culled, m.deferred))
    end
    if DucielPerf_GetNestedAddons then
        local n = DucielPerf_GetNestedAddons()
        if n.active == 1 then
            add(string.format("Nested addon folders: %s, %d packs added (%d folders read in %.1f ms)", onOff(n.on),
                n.registered or 0, n.listings or 0, n.ms or 0))
        else
            add("Nested addon folders: " .. onOff(n.on) .. (n.on == 1 and " (packs are added at the next login)" or ""))
        end
    end
    if DucielPerf_GetAddonCase then
        local c = DucielPerf_GetAddonCase()
        local fixed = {}
        for i = 1, table.getn(c.list) do
            if c.list[i].corrected == 1 then
                table.insert(fixed, c.list[i].folder .. " -> " .. c.list[i].name)
            end
        end
        if c.active == 1 then
            add("Addon folders with the wrong case: " .. onOff(c.on) .. ", "
                .. (table.getn(fixed) > 0 and table.concat(fixed, ", ") or "none"), table.getn(fixed) > 0)
        else
            add("Addon folders with the wrong case: " .. onOff(c.on)
                .. (c.on == 1 and " (names are checked at the next login)" or ""))
        end
    end
    if DucielPerf_GetStringBufferStats then
        local results, large, largeBytes, live = DucielPerf_GetStringBufferStats()
        add(string.format("Garbage-free strings: %d built, %d large (%.1f MB)", results, large, largeBytes / 1048576))
    end
    if DucielPerf_Watchdog then
        local on, thr, reports = DucielPerf_Watchdog()
        add(string.format("Freeze watchdog: %s, threshold %d ms, %d reports this session", onOff(on), thr or 0,
            reports or 0))
    end
    if DucielPerf_FrameStats then
        add("Frame counters: " .. onOff(DucielPerf_FrameStats()))
    end
    if DucielPerf_AllocTracking then
        add("Allocation tracking: " .. onOff(DucielPerf_AllocTracking()))
    end
    statusText:SetText(table.concat(lines, "\n"))
end
statusPage.onShow = updateStatus

-- --- Bottom bar -----------------------------------------------------------------
local minimapCheck = CreateFrame("CheckButton", "DucielPerfMinimapCheck", frame, "UICheckButtonTemplate")
minimapCheck:SetWidth(24)
minimapCheck:SetHeight(24)
minimapCheck:SetPoint("BOTTOMLEFT", frame, "BOTTOMLEFT", 18, 14)
DucielPerfMinimapCheckText:SetText("Minimap button")

local reloadButton = CreateFrame("Button", nil, frame, "UIPanelButtonTemplate")
reloadButton:SetWidth(110)
reloadButton:SetHeight(22)
reloadButton:SetPoint("BOTTOMRIGHT", frame, "BOTTOMRIGHT", -18, 16)
reloadButton:SetText("Reload UI")
reloadButton:SetScript("OnClick", function() ReloadUI() end)
setTooltip(reloadButton, "Reload UI", "Settings marked \"next start\" need the game to be restarted, not just a "
    .. "UI reload.")

-- 1.0: Expert mode (ui_expert): every setting one by one, the Diagnostics tab, every status counter.
local expertCheck = CreateFrame("CheckButton", "DucielPerfExpertCheck", frame, "UICheckButtonTemplate")
expertCheck:SetWidth(24)
expertCheck:SetHeight(24)
expertCheck:SetPoint("BOTTOMLEFT", frame, "BOTTOMLEFT", 160, 14)
DucielPerfExpertCheckText:SetText("Expert mode")
setTooltip(expertCheck, "Expert mode", "Shows every setting one by one (each group's settings under its "
    .. "checkbox), the experimental ones, the Diagnostics tab and every counter on the Status tab.")
local function setExpert(on)
    DucielPerf_SetSetting("ui_expert", on and 1 or 0)
    relayoutAll()
    expertCheck:SetChecked(expert)
    if pages[current] == statusPage then updateStatus() end
end
expertCheck:SetScript("OnClick", function() setExpert(this:GetChecked() ~= nil) end)

-- Refresh while shown: settings can also be changed by other addons (PerfLog).
local elapsed = 0
frame:SetScript("OnUpdate", function()
    elapsed = elapsed + arg1
    if elapsed < 1 then return end
    elapsed = 0
    if pages[current] == statusPage then updateStatus() end
    if pages[current] == worldPage then worldPage.onShow() end
    if pages[current] and type(pages[current].items) == "table" then refreshRows() end
end)
frame:SetScript("OnShow", function()
    relayoutAll()
    minimapCheck:SetChecked(getSetting("minimap") ~= 0)
    expertCheck:SetChecked(expert)
    showPage(current or 1)
end)
relayoutAll()

-- =============================================================================
-- Minimap button
-- =============================================================================

local mm = CreateFrame("Button", "DucielPerfMinimapButton", Minimap)
mm:SetWidth(31)
mm:SetHeight(31)
mm:SetFrameStrata("MEDIUM")
mm:SetFrameLevel(8)
mm:SetHighlightTexture("Interface\\Minimap\\UI-Minimap-ZoomButton-Highlight")
mm:RegisterForClicks("LeftButtonUp", "RightButtonUp")
mm:RegisterForDrag("LeftButton")
local mmIcon = mm:CreateTexture(nil, "BACKGROUND")
mmIcon:SetTexture("Interface\\Icons\\INV_Misc_Gear_01")
mmIcon:SetWidth(20)
mmIcon:SetHeight(20)
mmIcon:SetTexCoord(0.06, 0.94, 0.06, 0.94)
mmIcon:SetPoint("TOPLEFT", mm, "TOPLEFT", 6, -5)
local mmBorder = mm:CreateTexture(nil, "OVERLAY")
mmBorder:SetTexture("Interface\\Minimap\\MiniMap-TrackingBorder")
mmBorder:SetWidth(53)
mmBorder:SetHeight(53)
mmBorder:SetPoint("TOPLEFT", mm, "TOPLEFT", 0, 0)

local function placeMinimapButton(angle)
    local r = 80
    local a = math.rad(angle or 225)
    mm:ClearAllPoints()
    mm:SetPoint("CENTER", Minimap, "CENTER", r * math.cos(a), r * math.sin(a))
end

local function toggleFrame(page)
    if frame:IsShown() and (not page or page == current) then
        frame:Hide()
    else
        if page then current = page end
        frame:Show()
        if page then showPage(page) end
    end
end

mm:SetScript("OnClick", function()
    if arg1 == "RightButton" then toggleFrame(statusTab) else toggleFrame() end
end)
mm:SetScript("OnDragStart", function() this.dragging = true end)
mm:SetScript("OnDragStop", function()
    this.dragging = false
    if this.angle then DucielPerf_SetSetting("minimap_angle", math.floor(this.angle)) end
end)
mm:SetScript("OnUpdate", function()
    if not this.dragging then return end
    local mx, my = Minimap:GetCenter()
    local scale = Minimap:GetEffectiveScale()
    local px, py = GetCursorPosition()
    local angle = math.deg(math.atan2(py / scale - my, px / scale - mx))
    if angle < 0 then angle = angle + 360 end
    this.angle = angle
    placeMinimapButton(angle)
end)
setTooltip(mm, "DucielPerf " .. VERSION, "Left-click: settings\nRight-click: status\nDrag: move this button")

local function updateMinimapButton()
    if getSetting("minimap") ~= 0 then mm:Show() else mm:Hide() end
    placeMinimapButton(getSetting("minimap_angle"))
end

minimapCheck:SetScript("OnClick", function()
    DucielPerf_SetSetting("minimap", this:GetChecked() and 1 or 0)
    updateMinimapButton()
end)
setTooltip(minimapCheck, "Minimap button", "Without it, open this window with /ducielperf.")

updateMinimapButton()

-- =============================================================================
-- Slash commands
-- =============================================================================

-- 0.9.20: the full /dperf ft and /dperf wr reports go to Logs\ducielperf_reports.log
-- (DucielPerf_WriteReport, written by the DLL at once), with a header line: time,
-- command, duration, character, zone / subzone, position, fps. The chat gets one
-- summary line. report_chat 1, or "chat" after the command, prints it all in the chat.
local function reportHeader(cmd, secs, fps)
    local when = (date and date("%Y-%m-%d %H:%M:%S")) or "?"
    local zone = (GetRealZoneText and GetRealZoneText()) or ""
    local sub = (GetSubZoneText and GetSubZoneText()) or ""
    if sub ~= "" and sub ~= zone then zone = zone .. " / " .. sub end
    local pos = "position ?"
    if DucielPerf_ReportInfo then
        local x, y, z = DucielPerf_ReportInfo()
        if x then pos = string.format("x %.1f y %.1f z %.1f", x, y, z) end
    end
    return string.format("=== %s  /dperf %s %d  %d s  %s  %s  %s  %.1f fps", when, cmd, secs, secs,
        (UnitName and UnitName("player")) or "?", zone, pos, fps)
end
local function emitReport(cmd, secs, fps, lines, summary, chat)
    if not chat and getSetting("report_chat") ~= 1 and DucielPerf_WriteReport then
        local text = reportHeader(cmd, secs, fps) .. "\n" .. table.concat(lines, "\n") .. "\n"
        local ok, err = DucielPerf_WriteReport(text)
        if ok then
            msg(summary .. "; full report written to Logs\ducielperf_reports.log")
            return
        end
        msg(cmd .. ": " .. (err or "cannot write the report file") .. ", printed here instead")
    end
    for i = 1, table.getn(lines) do msg(lines[i]) end
end

-- /dperf ft [seconds]: floating combat text counters over the next 1-30 s (needs the
-- frame counters on). Inclusive: ftPass contains ftUpdate (which contains
-- ftRebuild) and ftRender; ftLive is a gauge (numbers alive per frame).
local FT_KEYS = { "worldRender", "ftPass", "ftUpdate", "ftLookup", "ftScale", "ftAlpha", "ftProject", "ftPlace",
    "ftMove", "ftRender", "ftSpawn", "ftRebuild" }
local ftFrame, ftT0, ftT1, ftLast, ftLeft, ftMax, ftMaxUnits, ftSecs, ftChat
local ftW = {} -- the frame with the slowest worldRender in the window
local function ftPrint()
    DucielPerf_GetFrameStats(nil, nil, ftT1)
    local frames = (ftT1.frames or 0) - (ftT0.frames or 0)
    if frames <= 0 then msg("ft: no frame counted"); return end
    local span = (ftT1.frameMs or 0) - (ftT0.frameMs or 0)
    if span <= 0 then span = 1000 end
    local live = (ftT1.ftLiveCalls or 0) - (ftT0.ftLiveCalls or 0)
    local lines = {}
    table.insert(lines, string.format("ft: %d frames in %.0f ms; ftLive avg %.0f max %d (units in list max %d)", frames, span,
        live / frames, ftMax, ftMaxUnits))
    table.insert(lines, string.format("  ft_life_ms %d (0 = 1500), ft_cap %d (0 = off), ft_projcache %d, ft_merge %d", getSetting("ft_life_ms") or 0,
        getSetting("ft_cap") or 0, getSetting("ft_projcache") or 0, getSetting("ft_merge") or 0))
    for i = 1, table.getn(FT_KEYS) do
        local k = FT_KEYS[i]
        local ms = (ftT1[k .. "Ms"] or 0) - (ftT0[k .. "Ms"] or 0)
        local calls = (ftT1[k .. "Calls"] or 0) - (ftT0[k .. "Calls"] or 0)
        local s = string.format("  %s: %.1f ms/s (%.2f ms/frame), %.0f calls/s", k, ms * 1000 / span, ms / frames,
            calls * 1000 / span)
        if k == "ftSpawn" then
            s = s .. string.format(", %.0f created/s", ((ftT1.ftSpawnBytes or 0) - (ftT0.ftSpawnBytes or 0)) * 1000 / span)
            s = s .. string.format(", %.0f capped/s", ((ftT1.ftCappedCalls or 0) - (ftT0.ftCappedCalls or 0)) * 1000 / span)
            s = s .. string.format(", %.0f merged/s into %.0f numbers", ((ftT1.ftMergedCalls or 0) - (ftT0.ftMergedCalls or 0)) * 1000 / span,
                (ftT1.ftMergedBytes or 0) - (ftT0.ftMergedBytes or 0))
        elseif k == "ftPlace" then
            local ours = (ftT1.ftPlaceBytes or 0) - (ftT0.ftPlaceBytes or 0)
            local checked = (ftT1.ftPlaceCheckCalls or 0) - (ftT0.ftPlaceCheckCalls or 0)
            if calls > 0 then s = s .. string.format(", %.3f ms per 1000", ms * 1000 / calls) end
            if ours > 0 then s = s .. string.format(", %.0f by ft_projcache", ours) end
            if checked > 0 then
                s = s .. string.format(", verify: %.0f compared, %.0f different", checked,
                    (ftT1.ftPlaceCheckBytes or 0) - (ftT0.ftPlaceCheckBytes or 0))
            end
        end
        table.insert(lines, s)
    end
    table.insert(lines, string.format("  slowest worldRender frame: %.1f ms frame, worldRender %.1f, ftPass %.2f (ftUpdate %.2f, ftRender %.2f), %d alive, %d created",
        ftW.frame or 0, ftW.world or 0, ftW.pass or 0, ftW.upd or 0, ftW.rend or 0, ftW.live or 0, ftW.spawn or 0))
    local pass = (ftT1.ftPassMs or 0) - (ftT0.ftPassMs or 0)
    emitReport("ft", ftSecs or 1, frames * 1000 / span, lines, string.format("ft: %.1f fps, ftPass %.2f ms/frame, %.0f numbers alive",
        frames * 1000 / span, pass / frames, live / frames), ftChat)
end
-- /dperf guid [seconds]: GUID lookup measurement (0.9.35). Counts the client's object
-- lookups by GUID for 1-120 s (default 30), then prints a summary; the full report
-- (with the bucket length spread) goes to Logs\ducielperf.log.
local guidFrame, guidLeft
local function guidStart(secs)
    if not (DucielPerf_GuidStats and DucielPerf_GetGuidStats) then msg("guid: not available"); return end
    if not DucielPerf_GuidStats(1) then msg("guid: could not start (see Logs\\ducielperf.log)"); return end
    guidLeft = secs
    if not guidFrame then
        guidFrame = CreateFrame("Frame")
        guidFrame:SetScript("OnUpdate", function()
            guidLeft = guidLeft - (arg1 or 0)
            if guidLeft > 0 then return end
            this:Hide()
            local t = DucielPerf_GetGuidStats()
            DucielPerf_GuidStats(0)
            local secs = t.seconds > 0 and t.seconds or 1
            msg(string.format("guid: %.0f s, %d lookups (%.0f/s), %.2f objects visited per lookup (max %d), "
                .. "%.0f ns each = %.3f ms of every second; table: %d objects in %d buckets, longest %d. Full report "
                .. "in Logs\\ducielperf.log", t.seconds, t.calls, t.calls / secs, t.calls > 0 and t.nodes / t.calls or 0,
                t.maxNodes, t.ns, t.msPerSecond, t.objects, t.buckets, t.longest))
        end)
    end
    guidFrame:Show()
    msg(string.format("guid: measuring object lookups by GUID for %d s...", secs))
end

-- /dperf hooks: who patches what (0.9.67, docs/hook-map.md). Code of every module compared
-- with its file on disk, trampolines, redirected pointers and imports, on a background
-- thread; report in Logs\ducielperf_reports.log, summary in the chat when done.
-- /dperf modsample [seconds] [label]: main-thread time by module for 1-600 s (default 60),
-- sampled every ~1 ms; keeps running across a /reload (the report is written by the DLL).
local waitFrame, waits = nil, {}
local function waitFor(getter, what)
    if not waitFrame then
        waitFrame = CreateFrame("Frame")
        waitFrame:SetScript("OnUpdate", function()
            local left = 0
            for g, w in pairs(waits) do
                local s = g()
                if s then msg(s); waits[g] = nil else left = left + 1 end
            end
            if left == 0 then this:Hide() end
        end)
    end
    waits[getter] = what
    waitFrame:Show()
end
local function hooksStart()
    if not (DucielPerf_HookMap and DucielPerf_GetHookMap) then msg("hooks: not available"); return end
    local ok, why = DucielPerf_HookMap()
    if not ok then msg("hooks: " .. (why or "could not start")); return end
    msg("hooks: scanning every module's code against its file (a few seconds)...")
    waitFor(DucielPerf_GetHookMap, "hooks")
end
local function modSampleStart(secs, label)
    if not (DucielPerf_ModuleSample and DucielPerf_GetModuleSample) then msg("modsample: not available"); return end
    if not label or label == "" then
        local zone = GetRealZoneText and GetRealZoneText() or "?"
        local raid = GetNumRaidMembers and GetNumRaidMembers() or 0
        local party = GetNumPartyMembers and GetNumPartyMembers() or 0
        label = string.format("%s, raid %d, party %d", zone, raid, party)
    end
    local ok, why = DucielPerf_ModuleSample(secs, label)
    if not ok then msg("modsample: " .. (why or "could not start")); return end
    msg(string.format("modsample: main thread by module for %d s (%s)... /dperf modsample 0 stops early", secs, label))
    waitFor(DucielPerf_GetModuleSample, "modsample")
end

-- /dperf lua [seconds]: every Lua -> C function call timed for 1-120 s (default 30, 0.9.36):
-- the C functions (game API, frame methods, DLL functions) that cost the most. Summary in
-- the chat, top 40 in Logs\ducielperf.log. Start and stop happen at the next frame end.
local luaFrame, luaLeft, luaStopping
local function luaCallsStart(secs)
    if not DucielPerf_LuaCalls then msg("lua: not available"); return end
    DucielPerf_LuaCalls(1)
    luaLeft, luaStopping = secs, false
    if not luaFrame then
        luaFrame = CreateFrame("Frame")
        luaFrame:SetScript("OnUpdate", function()
            if not luaStopping then
                luaLeft = luaLeft - (arg1 or 0)
                if luaLeft > 0 then return end
                DucielPerf_LuaCalls(0)
                luaStopping = true
                return
            end
            local r = DucielPerf_LuaCalls()
            if r == 1 then return end -- not stopped yet (next frame end)
            this:Hide()
            if type(r) == "string" then
                msg("lua: " .. r .. " Full list in Logs\\ducielperf.log")
            else
                msg("lua: could not measure (see Logs\\ducielperf.log)")
            end
        end)
    end
    luaFrame:Show()
    msg(string.format("lua: timing every Lua -> C function call for %d s...", secs))
end

-- /dperf events [seconds]: every event delivery to a frame counted for 1-120 s (default 30,
-- 1.0, docs/event-dispatch.md): per event, the frames it reached and how many of them were
-- filtered before Lua (ClassicAPI's unit filter), ran and called nothing, or did something.
-- Summary in the chat, the full list in Logs\ducielperf.log.
local evFrame, evLeft, evStopping
local function eventStatsStart(secs)
    if not DucielPerf_EventStats then msg("events: not available"); return end
    DucielPerf_EventStats(1)
    evLeft, evStopping = secs, false
    if not evFrame then
        evFrame = CreateFrame("Frame")
        evFrame:SetScript("OnUpdate", function()
            if not evStopping then
                evLeft = evLeft - (arg1 or 0)
                if evLeft > 0 then return end
                DucielPerf_EventStats(0)
                evStopping = true
                return
            end
            local r = DucielPerf_EventStats()
            if r == 1 then return end -- not stopped yet (next frame end)
            this:Hide()
            if type(r) == "string" then
                msg("events: " .. r .. " Full list in Logs\\ducielperf.log")
            else
                msg("events: could not measure (see Logs\\ducielperf.log)")
            end
        end)
    end
    evFrame:Show()
    msg(string.format("events: counting every event delivery for %d s...", secs))
end

local function ftStart(secs, chat)
    if not (DucielPerf_FrameStats and DucielPerf_GetFrameStats) then msg("ft: frame counters not available"); return end
    if not DucielPerf_FrameStats() then msg("ft: turn the frame counters (framestats) on first"); return end
    ftT0, ftT1, ftLast = ftT0 or {}, ftT1 or {}, ftLast or {}
    DucielPerf_GetFrameStats(nil, nil, ftT0)
    ftLeft, ftMax, ftMaxUnits, ftSecs, ftChat = secs, 0, 0, secs, chat
    ftW.world = nil
    if not ftFrame then
        ftFrame = CreateFrame("Frame")
        ftFrame:SetScript("OnUpdate", function()
            DucielPerf_GetFrameStats(ftLast)
            if (ftLast.ftLiveCalls or 0) > ftMax then ftMax = ftLast.ftLiveCalls end
            if (ftLast.ftLiveBytes or 0) > ftMaxUnits then ftMaxUnits = ftLast.ftLiveBytes end
            local w = ftLast.worldRenderMs or 0
            if not ftW.world or w > ftW.world then
                ftW.world, ftW.frame, ftW.pass = w, ftLast.frameMs or 0, ftLast.ftPassMs or 0
                ftW.upd, ftW.rend = ftLast.ftUpdateMs or 0, ftLast.ftRenderMs or 0
                ftW.live, ftW.spawn = ftLast.ftLiveCalls or 0, ftLast.ftSpawnBytes or 0
            end
            ftLeft = ftLeft - (arg1 or 0)
            if ftLeft <= 0 then this:Hide(); ftPrint() end
        end)
    end
    ftFrame:Show()
end

-- /dperf wr [seconds]: world render parts over the next 1-30 s (0.9.16, needs the frame
-- counters on). wrScene is the 3D scene inside worldRender; the wr* parts below it are
-- disjoint and wrOther is the rest of the scene. wrM2Animate bytes = models in the M2 scene.
-- 0.9.18: worldUpdate's parts (wu*, wuOther the rest of it), more scene parts, chatBubbles.
-- 0.9.19: wm* = parts of wuMap (nested: wmAreaWait / wmChunkCreate inside wmAreas, wmAreas .. wmPass4
-- inside wmUpdate); wrDoodadsWmo = the WMO doodad part of wrDoodads; doodad counts in the header.
-- 0.9.20: wmChunks .. wmChunkLiquid inside wmPass3 (wr_deep only), wmTailParticles inside wmTail,
-- wrDoodadShadow inside wrDoodadsWmo; far clip and map chunk rectangle line.
local WR_KEYS = { "worldRender", "worldUpdate", "wuUnits", "wuCamera", "wuWorld", "wuModelLists", "wuMap",
    "wmCamera", "wmLight", "wmUpdate", "wmAreas", "wmAreaWait", "wmChunkCreate", "wmWmoGroups", "wmWmoLoad",
    "wmPass1", "wmPass2", "wmPass3", "wmChunks", "wmChunkSort", "wmChunkWmo", "wmChunkLiquid", "wmPass4",
    "wmTail", "wmTailParticles", "wuModels", "groundFit", "modelCreate", "wuOther",
    "wrScene", "wrModels", "wrM2Animate", "wrDoodads", "wrDoodadsWmo", "wrDoodadShadow",
    "wrTerrain", "wrWmo", "wrCull", "wrWorldPrep", "wrLiquid",
    "wrWorld2", "wrSky", "wrDayNight", "wrWeather", "wrParticulates", "wrEffects", "wrTexCache", "wrTexWait",
    "wrM2Lights", "wrNameplates", "chatBubbles", "wrScreenFx", "wrOther", "ftPass" }
local wrFrame, wrT0, wrT1, wrLast, wrLeft, wrModelsMax, wrSecs, wrChat, wrA0, wrA1
local wrMc0, wrMc1 = nil, {} -- map chunk stats at the start / end of the window
local wrW = {} -- the frame with the slowest worldRender in the window
local function wrPrint()
    DucielPerf_GetFrameStats(nil, nil, wrT1)
    local frames = (wrT1.frames or 0) - (wrT0.frames or 0)
    if frames <= 0 then msg("wr: no frame counted"); return end
    local span = (wrT1.frameMs or 0) - (wrT0.frameMs or 0)
    if span <= 0 then span = 1000 end
    local models = (wrT1.wrM2AnimateBytes or 0) - (wrT0.wrM2AnimateBytes or 0)
    local lines = {}
    table.insert(lines, string.format("wr: %d frames in %.0f ms (%.1f fps, %.2f ms/frame); M2 models in scene avg %.0f max %d", frames,
        span, frames * 1000 / span, span / frames, models / frames, wrModelsMax))
    local dAdt = (wrT1.wrDoodadsBytes or 0) - (wrT0.wrDoodadsBytes or 0)
    local dWmo = (wrT1.wrDoodadsWmoBytes or 0) - (wrT0.wrDoodadsWmoBytes or 0)
    if dAdt + dWmo > 0 then
        table.insert(lines, string.format("  doodads per frame: terrain %.0f, WMO %.0f", dAdt / frames, dWmo / frames))
    end
    -- 0.9.65: root models through the animate loop (attached models are counted with their root).
    if DucielPerf_GetM2AnimStats and wrA0 then
        wrA1 = DucielPerf_GetM2AnimStats(wrA1)
        if DucielPerf_M2AnimTimers then DucielPerf_M2AnimTimers(0) end
        local function d(k) return ((wrA1[k] or 0) - (wrA0[k] or 0)) / frames end
        table.insert(lines, string.format("  m2animlod %s: root models per frame: animated %.1f, far skipped %.1f, "
            .. "off-screen skipped %.1f (protected %.1f, fresh %.1f, fallback %.1f); bones corrected %.0f",
            wrA1.on == 1 and "on" or "off", d("animated"), d("skippedLod"), d("skippedOffscreen"), d("protected"),
            d("fresh"), d("fallback"), d("bonesCorrected")))
        if d("fallback") > 0 then
            table.insert(lines, string.format("    not skipped: bone array %.1f, attached model not ready %.1f, not "
                .. "invertible %.1f (the first ones are named in Logs\\ducielperf.log)", d("fallbackBones"),
                d("fallbackChild"), d("fallbackInvert")))
        end
        -- Split of wrM2Animate (main thread). rest = advance time, view setup, draw-list pass,
        -- and the wait for the job thread when it runs (otherThread > 0).
        local total = ((wrT1.wrM2AnimateMs or 0) - (wrT0.wrM2AnimateMs or 0)) / frames
        local bones, skip, fx, light = d("bonesMs"), d("skipMs"), d("effectsMs"), d("lightMs")
        table.insert(lines, string.format("  wrM2Animate %.2f ms = bones %.2f (%.1f roots) + skip work %.2f (%.1f) + "
            .. "effects %.2f (%.1f models) + lighting %.2f (%.1f) + rest %.2f; job thread roots %.1f", total, bones,
            d("bonesCalls"), skip, d("skipCalls"), fx, d("effectsCalls"), light, d("lightCalls"),
            total - bones - skip - fx - light, d("otherThread")))
        local adv, js, jw = d("advanceMs"), d("jobStartMs"), d("jobWaitMs")
        table.insert(lines, string.format("    rest %.2f = advance time %.2f (%.1f models) + job start %.2f + job wait %.2f "
            .. "+ draw lists and other %.2f", total - bones - skip - fx - light, adv, d("advanceCalls"), js, jw,
            total - bones - skip - fx - light - adv - js - jw))
        -- 0.9.66: m2anim_threads (job thread roots above = roots on the workers)
        if (wrA1.threads or 0) > 0 then
            table.insert(lines, string.format("    m2anim_threads %d workers: %.2f scene animates on the pool per frame, main thread "
                .. "took %.1f roots, %.2f late wake-ups; checks %.0f, differ pool vs serial %.0f, serial vs serial %.0f",
                wrA1.threads, d("poolFrames"), d("poolMainRoots"), d("poolCancelled"),
                (wrA1.checkFrames or 0) - (wrA0.checkFrames or 0), (wrA1.checkDiffPool or 0) - (wrA0.checkDiffPool or 0),
                (wrA1.checkDiffSerial or 0) - (wrA0.checkDiffSerial or 0)))
        end
    end
    if DucielPerf_ReportInfo then
        local _, _, _, far, rw, rh = DucielPerf_ReportInfo()
        if far then
            table.insert(lines, string.format("  far clip %.0f, map chunk rectangle %d x %d (%d chunks)", far, rw or 0,
                rh or 0, (rw or 0) * (rh or 0)))
        end
    end
    -- 0.9.65: chunkcull counts over the same window
    if DucielPerf_GetMapChunkStats and wrMc0 then
        DucielPerf_GetMapChunkStats(wrMc1)
        local p = (wrMc1.cullPasses or 0) - (wrMc0.cullPasses or 0)
        if p > 0 then
            local function d(k) return ((wrMc1[k] or 0) - (wrMc0[k] or 0)) / p end
            table.insert(lines, string.format("  chunkcull per pass (%d passes): %.0f chunks visited, %.0f in view, "
                .. "%.0f lifetime, %.0f skipped, %.1f new; tiles %.1f walked, %.1f swept, %.1f skipped; object moves "
                .. "%.0f kept, %.0f dropped; edge band %.0f yd, %.0f chunks walked, %.0f cached, %.1f objects; "
                .. "depth cut %s, %.0f chunks dropped by it; 3D %s, %.0f chunks culled, %.1f tiles outside%s", p, d("cullVisited"),
                d("cullInView"), d("cullLifetime"), d("cullSkipped"), d("cullFresh"), d("areasWalked"),
                d("areasSwept"), d("areasSkipped"), d("wmoMoved"), d("wmoStamped"), wrMc1.band or 0,
                d("bandChunks"), d("bandCached"), d("bandMoves"), (wrMc1.depthCut == 1) and "on" or "off",
                d("depthCutChunks"), (wrMc1.cull3dOn == 1) and "on" or "off", d("cull3d"), d("tiles3d"),
                (d("dryPasses") > 0) and " (dry run: check on)" or ""))
            local vp = (wrMc1.verifyPasses or 0) - (wrMc0.verifyPasses or 0)
            if vp > 0 then
                table.insert(lines, string.format("  chunkcull check (%d passes): %d objects missing a slot, %d chunks "
                    .. "cut by depth but drawn, %d view box mismatches", vp, (wrMc1.wmoMissed or 0) - (wrMc0.wmoMissed or 0),
                    (wrMc1.chunkMissed or 0) - (wrMc0.chunkMissed or 0),
                    (wrMc1.cornerMismatch or 0) - (wrMc0.cornerMismatch or 0)))
            end
        end
    end
    for i = 1, table.getn(WR_KEYS) do
        local k = WR_KEYS[i]
        local ms = (wrT1[k .. "Ms"] or 0) - (wrT0[k .. "Ms"] or 0)
        local calls = (wrT1[k .. "Calls"] or 0) - (wrT0[k .. "Calls"] or 0)
        table.insert(lines, string.format("  %s: %.2f ms/frame, %.1f calls/frame", k, ms / frames, calls / frames))
    end
    if wrW.world then
        local s = string.format("  slowest worldRender frame: %.1f ms frame, worldRender %.1f:", wrW.frame or 0, wrW.world)
        for i = 2, table.getn(WR_KEYS) do
            local v = wrW[WR_KEYS[i]] or 0
            if v >= 0.05 then s = s .. string.format(" %s %.2f", WR_KEYS[i], v) end
        end
        table.insert(lines, s .. string.format(" (%d models)", wrW.models or 0))
    end
    local world = (wrT1.worldRenderMs or 0) - (wrT0.worldRenderMs or 0)
    emitReport("wr", wrSecs or 1, frames * 1000 / span, lines, string.format("wr: %.1f fps, worldRender %.2f ms/frame",
        frames * 1000 / span, world / frames), wrChat)
end
local function wrStart(secs, chat)
    if not (DucielPerf_FrameStats and DucielPerf_GetFrameStats) then msg("wr: frame counters not available"); return end
    if not DucielPerf_FrameStats() then msg("wr: turn the frame counters (framestats) on first"); return end
    wrT0, wrT1, wrLast = wrT0 or {}, wrT1 or {}, wrLast or {}
    DucielPerf_GetFrameStats(nil, nil, wrT0)
    if DucielPerf_M2AnimTimers then DucielPerf_M2AnimTimers(1) end -- 0.9.65: the split timers, for this run only
    if DucielPerf_GetM2AnimStats then wrA0 = DucielPerf_GetM2AnimStats(wrA0) end -- 0.9.65
    if DucielPerf_GetMapChunkStats then wrMc0 = DucielPerf_GetMapChunkStats(wrMc0 or {}) end
    wrLeft, wrModelsMax, wrSecs, wrChat = secs, 0, secs, chat
    wrW.world = nil
    if not wrFrame then
        wrFrame = CreateFrame("Frame")
        wrFrame:SetScript("OnUpdate", function()
            DucielPerf_GetFrameStats(wrLast)
            if (wrLast.wrM2AnimateBytes or 0) > wrModelsMax then wrModelsMax = wrLast.wrM2AnimateBytes end
            local w = wrLast.worldRenderMs or 0
            if not wrW.world or w > wrW.world then
                wrW.world, wrW.frame, wrW.models = w, wrLast.frameMs or 0, wrLast.wrM2AnimateBytes or 0
                for i = 2, table.getn(WR_KEYS) do
                    local k = WR_KEYS[i]
                    wrW[k] = wrLast[k .. "Ms"] or 0
                end
            end
            wrLeft = wrLeft - (arg1 or 0)
            if wrLeft <= 0 then this:Hide(); wrPrint() end
        end)
    end
    wrFrame:Show()
end

-- /dperf ui [seconds] [ab] [chat] (0.9.65): UI render counters over the next 1-30 s (needs the
-- frame counters on). uiRender contains worldRender (the 3D world is drawn from the UI);
-- uiDraw = uiRender - worldRender; uiQuads = the UI batches' entries and text (uimerge's detour):
-- calls = draw calls, bytes = textured regions. "ab": the same time with uimerge off, then on
-- (the setting is put back afterwards), for comparing draw calls and times in one go.
local UI_KEYS = { "uiRender", "worldRender", "uiDraw", "uiQuads", "uiBatch", "uiUpdate", "uiLayout",
    "uiLayoutQueue", "present" }
local uiFrame, uiT0, uiT1, uiLeft, uiSecs, uiChat, uiAb, uiPhase, uiSaved, uiSettle, uiLines, uiShort, uiFps
local function uiSummary()
    DucielPerf_GetFrameStats(nil, nil, uiT1)
    local merge = getSetting("uimerge") == 1 and "on" or "off"
    local frames = (uiT1.frames or 0) - (uiT0.frames or 0)
    if frames <= 0 then table.insert(uiLines, "ui (uimerge " .. merge .. "): no frame counted"); return end
    local span = (uiT1.frameMs or 0) - (uiT0.frameMs or 0)
    if span <= 0 then span = 1000 end
    local function d(k) return (uiT1[k] or 0) - (uiT0[k] or 0) end
    local draws, quads = d("uiQuadsCalls"), d("uiQuadsBytes")
    table.insert(uiLines, string.format("ui (uimerge %s): %d frames, %.1f fps, %.2f ms/frame; %.0f UI regions in %.0f draw calls per frame",
        merge, frames, frames * 1000 / span, span / frames, quads / frames, draws / frames))
    for i = 1, table.getn(UI_KEYS) do
        local k = UI_KEYS[i]
        table.insert(uiLines, string.format("  %s: %.2f ms/frame, %.1f calls/frame", k, d(k .. "Ms") / frames,
            d(k .. "Calls") / frames))
    end
    uiFps = frames * 1000 / span -- the report header gives the last half's fps
    table.insert(uiShort, string.format("uimerge %s %.1f fps, uiDraw %.2f ms, %.0f draws", merge, frames * 1000 / span,
        d("uiDrawMs") / frames, draws / frames))
end
local function uiStart(secs, ab, chat)
    if not (DucielPerf_FrameStats and DucielPerf_GetFrameStats) then msg("ui: frame counters not available"); return end
    if not DucielPerf_FrameStats() then msg("ui: turn the frame counters (framestats) on first"); return end
    local st = DucielPerf_GetUiMergeStats and DucielPerf_GetUiMergeStats()
    if ab and not (st and st.installed == 1) then msg("ui: uimerge is not installed (see Logs\ducielperf.log)"); ab = false end
    uiT0, uiT1, uiLines, uiShort = uiT0 or {}, uiT1 or {}, {}, {}
    uiSecs, uiChat, uiAb, uiPhase = secs, chat, ab, 1
    uiSaved = getSetting("uimerge")
    if ab then DucielPerf_SetSetting("uimerge", 0) end
    uiLeft, uiSettle = secs, ab and 0.5 or 0
    if uiSettle == 0 then DucielPerf_GetFrameStats(nil, nil, uiT0) end
    if not uiFrame then
        uiFrame = CreateFrame("Frame")
        uiFrame:SetScript("OnUpdate", function()
            local e = arg1 or 0
            if uiSettle > 0 then
                uiSettle = uiSettle - e
                if uiSettle <= 0 then DucielPerf_GetFrameStats(nil, nil, uiT0) end
                return
            end
            uiLeft = uiLeft - e
            if uiLeft > 0 then return end
            uiSummary()
            if uiAb and uiPhase == 1 then
                uiPhase, uiLeft, uiSettle = 2, uiSecs, 0.5
                DucielPerf_SetSetting("uimerge", 1)
                return
            end
            this:Hide()
            if uiAb then DucielPerf_SetSetting("uimerge", uiSaved or 0) end
            emitReport(uiAb and "ui ab" or "ui", uiSecs, uiFps or 0, uiLines, "ui: " .. table.concat(uiShort, "; "), uiChat)
        end)
    end
    uiFrame:Show()
    if ab then msg(string.format("ui: %d s with uimerge off, then %d s on...", secs, secs)) end
end

-- /dperf facing (0.9.29): once a second, the target's facing as the DLL reads it
-- (what followFacing turns models by) and the direction toward the target's own
-- target. For a mob turning in place to face someone, both should agree.
local facingFrame
local function toggleFacing()
    if not DP_UnitWorldPosition then
        msg("needs the models module (models=1)")
        return
    end
    if facingFrame and facingFrame:IsShown() then
        facingFrame:Hide()
        msg("facing: off")
        return
    end
    if not facingFrame then
        facingFrame = CreateFrame("Frame")
        local t = 0
        facingFrame:SetScript("OnUpdate", function()
            t = t + arg1
            if t < 1 then return end
            t = 0
            local x, y, _, f = DP_UnitWorldPosition("target")
            if not x then return end
            local line = string.format("facing: target %.2f rad (%d deg)", f, math.floor(math.deg(f) + 0.5))
            local g = DP_UnitTarget and DP_UnitTarget("target")
            local tx, ty
            if g then tx, ty = DP_UnitWorldPosition(g) end
            if tx and (tx ~= x or ty ~= y) then
                local a = math.mod(math.atan2(ty - y, tx - x) + 2 * math.pi, 2 * math.pi)
                line = line .. string.format(", toward its target %.2f rad (%d deg)", a, math.floor(math.deg(a) + 0.5))
            else
                line = line .. ", no target of its own"
            end
            msg(line)
        end)
    end
    facingFrame:Show()
    msg("facing: on (/dperf facing again to stop)")
end

-- /dperf ground (0.9.30): heights for checking area drawings. For you and your
-- target: the unit's z against the ground the DLL finds under it (standing on a
-- floor, about 0 apart); for the nearest spell area: its z against the ground.
local function groundCheck()
    if not DP_GroundHeight or not DP_UnitWorldPosition then
        msg("needs the models module (models=1)")
        return
    end
    local function unitLine(u)
        local x, y, z = DP_UnitWorldPosition(u)
        if not x then return end
        local g = DP_GroundHeight(x, y, z)
        msg(string.format("ground: %s z %.2f, ground under it %s", u, z,
            g and string.format("%.2f (%+.2f)", g, z - g) or "none found"))
    end
    unitLine("player")
    unitLine("target")
    if DP_GetAreaEffects then
        local px, py = DP_UnitWorldPosition("player")
        local best, bd
        for _, a in ipairs(DP_GetAreaEffects(60)) do
            local d = (a.x - px) * (a.x - px) + (a.y - py) * (a.y - py)
            if not bd or d < bd then best, bd = a, d end
        end
        if best then
            local g = DP_GroundHeight(best.x, best.y, best.z)
            msg(string.format("ground: spell area %d (%.0f yd away, radius %.1f) z %.2f, ground under it %s",
                best.spellId, math.sqrt(bd), best.radius, best.z,
                g and string.format("%.2f (%+.2f)", g, best.z - g) or "none found"))
        else
            msg("ground: no spell area within 60 yd")
        end
    end
end

-- /dperf shapetest [n] (0.9.31): draws n ground shapes (default 3000) at new spots
-- around you, 20 a second, keeping 20 alive (the oldest removed), like a boss mod
-- through a raid. Every 250 it prints the counts and the game's memory; the
-- files of removed shapes must be freed and the memory stay flat. Again to stop.
local shapeTest
local function shapeTestLine(t, tag)
    local s = DP_GetModelStats()
    msg(string.format("shapetest %s: %d drawn, %d failed; ground shapes %d in use, %d waiting, %d made, %d freed, "
        .. "%.0f KB held; game address space %.0f MB", tag, t.n, t.failed, s.groundShapes or 0,
        s.groundShapesWaiting or 0, s.groundShapesMade or 0, s.groundShapesFreed or 0, s.groundShapeKB or 0,
        s.addressSpaceMB or 0))
end
local function toggleShapeTest(n)
    if not DP_SpawnGroundShape or not DP_GetModelStats then
        msg("needs the models module (models=1)")
        return
    end
    if shapeTest and shapeTest.running then
        shapeTest.running = false
        msg("shapetest: stopped")
        return
    end
    local x, y, z = DP_UnitWorldPosition("player")
    if not x then return end
    local t = { running = true, total = n or 3000, n = 0, failed = 0, q = {}, acc = 0, x = x, y = y, z = z,
                finish = nil, frame = shapeTest and shapeTest.frame or CreateFrame("Frame") }
    shapeTest = t
    shapeTestLine(t, "start")
    t.frame:SetScript("OnUpdate", function()
        if t.finish then -- done: report once the last files are past their grace time
            t.finish = t.finish - arg1
            if t.finish <= 0 then
                t.finish = nil
                this:SetScript("OnUpdate", nil)
                shapeTestLine(t, "end (after the grace time)")
            end
            return
        end
        if not t.running then
            for _, id in ipairs(t.q) do DP_RemoveModel(id) end
            t.q = {}
            t.finish = 12
            shapeTestLine(t, "done")
            return
        end
        t.acc = t.acc + arg1
        if t.acc < 0.05 then return end
        t.acc = 0
        t.n = t.n + 1
        local a, r = t.n * 2.39996, 8 + math.mod(t.n * 7, 22) -- golden-angle spiral: a new spot each time
        local id = DP_SpawnGroundShape({ shape = "circle", radius = 6, r = 1, g = 0.5, b = 0, fill = 0.2 },
            t.x + math.cos(a) * r, t.y + math.sin(a) * r, t.z)
        if id then table.insert(t.q, id) else t.failed = t.failed + 1 end
        if table.getn(t.q) > 20 then DP_RemoveModel(table.remove(t.q, 1)) end
        if math.mod(t.n, 250) == 0 then shapeTestLine(t, "progress") end
        if t.n >= t.total then t.running = false end
    end)
    msg(string.format("shapetest: %d ground shapes, 20 a second (/dperf shapetest again to stop)", t.total))
end

-- 0.9.59: /dperf go [name]: the game objects within 40 yd and their fields;
-- /dperf go watch [name]: prints what changes (fields, objects appearing or going)
-- every 0.25 s within 60 yd, e.g. to see what a rogue's Disarm Trap changes.
local goFieldNames = { "state", "flags", "dynFlags", "animProgress", "displayId", "artKit", "faction", "level" }
local function goLine(o)
    return string.format("%s (%d, type %d) state %d flags 0x%X dynFlags 0x%X anim %d display %d art %d %s",
        o.name ~= "" and o.name or "?", o.entry, o.type, o.state, o.flags, o.dynFlags, o.animProgress, o.displayId,
        o.artKit, o.guid)
end
local goWatch
local function goCommand(rest)
    if not DP_GetGameObjects then
        msg("needs the models module (models=1)")
        return
    end
    local _, _, watch, name = string.find(rest or "", "^(watch)%s*(.*)$")
    if not watch then name = rest end
    if name == "" then name = nil end
    if not watch then
        local list = DP_GetGameObjects(40, name)
        msg(string.format("%d game objects within 40 yd%s:", table.getn(list), name and (" named " .. name) or ""))
        for i = 1, table.getn(list) do msg("  " .. goLine(list[i])) end
        return
    end
    if goWatch then
        goWatch:SetScript("OnUpdate", nil)
        goWatch = nil
        msg("go watch: stopped")
        return
    end
    goWatch = CreateFrame("Frame")
    local seen, out, clock = {}, {}, 0
    local function scan(report)
        local n = DP_ScanGameObjects(out, 60, name)
        local now = {}
        for i = 1, n do
            local o = out[i]
            local old = seen[o.guid]
            local cur = {}
            for _, k in ipairs(goFieldNames) do cur[k] = o[k] end
            if report and not old then msg("go watch: appeared " .. goLine(o)) end
            if report and old then
                for _, k in ipairs(goFieldNames) do
                    if old[k] ~= cur[k] then
                        msg(string.format("go watch: %s %s %s -> %s", o.name ~= "" and o.name or o.entry, k,
                            tostring(old[k]), tostring(cur[k])))
                    end
                end
            end
            now[o.guid] = cur
            cur.label = (o.name ~= "" and o.name or tostring(o.entry)) .. " " .. o.guid
        end
        if report then
            for guid, old in pairs(seen) do
                if not now[guid] then msg("go watch: gone " .. old.label) end
            end
        end
        seen = now
    end
    scan(false)
    local count = 0
    for _ in pairs(seen) do count = count + 1 end
    msg(string.format("go watch: %d game objects within 60 yd%s; changes are printed (/dperf go watch again to stop)",
        count, name and (" named " .. name) or ""))
    goWatch:SetScript("OnUpdate", function()
        clock = clock + (arg1 or 0)
        if clock < 0.25 then return end
        clock = 0
        scan(true)
    end)
end

SLASH_DUCIELPERF1 = "/ducielperf"
SLASH_DUCIELPERF2 = "/dperf"
SlashCmdList["DUCIELPERF"] = function(text)
    text = string.lower(text or "")
    if text == "status" then
        toggleFrame(statusTab)
    elseif text == "minimap" then
        DucielPerf_SetSetting("minimap", getSetting("minimap") ~= 0 and 0 or 1)
        updateMinimapButton()
        minimapCheck:SetChecked(getSetting("minimap") ~= 0)
    elseif text == "expert" then
        -- 1.0: Expert mode of the settings window.
        setExpert(getSetting("ui_expert") ~= 1)
        msg("Expert mode " .. (expert and "on: every setting is shown one by one" or "off"))
    elseif text == "group" or string.find(text, "^group%s") then
        -- 1.0: /dperf group [name on|off]: a switch group of settings at once (the benchmark's
        -- A/B lines can measure a whole group).
        local _, _, id, arg = string.find(text, "^group%s*(%S*)%s*(%a*)")
        local g = GroupById[id or ""]
        if g and g.kind == "switch" then
            if arg == "on" or arg == "off" then
                setGroup(g, arg == "on")
                refreshRows()
            end
            msg(g.label .. " (" .. g.id .. "): " .. groupTag(g))
            for _, s in ipairs(g.members) do
                if s.driven then
                    local v, available = shownValue(s)
                    msg("  " .. s.key .. " = " .. (available and tostring(v) or "unavailable"))
                end
            end
            return
        end
        if id and id ~= "" then msg("no group " .. id) end
        msg("/dperf group <name> on|off; groups:")
        for _, gg in ipairs(Groups) do
            if gg.kind == "switch" then msg("  " .. gg.id .. " (" .. gg.label .. "): " .. groupTag(gg)) end
        end
    elseif text == "wb" or string.find(text, "^wb%s") then
        wbSlash(text)
    elseif text == "reset" or string.find(text, "^reset%s") then
        resetSlash(text)
    elseif text == "facing" then
        toggleFacing()
    elseif string.find(text, "^shapetest") then
        local _, _, n = string.find(text, "^shapetest%s+(%d+)")
        toggleShapeTest(n and tonumber(n) or nil)
    elseif text == "ground" then
        groundCheck()
    elseif text == "hidden" then
        DucielPerf_GetHiddenUnitEventsStats()
    elseif text == "lua" or string.find(text, "^lua%s") then
        local _, _, n = string.find(text, "^lua%s+(%d+)")
        n = tonumber(n) or 30
        if n < 1 then n = 1 elseif n > 120 then n = 120 end
        luaCallsStart(n)
    elseif text == "guid" or string.find(text, "^guid%s") then
        local _, _, n = string.find(text, "^guid%s+(%d+)")
        n = tonumber(n) or 30
        if n < 1 then n = 1 elseif n > 120 then n = 120 end
        guidStart(n)
    elseif text == "events" or string.find(text, "^events%s") then
        local _, _, n = string.find(text, "^events%s+(%d+)")
        n = tonumber(n) or 30
        if n < 1 then n = 1 elseif n > 120 then n = 120 end
        eventStatsStart(n)
    elseif text == "hooks" then
        hooksStart()
    elseif text == "modsample" or string.find(text, "^modsample%s") then
        local _, _, n, label = string.find(text, "^modsample%s+(%d+)%s*(.*)$")
        n = tonumber(n) or 60
        if n == 0 then
            if DucielPerf_ModuleSample then DucielPerf_ModuleSample(0) end
            return
        end
        if n > 600 then n = 600 end
        modSampleStart(n, label)
    elseif string.find(text, "^alloccheck") then
        -- 0.9.41: check mode of the Lua allocator chunk index (not saved).
        if not DucielPerf_AllocCheck then return end
        local _, _, arg = string.find(text, "^alloccheck%s*(%a*)")
        local on
        if arg == "on" then on = DucielPerf_AllocCheck(1)
        elseif arg == "off" then on = DucielPerf_AllocCheck(0)
        else on = DucielPerf_AllocCheck(DucielPerf_AllocCheck() and 0 or 1) end
        msg("Lua allocator check mode " .. (on and "on: the game's chunk scan also runs on every free and resize "
            .. "(slow, like without the index); results on the Status tab and in Logs\\ducielperf.log "
            .. "(/dperf alloccheck off)" or "off"))
    elseif string.find(text, "^luavm") then
        -- Rebuilt Lua interpreter and table lookups (docs/luavm.md): switches (not saved; the
        -- Performance tab saves them) and the benchmark against the game's own code.
        if not DucielPerf_LuaVm then return end
        local _, _, arg = string.find(text, "^luavm%s*(%a*)")
        if arg == "bench" then
            msg("Lua VM benchmark: the game's interpreter, its lookups replaced, both replaced (a few seconds)...")
            local r = DucielPerf_LuaVmBench()
            for line in string.gfind(r or "", "[^\n]+") do msg(line) end
            return
        elseif arg == "on" or arg == "off" then
            DucielPerf_LuaVm(arg == "on" and 1 or 0)
            DucielPerf_LuaHGet(arg == "on" and 1 or 0)
        end
        msg("Lua interpreter: " .. (DucielPerf_LuaVm() and "rebuilt (luavm on)" or "the game's")
            .. ", table lookups: " .. (DucielPerf_LuaHGet() and "rebuilt (luahget on)" or "the game's")
            .. " (/dperf luavm on|off|bench)")
    elseif string.find(text, "^methodcheck") then
        -- 0.9.33: check mode of the frame method lookup cache (not saved).
        if not DucielPerf_MethodCacheCheck then return end
        local _, _, arg = string.find(text, "^methodcheck%s*(%a*)")
        local on
        if arg == "on" then on = DucielPerf_MethodCacheCheck(1)
        elseif arg == "off" then on = DucielPerf_MethodCacheCheck(0)
        else on = DucielPerf_MethodCacheCheck(DucielPerf_MethodCacheCheck() and 0 or 1) end
        msg("Frame method lookup check mode " .. (on and "on: the game's search also runs on every cached call "
            .. "and differences go to Logs\\ducielperf.log (as slow as no cache; /dperf methodcheck off)" or "off"))
    elseif string.find(text, "^ftlife") or string.find(text, "^ftcap") or string.find(text, "^ftproj")
        or string.find(text, "^ftmerge") then
        local _, _, which, n = string.find(text, "^(ft%a+)%s*(%d*)")
        local key = ({ ftlife = "ft_life_ms", ftcap = "ft_cap", ftproj = "ft_projcache", ftmerge = "ft_merge" })[which]
            or "ft_cap"
        if n and n ~= "" then DucielPerf_SetSetting(key, tonumber(n)) end
        msg(string.format("%s = %d", key, getSetting(key) or 0))
    elseif string.find(text, "^ft") then
        local _, _, n = string.find(text, "^ft%s+(%d+)")
        n = tonumber(n) or 1
        if n < 1 then n = 1 elseif n > 30 then n = 30 end
        ftStart(n, string.find(text, "chat") ~= nil)
    elseif text == "wr" or string.find(text, "^wr%s") then
        local _, _, n = string.find(text, "^wr%s+(%d+)")
        n = tonumber(n) or 1
        if n < 1 then n = 1 elseif n > 30 then n = 30 end
        wrStart(n, string.find(text, "chat") ~= nil)
    elseif text == "uimerge" or string.find(text, "^uimerge%s") then
        -- 0.9.65: UI draw merge on / off (live), with its totals since start.
        local _, _, n = string.find(text, "^uimerge%s+(%d)")
        if n then DucielPerf_SetSetting("uimerge", tonumber(n)) end
        local st = DucielPerf_GetUiMergeStats and DucielPerf_GetUiMergeStats()
        if not (st and st.installed == 1) then msg("uimerge: not installed (see Logs\ducielperf.log)"); return end
        msg(string.format("uimerge %s: %.0f batches, %.0f regions in %.0f draw calls since start (%.0f merged)",
            st.on == 1 and "on" or "off", st.batches, st.quads, st.draws, st.merged))
    elseif text == "ui" or string.find(text, "^ui%s") then
        local _, _, n = string.find(text, "^ui%s+(%d+)")
        n = tonumber(n) or 2
        if n < 1 then n = 1 elseif n > 30 then n = 30 end
        uiStart(n, string.find(text, "ab") ~= nil, string.find(text, "chat") ~= nil)
    elseif text == "netrec" or string.find(text, "^netrec%s") then
        -- 0.9.64: world packet recording (/replay, the DucielReplay addon); "mark" opens / closes the benchmark window.
        if not DucielPerf_NetRec then msg("netrec: not available"); return end
        local rec, file, packets, bytes, open = DucielPerf_NetRec(string.find(text, "mark") and "mark" or nil)
        if rec ~= 1 then msg("netrec: not recording (/replay to start one)"); return end
        msg(string.format("netrec: %s, %d messages, %.1f MB%s", file, packets, bytes / 1048576,
            open == 1 and ", window open (/dperf netrec mark closes it)" or ""))
    elseif text == "netplay" or string.find(text, "^netplay%s") then
        -- 0.9.64: replay a recording (setting netplay); the world is the recording's until the game ends.
        if not DucielPerf_NetPlay then msg("netplay: not available"); return end
        local _, _, file = string.find(text, "^netplay%s+(%S+)")
        if file == "status" then
            local state, m, fed, dropped, blocked, p = DucielPerf_NetPlayStatus()
            msg(string.format("netplay: %s, %d fed, %d live dropped, %d sends blocked, %.0f%% - %s", state, fed,
                dropped, blocked, (p or 0) * 100, m or ""))
            return
        end
        local _, m = DucielPerf_NetPlay(file)
        msg("netplay: " .. (m or ""))
    elseif text == "raidicons" or string.find(text, "^raidicons%s") then
        -- 0.9.62: raid target icons through walls or hidden out of sight (setting raid_icons_walls).
        local _, _, arg = string.find(text, "^raidicons%s*(%a*)")
        local v = getSetting("raid_icons_walls") or 0
        if not CanSetWorldMarker then
            msg("needs the world markers module (worldmarkers=1)")
            return
        end
        if arg == "walls" or arg == "on" then v = 1
        elseif arg == "hide" or arg == "off" then v = 0
        else v = v ~= 0 and 0 or 1 end
        DucielPerf_SetSetting("raid_icons_walls", v)
        msg("raid target icons " .. (getSetting("raid_icons_walls") ~= 0 and "shown through walls (/dperf raidicons hide)"
            or "hidden while their unit is out of sight (/dperf raidicons walls)"))
    elseif text == "go" or string.find(text, "^go%s") then
        local _, _, rest = string.find(text, "^go%s*(.*)$")
        goCommand(rest)
    elseif text == "report" then
        -- 0.9.26: what to send when asking for help.
        msg("To report a problem, send these files from your WoW folder's Logs folder:")
        msg("  ducielperf_info.log (your setup: settings, addons, DLLs, loading times)")
        msg("  ducielperf.log, ducielperf_freezes.log and ducielperf_reports.log (if present)")
        msg("  after a crash: ducielperf_crash.log; after a disconnect: ducielperf_net.log")
        msg("  and your PerfLog log from CustomData if you use PerfLog. Close the game first so every file is complete.")
        local infoOn = DucielPerf_GetSetting and DucielPerf_GetSetting("infolog")
        if infoOn == 0 then
            msg("The session info log is off: switch on \"Session info log\" (Features tab, Bug reports) and restart the game.")
        end
    elseif text == "allocstats" or string.find(text, "^allocstats%s") then
        -- 1.0.1: memory allocated in freezes (setting allocstats, with the freeze watchdog).
        if not DucielPerf_AllocStats then
            msg("allocstats: not available (needs the framestats module)")
            return
        end
        local _, _, arg = string.find(text, "^allocstats%s*(%a*)")
        if arg == "on" or arg == "off" then
            DucielPerf_SetSetting("allocstats", arg == "on" and 1 or 0)
            if arg == "on" and getSetting("watchdog") ~= 1 then
                msg("allocstats: the freeze watchdog is off (watchdog=1): nothing is measured without it")
            end
        end
        local on, freezes, summary = DucielPerf_AllocStats(arg == "" and "write" or nil)
        msg("allocstats " .. (on and "on" or "off") .. ", " .. (freezes or 0) .. " freezes measured this session" ..
            ((arg == "" and (freezes or 0) > 0) and " (written to Logs\\ducielperf_freezes.log)" or ""))
        if (freezes or 0) > 0 then
            for line in string.gfind(summary or "", "[^\n]+") do msg("  " .. line) end
        end
    elseif text == "netlog" then
        -- 1.0.1: the network message journal, written now (it is also written when the world is left).
        if not DucielPerf_NetLog then
            msg("this ducielperf.dll has no network journal")
        else
            local ok, why = DucielPerf_NetLog()
            msg(ok or why)
        end
    elseif text == "" then
        toggleFrame()
    else
        -- One short line per command: a single long message overflows the chat frame.
        local help = {
            "/dperf commands (/ducielperf alone opens the settings):",
            "  status | report (log files to send) | minimap (show/hide the button)",
            "  netlog: write the last network messages to Logs\\ducielperf_net.log",
            "  expert: every setting one by one | group [name on|off]: a group of settings at once",
            "  wb [remove <boss>|clear]: world boss locks | reset [cancel]: queued instance reset",
            "  hidden: muted hidden unit frames | raidicons [walls|hide] | go [watch] [name]: game objects",
            "  luavm [on|off|bench]: rebuilt Lua interpreter and lookups, or the benchmark",
            "  methodcheck [on|off] | alloccheck [on|off]: check modes (method cache, allocator index)",
            "  guid [s]: object lookups by GUID | lua [s]: every Lua -> C call | hooks: who patches what",
            "  allocstats [on|off]: memory allocated in freezes, this session (with the watchdog)",
            "  events [s]: which frames each event reaches and whether they do anything (default 30 s)",
            "  modsample [s] [label]: main-thread time by module (default 60 s, max 600)",
            "  ft [s] [chat] | ftlife <ms> | ftcap <n> | ftproj 0|1|2 | ftmerge <n>: combat text",
            "  wr [s] [chat]: world render | ui [s] [ab] [chat]: UI draws | uimerge [0|1]",
            "  ft / wr / ui reports go to Logs\\ducielperf_reports.log unless \"chat\" (or report_chat=1)",
        }
        for _, line in ipairs(help) do
            -- modsample exists in diag builds only (./build.sh diag)
            if DucielPerf_ModuleSample or not string.find(line, "^  modsample") then msg(line) end
        end
    end
end

-- =============================================================================
-- EventRegistry dispatch timing (docs/hook-map.md section 7; capi_cbtime=1 in ducielperf.cfg; measuring only)
-- =============================================================================
-- ClassicAPI's GlobalCallbackRegistry.lua:25 is the OnEvent of EventRegistry and of
-- every registry made from it (pfUI.events): scripttime puts all their callbacks on
-- that one line. This times each event's dispatch and each callback (named by its
-- source:line). The benchmark calls DucielPerf_CbTimeReset() at its window's start
-- and DucielPerf_CbTimeFlush() at its end (report: Logs\ducielperf_reports.log).
if DucielPerf_CbTimeOn and DucielPerf_CbTimeOn() == 1 then
    local clock, source = DucielPerf_Clock, DucielPerf_FuncSource
    local evStats, cbStats, slowest = {}, {}, {}
    local isWrapper = {}

    local function tally(t, k, dt)
        local e = t[k]
        if not e then
            e = { ms = 0, n = 0, max = 0 }
            t[k] = e
        end
        e.ms = e.ms + dt
        e.n = e.n + 1
        if dt > e.max then e.max = dt end
    end

    local function wrapFunc(regName, event, f)
        local label = regName .. " " .. event .. " " .. (source(f) or tostring(f))
        local w = function(...)
            local t = clock()
            f(unpack(arg))
            tally(cbStats, label, clock() - t)
        end
        isWrapper[w] = true
        return w
    end

    local function wrapRegistry(reg, regName)
        if type(reg) ~= "table" or type(reg.TriggerEvent) ~= "function" or reg.dpCbTime then return end
        reg.dpCbTime = true
        local orig = reg.TriggerEvent
        reg.TriggerEvent = function(self, event, ...)
            local tables = self.callbackTables
            if tables and event then
                for _, tbl in pairs(tables) do
                    local cbs = tbl[event]
                    if cbs then
                        for owner, f in pairs(cbs) do
                            if type(f) == "function" and not isWrapper[f] then cbs[owner] = wrapFunc(regName, event, f) end
                        end
                    end
                end
            end
            local t = clock()
            orig(self, event, unpack(arg))
            local dt = clock() - t
            local key = regName .. " " .. tostring(event)
            tally(evStats, key, dt)
            if dt >= 1 then table.insert(slowest, { dt, key, GetTime() }) end
        end
    end

    function DucielPerf_CbTimeReset()
        evStats, cbStats, slowest = {}, {}, {}
    end

    local function sorted(t)
        local list = {}
        for k, e in pairs(t) do table.insert(list, { k, e }) end
        table.sort(list, function(a, b) return a[2].ms > b[2].ms end)
        return list
    end

    function DucielPerf_CbTimeFlush()
        local out = { "=== cbtime: EventRegistry / pfUI.events dispatch, ms total, calls, max ms" }
        for i, x in ipairs(sorted(evStats)) do
            if i > 40 then break end
            table.insert(out, string.format("event %9.2f %7d %7.2f  %s", x[2].ms, x[2].n, x[2].max, x[1]))
        end
        for i, x in ipairs(sorted(cbStats)) do
            if i > 60 then break end
            table.insert(out, string.format("cb    %9.2f %7d %7.2f  %s", x[2].ms, x[2].n, x[2].max, x[1]))
        end
        table.sort(slowest, function(a, b) return a[1] > b[1] end)
        for i, x in ipairs(slowest) do
            if i > 20 then break end
            table.insert(out, string.format("slow  %9.2f at GetTime %.3f  %s", x[1], x[3], x[2]))
        end
        DucielPerf_WriteReport(table.concat(out, "\n"))
    end

    local f = CreateFrame("Frame")
    f:RegisterEvent("PLAYER_ENTERING_WORLD")
    f:SetScript("OnEvent", function()
        wrapRegistry(EventRegistry, "EventRegistry")
        wrapRegistry(pfUI and pfUI.events, "pfUI.events")
    end)
end
