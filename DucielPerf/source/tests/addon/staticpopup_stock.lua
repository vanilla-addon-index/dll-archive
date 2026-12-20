-- Stand-ins for the client's popups and Escape key, with the code of OctoWoW's
-- StaticPopup.lua and UIParent.lua (Interface\FrameXML in patch-4.mpq) that the
-- esc_requests section relies on. Loaded after wow_mock.lua, before DucielPerf.lua.

CALLS = {} -- what reached the server or the rest of the Escape key
local function call(name) return function() table.insert(CALLS, name) end end

STATICPOPUP_NUMDIALOGS = 4
StaticPopup_DisplayedFrames = {}

local function rez()
    return { button1 = "Accept", button2 = "Decline", OnAccept = call("AcceptResurrect"),
        OnCancel = call("DeclineResurrect"), timeout = 60, hideOnEscape = 1 }
end
StaticPopupDialogs = {
    RESURRECT = rez(),
    RESURRECT_NO_SICKNESS = rez(),
    RESURRECT_NO_TIMER = rez(),
    AREA_SPIRIT_HEAL = { button1 = "Cancel", OnAccept = call("CancelAreaSpiritHeal"), hideOnEscape = 1 },
    CONFIRM_SUMMON = { button1 = "Accept", button2 = "Cancel", OnAccept = call("ConfirmSummon"), hideOnEscape = 1 },
    PARTY_INVITE = { OnAccept = call("AcceptGroup"), OnCancel = call("DeclineGroup"), hideOnEscape = 1 },
    TRADE = { OnAccept = call("BeginTrade"), OnCancel = call("CancelTrade"), hideOnEscape = 1 },
    DUEL_REQUESTED = { OnAccept = call("AcceptDuel"), OnCancel = call("CancelDuel"), hideOnEscape = 1 },
    DELETE_ITEM = { OnAccept = call("DeleteCursorItem"), OnCancel = call("ClearCursor"), hideOnEscape = 1 },
    DEATH = { OnAccept = call("RepopMe") },
}

local Popup = {}
Popup.__index = Popup
function Popup.IsShown(self) return self.shown and 1 or nil end
function Popup.Hide(self)
    self.shown = false
    for i, f in ipairs(StaticPopup_DisplayedFrames) do
        if f == self then table.remove(StaticPopup_DisplayedFrames, i) break end
    end
end
for i = 1, STATICPOPUP_NUMDIALOGS do setglobal("StaticPopup" .. i, setmetatable({}, Popup)) end

function StaticPopup_Show(which)
    local info = StaticPopupDialogs[which]
    for i = 1, STATICPOPUP_NUMDIALOGS do
        local dialog = getglobal("StaticPopup" .. i)
        if not dialog:IsShown() then
            dialog.which = which
            dialog.timeleft = info.timeout or 0
            dialog.hideOnEscape = info.hideOnEscape
            dialog.shown = true
            table.insert(StaticPopup_DisplayedFrames, dialog)
            return dialog
        end
    end
end

function StaticPopup_OnClick(dialog, index)
    local info = StaticPopupDialogs[dialog.which]
    local f = info.OnCancel
    if index == 1 then f = info.OnAccept end
    if f then f(dialog.data, "clicked") end
    dialog:Hide()
end

-- The end of StaticPopup_OnUpdate: the time limit.
function StaticPopup_Expire(dialog)
    local OnCancel = StaticPopupDialogs[dialog.which].OnCancel
    if OnCancel then OnCancel(dialog.data, "timeout") end
    dialog:Hide()
end

function StaticPopup_EscapePressed()
    local closed = nil
    local shown = {}
    for _, frame in pairs(StaticPopup_DisplayedFrames) do table.insert(shown, frame) end
    for _, frame in pairs(shown) do
        if frame:IsShown() and frame.hideOnEscape then
            local OnCancel = StaticPopupDialogs[frame.which].OnCancel
            if OnCancel then OnCancel(frame.data, "clicked") end
            frame:Hide()
            closed = 1
        end
    end
    return closed
end

-- The rest of the key: one thing at a time, as ToggleGameMenu does.
ESC_REST = {}
function ToggleGameMenu()
    if StaticPopup_EscapePressed() then return end
    table.insert(CALLS, table.remove(ESC_REST, 1) or "GameMenu")
end
