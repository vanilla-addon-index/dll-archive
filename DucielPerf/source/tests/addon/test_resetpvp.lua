-- Queued instance reset (setting reset_queue) and the PvP entry of the player menu
-- (setting pvp_menu). Runs after wow_mock.lua, unitpopup_stock.lua and DucielPerf.lua.

local function check(cond, text) assert(cond, "test_resetpvp: " .. text) end

local queue = getglobal("DucielPerfResetQueue")
local pvpWatch = getglobal("DucielPerfPvpWatch")
check(queue and pvpWatch, "frames made")

local FAIL = "Cannot reset Scholomance.  There are players still inside the instance."
local FAIL_OFF = "Cannot reset Stratholme.  There are players offline in your party."
local OK = "Scholomance has been reset."

local function fire(frame, ev, a1)
    event = ev
    frame:_fire("OnEvent", a1)
end
-- The game sends a system message to the chat frames first, then to the addons' frames.
local function deliver()
    local msgs = PENDING
    PENDING = {}
    for _, m in ipairs(msgs) do
        arg1 = m
        ChatFrame_OnEvent("CHAT_MSG_SYSTEM")
        if queue:IsShown() then fire(queue, "CHAT_MSG_SYSTEM", m) end
    end
end
-- Time passes by 0.25 s steps; the server answers within the next step.
local function run(seconds)
    local steps = math.floor(seconds / 0.25 + 0.5)
    for _ = 1, steps do
        deliver()
        NOW = NOW + 0.25
        if queue:IsShown() then queue:_fire("OnUpdate", 0.25) end
    end
    deliver()
end
local mark = 0
local function since(pattern)
    local n = 0
    for i = mark + 1, table.getn(calls) do
        if string.find(calls[i], pattern, 1, true) then n = n + 1 end
    end
    return n
end
local function reset()
    mark, RESETS, SHOWN, PENDING = table.getn(calls), 0, {}, {}
end
local function openMenu()
    UIDROPDOWNMENU_INIT_MENU = "PlayerFrameDropDown"
    UnitPopup_ShowMenu(PlayerFrameDropDown, "SELF", "player")
    local byValue = {}
    for i, e in ipairs(MENU) do byValue[e.value] = e; e.pos = i end
    return byValue
end
local function click(value)
    this = { value = value }
    UnitPopup_OnClick()
    this = nil
end
local function accept() StaticPopupDialogs["CONFIRM_RESET_INSTANCES"].OnAccept() end

-- --- The menu entry and the reset path ------------------------------------------------
local m = openMenu()
check(m.DUCIELPERF_PVP, "PvP entry in the player menu")
check(m.DUCIELPERF_PVP.pos == m.RESET_INSTANCES.pos + 1, "PvP entry right after Reset all instances")
check(m.CANCEL and m.XP, "other entries kept")

-- Solo, players inside: the first refusal is shown with one queued line, retries are silent.
GROUP.leader = false
reset()
SERVER = function(n) if n <= 3 then return { FAIL } end return { OK } end
click("RESET_INSTANCES")
check(POPUP == "CONFIRM_RESET_INSTANCES", "menu entry opens the confirmation")
accept()
check(RESETS == 1, "first attempt sent at once")
run(1)
check(table.getn(SHOWN) == 1 and SHOWN[1] == FAIL, "first refusal shown")
check(since("reset queued") == 1, "queued once")
check(string.find(StaticPopupDialogs["CONFIRM_RESET_INSTANCES"].text, "Cancel it", 1, true), "popup asks to cancel")
check(openMenu().RESET_INSTANCES.text == "Cancel queued reset", "menu entry reads Cancel queued reset")
run(4.5)
check(RESETS == 2, "retried after 5 s (" .. RESETS .. ")")
run(5)
check(RESETS == 3, "retried again after 5 s (" .. RESETS .. ")")
check(table.getn(SHOWN) == 1, "the retries' refusals are hidden")
check(since("reset queued") == 1, "no new line per retry")
-- A group change retries at once (once the last answer is in).
fire(queue, "PARTY_MEMBERS_CHANGED")
run(3.25)
check(RESETS == 4, "retried after a group change (" .. RESETS .. ")")
run(3.5)
check(SHOWN[table.getn(SHOWN)] == OK, "success shown")
check(since("queued reset done") == 1, "done once")
check(not queue:IsShown(), "queue idle")
check(StaticPopupDialogs["CONFIRM_RESET_INSTANCES"].text == CONFIRM_RESET_INSTANCES, "popup text back")
check(openMenu().RESET_INSTANCES.text == RESET_INSTANCES, "menu text back")
run(20)
check(RESETS == 4, "no attempt after success")

