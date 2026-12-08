-- Before DucielPerf.lua: the DLL's process check and the scriptProfile CVar
-- (WARN_PROFILE: "1", "0", or nil = GetCVar errors like an unknown CVar).
function DucielPerf_IsDllLoaded(name) return name == "ClassicAPI.dll" end
function GetCVar(name)
    if name ~= "scriptProfile" or not WARN_PROFILE then error("unknown CVar " .. tostring(name)) end
    return WARN_PROFILE
end
