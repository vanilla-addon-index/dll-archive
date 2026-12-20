-- Mock of the WoW 1.12 frame API and the DLL functions, enough to run
-- assets/addons/DucielPerf/DucielPerf.lua in plain Lua 5.0 (tests/run_tests.sh).
function setglobal(n, v) _G[n] = v end
function getglobal(n) return _G[n] end
-- Minimal WoW 1.12 API mock to run DucielPerf.lua in plain Lua 5.0.
calls = {}
function log(s) table.insert(calls, s) end

-- Generic widget: any unknown method is a no-op returning nil, scripts stored.
-- One shared no-op (no new closure per call: tests/test_replaystatus.cpp counts the bytes a poll allocates).
local Widget = {}
ALL_WIDGETS = {} -- every widget, so tests can look for a text
local function noop() return nil end
local function newWidget(kind, name, parent)
    local w = { _kind = kind, _scripts = {}, _shown = true, _checked = nil, _text = "", _name = name }
    setmetatable(w, { __index = function(t, k)
        if Widget[k] then return Widget[k] end
        return noop
    end })
    if name then setglobal(name, w) end
    table.insert(ALL_WIDGETS, w)
    return w
end
function Widget.SetScript(self, k, f) self._scripts[k] = f end
function Widget.GetScript(self, k) return self._scripts[k] end
function Widget.Show(self) self._shown = true; self:_fire("OnShow") end
function Widget.Hide(self) self._shown = false end
function Widget.IsShown(self) return self._shown end
function Widget.SetChecked(self, v) self._checked = v and 1 or false end
function Widget.GetChecked(self) return self._checked or nil end
function Widget.SetText(self, t) self._text = t end
function Widget.GetText(self) return self._text end
function Widget.GetCenter(self) return 500, 500 end
function Widget.GetEffectiveScale(self) return 1 end
function Widget.CreateTexture(self) return newWidget("Texture") end
function Widget.CreateFontString(self) return newWidget("FontString") end
function Widget._fire(self, k, a1)
    local f = self._scripts[k]
    if f then
        local old, olda = this, arg1
        this = self; arg1 = a1
        f()
        this = old; arg1 = olda
    end
end

function CreateFrame(kind, name, parent, template)
    local w = newWidget(kind, name, parent)
    w._shown = true
    if template == "UICheckButtonTemplate" and name then newWidget("FontString", name .. "Text") end
    return w
end

UIParent = newWidget("Frame", "UIParent")
Minimap = newWidget("Frame", "Minimap")
GameTooltip = newWidget("GameTooltip", "GameTooltip")
DEFAULT_CHAT_FRAME = { AddMessage = function(self, m) log("chat: " .. m) end }
UISpecialFrames = {}
SlashCmdList = {}
tinsert = table.insert

function gcinfo() return 61234, 80000 end
function GetCursorPosition() return 580, 420 end
function GetBindingKey(b) if b == "Interact" then return "F" end end
function ReloadUI() log("reload") end
function LoadAddOn() end
function ShowUIPanel() end

-- DLL functions
local S = {
    { "inflate", "Faster MPQ decompression", "perf", 1, 1, 1, 1, 0, 1, 1, 1, nil, "help", "loading", "basic", 1, 1 },
    { "strbuf", "Garbage-free string building", "perf", 1, 1, 1, 1, 0, 1, nil, 1, nil, "help", "addons", "basic", 1, 2 },
    { "gcdefer_mb", "Combat GC limit (MB)", "perf", nil, 128, 128, 128, 8, 512, 1, 1, nil, "help", "raids", "expert", nil, 3 },
    { "layoutqueue", "Fast UI layout queue", "perf", 1, 1, 1, 1, 0, 1, 1, 1, nil, "help", "interface", "basic", 1, 4 },
    { "hiddenunitevents", "Mute hidden unit frames", "perf", 1, 1, 1, 1, 0, 1, 1, 1, nil, "help", "interface", "basic", 1, 5 },
    { "uifixes", "Default UI fixes", "features", 1, 1, 1, 1, 0, 1, 1, 1, nil, "help", "fixes", "basic", 1, 6 },
    { "watchdog", "Freeze watchdog", "diag", 1, 0, 0, 0, 0, 1, 1, 1, nil, "help", "diag", "expert", nil, 7 },
    { "infolog", "Session info log", "diag", 1, 0, 0, 1, 0, 1, 1, 1, nil, "help", "reports", "basic", nil, 8 },
    { "worldmarkers", "World markers", "features", 1, 1, 0, 1, 0, 1, nil, 1, 1, "help", "features", "basic", nil, 9 },
    { "ft_life_ms", "Damage number lifetime (ms)", "features", nil, 0, 0, 0, 0, 3000, 1, 1, nil, "help", "combattext", "expert", nil, 10 },
    { "ft_cap", "DoT number limit", "features", nil, 0, 0, 0, 0, 1000, 1, 1, nil, "help", "combattext", "expert", nil, 11 },
    { "ft_projcache", "Faster damage number placement", "features", nil, 0, 0, 0, 0, 2, 1, 1, nil, "help", "combattext", "expert", nil, 12 },
    { "ft_merge", "Merge damage numbers above", "features", nil, 0, 0, 0, 0, 1000, 1, 1, nil, "help", "combattext", "expert", nil, 13 },
    { "interact", "Interact", "features", 1, 1, 1, 1, 0, 1, nil, nil, nil, "help", "features", "basic", nil, 14 },
    { "minimap", "Minimap button", "ui", 1, 1, 1, 1, 0, 1, 1, 1, nil, "", "ui", "hidden", nil, 15 },
    { "minimap_angle", "Minimap pos", "ui", nil, 225, 225, 225, 0, 359, 1, 1, nil, "", "ui", "hidden", nil, 16 },
    { "report_chat", "Reports in chat", "diag", 1, 0, 0, 0, 0, 1, 1, 1, nil, "help", "diag", "expert", nil, 17 },
    { "ui_expert", "Expert mode", "ui", 1, 0, 0, 0, 0, 1, 1, 1, nil, "help", "ui", "hidden", nil, 18 },
    { "esc_requests", "Escape keeps resurrections and summons", "features", 1, 1, 1, 1, 0, 1, 1, 1, nil, "help", "features", "basic", nil, 19 },
}
function DucielPerf_SettingInfo(i)
    local s = S[i]
    if not s then return nil end
    return s[1], s[2], s[3], s[4], s[5], s[6], s[7], s[8], s[9], s[10], s[11], s[12], s[13], s[14], s[15], s[16], s[17]
