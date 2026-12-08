-- Login warnings (docs/luavm-callpath.md): the scriptProfile warning shows at
-- PLAYER_ENTERING_WORLD only when the CVar is "1". Runs after warn_pre.lua and DucielPerf.lua.
for _, w in ipairs(ALL_WIDGETS) do
    local f = w._scripts.OnEvent
    if f then this = w; event = "PLAYER_ENTERING_WORLD"; f(); this = nil end
end
local found = false
for _, c in ipairs(calls) do
    if string.find(c, "Script profiling is on", 1, true) then found = true end
end
local want = WARN_PROFILE == "1"
if found ~= want then
    error("test_warn: scriptProfile " .. tostring(WARN_PROFILE) .. ": warning " .. (found and "shown" or "not shown"))
end
print("test_warn: scriptProfile " .. tostring(WARN_PROFILE) .. ": ok")