-- Works the first time: the game's message only, nothing queued.
reset()
SERVER = function() return { OK } end
accept()
run(4)
check(RESETS == 1 and since("DucielPerf") == 0, "first-time success: no line of ours")
check(not queue:IsShown(), "idle after first-time success")

-- Nothing to reset (no answer): nothing queued.
reset()
SERVER = function() return {} end
accept()
run(4)
check(RESETS == 1 and not queue:IsShown(), "no answer: nothing queued")

-- Cancel from the menu (confirmation again).
reset()
SERVER = function() return { FAIL } end
accept()
run(6)
check(queue:IsShown(), "queued")
accept()
check(since("queued reset cancelled") == 1, "cancel from the menu")
local n = RESETS
run(20)
check(RESETS == n and not queue:IsShown(), "no attempt after cancel")
run(1)
-- A late refusal after cancel is shown normally.
SHOWN = {}
arg1 = FAIL
ChatFrame_OnEvent("CHAT_MSG_SYSTEM")
check(table.getn(SHOWN) == 1, "refusals shown when nothing is queued")

-- Gives up after 10 minutes, about every 5 s in between.
reset()
SERVER = function() return { FAIL_OFF, FAIL } end
accept()
run(610)
check(since("given up") == 1, "gives up after 10 minutes")
check(RESETS >= 110 and RESETS <= 125, "about every 5 s (" .. RESETS .. ")")
check(table.getn(SHOWN) == 2, "only the first attempt's two refusals shown (" .. table.getn(SHOWN) .. ")")
check(not queue:IsShown(), "idle after giving up")

-- Group member who is not the leader: one attempt, nothing queued.
reset()
GROUP.party, GROUP.leader = 2, false
accept()
check(RESETS == 1 and not queue:IsShown(), "not leader: plain reset")
run(10)
check(RESETS == 1, "not leader: no retry")

-- Leader, then not leader any more.
reset()
GROUP.leader = true
accept()
run(6)
check(queue:IsShown(), "leader: queued")
GROUP.leader = false
fire(queue, "PARTY_LEADER_CHANGED")
check(since("no longer the group's leader") == 1 and not queue:IsShown(), "stops when no longer leader")

-- Entering an instance stops it; leaving one retries at once.
reset()
GROUP.leader, GROUP.inside = true, true -- asked from inside: the player is one of those inside
accept()
run(6)
check(queue:IsShown(), "queued from inside")
GROUP.inside = false
local before = RESETS
fire(queue, "PLAYER_ENTERING_WORLD")
run(3.25)
check(RESETS == before + 1 and queue:IsShown(), "loading screen out of the instance: retried at once")
GROUP.inside = true
fire(queue, "PLAYER_ENTERING_WORLD")
check(since("entered an instance") == 1 and not queue:IsShown(), "stops when entering an instance")
GROUP.inside, GROUP.party, GROUP.leader = false, 0, false

