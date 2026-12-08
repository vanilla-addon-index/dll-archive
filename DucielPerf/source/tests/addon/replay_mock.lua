-- More of the WoW 1.12 API for the DucielReplay addon (tests/addon/test_replay.lua),
-- loaded after wow_mock.lua and before the addon.

local baseCreate = CreateFrame
function CreateFrame(kind, name, parent, template)
    local w = baseCreate(kind, name, parent, template)
    w.GetWidth = function() return 500 end
    w.GetLeft = function() return 100 end
    w.GetHighlightTexture = function() return baseCreate("Texture") end
    -- The addon's polling frame: the one unnamed plain frame given an OnUpdate.
    local set = w.SetScript
    w.SetScript = function(self, k, f)
        set(self, k, f)
        if k == "OnUpdate" and kind == "Frame" and not name then REPLAY_POLL_FRAME = self end
    end
    return w
end

UNKNOWNOBJECT = "Unknown"
function FauxScrollFrame_Update() end
function FauxScrollFrame_GetOffset() return 0 end
function FauxScrollFrame_OnVerticalScroll(h, f) f() end
function UnitName(u)
    if u == "player" then return "Duciel" end
    if u == "0xF130002D2B0012AA" then return "Ragnaros" end
end
function GetCVar(k) if k == "realmName" then return "Nordanaar" end end
function GetRealZoneText() return "Stormwind City" end
function GetInventoryItemLink(u, slot) if slot == 13 then return "[Earthstrike]" end end
function GetInventoryItemTexture() return "Interface\\Icons\\Spell_Nature_AbolishMagic" end
function GetContainerItemLink() end
function GetContainerItemInfo() end

-- Bindings of an AZERTY player (ZQSD); StaticPopup accepts at once.
local BINDINGS = {MOVEFORWARD = {"Z", "UP"}, MOVEBACKWARD = {"S"}, STRAFELEFT = {"A"}, TURNLEFT = {"Q"},
                  STRAFERIGHT = {"E"}, TURNRIGHT = {"D"}, JUMP = {"SPACE"}}
function GetBindingKey(action)
    local b = BINDINGS[action]
    if b then return b[1], b[2] end
end
StaticPopupDialogs = {}
function StaticPopup_Show(which, a1)
    POPUP_TEXT = string.format(StaticPopupDialogs[which].text, a1 or "")
    StaticPopupDialogs[which].OnAccept()
end

-- Group and units, for the automatic boss marks.
MOCK_UNITS = {} -- unit -> {name, class, combat, dead}
function GetNumRaidMembers() return 0 end
function GetNumPartyMembers() return 0 end
function UnitExists(u) return MOCK_UNITS[u] ~= nil end
function UnitClassification(u) return MOCK_UNITS[u] and MOCK_UNITS[u].class or "normal" end
function UnitAffectingCombat(u) return MOCK_UNITS[u] and MOCK_UNITS[u].combat end
function UnitIsDead(u) return MOCK_UNITS[u] and MOCK_UNITS[u].dead end
local baseUnitName = UnitName
function UnitName(u)
    if MOCK_UNITS[u] and MOCK_UNITS[u].name then return MOCK_UNITS[u].name end
    return baseUnitName(u)
end
