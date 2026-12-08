-- DucielReplay: record, watch and benchmark world replays (ducielperf.dll, served by it).
-- /replay opens the window. The DLL side is src/modules/netrec.cpp; how it works:
-- docs/netreplay.md.
--
-- A recording starts at once: the DLL follows the world while you play and writes it
-- first (before the first login, at the next world entry). A replay turns
-- this game into the recording's world until the game ends: the "Close game"
-- button ends it (nothing of the replayed world is saved).

local ROWS = 8
local ROW_H = 20
local POLL = 0.1      -- seconds between polls of the DLL's state
local IDLE_POLL = 1   -- 1.0: when nothing needs the fast one (window and bar hidden, not recording)

-- The poll (below) reads the DLL's state into stBuf: DucielReplay_Status(t) fills t (no new
-- table per poll, 1.0). wake(): the next frame polls (after a command, the window shown).
local stBuf = {}
local lastPoll = 0
local function wake() lastPoll = -1e9 end

local function msg(text)
    DEFAULT_CHAT_FRAME:AddMessage("|cff33ff99DucielReplay|r: " .. (text or ""))
end

local function clock(s)
    if not s or s < 0 then s = 0 end
    s = math.floor(s + 0.5)
    local h = math.floor(s / 3600)
    local m = math.floor(math.mod(s, 3600) / 60)
    if h > 0 then return string.format("%d:%02d:%02d", h, m, math.mod(s, 60)) end
    return string.format("%d:%02d", m, math.mod(s, 60))
end

local function megabytes(b) return string.format("%.1f MB", (b or 0) / 1048576) end

-- "2026-11-26_133406.bin" -> "26 Nov 13:34"
local MONTHS = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"}
local function fileDate(file)
    local _, _, y, mo, d, h, mi = string.find(file or "", "^(%d+)-(%d+)-(%d+)_(%d%d)(%d%d)")
    if not y then return file or "" end
    return string.format("%d %s %s:%s", tonumber(d), MONTHS[tonumber(mo)] or mo, h, mi)
end

local function available() return DucielReplay_Status ~= nil end

-- --- Main window --------------------------------------------------------------------------

local win = CreateFrame("Frame", "DucielReplayFrame", UIParent)
win:SetWidth(470)
win:SetHeight(464)
win:SetPoint("CENTER", UIParent, "CENTER", 0, 60)
win:SetBackdrop({
    bgFile = "Interface\\DialogFrame\\UI-DialogBox-Background",
    edgeFile = "Interface\\DialogFrame\\UI-DialogBox-Border",
    tile = true, tileSize = 32, edgeSize = 32,
    insets = {left = 11, right = 12, top = 12, bottom = 11},
})
win:SetFrameStrata("DIALOG")
win:EnableMouse(true)
win:SetMovable(true)
win:RegisterForDrag("LeftButton")
win:SetScript("OnDragStart", function() this:StartMoving() end)
win:SetScript("OnDragStop", function() this:StopMovingOrSizing() end)
win:Hide()
tinsert(UISpecialFrames, "DucielReplayFrame")

local title = win:CreateFontString(nil, "ARTWORK", "GameFontNormalLarge")
title:SetPoint("TOP", win, "TOP", 0, -18)
title:SetText("DucielReplay")

local closeX = CreateFrame("Button", "DucielReplayFrameClose", win, "UIPanelCloseButton")
closeX:SetPoint("TOPRIGHT", win, "TOPRIGHT", -6, -6)

local function label(parent, font, text)
    local fs = parent:CreateFontString(nil, "ARTWORK", font or "GameFontHighlightSmall")
    fs:SetJustifyH("LEFT")
    if text then fs:SetText(text) end
    return fs
end

local function button(name, parent, text, width)
    local b = CreateFrame("Button", name, parent, "UIPanelButtonTemplate")
    b:SetWidth(width or 90)
    b:SetHeight(22)
    b:SetText(text)
    return b
end

-- Recording section.
local recHead = label(win, "GameFontNormal", "Recording")
recHead:SetPoint("TOPLEFT", win, "TOPLEFT", 22, -44)

local recStatus = label(win, "GameFontHighlightSmall")
recStatus:SetPoint("TOPLEFT", recHead, "BOTTOMLEFT", 0, -6)
recStatus:SetWidth(420)

local recBtn = button("DucielReplayRecord", win, "Record", 100)
recBtn:SetPoint("TOPLEFT", recStatus, "BOTTOMLEFT", 0, -8)

local markBtn = button("DucielReplayMark", win, "Mark start", 100)
markBtn:SetPoint("LEFT", recBtn, "RIGHT", 6, 0)

local everyCb = CreateFrame("CheckButton", "DucielReplayEvery", win, "UICheckButtonTemplate")
everyCb:SetWidth(24)
everyCb:SetHeight(24)
everyCb:SetPoint("LEFT", markBtn, "RIGHT", 10, 0)
getglobal("DucielReplayEveryText"):SetText("Record every login")
local autoCb = CreateFrame("CheckButton", "DucielReplayAutoMarks", win, "UICheckButtonTemplate")
autoCb:SetWidth(24)
autoCb:SetHeight(24)
autoCb:SetPoint("TOPLEFT", recBtn, "BOTTOMLEFT", -2, -2)
getglobal("DucielReplayAutoMarksText"):SetText("Mark boss fights by themselves")
autoCb:SetScript("OnEnter", function()
    GameTooltip:SetOwner(this, "ANCHOR_RIGHT")
    GameTooltip:SetText("Mark boss fights by themselves", 1, 1, 1)
    GameTooltip:AddLine("While recording: a fight starts when your group is in combat with a boss, and ends " ..
        "when nobody in the group is in combat any more (a kill or a wipe), named after the boss. " ..
        "Boss mods can mark too: /replay mark start <name>, /replay mark stop.", nil, nil, nil, 1)
    GameTooltip:Show()
end)
autoCb:SetScript("OnLeave", function() GameTooltip:Hide() end)
autoCb:SetScript("OnClick", function()
    DucielReplayDB = DucielReplayDB or {}
    DucielReplayDB.noAutoMarks = not this:GetChecked() and true or nil
end)

everyCb:SetScript("OnEnter", function()
    GameTooltip:SetOwner(this, "ANCHOR_RIGHT")
    GameTooltip:SetText("Record every login", 1, 1, 1)
    GameTooltip:AddLine("From the next game start on, every session is recorded from the login.", nil, nil, nil, 1)
    GameTooltip:Show()
end)
everyCb:SetScript("OnLeave", function() GameTooltip:Hide() end)

-- Record raids / dungeons by themselves (DucielReplayDB.autoRaid / autoDungeon; the
-- logic is autoInstance below).
local function instanceCheck(name, text, key, x, tip)
    local cb = CreateFrame("CheckButton", name, win, "UICheckButtonTemplate")
    cb:SetWidth(24)
    cb:SetHeight(24)
    cb:SetPoint("TOPLEFT", autoCb, "BOTTOMLEFT", x, 2)
    getglobal(name .. "Text"):SetText(text)
    cb:SetScript("OnEnter", function()
        GameTooltip:SetOwner(this, "ANCHOR_RIGHT")
        GameTooltip:SetText(text, 1, 1, 1)
        GameTooltip:AddLine(tip .. " The recording goes on while you are dead or a ghost outside it (released, " ..
            "running back), and stops once you are alive outside it for 10 seconds (5 minutes after a " ..
            "resurrection at the spirit healer). A recording you started yourself is never stopped.",
            nil, nil, nil, 1)
        GameTooltip:Show()
    end)
    cb:SetScript("OnLeave", function() GameTooltip:Hide() end)
    cb:SetScript("OnClick", function()
        DucielReplayDB = DucielReplayDB or {}
        DucielReplayDB[key] = this:GetChecked() and true or nil
    end)
    return cb
