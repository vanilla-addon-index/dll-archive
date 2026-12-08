-- World boss lockouts in the Raid Info window (setting worldboss): the chat message
-- reaches the DLL, the locks are listed after the server's saves while the window fills
-- its rows (and only then), rows past ten are made, the button is enabled, the saves teach
-- the reset, the setting off leaves the game's window as it was.
-- Runs after wow_mock.lua, raidinfo_stock.lua and DucielPerf.lua.

local function check(cond, text) assert(cond, "test_worldboss: " .. text) end
local function row(i) return getglobal("RaidInfoInstance" .. i) end
local function text(i, part) return getglobal("RaidInfoInstance" .. i .. part):GetText() end
local function shownRows()
    local n = 0
    for i = 1, 30 do
        local r = row(i)
        if r and r:IsShown() then n = n + 1 end
    end
    return n
end

-- Two server saves, no world boss lock: the game's window as it is.
SERVER_SAVES = { { "Molten Core", 6013, 437032 }, { "Onyxia's Lair", 6354, 5032 } }
RaidInfoFrame_Update()
check(shownRows() == 2 and text(1, "Name") == "Molten Core" and text(2, "ID") == 6354, "two saves, two rows")

-- The kill message: recorded, the button is enabled.
RaidFrameRaidInfoButton._enabled = false
fireEvent("CHAT_MSG_SYSTEM", "You are now locked out of Emeriss until the next weekly reset.")
check(table.getn(WB_LOCKS) == 1 and WB_LOCKS[1].boss == "Emeriss" and WB_LOCKS[1].killed, "Emeriss recorded")
check(RaidFrameRaidInfoButton._enabled, "Raid Info button enabled at the kill")
fireEvent("CHAT_MSG_SYSTEM", "Duciel has come online.")
check(table.getn(WB_LOCKS) == 1, "other system messages: nothing")

-- The window: the server's saves first, then the lock, "-" as its ID.
RaidInfoFrame_Update()
check(shownRows() == 3, "three rows")
check(text(1, "Name") == "Molten Core" and text(3, "Name") == "Emeriss", "the lock after the server's saves")
check(text(3, "ID") == "-" and text(3, "Reset") == "Resets in " .. WB_LEFT .. "s", "ID '-' and the time left")
check(GetNumSavedInstances() == 2 and GetSavedInstanceInfo(3) == nil, "other addons still see only the server's saves")
check(MAX_RAID_INFOS == 10, "MAX_RAID_INFOS given back")

-- An "already" message for a known lock: nothing new.
fireEvent("CHAT_MSG_SYSTEM", "You are already locked out of Emeriss until the next weekly reset.")
check(table.getn(WB_LOCKS) == 1, "already, known: no second lock")
fireEvent("CHAT_MSG_SYSTEM", "You are already locked out of Lord Kazzak until the next weekly reset.")
check(table.getn(WB_LOCKS) == 2 and not WB_LOCKS[2].killed, "already, unknown: recorded as seen")

-- Window open: a new lock refreshes it at once.
RaidInfoFrame._shown = true
fireEvent("CHAT_MSG_SYSTEM", "You are now locked out of Dark Reaver of Karazhan until the next weekly reset.")
check(shownRows() == 5 and text(5, "Name") == "Dark Reaver of Karazhan", "open window refreshed at the kill")
RaidInfoFrame._shown = false

-- More than ten rows: rows 11.. are made from the template, row 10 goes under row 9.
for _, b in ipairs({ "Azuregos", "Lethon", "Ysondre", "Taerar", "Concavius", "Boss Seven" }) do
    fireEvent("CHAT_MSG_SYSTEM", "You are now locked out of " .. b .. " until the next weekly reset.")
end
check(table.getn(WB_LOCKS) == 9, "nine locks")
RaidInfoFrame_Update()
check(row(11) and row(11)._template == "RaidInfoInstanceTemplate", "row 11 made from the template")
check(shownRows() == 11 and text(11, "Name") == "Boss Seven" and text(11, "ID") == "-", "eleven rows shown")
check(row(10).dpMoved, "row 10 anchored under row 9")
check(RaidInfoScrollChildFrame._height == 11 * 35 + 10, "scroll child tall enough for eleven rows")
check(MAX_RAID_INFOS == 10 and GetNumSavedInstances() == 2, "globals given back")

-- Fewer locks again: the extra rows are hidden by the game's loop (MAX_RAID_INFOS raised meanwhile).
DucielPerf_WorldBossRemove("N'Zoth", "Duciel", "boss seven")
DucielPerf_WorldBossRemove("N'Zoth", "Duciel", "concavius")
RaidInfoFrame_Update()
check(shownRows() == 9 and not row(10):IsShown() and not row(11):IsShown(), "rows 10 and 11 hidden again")

-- The setting off: the game's window as it is, made rows hidden.
WB_ON = 0
RaidInfoFrame_Update()
check(shownRows() == 2, "off: only the server's saves")
fireEvent("CHAT_MSG_SYSTEM", "You are now locked out of Boss Eight until the next weekly reset.")
check(table.getn(WB_LOCKS) == 7, "off: nothing recorded")
WB_ON = 1

-- Only world boss locks: the button is enabled by the game's event, and the window lists them.
SERVER_SAVES = {}
RaidFrame.hasRaidInfo = 1
RaidFrameRaidInfoButton._enabled = false
local oe = event
event = "UPDATE_INSTANCE_INFO"
RaidFrame_OnEvent()
event = oe
check(RaidFrameRaidInfoButton._enabled, "no server save, world boss locks: button enabled")
check(shownRows() == 7 and text(1, "Name") == "Emeriss", "the locks fill the window from row 1")

-- No save and no lock: the rows are hidden (the game's code leaves them).
WB_LOCKS = {}
RaidInfoFrame_Update()
check(shownRows() == 0, "nothing saved: no row")

-- The server's saves reach the DLL (weekly reset).
SERVER_SAVES = { { "Molten Core", 6013, 437032 }, { "Onyxia's Lair", 6354, 5032 } }
WB_SAVES = {}
fireEvent("UPDATE_INSTANCE_INFO")
check(table.getn(WB_SAVES) == 2 and WB_SAVES[1] == 437032 and WB_SAVES[2] == 5032, "saves passed to the DLL")

-- An error in the game's function: the globals are given back, the error goes on.
fireEvent("CHAT_MSG_SYSTEM", "You are now locked out of Emeriss until the next weekly reset.")
RAIDINFO_FAIL = "boom"
local ok, err = pcall(RaidInfoFrame_Update)
RAIDINFO_FAIL = nil
check(not ok and string.find(err, "boom"), "the error goes on")
check(GetNumSavedInstances() == 2 and MAX_RAID_INFOS == 10, "globals given back after the error")

-- /dperf wb
calls = {}
SlashCmdList["DUCIELPERF"]("wb")
local listed, reset = false, false
for _, c in ipairs(calls) do
    if string.find(c, "Emeriss: resets in", 1, true) then listed = true end
    if string.find(c, "next weekly reset", 1, true) then reset = true end
end
check(listed and reset, "/dperf wb lists the locks and the next reset")
SlashCmdList["DUCIELPERF"]("wb remove emeriss")
check(table.getn(WB_LOCKS) == 0, "/dperf wb remove")

print("test_worldboss: all passed")
