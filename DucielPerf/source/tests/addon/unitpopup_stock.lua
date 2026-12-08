-- Stand-ins for what the queued instance reset and the PvP menu entry use, with the
-- behaviour of OctoWoW's FrameXML (patch-4.mpq UnitPopup.lua and StaticPopup.lua,
-- patch-5.mpq GlobalStrings.lua): the player menu (UnitPopupMenus.SELF), its show /
-- hide / click functions, the reset confirmation, ChatFrame_OnEvent, the group and
-- PvP API, and a server that answers ResetInstances() on the next tick.
-- Loaded after wow_mock.lua, before DucielPerf.lua.

INSTANCE_RESET_FAILED = "Cannot reset %s.  There are players still inside the instance."
INSTANCE_RESET_FAILED_OFFLINE = "Cannot reset %s.  There are players offline in your party."
INSTANCE_RESET_FAILED_ZONING = "Cannot reset %s.  There are players in your party attempting to zone into an instance."
INSTANCE_RESET_SUCCESS = "%s has been reset."
RESET_INSTANCES = "Reset all instances"
CONFIRM_RESET_INSTANCES = "Do you really want to reset all of your instances?"

NOW = 1000
function GetTime() return NOW end

GROUP = { party = 0, raid = 0, leader = false, inside = false }
function GetNumPartyMembers() return GROUP.party end
function GetNumRaidMembers() return GROUP.raid end
function IsPartyLeader() return GROUP.leader and 1 or nil end
function IsRaidLeader() return GROUP.raid > 0 and GROUP.leader and 1 or nil end
-- MEMBERS["party1"] = { name, online }: the group members (party or raid units).
MEMBERS = {}
function UnitName(u)
    if u == "player" then return "Duciel" end
    return MEMBERS[u] and MEMBERS[u].name
end
function UnitIsConnected(u) if u == "player" then return 1 end return MEMBERS[u] and MEMBERS[u].online and 1 or nil end
function IsInInstance() if GROUP.inside then return 1, "party" end return nil, "none" end

-- The server: SERVER(n) gives the system messages answering the n-th ResetInstances().
RESETS = 0
SERVER = function() return {} end
PENDING = {}
function ResetInstances()
    RESETS = RESETS + 1
    for _, m in ipairs(SERVER(RESETS)) do table.insert(PENDING, m) end
end

-- Chat frames: what reached ChatFrame_OnEvent's original.
SHOWN = {}
function ChatFrame_OnEvent(ev)
    if ev == "CHAT_MSG_SYSTEM" then table.insert(SHOWN, arg1) end
end

StaticPopupDialogs = {}
StaticPopupDialogs["CONFIRM_RESET_INSTANCES"] = {
    text = CONFIRM_RESET_INSTANCES,
    OnAccept = function() ResetInstances() end,
}
POPUP = nil
function StaticPopup_Show(which) POPUP = which end

-- PvP: TogglePVP asks the server, which sets the wanted flag (PLAYER_FLAGS_PVP_DESIRED) at once;
-- the client then prints PVP_TOGGLE_ON/OFF_VERBOSE (PVP_MSGS, delivered by the test). Flagged at
-- once when turned on, except in a sanctuary (PVP.sanctuary); unflagged after the timer (PVP_DROP()).
PVP_TOGGLE_OFF_VERBOSE = "You will be unflagged for PvP combat after five minutes of non-PvP action in friendly territory."
PVP_TOGGLE_ON_VERBOSE = "You are now flagged for PvP combat and will remain so until toggled off."
PVP = { flagged = false, wanted = false, toggles = 0, sanctuary = false }
PVP_MSGS = {}
function UnitIsPVP(u) return u == "player" and PVP.flagged and 1 or nil end
function TogglePVP()
    PVP.toggles = PVP.toggles + 1
    PVP.wanted = not PVP.wanted
    if PVP.wanted and not PVP.sanctuary then PVP.flagged = true end
    table.insert(PVP_MSGS, PVP.wanted and PVP_TOGGLE_ON_VERBOSE or PVP_TOGGLE_OFF_VERBOSE)
end
function PVP_DROP() if not PVP.wanted then PVP.flagged = false end end

UnitPopupButtons = {
    LOOT_METHOD = { text = "Loot", dist = 0 }, LEAVE = { text = "Leave Party", dist = 0 },
    RESET_INSTANCES = { text = RESET_INSTANCES, dist = 0 }, XP = { text = "XP", dist = 0 },
    MOVE = { text = "Move", dist = 0 }, CANCEL = { text = "Cancel", dist = 0 },
}
UnitPopupMenus = { SELF = { "LOOT_METHOD", "LEAVE", "RESET_INSTANCES", "XP", "MOVE", "CANCEL" } }
UnitPopupShown = { {}, {}, {} }
UIDROPDOWNMENU_MENU_LEVEL = 1
PlayerFrameDropDown = { name = "PlayerFrameDropDown" }

function UnitPopup_HideButtons()
    local dd = getglobal(UIDROPDOWNMENU_INIT_MENU)
    for i, v in ipairs(UnitPopupMenus[dd.which]) do
        UnitPopupShown[UIDROPDOWNMENU_MENU_LEVEL][i] = 1
        if v == "LEAVE" and GROUP.party + GROUP.raid == 0 then UnitPopupShown[UIDROPDOWNMENU_MENU_LEVEL][i] = 0 end
    end
end
-- MENU: the entries shown, { value, text, tooltipText }.
MENU = {}
function UnitPopup_ShowMenu(dropdownMenu, which, unit, name)
    dropdownMenu.which = which
    UnitPopup_HideButtons()
    MENU = {}
    for i, v in ipairs(UnitPopupMenus[which]) do
        if UnitPopupShown[UIDROPDOWNMENU_MENU_LEVEL][i] == 1 then
            table.insert(MENU, { value = v, text = UnitPopupButtons[v].text, tip = UnitPopupButtons[v].tooltipText })
        end
    end
end
CLICKED = {}
function UnitPopup_OnClick()
    local button = this.value
    table.insert(CLICKED, button)
    if button == "RESET_INSTANCES" then StaticPopup_Show("CONFIRM_RESET_INSTANCES") end
end

local origGet = DucielPerf_GetSetting
FEATURE = { reset_queue = 1, pvp_menu = 1 }
function DucielPerf_GetSetting(key)
    if FEATURE[key] then return FEATURE[key], FEATURE[key], nil end
    return origGet(key)
end