end
local raidCb = instanceCheck("DucielReplayAutoRaid", "Record raids", "autoRaid", 0,
    "Recording starts by itself when you enter a raid instance.")
local dungeonCb = instanceCheck("DucielReplayAutoDungeon", "Record dungeons", "autoDungeon", 150,
    "Recording starts by itself when you enter a dungeon (5 to 10 players).")

-- Recordings list.
local listHead = label(win, "GameFontNormal", "Recordings")
listHead:SetPoint("TOPLEFT", recBtn, "BOTTOMLEFT", 0, -54)

local folderNote = label(win, "GameFontDisableSmall", "WoW\\Replays")
folderNote:SetPoint("LEFT", listHead, "RIGHT", 8, 0)

local listBox = CreateFrame("Frame", nil, win)
listBox:SetPoint("TOPLEFT", listHead, "BOTTOMLEFT", -4, -4)
listBox:SetWidth(430)
listBox:SetHeight(ROWS * ROW_H + 8)
listBox:SetBackdrop({
    bgFile = "Interface\\ChatFrame\\ChatFrameBackground",
    edgeFile = "Interface\\Tooltips\\UI-Tooltip-Border",
    tile = true, tileSize = 16, edgeSize = 12,
    insets = {left = 3, right = 3, top = 3, bottom = 3},
})
listBox:SetBackdropColor(0, 0, 0, 0.5)
listBox:SetBackdropBorderColor(0.5, 0.5, 0.5, 1)

local scroll = CreateFrame("ScrollFrame", "DucielReplayScroll", listBox, "FauxScrollFrameTemplate")
scroll:SetPoint("TOPLEFT", listBox, "TOPLEFT", 4, -4)
scroll:SetPoint("BOTTOMRIGHT", listBox, "BOTTOMRIGHT", -26, 4)

local emptyText = label(listBox, "GameFontDisableSmall", "No recording yet: press Record.")
emptyText:SetPoint("CENTER", listBox, "CENTER", 0, 0)

local list = {}       -- from DucielReplay_List
local selected = nil  -- file name
local rows = {}
local updateList
local updateFightButton -- the benchmark's fight choice (below)

for i = 1, ROWS do
    local r = CreateFrame("Button", nil, listBox)
    r:SetHeight(ROW_H)
    r:SetPoint("TOPLEFT", listBox, "TOPLEFT", 6, -4 - (i - 1) * ROW_H)
    r:SetPoint("RIGHT", listBox, "RIGHT", -28, 0)
    r:SetHighlightTexture("Interface\\QuestFrame\\UI-QuestTitleHighlight", "ADD")
    local sel = r:CreateTexture(nil, "BACKGROUND")
    sel:SetAllPoints(r)
    sel:SetTexture(1, 0.82, 0, 0.25)
    sel:Hide()
    r.sel = sel
    r.left = label(r, "GameFontHighlightSmall")
    r.left:SetPoint("LEFT", r, "LEFT", 4, 0)
    r.left:SetWidth(250)
    r.right = r:CreateFontString(nil, "ARTWORK", "GameFontHighlightSmall")
    r.right:SetJustifyH("RIGHT")
    r.right:SetPoint("RIGHT", r, "RIGHT", -4, 0)
    r:SetScript("OnClick", function()
        if this.file and this.file ~= selected then selected = this.file; fightIndex = 1 end
        updateList()
        updateFightButton()
    end)
    r:SetScript("OnDoubleClick", function()
        if this.file and this.playable then
            selected = this.file
            DucielReplay_Watch()
        end
    end)
    rows[i] = r
end

updateList = function()
    local n = table.getn(list)
    FauxScrollFrame_Update(scroll, n, ROWS, ROW_H)
    local off = FauxScrollFrame_GetOffset(scroll)
    if n == 0 then emptyText:Show() else emptyText:Hide() end
    for i = 1, ROWS do
        local r = rows[i]
        local e = list[i + off]
        if e then
            r.file = e.file
            r.playable = e.playable
            local who = e.character ~= "" and e.character or "?"
            local zone = (e.zone and e.zone ~= "") and ("  |cffaaaaaa" .. e.zone .. "|r") or ""
            r.left:SetText(fileDate(e.file) .. "   " .. who .. zone)
            local info
            if e.recording then
                info = "|cffff4040recording|r"
            elseif e.pending then -- 1.0: read in the background, the list comes again then
                info = "|cff888888reading...|r  " .. megabytes(e.size)
            elseif not e.playable then
                info = "|cff888888no world entry|r  " .. megabytes(e.size)
            else
                info = clock(e.secs) .. "   " .. megabytes(e.size)
                local nf = e.fights and table.getn(e.fights) or 0
                if nf > 0 then info = info .. "   " .. nf .. (nf > 1 and " fights" or " fight") end
            end
            r.right:SetText(info)
            if e.file == selected then r.sel:Show() else r.sel:Hide() end
            r:Show()
        else
            r.file = nil
            r:Hide()
        end
    end
end

scroll:SetScript("OnVerticalScroll", function() FauxScrollFrame_OnVerticalScroll(ROW_H, updateList) end)

local function refreshList()
    if not available() then return end
    list = DucielReplay_List() or {}
    local found = false
    for i = 1, table.getn(list) do
        if list[i].file == selected then found = true end
    end
    if not found then
        selected = nil
        for i = 1, table.getn(list) do
            if list[i].playable then selected = list[i].file; break end
        end
    end
    updateList()
    if updateFightButton then updateFightButton() end
end

local function selectedEntry()
    for i = 1, table.getn(list) do
        if list[i].file == selected then return list[i] end
    end
end

-- Actions on the selected recording.
local watchBtn = button("DucielReplayWatchBtn", win, "Watch", 90)
watchBtn:SetPoint("TOPLEFT", listBox, "BOTTOMLEFT", 4, -8)

local benchBtn = button("DucielReplayBenchBtn", win, "Benchmark", 90)
benchBtn:SetPoint("LEFT", watchBtn, "RIGHT", 6, 0)

local runsBox = CreateFrame("EditBox", "DucielReplayRuns", win, "InputBoxTemplate")
runsBox:SetWidth(28)
runsBox:SetHeight(20)
runsBox:SetPoint("LEFT", benchBtn, "RIGHT", 12, 0)
runsBox:SetAutoFocus(false)
runsBox:SetNumeric(true)
runsBox:SetMaxLetters(2)
runsBox:SetText("6")
runsBox:SetScript("OnEnterPressed", function() this:ClearFocus() end)
runsBox:SetScript("OnEscapePressed", function() this:ClearFocus() end)
local runsLabel = label(win, "GameFontHighlightSmall", "runs")
runsLabel:SetPoint("LEFT", runsBox, "RIGHT", 4, 0)

local refreshBtn = button("DucielReplayRefresh", win, "Refresh", 80)
refreshBtn:SetPoint("TOPRIGHT", listBox, "BOTTOMRIGHT", -4, -8)
refreshBtn:SetScript("OnClick", function() refreshList() end)

-- Delete: to the Recycle Bin, after a confirmation.
local pendingDelete
StaticPopupDialogs["DUCIELREPLAY_DELETE"] = {
    text = "Delete this recording?\n%s\n\nIt goes to the Recycle Bin.",
    button1 = YES or "Yes",
    button2 = NO or "No",
    OnAccept = function()
        if not pendingDelete then return end
        local ok, m = DucielReplay_Delete(pendingDelete)
        msg(m)
        pendingDelete = nil
        refreshList()
    end,
    timeout = 0,
    whileDead = 1,
    hideOnEscape = 1,
}