-- An offline member: the server refuses while they are in the group. One line names
-- them, no 5 s retries; one attempt when they come back or leave, within 10 minutes.
local function bobOffline() return MEMBERS.party1 and MEMBERS.party1.name == "Bob" and not MEMBERS.party1.online end
SERVER = function() if bobOffline() then return { FAIL_OFF } end return { OK } end
GROUP.party, GROUP.leader = 2, true
MEMBERS = { party1 = { name = "Bob", online = false }, party2 = { name = "Ann", online = true } }
reset()
accept()
run(4)
check(since("reset refused by the server") == 1 and since("Bob is offline") == 1, "offline: one line naming Bob")
check(since("reset queued") == 0, "offline: not the players-inside line")
run(60)
check(RESETS == 1, "offline: no 5 s retries (" .. RESETS .. ")")
fire(queue, "PARTY_MEMBERS_CHANGED")
run(4)
check(RESETS == 1, "offline: a group event without change, no attempt")
MEMBERS.party1.online = true
fire(queue, "PARTY_MEMBER_ENABLE", "party1")
run(4)
check(RESETS == 2 and since("queued reset done") == 1 and not queue:IsShown(), "back online: one attempt, done")
-- Leaves the group.
MEMBERS.party1.online = false
reset()
accept()
run(30)
check(RESETS == 1, "offline again: waiting")
GROUP.party, MEMBERS.party1 = 1, { name = "Ann", online = true }
MEMBERS.party2 = nil
fire(queue, "PARTY_MEMBERS_CHANGED")
run(4)
check(RESETS == 2 and not queue:IsShown(), "offline member left: one attempt, done")
-- A missed group event: the 5 s look at the offline members still sees the change.
GROUP.party, MEMBERS = 2, { party1 = { name = "Bob", online = false }, party2 = { name = "Ann", online = true } }
reset()
accept()
run(10)
MEMBERS.party1.online = true
run(7)
check(RESETS == 2 and not queue:IsShown(), "change seen without an event")
-- Still offline after 10 minutes: given up, one attempt only, its refusal shown once.
MEMBERS.party1.online = false
reset()
accept()
run(610)
check(RESETS == 1 and since("given up") == 1 and since("Bob still offline") == 1, "offline: given up after 10 min")
check(table.getn(SHOWN) == 1 and not queue:IsShown(), "offline: one refusal shown")
-- Offline and players inside: the 5 s retries go on (the inside refusal decides).
SERVER = function(n) if n <= 2 then return { FAIL_OFF, FAIL } end return { OK } end
reset()
accept()
run(9)
check(RESETS == 2 and since("reset queued") == 1 and since("Bob is offline") == 1, "inside and offline: retried every 5 s")
run(5)
check(not queue:IsShown() and since("queued reset done") == 1, "inside and offline: done")
GROUP.party, GROUP.leader, MEMBERS = 0, false, {}

-- /dperf reset and /dperf reset cancel.
reset()
SlashCmdList["DUCIELPERF"]("reset")
check(RESETS == 1, "/dperf reset sends a reset")
run(6)
check(queue:IsShown() and since("reset queued") == 1, "/dperf reset queues")
SlashCmdList["DUCIELPERF"]("reset cancel")
check(since("queued reset cancelled") == 1 and not queue:IsShown(), "/dperf reset cancel")
SlashCmdList["DUCIELPERF"]("reset cancel")
check(since("no reset queued") == 1, "nothing to cancel")

-- Setting off: one attempt, refusals shown, nothing queued.
reset()
SERVER = function() return { FAIL } end
FEATURE.reset_queue = 0
accept()
run(12)
check(RESETS == 1 and table.getn(SHOWN) == 1 and not queue:IsShown(), "off: game's behaviour")
-- Switched off while queued.
FEATURE.reset_queue = 1
reset()
accept()
run(6)
FEATURE.reset_queue = 0
run(1)
check(not queue:IsShown() and since("setting off") == 1, "switched off while queued")
FEATURE.reset_queue = 1

