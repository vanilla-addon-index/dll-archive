-- uifixes: the chat fade and key label fixes wrap the game's functions; on,
-- oldAlpha survives a fade end during a hover and an unbound no-range button
-- loses its stale label; off (live), the game's behaviour is unchanged.
-- Runs after wow_mock.lua, uifixes_stock.lua and DucielPerf.lua.

local function check(cond, text) assert(cond, "test_uifixes: " .. text) end
local function setUi(v) DucielPerf_SetSetting("uifixes", v) end

-- --- Chat fade ---------------------------------------------------------------------
local tab = { hidden = false }
function tab.Hide(self) self.hidden = true end

local cf = { oldAlpha = 0.25, hover = 1 }
FCF_ChatTabFadeFinished(tab, cf)
check(tab.hidden, "the tab is still hidden")
check(cf.oldAlpha == 0.25, "oldAlpha kept while hovering")

cf = { oldAlpha = 0.25, hover = nil }
FCF_ChatTabFadeFinished(tab, cf)
check(cf.oldAlpha == nil, "oldAlpha cleared when not hovering (game's behaviour)")

setUi(0)
cf = { oldAlpha = 0.25, hover = 1 }
FCF_ChatTabFadeFinished(tab, cf)
check(cf.oldAlpha == nil, "off: oldAlpha cleared as the game does")
setUi(1)

-- --- Key labels --------------------------------------------------------------------
local Button = {}
Button.__index = Button
function Button.GetName(self) return self._name end
function Button.GetID(self) return self._id end
local function button(id, action)
    local b = setmetatable({ _name = "ActionButton" .. id, _id = id, action = action }, Button)
    local h = { _text = nil }
    function h.SetText(self, t) self._text = t end
    function h.SetTextHeight() end
    function h.SetPoint() end
    setglobal(b._name .. "HotKey", h)
    return b, h
end
local function update(b)
    local old = this
    this = b
    ActionButton_UpdateHotkeys()
    this = old
end

-- A stance (no range) on button 1, bound to "1", then unbound.
ACTIONS[1] = { range = false }
local b1, h1 = button(1, 1)
BINDINGS.ACTIONBUTTON1 = "1"
update(b1)
check(h1._text == "1", "bound: the key's label")
BINDINGS.ACTIONBUTTON1 = nil
update(b1)
check(h1._text == "", "unbound stance: stale label cleared")

-- Off: the game leaves the stale label.
setUi(0)
BINDINGS.ACTIONBUTTON1 = "1"
update(b1)
BINDINGS.ACTIONBUTTON1 = nil
update(b1)
check(h1._text == "1", "off: stale label stays (game's behaviour)")
setUi(1)

-- A ranged spell, unbound, in range: the range dot is kept.
ACTIONS[2] = { range = true, inRange = true }
local b2, h2 = button(2, 2)
update(b2)
check(h2._text == RANGE_INDICATOR, "unbound ranged action in range: range indicator kept")

-- An empty button: cleared by the game itself.
local b3, h3 = button(3, 3)
h3._text = "X"
update(b3)
check(h3._text == "", "empty button cleared")

-- Multi-bar type name passed through.
ACTIONS[61] = { range = false }
local b4, h4 = button(5, 61)
BINDINGS.MULTIACTIONBAR1BUTTON5 = "SHIFT-5"
local old = this
this = b4
ActionButton_UpdateHotkeys("MULTIACTIONBAR1BUTTON")
check(h4._text == "SHIFT-5", "multi-bar: bound label")
BINDINGS.MULTIACTIONBAR1BUTTON5 = nil
ActionButton_UpdateHotkeys("MULTIACTIONBAR1BUTTON")
this = old
check(h4._text == "", "multi-bar: stale label cleared")

print("test_uifixes: all passed")