local deleteBtn = button("DucielReplayDelete", win, "Delete", 64)
deleteBtn:SetPoint("RIGHT", refreshBtn, "LEFT", -6, 0)
deleteBtn:SetScript("OnClick", function()
    local e
    for i = 1, table.getn(list) do
        if list[i].file == selected then e = list[i] end
    end
    if not e then msg("choose a recording first"); return end
    if e.recording then msg("this recording is still being written: stop it first"); return end
    pendingDelete = e.file
    local who = (e.character and e.character ~= "") and ("  " .. e.character) or ""
    StaticPopup_Show("DUCIELREPLAY_DELETE", fileDate(e.file) .. who)
end)

-- Which marked fight the benchmark measures (cycles through the selected recording's).
local fightIndex = 1
local fightBtn = button("DucielReplayFight", win, "Fight: -", 280)
fightBtn:SetPoint("TOPLEFT", watchBtn, "BOTTOMLEFT", 0, -6)
local NO_FIGHTS = {}
local function fightsOf(e) return e and e.fights or NO_FIGHTS end
updateFightButton = function()
    local e = selectedEntry()
    local f = fightsOf(e)
    local n = table.getn(f)
    if fightIndex > n then fightIndex = 1 end
    if n == 0 then
        fightBtn:SetText("Fight: none marked (the first 3 minutes)")
    else
        local x = f[fightIndex]
        local name = (x.name and x.name ~= "") and x.name or "fight"
        fightBtn:SetText(string.format("Fight %d/%d: %s at %s (%s)", fightIndex, n, name, clock(x.t), clock(x.len)))
    end
end
fightBtn:SetScript("OnClick", function()
    local n = table.getn(fightsOf(selectedEntry()))
    if n > 0 then fightIndex = math.mod(fightIndex, n) + 1 end
    updateFightButton()
end)
fightBtn:SetScript("OnEnter", function()
    GameTooltip:SetOwner(this, "ANCHOR_RIGHT")
    GameTooltip:SetText("Benchmarked fight", 1, 1, 1)
    GameTooltip:AddLine("Click to choose which marked fight the benchmark measures.", nil, nil, nil, 1)
    GameTooltip:Show()
end)
fightBtn:SetScript("OnLeave", function() GameTooltip:Hide() end)

local benchStatus = label(win, "GameFontHighlightSmall")
benchStatus:SetPoint("TOPLEFT", fightBtn, "BOTTOMLEFT", 0, -8)
benchStatus:SetWidth(330)

local benchOff = button("DucielReplayBenchOff", win, "Turn off", 80)
benchOff:SetPoint("TOPRIGHT", refreshBtn, "BOTTOMRIGHT", 0, -6)
benchOff:SetScript("OnClick", function()
    local _, m = DucielReplay_Bench(nil, 0)
    msg(m)
end)

local hint = label(win, "GameFontDisableSmall",
    "Watching turns this game into the recording's world until you close the game. " ..
    "Nothing is sent to the server and nothing of the replay is saved.")
hint:SetPoint("BOTTOMLEFT", win, "BOTTOMLEFT", 22, 18)
hint:SetWidth(426)

function DucielReplay_Watch()
    local e = selectedEntry()
    if not e then msg("choose a recording first"); return end
    if not e.playable then msg("this recording has no world entry: it cannot be replayed"); return end
    local ok, m = DucielReplay_Play(e.file)
    msg(m)
    wake()
    if ok then
        win:Hide()
        DucielReplayBar:Show()
    end
end

watchBtn:SetScript("OnClick", function() DucielReplay_Watch() end)
benchBtn:SetScript("OnClick", function()
    local e = selectedEntry()
    if not e then msg("choose a recording first"); return end
    if not e.playable then msg("this recording has no world entry: it cannot be replayed"); return end
    local runs = tonumber(runsBox:GetText()) or 6
    if runs < 1 then runs = 1 end
    -- 0.9.68: the first run (the warm-up) starts at once in this game.
    local ok, m, started = DucielReplay_Bench(e.file, runs, table.getn(fightsOf(e)) > 0 and fightIndex or 1, true)
    msg(m)
    wake()
    if started then
        win:Hide()
        if DucielReplay_Status().benchSession then
            msg("The runs follow each other in this game, then it closes. The first run warms the caches: compare the others.")
        else
            msg("This first run warms the caches, then the game closes: each later login runs the benchmark once " ..
                "and closes the game. Compare the runs after the first.")
        end
    elseif ok then
        msg("Log out and back in (or restart the game): each login runs the benchmark once and closes the game. " ..
            "The first run warms the caches: compare the others.")
    end
end)

recBtn:SetScript("OnClick", function()
    local st = DucielReplay_Status()
    local ok, m = DucielReplay_Record(st.rec == "off" and "start" or "stop")
    msg(m)
    wake()
    refreshList()
end)
markBtn:SetScript("OnClick", function()
    local _, m = DucielReplay_Record("mark")
    msg(m)
end)
markBtn:SetScript("OnEnter", function()
    GameTooltip:SetOwner(this, "ANCHOR_RIGHT")
    GameTooltip:SetText("Marks", 1, 1, 1)
    GameTooltip:AddLine("Mark the start and the end of a fight (boss fights are marked by themselves, see the " ..
        "checkbox). A benchmark measures the fight you choose; watching shows the marks on the time bar.",
        nil, nil, nil, 1)
    GameTooltip:Show()
end)
markBtn:SetScript("OnLeave", function() GameTooltip:Hide() end)
everyCb:SetScript("OnClick", function()
    local _, m = DucielReplay_Record("every", this:GetChecked() and true or false)
    msg(m)
end)

-- 1.0: the window polls ten times a second; its texts are built again only when what they
-- show changed (no new strings while nothing moves).
local recKey, benchKey = {}, {}
local function updateWindow(st)
    if st.rec == "on" then
        local k = recKey
        local secs, mb = math.floor(st.recSecs + 0.5), math.floor(st.recMB * 10 + 0.5)
        if k.rec ~= "on" or k.secs ~= secs or k.mb ~= mb or k.inputs ~= st.recInputs or k.markOpen ~= st.markOpen or
            k.markName ~= st.markName or k.failed ~= st.recFailed then
            k.rec, k.secs, k.mb, k.inputs, k.markOpen, k.markName, k.failed =
                "on", secs, mb, st.recInputs, st.markOpen, st.markName, st.recFailed
            local t = string.format("|cffff4040Recording|r  %s  %s  %d inputs", clock(st.recSecs),
                megabytes(st.recMB * 1048576), st.recInputs)
            if st.markOpen then t = t .. "  |cffffd100fight: " .. ((st.markName and st.markName ~= "") and st.markName or "marked") .. "|r" end
            if st.recFailed then t = t .. "  |cffff0000write errors!|r" end
            recStatus:SetText(t)
        end
        recBtn:SetText("Stop")
        markBtn:Enable()
    elseif st.rec == "armed" then
        recKey.rec = "armed"
        recStatus:SetText("|cffffd100Waiting for a loading screen|r (an instance, a portal, a hearthstone, or log out and in)")
        recBtn:SetText("Cancel")
        markBtn:Disable()
    else
        recKey.rec = "off"
        recStatus:SetText(st.replaying and "A replay is running: nothing is recorded." or "Not recording.")
        recBtn:SetText("Record")
        markBtn:Disable()
    end
    markBtn:SetText(st.markOpen and "Mark end" or "Mark start")
    DucielReplayDB = DucielReplayDB or {}
    autoCb:SetChecked(not DucielReplayDB.noAutoMarks)
    raidCb:SetChecked(DucielReplayDB.autoRaid)
    dungeonCb:SetChecked(DucielReplayDB.autoDungeon)
    everyCb:SetChecked(st.recEvery)
    local k = benchKey
    if st.bench == 1 then
        if not k.on or k.runs ~= st.benchRuns or k.file ~= st.benchFile or k.ab ~= st.benchAB or
            k.session ~= st.benchSession then
            k.on, k.runs, k.file, k.ab, k.session = true, st.benchRuns, st.benchFile, st.benchAB, st.benchSession
            local runs = st.benchRuns > 0 and (st.benchRuns .. " run" .. (st.benchRuns > 1 and "s" or "") .. " left") or "on"
            benchStatus:SetText("|cffffd100Benchmark " .. runs .. "|r: " .. (st.benchFile or "?") ..
                (st.benchAB and ("  A/B " .. st.benchAB) or "") ..
                (st.benchSession and "\nThe next login replays it run after run, then closes the game."
                    or "\nEach login replays it once and closes the game."))
        end
        benchOff:Show()
    else
        if k.on ~= false then benchStatus:SetText(""); k.on = false end
        benchOff:Hide()
    end
    local e = selectedEntry()
    if e and e.playable and not st.replaying then watchBtn:Enable(); benchBtn:Enable()
    else watchBtn:Disable(); benchBtn:Disable() end
    if e and not e.recording then deleteBtn:Enable() else deleteBtn:Disable() end
end

-- --- Replay bar ---------------------------------------------------------------------------

local bar = CreateFrame("Frame", "DucielReplayBar", UIParent)
bar:SetWidth(660)
bar:SetHeight(104)
bar:SetPoint("BOTTOM", UIParent, "BOTTOM", 0, 120)
bar:SetBackdrop({
    bgFile = "Interface\\ChatFrame\\ChatFrameBackground",
    edgeFile = "Interface\\Tooltips\\UI-Tooltip-Border",
    tile = true, tileSize = 16, edgeSize = 14,
    insets = {left = 4, right = 4, top = 4, bottom = 4},
})
bar:SetBackdropColor(0, 0, 0, 0.75)
bar:SetBackdropBorderColor(0.6, 0.6, 0.6, 1)
bar:SetFrameStrata("HIGH")
bar:EnableMouse(true)
bar:SetMovable(true)
bar:RegisterForDrag("LeftButton")
bar:SetScript("OnDragStart", function() this:StartMoving() end)
bar:SetScript("OnDragStop", function() this:StopMovingOrSizing() end)
bar:Hide()

local barTitle = label(bar, "GameFontNormalSmall")
barTitle:SetPoint("TOPLEFT", bar, "TOPLEFT", 12, -10)
barTitle:SetWidth(450)

local closeGame = button("DucielReplayCloseGame", bar, "Close game", 96)
closeGame:SetPoint("TOPRIGHT", bar, "TOPRIGHT", -10, -6)
closeGame:SetScript("OnClick", function() DucielReplay_Control("close") end)
closeGame:SetScript("OnEnter", function()
    GameTooltip:SetOwner(this, "ANCHOR_TOP")
    GameTooltip:SetText("Close game", 1, 1, 1)
    GameTooltip:AddLine("Ends the game at once: the replayed world cannot go back to live play, " ..
        "and nothing of it is saved.", nil, nil, nil, 1)
    GameTooltip:Show()
end)
closeGame:SetScript("OnLeave", function() GameTooltip:Hide() end)

-- 0.9.68: out of the replay without closing the game: a logout to the character screen.
local leaveBtn = button("DucielReplayLeave", bar, "Leave", 70)
leaveBtn:SetPoint("RIGHT", closeGame, "LEFT", -6, 0)
leaveBtn:SetScript("OnClick", function()
    local ok, m = DucielReplay_Control("leave")
    msg(m)
    if ok then Logout() end
end)
leaveBtn:SetScript("OnEnter", function()
    GameTooltip:SetOwner(this, "ANCHOR_TOP")
    GameTooltip:SetText("Leave the replay", 1, 1, 1)
    GameTooltip:AddLine("Logs out to the character screen (as a logout does: at once in a city or an inn, " ..
        "else after 20 s); enter the world again to play. Nothing of the replay is saved, and neither is what " ..
        "addons changed earlier in this game.", nil, nil, nil, 1)
    GameTooltip:Show()
end)
leaveBtn:SetScript("OnLeave", function() GameTooltip:Hide() end)

local progress = CreateFrame("StatusBar", "DucielReplayProgress", bar)
progress:SetPoint("TOPLEFT", bar, "TOPLEFT", 12, -32)
progress:SetPoint("TOPRIGHT", bar, "TOPRIGHT", -12, -32)
progress:SetHeight(14)
progress:SetStatusBarTexture("Interface\\TargetingFrame\\UI-StatusBar")
progress:SetStatusBarColor(0.2, 0.6, 1)
progress:SetMinMaxValues(0, 1)
progress:EnableMouse(true)
local progressBg = progress:CreateTexture(nil, "BACKGROUND")
progressBg:SetAllPoints(progress)
progressBg:SetTexture(0.15, 0.15, 0.15, 0.9)
local seekMarker = progress:CreateTexture(nil, "OVERLAY")
seekMarker:SetWidth(2)
seekMarker:SetHeight(18)
seekMarker:SetTexture(1, 1, 1, 0.9)
seekMarker:Hide()
local timeText = progress:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
timeText:SetPoint("CENTER", progress, "CENTER", 0, 0)

local markTicks = {}
local function tick(i)
    if not markTicks[i] then
        local t = progress:CreateTexture(nil, "OVERLAY")
        t:SetWidth(2)
        t:SetHeight(14)
        t:SetTexture(1, 0.82, 0, 1)
        markTicks[i] = t
    end
    return markTicks[i]
end

local lastStatus

local function control(cmd, arg)
    local ok, m = DucielReplay_Control(cmd, arg)
    if not ok and m and m ~= "" then msg(m) end
    return ok
end

progress:SetScript("OnMouseDown", function()
    local st = lastStatus
    if not st or not st.len or st.len <= 0 then return end
    local x = GetCursorPosition() / this:GetEffectiveScale()
    local f = (x - this:GetLeft()) / this:GetWidth()
    if f < 0 then f = 0 elseif f > 1 then f = 1 end
    control("seek", f * st.len)
end)
progress:SetScript("OnEnter", function()
    GameTooltip:SetOwner(this, "ANCHOR_TOP")
    GameTooltip:SetText("Click to go there", 1, 1, 1)
    GameTooltip:AddLine("Ahead: played fast. Back, or far ahead: the world is rebuilt as it was there " ..
        "(a short loading screen). Yellow ticks are marks.", nil, nil, nil, 1)
    GameTooltip:Show()
end)
progress:SetScript("OnLeave", function() GameTooltip:Hide() end)

local function jump(d)
    if lastStatus then control("seek", math.max(0, (lastStatus.t or 0) + d)) end
end

local back30 = button("DucielReplayBack30", bar, "-30 s", 46)
back30:SetPoint("TOPLEFT", progress, "BOTTOMLEFT", 0, -8)
back30:SetScript("OnClick", function() jump(-30) end)

local back10 = button("DucielReplayBack10", bar, "-10 s", 46)
back10:SetPoint("LEFT", back30, "RIGHT", 3, 0)
back10:SetScript("OnClick", function() jump(-10) end)

local pauseBtn = button("DucielReplayPause", bar, "Pause", 60)
pauseBtn:SetPoint("LEFT", back10, "RIGHT", 3, 0)
pauseBtn:SetScript("OnClick", function()
    if lastStatus and lastStatus.paused then control("resume") else control("pause") end
end)

local fwd10 = button("DucielReplayFwd10", bar, "+10 s", 46)
fwd10:SetPoint("LEFT", pauseBtn, "RIGHT", 3, 0)
fwd10:SetScript("OnClick", function() jump(10) end)

local fwd30 = button("DucielReplayFwd30", bar, "+30 s", 46)
fwd30:SetPoint("LEFT", fwd10, "RIGHT", 3, 0)
fwd30:SetScript("OnClick", function() jump(30) end)

local prevMark = button("DucielReplayPrevMark", bar, "< Mark", 56)
prevMark:SetPoint("LEFT", fwd30, "RIGHT", 3, 0)
prevMark:SetScript("OnClick", function()
    local st = lastStatus
    if not st or not st.marks then return end
    for i = table.getn(st.marks), 1, -1 do
        if st.marks[i] < st.t - 2 then control("seek", st.marks[i]); return end
    end
    msg("no mark before")
end)

local nextMark = button("DucielReplayNextMark", bar, "Mark >", 56)
nextMark:SetPoint("LEFT", prevMark, "RIGHT", 3, 0)
nextMark:SetScript("OnClick", function()
    local st = lastStatus
    if not st or not st.marks then return end
    for i = 1, table.getn(st.marks) do
        if st.marks[i] > st.t + 0.5 then control("seek", st.marks[i]); return end
    end
    msg("no mark ahead")
end)

local SPEEDS = {1, 2, 4, 0.5}
local speedBtn = button("DucielReplaySpeed", bar, "x1", 38)
speedBtn:SetPoint("LEFT", nextMark, "RIGHT", 3, 0)
speedBtn:SetScript("OnClick", function()
    local cur = lastStatus and lastStatus.speed or 1
    local nxt = SPEEDS[1]
    for i = 1, table.getn(SPEEDS) do
        if SPEEDS[i] == cur then nxt = SPEEDS[math.mod(i, table.getn(SPEEDS)) + 1] end
    end
    control("speed", nxt)
end)

-- The player's own movement keys for the freecam (DLL: "F:Z,UP;B:S;L:Q,A;R:D;U:SPACE").
local function keysOf(actions)
    local out = {}
    for i = 1, table.getn(actions) do
        local k1, k2 = GetBindingKey(actions[i])
        if k1 then table.insert(out, k1) end
        if k2 then table.insert(out, k2) end
    end
    return table.concat(out, ",")
end
local function freecamKeys()
    return "F:" .. keysOf({"MOVEFORWARD"}) .. ";B:" .. keysOf({"MOVEBACKWARD"}) ..
        ";L:" .. keysOf({"STRAFELEFT", "TURNLEFT"}) .. ";R:" .. keysOf({"STRAFERIGHT", "TURNRIGHT"}) ..
        ";U:" .. keysOf({"JUMP"})
end

local freecamBtn = button("DucielReplayFreecam", bar, "Freecam", 64)
freecamBtn:SetPoint("LEFT", speedBtn, "RIGHT", 3, 0)
freecamBtn:SetScript("OnClick", function()
    local on = not (lastStatus and lastStatus.freecam)
    local ok, m = DucielReplay_Control("freecam", on, freecamKeys())
    msg(m)
end)
freecamBtn:SetScript("OnEnter", function()
    GameTooltip:SetOwner(this, "ANCHOR_TOP")
    GameTooltip:SetText("Freecam", 1, 1, 1)
    GameTooltip:AddLine("First person. Your movement keys move the camera, Space: up, Ctrl: down, Shift: " ..
        "faster; drag with the mouse to look around. Works while paused. Only what the recording had " ..
        "around you is there.", nil, nil, nil, 1)
    GameTooltip:Show()
end)
freecamBtn:SetScript("OnLeave", function() GameTooltip:Hide() end)

-- Keys held by the recorded player (from its movement flags; default bindings shown).
local KEYS = {
    {"Q", 4, 0, 1}, {"W", 1, 1, 1}, {"E", 8, 2, 1},
    {"A", 16, 0, 0}, {"S", 2, 1, 0}, {"D", 32, 2, 0},
}
local keyBox = CreateFrame("Frame", nil, bar)
keyBox:SetWidth(3 * 20 + 46)
keyBox:SetHeight(40)
keyBox:SetPoint("TOPRIGHT", progress, "BOTTOMRIGHT", 0, -6)
local keyCells = {}
local function keyCell(text, x, y, w)
    local c = CreateFrame("Frame", nil, keyBox)
    c:SetWidth(w or 18)
    c:SetHeight(18)
    c:SetPoint("BOTTOMLEFT", keyBox, "BOTTOMLEFT", x, y)
    local bg = c:CreateTexture(nil, "BACKGROUND")
    bg:SetAllPoints(c)
    bg:SetTexture(0.25, 0.25, 0.25, 0.9)
    c.bg = bg
    local fs = c:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    fs:SetPoint("CENTER", c, "CENTER", 0, 0)
    fs:SetText(text)
    return c
end
for i = 1, table.getn(KEYS) do
    local k = KEYS[i]
    local c = keyCell(k[1], k[3] * 20, k[4] * 20)
    c.mask = k[2]
    keyCells[i] = c
end
local jumpCell = keyCell("Jump", 3 * 20 + 2, 0, 44)
jumpCell.mask = 24576 -- jumping 0x2000 + falling 0x4000
keyCells[table.getn(keyCells) + 1] = jumpCell
local swimCell = keyCell("Swim", 3 * 20 + 2, 20, 44)
swimCell.mask = 2097152 -- swimming 0x200000
keyCells[table.getn(keyCells) + 1] = swimCell

local function updateKeys(flags)
    flags = flags or 0
    for i = 1, table.getn(keyCells) do
        local c = keyCells[i]
        local on = math.mod(math.floor(flags / c.mask), 2) == 1
        if c.mask == 24576 then on = math.mod(math.floor(flags / 8192), 4) > 0 end
        if on then c.bg:SetTexture(1, 0.82, 0, 0.9) else c.bg:SetTexture(0.25, 0.25, 0.25, 0.9) end
    end
end

-- Recorded actions: a feed above the bar, newest at the bottom.
local FEED = 8
local feed = CreateFrame("Frame", "DucielReplayFeed", UIParent)
feed:SetWidth(300)
feed:SetHeight(FEED * 18)
feed:SetPoint("BOTTOMLEFT", bar, "TOPLEFT", 0, 6)
feed:Hide()
local feedLines = {}
for i = 1, FEED do
    local l = CreateFrame("Frame", nil, feed)
    l:SetWidth(300)
    l:SetHeight(18)
    l:SetPoint("BOTTOMLEFT", feed, "BOTTOMLEFT", 0, (i - 1) * 18)
    l.icon = l:CreateTexture(nil, "ARTWORK")
    l.icon:SetWidth(16)
    l.icon:SetHeight(16)
    l.icon:SetPoint("LEFT", l, "LEFT", 0, 0)
    l.text = l:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    l.text:SetPoint("LEFT", l.icon, "RIGHT", 4, 0)
    l.text:SetJustifyH("LEFT")
    l.text:SetShadowOffset(1, -1)
    feedLines[i] = l
end
local feedItems = {} -- {t, icon, text}, newest last
local QUESTION = "Interface\\Icons\\INV_Misc_QuestionMark"

local function spellText(id)
    if SpellInfo then
        local name, rank, icon = SpellInfo(id)
        if name then
            if rank and rank ~= "" then name = name .. " (" .. rank .. ")" end
            return name, icon
        end
    end
    return "spell " .. id, QUESTION
end

local function unitText(guid)
    if not guid then return "?" end
    local ok, name = pcall(UnitName, guid) -- SuperWoW takes GUIDs as unit names
    if ok and name and name ~= "" and name ~= UNKNOWNOBJECT then return name end
    return "unit " .. string.sub(guid, -6)
end

-- CMSG_USE_ITEM: bag 255 = the character's own slots (0-18 equipped, 23-38 backpack), 19-22 bags.
local function itemText(bag, slot)
    local link, icon
    if bag == 255 and slot <= 18 then
        link = GetInventoryItemLink("player", slot + 1)
        icon = GetInventoryItemTexture("player", slot + 1)
    elseif bag == 255 and slot >= 23 and slot <= 38 then
        link = GetContainerItemLink(0, slot - 22)
        icon = GetContainerItemInfo(0, slot - 22)
    elseif bag >= 19 and bag <= 22 then
        link = GetContainerItemLink(bag - 18, slot + 1)
        icon = GetContainerItemInfo(bag - 18, slot + 1)
    end
    return link or "an item", icon or QUESTION
end

local function describe(e)
    local k = e.kind
    if k == "cast" then local n, i = spellText(e.id); return "|cffffffffCast|r " .. n, i end
    if k == "cancelcast" then local n, i = spellText(e.id); return "|cffaaaaaaStop casting|r " .. n, i end
    if k == "cancelaura" then local n, i = spellText(e.id); return "|cffaaaaaaCancel|r " .. n, i end
    if k == "target" then
        if not e.guid or e.guid == "0x0000000000000000" then return "|cffaaaaaaClear target|r", "Interface\\Icons\\Ability_Hunter_SniperShot" end
        return "|cffffffffTarget|r " .. unitText(e.guid), "Interface\\Icons\\Ability_Hunter_SniperShot"
    end
    if k == "attack" then return "|cffffffffAttack|r " .. unitText(e.guid), "Interface\\Icons\\INV_Sword_04" end
    if k == "stopattack" then return "|cffaaaaaaStop attacking|r", "Interface\\Icons\\INV_Sword_04" end
    if k == "item" then local n, i = itemText(e.bag, e.slot); return "|cffffffffUse|r " .. n, i end
    if k == "use" then return "|cffffffffUse|r " .. unitText(e.guid), "Interface\\Icons\\INV_Misc_Gear_01" end
    if k == "pet" then
        local spell = math.mod(e.id, 16777216)
        if spell > 10 then local n, i = spellText(spell); return "|cffffffffPet:|r " .. n, i end
        return "|cffffffffPet command|r", "Interface\\Icons\\Ability_Hunter_BeastCall"
    end
    if k == "markstart" then return "|cffffd100Mark: window start|r", "Interface\\Icons\\INV_Misc_PocketWatch_01" end
    if k == "markstop" then return "|cffffd100Mark: window end|r", "Interface\\Icons\\INV_Misc_PocketWatch_01" end
    return nil
end

local function updateFeed()
    local n = table.getn(feedItems)
    for i = 1, FEED do
        local l = feedLines[i]
        local it = feedItems[n - i + 1]
        if it then
            l.icon:SetTexture(it.icon)
            l.text:SetText("|cff888888" .. clock(it.t) .. "|r  " .. it.text)
            l:Show()
        else
            l:Hide()
        end
    end
end

local eventSeq = 0
local function pollEvents()
    local events, last = DucielReplay_Events(eventSeq)
    if not events then return end
    eventSeq = last or eventSeq
    local added = false
    for i = 1, table.getn(events) do
        local text, icon = describe(events[i])
        if text then
            table.insert(feedItems, {t = events[i].t, text = text, icon = icon or QUESTION})
            added = true
        end
    end
    while table.getn(feedItems) > FEED do table.remove(feedItems, 1) end
    if added then updateFeed() end
end

local lastRewinds = 0
local BAR_BUTTONS = {back30, back10, pauseBtn, fwd10, fwd30, prevMark, nextMark, speedBtn, freecamBtn}
-- 1.0: as the window, texts built again only when what they show changed.
local bk = {}
local function barTitleChanged(st)
    local seekS = st.seekTo and math.floor(st.seekTo + 0.5) or -1
    local tS = st.rewinding and math.floor((st.t or 0) + 0.5) or -1
    if bk.watch == st.watch and bk.playFile == st.playFile and bk.leaving == st.leaving and bk.play == st.play and
        bk.msg == st.msg and bk.loadingMap == st.loadingMap and bk.rewinding == st.rewinding and bk.seekS == seekS and
        bk.tS == tS and bk.seeking == st.seeking and bk.paused == st.paused and bk.speed == st.speed and
        bk.benchSession == st.benchSession and bk.benchRuns == st.benchRuns and bk.variant == st.variant then
        return false
    end
    bk.watch, bk.playFile, bk.leaving, bk.play, bk.msg, bk.loadingMap, bk.rewinding, bk.seekS = st.watch,
        st.playFile, st.leaving, st.play, st.msg, st.loadingMap, st.rewinding, seekS
    bk.tS, bk.seeking, bk.paused, bk.speed, bk.benchSession, bk.benchRuns, bk.variant = tS, st.seeking, st.paused,
        st.speed, st.benchSession, st.benchRuns, st.variant
    return true
end
local function updateBar(st)
    lastStatus = st
    local len = st.len or 0
    local t = st.t or 0
    if t < 0 then t = 0 end
    progress:SetMinMaxValues(0, len > 0 and len or 1)
    progress:SetValue(t)
    if barTitleChanged(st) then
        local what = st.watch and "Watching" or "Benchmark"
        local state
        if st.leaving then state = "|cffffd100logging out|r (the character screen next)"
        elseif st.play == "done" then state = "|cff40ff40ended|r"
        elseif st.play == "failed" then state = "|cffff4040failed|r: " .. (st.msg or "")
        elseif st.play == "entry" or st.loadingMap then state = "|cffffd100loading the map|r"
        elseif st.rewinding then state = "|cffffd100rewinding to " .. clock(st.seekTo) .. "|r (" .. clock(st.t) .. ")"
        elseif st.seeking then state = "|cffffd100going to " .. clock(st.seekTo) .. "|r"
        elseif st.paused then state = "|cffffd100paused|r"
        else
            local more = st.benchSession and (st.benchRuns or 0) > 0
            state = st.watch and ("playing x" .. (st.speed or 1)) or
                ("measuring frame times" .. (st.variant and (", " .. st.variant) or "") ..
                 (more and (" (" .. st.benchRuns .. " more run" .. (st.benchRuns > 1 and "s" or "") .. " after this one)")
                       or " (the game closes at the end)"))
        end
        barTitle:SetText(what .. "  |cffffffff" .. fileDate(st.playFile) .. "|r   " .. state)
    end
    local tS, lenS = math.floor(t + 0.5), math.floor(len + 0.5)
    if bk.timeS ~= tS or bk.lenS ~= lenS then
        bk.timeS, bk.lenS = tS, lenS
        timeText:SetText(clock(t) .. " / " .. clock(len))
    end
    if st.seeking and st.seekTo and len > 0 then
        seekMarker:ClearAllPoints()
        seekMarker:SetPoint("CENTER", progress, "LEFT", progress:GetWidth() * st.seekTo / len, 0)
        seekMarker:Show()
    else
        seekMarker:Hide()
    end
    local nm = st.marks and table.getn(st.marks) or 0
    for i = 1, nm do
        local tk = tick(i)
        tk:ClearAllPoints()
        tk:SetPoint("CENTER", progress, "LEFT", len > 0 and progress:GetWidth() * st.marks[i] / len or 0, 0)
        tk:Show()
    end
    for i = nm + 1, table.getn(markTicks) do markTicks[i]:Hide() end
    local live = st.watch and (st.play == "playing" or st.play == "done") and not st.loadingMap and not st.leaving
    if st.watch then leaveBtn:Show() else leaveBtn:Hide() end
    if st.watch and not st.loadingMap then leaveBtn:Enable() else leaveBtn:Disable() end
    for i = 1, table.getn(BAR_BUTTONS) do
        local b = BAR_BUTTONS[i]
        if live then b:Enable() else b:Disable() end
        if st.watch then b:Show() else b:Hide() end
    end
    pauseBtn:SetText(st.paused and "Play" or "Pause")
    if bk.speedText ~= st.speed then bk.speedText = st.speed; speedBtn:SetText("x" .. (st.speed or 1)) end
    freecamBtn:SetText(st.freecam and "|cff40ff40Freecam|r" or "Freecam")
    if st.rewinds ~= lastRewinds then -- the actions feed starts again with the rewound world
        lastRewinds = st.rewinds
        feedItems = {}
        updateFeed()
    end
    if st.watch then keyBox:Show(); feed:Show() else keyBox:Hide(); feed:Hide() end
    updateKeys(st.moveFlags)
end

-- --- Minimap button -----------------------------------------------------------------------
-- Left-click: the window (the bar during a replay). Right-click: record / stop. Drag: move.

local function toggleMain()
    if not available() then
        msg("not available: ducielperf.dll is not loaded, or replay=0 in ducielperf.cfg")
        return
    end
    local st = DucielReplay_Status()
    if st.replaying then
        if DucielReplayBar:IsShown() then DucielReplayBar:Hide() else DucielReplayBar:Show() end
    elseif win:IsShown() then
        win:Hide()
    else
        win:Show()
    end
end

local mm = CreateFrame("Button", "DucielReplayMinimapButton", Minimap)
mm:SetWidth(31)
mm:SetHeight(31)
mm:SetFrameStrata("MEDIUM")
mm:SetFrameLevel(8)
mm:SetHighlightTexture("Interface\\Minimap\\UI-Minimap-ZoomButton-Highlight")
mm:RegisterForClicks("LeftButtonUp", "RightButtonUp")
mm:RegisterForDrag("LeftButton")
local mmIcon = mm:CreateTexture(nil, "BACKGROUND")
mmIcon:SetTexture("Interface\\Icons\\INV_Misc_Spyglass_03")
mmIcon:SetWidth(20)
mmIcon:SetHeight(20)
mmIcon:SetTexCoord(0.06, 0.94, 0.06, 0.94)
mmIcon:SetPoint("TOPLEFT", mm, "TOPLEFT", 6, -5)
local mmBorder = mm:CreateTexture(nil, "OVERLAY")
mmBorder:SetTexture("Interface\\Minimap\\MiniMap-TrackingBorder")
mmBorder:SetWidth(53)
mmBorder:SetHeight(53)
mmBorder:SetPoint("TOPLEFT", mm, "TOPLEFT", 0, 0)
local mmDot = mm:CreateTexture(nil, "OVERLAY") -- red while recording
mmDot:SetTexture(1, 0.15, 0.15, 1)
mmDot:SetWidth(6)
mmDot:SetHeight(6)
mmDot:SetPoint("BOTTOMRIGHT", mm, "BOTTOMRIGHT", -7, 7)
mmDot:Hide()

local function placeMinimapButton(angle)
    local r = 80
    local a = math.rad(angle or 200)
    mm:ClearAllPoints()
    mm:SetPoint("CENTER", Minimap, "CENTER", r * math.cos(a), r * math.sin(a))
end
placeMinimapButton(200)

mm:SetScript("OnClick", function()
    if arg1 == "RightButton" and available() then
        local st = DucielReplay_Status()
        local _, m = DucielReplay_Record(st.rec == "off" and "start" or "stop")
        msg(m)
        wake()
        if win:IsShown() then refreshList() end
    else
        toggleMain()
    end
end)
mm:SetScript("OnDragStart", function() this.dragging = true end)
mm:SetScript("OnDragStop", function()
    this.dragging = false
    if this.angle then
        DucielReplayDB = DucielReplayDB or {}
        DucielReplayDB.minimapAngle = math.floor(this.angle)
    end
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
mm:SetScript("OnEnter", function()
    GameTooltip:SetOwner(this, "ANCHOR_LEFT")
    GameTooltip:SetText("DucielReplay", 1, 1, 1)
    if available() then
        local st = DucielReplay_Status()
        if st.rec == "on" then GameTooltip:AddLine("|cffff4040Recording|r " .. clock(st.recSecs))
        elseif st.rec == "armed" then GameTooltip:AddLine("|cffffd100Recording at the next loading screen|r")
        elseif st.replaying then GameTooltip:AddLine("Replay: " .. fileDate(st.playFile)) end
    end
    GameTooltip:AddLine("Left-click: recordings and replays", 0.8, 0.8, 0.8)
    GameTooltip:AddLine("Right-click: record / stop", 0.8, 0.8, 0.8)
    GameTooltip:AddLine("Drag: move this button", 0.8, 0.8, 0.8)
    GameTooltip:Show()
end)
mm:SetScript("OnLeave", function() GameTooltip:Hide() end)

local loader = CreateFrame("Frame")
loader:RegisterEvent("VARIABLES_LOADED")
loader:SetScript("OnEvent", function()
    DucielReplayDB = DucielReplayDB or {}
    placeMinimapButton(DucielReplayDB.minimapAngle or 200)
    if DucielReplayDB.minimapHidden then mm:Hide() end
end)

-- --- Polling, notes, slash command ----------------------------------------------------------

local noted = {serial = -1, character = false, zone = ""}

-- Automatic boss fight marks: a fight starts when the group is in combat with a boss
-- ("worldboss": the raid bosses), named after it, and ends when nobody in the group
-- has been in combat for 3 seconds (a kill or a wipe).
local auto = {open = false, quiet = 0, last = 0}
-- The player (or its target) and the group's members (or their targets), and how many: the unit
-- names are made once (1.0: no new table or string per check).
local PARTY, PARTY_T, RAID, RAID_T = {"player"}, {"target"}, {"player"}, {"target"}
for i = 1, 4 do PARTY[i + 1] = "party" .. i; PARTY_T[i + 1] = "party" .. i .. "target" end
for i = 1, 40 do RAID[i + 1] = "raid" .. i; RAID_T[i + 1] = "raid" .. i .. "target" end
local function groupUnits(targets)
    local raid = GetNumRaidMembers and GetNumRaidMembers() or 0
    if raid > 0 then return targets and RAID_T or RAID, 1 + math.min(raid, 40) end
    local party = GetNumPartyMembers and GetNumPartyMembers() or 0
    return targets and PARTY_T or PARTY, 1 + math.min(party, 4)
end
local function bossInCombat()
    local units, n = groupUnits(true)
    for i = 1, n do
        local u = units[i]
        if UnitExists(u) and UnitClassification(u) == "worldboss" and UnitAffectingCombat(u) and not UnitIsDead(u) then
            return UnitName(u)
        end
    end
end
local function groupInCombat()
    local units, n = groupUnits(false)
    for i = 1, n do
        if UnitAffectingCombat(units[i]) then return true end
    end
    return false
end
local function autoMarks(st, now)
    if st.rec ~= "on" or (DucielReplayDB and DucielReplayDB.noAutoMarks) then auto.open = false; return end
    if now - auto.last < 1 then return end
    auto.last = now
    if auto.open and not st.markOpen then auto.open = false end -- ended by hand
    if not auto.open then
        local boss = bossInCombat()
        if boss then
            local ok, m = DucielReplay_Record("mark", "start", boss)
            if ok then auto.open = true; auto.quiet = 0; msg(m) end
        end
    elseif groupInCombat() then
        auto.quiet = 0
    else
        auto.quiet = auto.quiet + 1
        if auto.quiet >= 3 then
            local _, m = DucielReplay_Record("mark", "stop")
            auto.open = false
            msg(m)
        end
    end
end

-- Recording raids and dungeons by themselves (the "Record raids" / "Record dungeons"
-- checkboxes). The addon starts a recording when the player is in an instance of a
-- checked kind and nothing records yet, and stops only a recording it started itself:
-- once the player is alive outside the instance for AUTO_LEAVE seconds. Dead or a ghost
-- outside it (released at the graveyard, running back) never counts; after a death
-- outside (a spirit healer's resurrection) the player has AUTO_RETURN seconds to get
-- back in. Stopped by hand inside: not started again until the player leaves alive.
local AUTO_LEAVE, AUTO_RETURN = 10, 300
local inst = {owned = false, held = false, outSince = nil, diedOutside = false, last = 0}
local function instanceKind()
    if not IsInInstance then return nil end
    local inside, kind = IsInInstance()
    if inside and (kind == "raid" or kind == "party") then return kind end
end
local function autoInstance(st, now)
    if st.replaying then inst.owned, inst.held = false, false; return end
    if now - inst.last < 1 then return end
    inst.last = now
    local kind = instanceKind()
    local dead = UnitIsDeadOrGhost and UnitIsDeadOrGhost("player") and true or false
    if inst.owned and st.rec == "off" then -- stopped by hand (or the DLL closed it)
        inst.owned = false
        inst.held = kind ~= nil or dead
    end
    if kind then
        inst.outSince, inst.diedOutside = nil, false
        local db = DucielReplayDB
        local wanted = db and ((kind == "raid" and db.autoRaid) or (kind == "party" and db.autoDungeon))
        if inst.owned or inst.held or st.rec ~= "off" or not wanted then return end
        local ok, m = DucielReplay_Record("start")
        wake()
        if ok then inst.owned = true else inst.held = true end -- refused: not every second
        msg((kind == "raid" and "raid: " or "dungeon: ") .. (m or ""))
        return
    end
    if dead then -- released outside, running back: keep recording
        inst.outSince, inst.diedOutside = nil, inst.owned or inst.diedOutside
        return
    end
    inst.held = false
    if not inst.owned then return end
    inst.outSince = inst.outSince or now
    if now - inst.outSince >= (inst.diedOutside and AUTO_RETURN or AUTO_LEAVE) then
        local _, m = DucielReplay_Record("stop")
        inst.owned, inst.outSince, inst.diedOutside = false, nil, false
        msg("left the instance: " .. (m or ""))
    end
end

local function writeNotes(st)
    if st.rec ~= "on" then return end
    if noted.serial ~= st.recSerial then
        noted.serial = st.recSerial
        noted.character = false
        noted.zone = ""
    end
    if not noted.character then
        local name = UnitName("player")
        if name and name ~= "" and name ~= UNKNOWNOBJECT then
            local realm = GetCVar and GetCVar("realmName") or ""
            DucielReplay_Record("note", 1, (realm ~= "" and (name .. " - " .. realm)) or name)
            noted.character = true
        end
    end
    local zone = GetRealZoneText and GetRealZoneText() or ""
    if zone and zone ~= "" and zone ~= noted.zone then
        DucielReplay_Record("note", 2, zone)
        noted.zone = zone
    end
end

-- Polled on the DLL's real clock: while a watch replay is paused, the game's own
-- time (GetTime, OnUpdate's elapsed) stands still.
local poll = CreateFrame("Frame")
local wasRec, listSeen, pollEvery = nil, nil, POLL
local function realTime() return DucielReplay_RealTime and DucielReplay_RealTime() or GetTime() end

-- Freecam keys go to the camera, not to the game, unless something is being typed.
local function typing()
    if GetCurrentKeyBoardFocus and GetCurrentKeyBoardFocus() then return true end
    return ChatFrameEditBox and ChatFrameEditBox:IsVisible() and true or false
end

poll:SetScript("OnUpdate", function()
    if not available() then return end
    local now = realTime()
    if now - lastPoll < pollEvery then return end
    lastPoll = now
    local st = DucielReplay_Status(stBuf)
    if st.freecam then DucielReplay_Control("freecamkeys", not typing()) end
    writeNotes(st)
    autoMarks(st, now)
    autoInstance(st, now)
    if st.replaying then
        if not bar:IsShown() then bar:Show() end
        if st.watch and st.eventSeq ~= eventSeq then pollEvents() end
        updateBar(st)
    end
    -- The list again when a recording starts or ends, or the DLL read a recording (listSeq).
    if win:IsShown() and ((wasRec ~= nil and wasRec ~= st.rec) or st.listSeq ~= listSeen) then refreshList() end
    wasRec, listSeen = st.rec, st.listSeq
    if st.rec == "on" then mmDot:Show() else mmDot:Hide() end
    if win:IsShown() then updateWindow(st) end
    -- When the next poll: a benchmark, as little UI work as possible; nothing recorded, played or
    -- shown, once a second (1.0: wake() brings the fast one back at once).
    if st.replaying then pollEvery = st.watch and POLL or 1
    elseif st.rec ~= "off" or win:IsShown() then pollEvery = POLL
    else pollEvery = IDLE_POLL end
end)

win:SetScript("OnShow", function()
    wake()
    refreshList()
    if available() then updateWindow(DucielReplay_Status(stBuf)) end
end)

SLASH_DUCIELREPLAY1 = "/replay"
SLASH_DUCIELREPLAY2 = "/dreplay"
SlashCmdList["DUCIELREPLAY"] = function(text)
    if not available() then
        msg("not available: ducielperf.dll is not loaded, or replay=0 in ducielperf.cfg")
        return
    end
    local raw = text or ""
    text = string.lower(raw)
    local st = DucielReplay_Status()
    if text == "record" or text == "start" then
        local _, m = DucielReplay_Record("start"); msg(m)
    elseif text == "stop" then
        local _, m = DucielReplay_Record("stop"); msg(m)
    elseif text == "mark" or string.find(text, "^mark%s") then
        local _, _, how, name = string.find(raw, "^%s*%a+%s*(%a*)%s*(.-)%s*$")
        how = string.lower(how or "")
        local _, m
        if how == "start" then _, m = DucielReplay_Record("mark", "start", name ~= "" and name or nil)
        elseif how == "stop" or how == "end" then _, m = DucielReplay_Record("mark", "stop")
        else _, m = DucielReplay_Record("mark") end
        msg(m)
    elseif text == "pause" then
        control(st.paused and "resume" or "pause")
    elseif text == "freecam" then
        local _, m = DucielReplay_Control("freecam", not st.freecam, freecamKeys()); msg(m)
    elseif text == "minimap" then
        DucielReplayDB = DucielReplayDB or {}
        DucielReplayDB.minimapHidden = mm:IsShown() and true or nil
        if DucielReplayDB.minimapHidden then mm:Hide() else mm:Show() end
    else
        toggleMain()
    end
    wake()
end
