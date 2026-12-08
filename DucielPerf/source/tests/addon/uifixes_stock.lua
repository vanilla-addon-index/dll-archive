-- Stand-ins for the two FrameXML functions the uifixes section wraps, with
-- the behaviour of OctoWoW's versions (Interface\FrameXML in patch-4.mpq):
-- FCF_ChatTabFadeFinished hides the tab and always clears oldAlpha;
-- ActionButton_UpdateHotkeys writes no text for an unbound button holding an
-- action without range. Loaded after wow_mock.lua, before DucielPerf.lua.

function FCF_ChatTabFadeFinished(chatTab, chatFrame)
    chatTab:Hide()
    chatFrame.oldAlpha = nil
end

RANGE_INDICATOR = "*"
BINDINGS = {}     -- binding name -> key
ACTIONS = {}      -- action slot -> { range = bool, inRange = bool }
function GetBindingKey(b)
    if b == "Interact" then return "F" end
    return BINDINGS[b]
end
function GetBindingText(key, prefix, abbrev) return key or "" end
function HasAction(a) return ACTIONS[a] ~= nil end
function ActionHasRange(a) return ACTIONS[a] and ACTIONS[a].range end
function IsActionInRange(a) return ACTIONS[a] and ACTIONS[a].inRange and 1 or 0 end

function ActionButton_UpdateHotkeys(actionButtonType)
    if not actionButtonType then actionButtonType = "ACTIONBUTTON" end
    local hotkey = getglobal(this:GetName() .. "HotKey")
    local binding = actionButtonType .. this:GetID()
    local action = this.action
    if GetBindingText(GetBindingKey(binding), "KEY_", 1) == "" then
        if not HasAction(action) then
            hotkey:SetText("")
        elseif ActionHasRange(action) then
            if IsActionInRange(action) == 1 then
                hotkey:SetText(RANGE_INDICATOR)
            else
                hotkey:SetText("")
            end
        end
    else
        hotkey:SetText(GetBindingText(GetBindingKey(binding), "KEY_", 1))
    end
end