end
-- 1.0: the settings window's groups (settings.cpp k_groups).
local G = {
    { "loading", "perf", "Faster loading", "loading help", "switch" },
    { "addons", "perf", "Faster addons", "addons help", "switch" },
    { "interface", "perf", "Smoother interface", "interface help", "switch" },
    { "raids", "perf", "Raids and big pulls", "raids help", "switch" },
    { "experimental", "perf", "Experimental", "experimental help", "list", 1 },
    { "fixes", "features", "Game bug fixes", "fixes help", "switch" },
    { "features", "features", "Features", "", "list" },
    { "combattext", "features", "Damage numbers", "", "list" },
    { "reports", "features", "Bug reports", "", "list" },
    { "diag", "diag", "Diagnostics", "diag help", "list", 1 },
    { "ui", "ui", "Addon", "", "list", 1 },
}
function DucielPerf_GroupInfo(i)
    local g = G[i]
    if not g then return nil end
    return g[1], g[2], g[3], g[4], g[5], g[6]
end
local function findS(key) for _, s in ipairs(S) do if s[1] == key then return s end end end
function DucielPerf_GetSetting(key) local s = findS(key); return s[5], s[6], s[12] end
function DucielPerf_SetSetting(key, v)
    log("set " .. key .. "=" .. tostring(v))
    local s = findS(key); s[6] = v; if s[10] then s[5] = v end
    return s[5], nil
end
function GetWeirdUtilsVersion() return "0.9.0" end
function DucielPerf_GetGCStats(t) t.cycles = 3; t.totalMs = 300; t.lastMs = 100; t.maxMs = 120; t.deferOn = 1
    t.deferring = 0; t.deferred = 2; t.deferredFights = 1; t.deferCapHits = 0; return 3, 300 end
function DucielPerf_GetFrameLevelStats() return 32, 0, 19890, 20, 1.99, 16874 end
-- 0.9.29: world model update stats for /dperf status, and nested addons.
function DP_GetModelStats()
    return { models = 12, drawn = 10, groundShapes = 40, created = 55, culled = 7, respawned = 3, deferred = 2,
             slowUpdates = 1, lastUpdateMs = 0.3, maxUpdateMs = 24.5 }
end
function DucielPerf_GetNestedAddons() return { on = 1, active = 1, registered = 14, listings = 383, ms = 13.4 } end
function DucielPerf_GetLayoutQueueStats(t) t = t or {}; t.installed = 1; t.on = 1; t.verify = 1; t.calls = 500
    t.already = 100; t.none = 300; t.one = 80; t.walk = 15; t.fallback = 5; t.verified = 400; t.mismatches = 0
    return t end
function DucielPerf_GetStringBufferStats() return 1000, 3, 2000000, 0 end
function DucielPerf_Watchdog() return 1, 150, 4 end
function DucielPerf_FrameStats() return 1 end
function DucielPerf_AllocTracking() return nil end
WorldMarkers = { UI_WorldMarker = function(i, u) log("marker " .. i .. " " .. tostring(u)) end,
    UI_ClearWorldMarker = function(i) log("clear " .. tostring(i)) end }
function GetWorldMarker(i) if i == 2 then return 1, 2, 3, 4 end end
function InteractNearest() end
function LootAllCorpses() log("lootall") end
