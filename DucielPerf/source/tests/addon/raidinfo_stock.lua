-- Stand-ins for the Raid Info window as OctoWoW ships it (Interface\FrameXML\RaidFrame.lua
-- in patch-4.mpq, RaidFrame.xml in patch.MPQ): ten RaidInfoInstance<i> rows from
-- RaidInfoInstanceTemplate (Name, ID, Reset), RaidInfoFrame_Update, the Raid Info button
-- in RaidFrame_OnEvent; the server's saves; and the DLL's world boss functions
-- (worldboss.cpp) over a plain table. Loaded after wow_mock.lua, before DucielPerf.lua.
_G = _G or getfenv(0)

-- Frames that registered events get them from fireEvent.
local mockCreateFrame = CreateFrame
EVENT_FRAMES = {}
function CreateFrame(kind, name, parent, template)
    local w = mockCreateFrame(kind, name, parent, template)
    w._events = {}
    w.RegisterEvent = function(self, e) self._events[e] = true; table.insert(EVENT_FRAMES, self) end
    if template == "RaidInfoInstanceTemplate" then
        if name then
            for _, part in ipairs({ "Name", "ID", "Reset" }) do mockCreateFrame("FontString", name .. part) end
        end
        w._template = template
    end
    return w
end
function fireEvent(e, a1)
    local oe, oa = event, arg1
    event, arg1 = e, a1
    local seen = {}
    for _, f in ipairs(EVENT_FRAMES) do
        if f._events[e] and not seen[f] and f._scripts.OnEvent then
            seen[f] = true
            local ot = this
            this = f
            f._scripts.OnEvent()
            this = ot
        end
    end
    event, arg1 = oe, oa
end

-- RaidFrame.xml
RaidInfoFrame = CreateFrame("Frame", "RaidInfoFrame")
RaidInfoFrame._shown = false
function RaidInfoFrame.IsVisible(self) return self._shown end
RaidInfoScrollFrame = CreateFrame("ScrollFrame", "RaidInfoScrollFrame")
RaidInfoScrollFrameScrollBar = CreateFrame("Slider", "RaidInfoScrollFrameScrollBar")
RaidInfoScrollChildFrame = CreateFrame("Frame", "RaidInfoScrollChildFrame")
function RaidInfoScrollChildFrame.SetHeight(self, h) self._height = h end
for i = 1, 10 do CreateFrame("Frame", "RaidInfoInstance" .. i, RaidInfoScrollChildFrame, "RaidInfoInstanceTemplate") end
RaidFrameRaidInfoButton = CreateFrame("Button", "RaidFrameRaidInfoButton")
RaidFrameRaidInfoButton._enabled = false
function RaidFrameRaidInfoButton.Enable(self) self._enabled = true end
function RaidFrameRaidInfoButton.Disable(self) self._enabled = false end
RaidFrame = CreateFrame("Frame", "RaidFrame")

-- The server's saves: { name, id, seconds left }.
SERVER_SAVES = {}
function GetNumSavedInstances() return table.getn(SERVER_SAVES) end
function GetSavedInstanceInfo(i)
    local s = SERVER_SAVES[i]
    if s then return s[1], s[2], s[3] end
end
RESETS_IN = "Resets in"
function SecondsToTime(s) return tostring(s) .. "s" end
function GetCVar(k) if k == "realmName" then return "N'Zoth" end end
function UnitName(u) if u == "player" then return "Duciel" end end
UNKNOWNOBJECT = "Unknown"

-- RaidFrame.lua (patch-4.mpq)
MAX_RAID_INFOS = 10
function RaidFrame_OnEvent()
    if event == "UPDATE_INSTANCE_INFO" then
        if not RaidFrame.hasRaidInfo then
            RaidFrame.hasRaidInfo = 1
            return
        end
        if GetNumSavedInstances() > 0 then
            RaidFrameRaidInfoButton:Enable()
        else
            RaidFrameRaidInfoButton:Disable()
        end
        RaidInfoFrame_Update()
    end
end
RAIDINFO_FAIL = nil -- set to make the game's function fail (the wrapper restores the globals)
function RaidInfoFrame_Update()
    local savedInstances = GetNumSavedInstances()
    local instanceName, instanceID, instanceReset
    if savedInstances > 0 then
        for i = 1, MAX_RAID_INFOS do
            if i <= savedInstances then
                instanceName, instanceID, instanceReset = GetSavedInstanceInfo(i)
                _G["RaidInfoInstance" .. i .. "Name"]:SetText(instanceName)
                _G["RaidInfoInstance" .. i .. "ID"]:SetText(instanceID)
                _G["RaidInfoInstance" .. i .. "Reset"]:SetText(RESETS_IN .. " " .. SecondsToTime(instanceReset))
                _G["RaidInfoInstance" .. i]:Show()
            else
                _G["RaidInfoInstance" .. i]:Hide()
            end
        end
        if RAIDINFO_FAIL then error(RAIDINFO_FAIL) end
        if savedInstances > 4 then RaidInfoScrollFrameScrollBar:Show() else RaidInfoScrollFrameScrollBar:Hide() end
        RaidInfoScrollFrame:UpdateScrollChildRect()
    end
end

-- The DLL (worldboss.cpp) over a table: locks of N'Zoth/Duciel, a fixed time left.
WB_ON = 1
WB_LOCKS = {}  -- { boss, left, killed }
WB_SAVES = {}  -- seconds left passed to DucielPerf_WorldBossSave
WB_LEFT = 3 * 86400
function DucielPerf_WorldBossMessage(text, realm, ch)
    if WB_ON == 0 then return nil end
    local _, _, kind, boss = string.find(text, "^You are (%a+) locked out of (.-) until the next weekly reset%.?$")
    if not boss or (kind ~= "now" and kind ~= "already") then return nil end
    for _, l in ipairs(WB_LOCKS) do
        if l.realm == realm and l.ch == ch and l.boss == boss then
            if kind == "already" then return boss, kind, "known" end
            l.killed = true
            return boss, kind, "updated"
        end
    end
    table.insert(WB_LOCKS, { realm = realm, ch = ch, boss = boss, left = WB_LEFT, killed = kind == "now" })
    return boss, kind, "added"
end
local function mine(realm, ch)
    local v = {}
    for _, l in ipairs(WB_LOCKS) do if l.realm == realm and l.ch == ch then table.insert(v, l) end end
    return v
end
function DucielPerf_GetNumWorldBossLocks(realm, ch)
    if WB_ON == 0 then return 0 end
    return table.getn(mine(realm, ch))
end
function DucielPerf_GetWorldBossLockInfo(realm, ch, i)
    if WB_ON == 0 then return nil end
    local l = mine(realm, ch)[i]
    if l then return l.boss, l.left, l.killed, 1796000000, 1796000000 + l.left end
end
function DucielPerf_WorldBossSave(realm, left) table.insert(WB_SAVES, left); return false end
function DucielPerf_WorldBossReset(realm) return 86400, "raid", 1796781600 end
function DucielPerf_WorldBossRemove(realm, ch, boss)
    local removed = false
    for i = table.getn(WB_LOCKS), 1, -1 do
        local l = WB_LOCKS[i]
        if l.realm == realm and l.ch == ch and (not boss or string.lower(l.boss) == string.lower(boss)) then
            table.remove(WB_LOCKS, i)
            removed = true
        end
    end
    return removed
end
local mockGetSetting = DucielPerf_GetSetting
function DucielPerf_GetSetting(key)
    if key == "worldboss" then return WB_ON, WB_ON, nil end
    return mockGetSetting(key)
end
function date(f, t) return "date(" .. tostring(t) .. ")" end