-- --- PvP entry -------------------------------------------------------------------------
m = openMenu()
check(m.DUCIELPERF_PVP.text == "Enable PvP", "not flagged: Enable PvP")
click("DUCIELPERF_PVP")
check(PVP.toggles == 1 and PVP.flagged, "click toggles PvP on")
check(openMenu().DUCIELPERF_PVP.text == "Disable PvP", "flagged: Disable PvP")
click("DUCIELPERF_PVP")
check(PVP.toggles == 2 and PVP.flagged, "asked off, still flagged")
check(openMenu().DUCIELPERF_PVP.text == "PvP: turning off...", "turning off shown")
click("DUCIELPERF_PVP")
check(openMenu().DUCIELPERF_PVP.text == "Disable PvP", "asked on again: Disable PvP")
-- /pvp goes through TogglePVP too; the flag drops after the timer.
SlashCmdList_PVP = function() TogglePVP() end
SlashCmdList_PVP()
check(openMenu().DUCIELPERF_PVP.text == "PvP: turning off...", "/pvp off: turning off shown")
PVP_DROP()
fire(pvpWatch, "UNIT_FACTION", "player")
check(openMenu().DUCIELPERF_PVP.text == "Enable PvP", "flag dropped: Enable PvP")
-- Other entries still reach the game's handler.
CLICKED = {}
click("XP")
check(CLICKED[1] == "XP", "other entries dispatched")
click("DUCIELPERF_PVP")
check(table.getn(CLICKED) == 1, "PvP entry not passed on")
-- Setting off: hidden.
FEATURE.pvp_menu = 0
m = openMenu()
check(not m.DUCIELPERF_PVP and m.RESET_INSTANCES and m.XP, "off: entry hidden, others kept")
FEATURE.pvp_menu = 1
check(openMenu().DUCIELPERF_PVP, "on again: entry back")

-- --- The PvP wanted flag, not UnitIsPVP (bug of 6 Dec: pfUI menu kept "Enable PvP") ----------
local function pvpMessages() -- the client's CHAT_MSG_SYSTEM after a flag change
    local msgs = PVP_MSGS
    PVP_MSGS = {}
    for _, m in ipairs(msgs) do fire(pvpWatch, "CHAT_MSG_SYSTEM", m) end
end
-- pfUI: ClassicAPI_ToggleUnitMenu shows a copy of SELF named CLASSICAPI_UNITMENU, with its own dropdown.
ClassicAPIUnitMenuDropDown = { name = "ClassicAPIUnitMenuDropDown" }
local function openClassicMenu()
    local scratch = {}
    for _, v in ipairs(UnitPopupMenus["SELF"]) do if v ~= "CANCEL" then table.insert(scratch, v) end end
    UnitPopupMenus["CLASSICAPI_UNITMENU"] = scratch
    UIDROPDOWNMENU_INIT_MENU = "ClassicAPIUnitMenuDropDown"
    UnitPopup_ShowMenu(ClassicAPIUnitMenuDropDown, "CLASSICAPI_UNITMENU", "player")
    local byValue = {}
    for _, e in ipairs(MENU) do byValue[e.value] = e end
    return byValue
