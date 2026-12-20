-- esc_requests: Escape leaves the resurrection and summon popups alone and does
-- the rest of its work; buttons, time limit and other popups are unchanged; off
-- (live), the game's behaviour. Runs after wow_mock.lua, staticpopup_stock.lua
-- and DucielPerf.lua.

local function check(cond, text) assert(cond, "test_escrequests: " .. text) end
local function set(v) DucielPerf_SetSetting("esc_requests", v) end
local function calls()
    local s = table.concat(CALLS, " ")
    CALLS = {}
    return s
end
local function expect(want, text)
    local got = calls()
    check(got == want, text .. ": got '" .. got .. "', expected '" .. want .. "'")
end

local DECLINE = { RESURRECT = "DeclineResurrect", RESURRECT_NO_SICKNESS = "DeclineResurrect",
    RESURRECT_NO_TIMER = "DeclineResurrect", CONFIRM_SUMMON = "", AREA_SPIRIT_HEAL = "" }
local ACCEPT = { RESURRECT = "AcceptResurrect", RESURRECT_NO_SICKNESS = "AcceptResurrect",
    RESURRECT_NO_TIMER = "AcceptResurrect", CONFIRM_SUMMON = "ConfirmSummon",
    AREA_SPIRIT_HEAL = "CancelAreaSpiritHeal" }

check(DucielPerf_GetSetting("esc_requests") == 1, "on by default")
for which, declined in pairs(DECLINE) do
    local info = StaticPopupDialogs[which]
    local onCancel, onAccept = info.OnCancel, info.OnAccept

    -- On: the popup stays, and each press goes on to the rest of the key.
    local f = StaticPopup_Show(which)
    ESC_REST = { "SpellStopCasting", "CloseAllWindows", "ClearTarget" }
    for _ = 1, 4 do ToggleGameMenu() end
    expect("SpellStopCasting CloseAllWindows ClearTarget GameMenu", which .. " on: the rest of Escape")
    check(f:IsShown(), which .. " on: still shown")
    check(f.hideOnEscape == 1 and info.hideOnEscape == 1, which .. " on: flags as the game set them")

    -- Accept, decline and the time limit, after an Escape.
    StaticPopup_OnClick(f, 1)
    expect(ACCEPT[which], which .. ": accept")
    check(not f:IsShown(), which .. ": accept closes it")
    f = StaticPopup_Show(which)
    StaticPopup_EscapePressed()
    StaticPopup_OnClick(f, 2)
    expect(declined, which .. ": decline")
    check(not f:IsShown(), which .. ": decline closes it")
    f = StaticPopup_Show(which)
    StaticPopup_EscapePressed()
    StaticPopup_Expire(f)
    expect(declined, which .. ": time limit")

    -- Switched off while it is shown: the next Escape closes it, as the game does.
    f = StaticPopup_Show(which)
    ToggleGameMenu()
    expect("GameMenu", which .. ": on")
    set(0)
    ToggleGameMenu()
    expect(declined, which .. " off: closed by Escape")
    check(not f:IsShown(), which .. " off: hidden")
    set(1)
    check(info.OnCancel == onCancel and info.OnAccept == onAccept, which .. ": definition unchanged")
end

-- The other popups close on Escape as before, also next to a request.
for which, declined in pairs({ PARTY_INVITE = "DeclineGroup", TRADE = "CancelTrade", DUEL_REQUESTED = "CancelDuel",
    DELETE_ITEM = "ClearCursor" }) do
    local rez, other, summon = StaticPopup_Show("RESURRECT"), StaticPopup_Show(which), StaticPopup_Show("CONFIRM_SUMMON")
    ToggleGameMenu()
    expect(declined, which .. ": closed, and the key stops there")
    check(rez:IsShown() and summon:IsShown() and not other:IsShown(), which .. ": only this one closed")
    ToggleGameMenu()
    expect("GameMenu", which .. ": next press")
    rez:Hide()
    summon:Hide()
end

-- A popup without hideOnEscape (DEATH, or a request an addon changed) is left as it is.
local death = StaticPopup_Show("DEATH")
StaticPopupDialogs.RESURRECT.hideOnEscape = nil
local rez = StaticPopup_Show("RESURRECT")
ToggleGameMenu()
expect("GameMenu", "no hideOnEscape")
check(death:IsShown() and rez:IsShown() and rez.hideOnEscape == nil, "no hideOnEscape: nothing added")
death:Hide()
rez:Hide()
StaticPopupDialogs.RESURRECT.hideOnEscape = 1

-- An addon that replaces the definition, or hooks the function after this one.
StaticPopupDialogs.CONFIRM_SUMMON = { OnCancel = function() error("summon refused") end, hideOnEscape = true }
local hooked, prev = 0, StaticPopup_EscapePressed
StaticPopup_EscapePressed = function() hooked = hooked + 1 return prev() end
local summon = StaticPopup_Show("CONFIRM_SUMMON")
ToggleGameMenu()
expect("GameMenu", "addon's definition")
check(summon:IsShown() and summon.hideOnEscape == true and hooked == 1, "addon's definition and hook kept")

print("test_escrequests: ok")