end
PVP.wanted, PVP.flagged, PVP_MSGS = false, false, {}
fire(pvpWatch, "CHAT_MSG_SYSTEM", PVP_TOGGLE_OFF_VERBOSE)
check(openClassicMenu().DUCIELPERF_PVP.text == "Enable PvP", "ClassicAPI menu: Enable PvP")
click("DUCIELPERF_PVP")
pvpMessages()
check(openClassicMenu().DUCIELPERF_PVP.text == "Disable PvP", "ClassicAPI menu after enabling: Disable PvP")
click("DUCIELPERF_PVP")
pvpMessages()
check(openClassicMenu().DUCIELPERF_PVP.text == "PvP: turning off...", "ClassicAPI menu: turning off")
PVP_DROP()
check(openClassicMenu().DUCIELPERF_PVP.text == "Enable PvP", "ClassicAPI menu: off")
FEATURE.pvp_menu = 0
check(not openClassicMenu().DUCIELPERF_PVP, "ClassicAPI menu: hidden when off")
FEATURE.pvp_menu = 1
-- In a sanctuary UnitIsPVP stays false: the wanted flag still gives Disable PvP.
PVP.sanctuary = true
click("DUCIELPERF_PVP")
check(not PVP.flagged and PVP.wanted, "sanctuary: wanted, not flagged")
pvpMessages()
check(openMenu().DUCIELPERF_PVP.text == "Disable PvP", "sanctuary: Disable PvP (stock)")
check(openClassicMenu().DUCIELPERF_PVP.text == "Disable PvP", "sanctuary: Disable PvP (ClassicAPI)")
click("DUCIELPERF_PVP")
pvpMessages()
check(openMenu().DUCIELPERF_PVP.text == "Enable PvP", "sanctuary: off again")
-- Changed without TogglePVP (the server, another addon's saved reference): the client's message is enough.
fire(pvpWatch, "CHAT_MSG_SYSTEM", PVP_TOGGLE_ON_VERBOSE)
check(openMenu().DUCIELPERF_PVP.text == "Disable PvP", "message alone: Disable PvP")
fire(pvpWatch, "CHAT_MSG_SYSTEM", PVP_TOGGLE_OFF_VERBOSE)
check(openMenu().DUCIELPERF_PVP.text == "Enable PvP", "message alone: Enable PvP")
PVP.sanctuary = false
-- ClassicAPI's GetPVPDesired() wins when present.
local desired = 1
GetPVPDesired = function() return desired end
check(openClassicMenu().DUCIELPERF_PVP.text == "Disable PvP", "GetPVPDesired 1: Disable PvP")
desired = nil
PVP.flagged = true
check(openClassicMenu().DUCIELPERF_PVP.text == "PvP: turning off...", "GetPVPDesired nil, flagged: turning off")
PVP.flagged = false
check(openClassicMenu().DUCIELPERF_PVP.text == "Enable PvP", "GetPVPDesired nil: Enable PvP")
GetPVPDesired = nil
PVP.wanted = false

-- --- pfUI: its player frame opens the same menu, with RESET_INSTANCES_FIX ------------------
UnitPopupButtons["RESET_INSTANCES_FIX"] = { text = RESET_INSTANCES, dist = 0 }
for i, v in ipairs(UnitPopupMenus["SELF"]) do
    if v == "RESET_INSTANCES" then UnitPopupMenus["SELF"][i] = "RESET_INSTANCES_FIX" end
end
local origClick = UnitPopup_OnClick -- pfUI's hooksecurefunc: after the current one
UnitPopup_OnClick = function()
    origClick()
    if this.value == "RESET_INSTANCES_FIX" then StaticPopup_Show("CONFIRM_RESET_INSTANCES") end
end
m = openMenu()
check(m.RESET_INSTANCES_FIX and m.DUCIELPERF_PVP and m.DUCIELPERF_PVP.pos == m.RESET_INSTANCES_FIX.pos + 1,
    "pfUI: PvP entry kept after its reset entry")
reset()
SERVER = function() return { FAIL } end
POPUP = nil
click("RESET_INSTANCES_FIX")
check(POPUP == "CONFIRM_RESET_INSTANCES", "pfUI: confirmation")
accept()
run(6)
check(openClassicMenu().RESET_INSTANCES_FIX.text == "Cancel queued reset", "pfUI: cancel text on its entry")
accept()
check(not queue:IsShown(), "pfUI: cancelled")
check(openClassicMenu().RESET_INSTANCES_FIX.text == RESET_INSTANCES, "pfUI: text back")
PVP.toggles = 0
click("DUCIELPERF_PVP")
check(PVP.toggles == 1, "pfUI: PvP entry works")

print("test_resetpvp: all passed")
