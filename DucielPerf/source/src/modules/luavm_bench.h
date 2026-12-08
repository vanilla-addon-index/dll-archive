// The Lua VM benchmark (docs/luavm.md): shared by the game (DucielPerf_LuaVmBench,
// perf_luavm.cpp) and the host test (test_luavm bench). Defines the global
// DucielPerf_LuaVmBenchList = { {name, fn}, ... }; each fn returns a checksum that must
// be the same under both VMs. Shapes taken from addon code: OnUpdate loops, method
// calls on frames, event tables, string building.
#pragma once

static const char k_luavm_bench[] = R"LUA(

local function fib(n) if n < 2 then return n end return fib(n - 1) + fib(n - 2) end

local Frame = {}
Frame.__index = Frame
function Frame:GetValue() return self.value end
function Frame:SetValue(v) self.value = v end
function Frame:IsShown() return self.shown end

DucielPerf_LuaVmBenchCounter = 0

DucielPerf_LuaVmBenchList = {
  { "fib(24) calls", function() return fib(24) end },
  { "numeric for", function()
      local x = 0
      for i = 1, 2000000 do x = x + i * 2 - 1 end
      return x
    end },
  { "array read/write", function()
      local t = {}
      for i = 1, 300000 do t[i] = i end
      local s = 0
      for r = 1, 5 do for i = 1, 300000 do s = s + t[i] end end
      return s
    end },
  { "string-key fields", function()
      local o = { x = 0, y = 0, health = 100, name = "a" }
      for i = 1, 1000000 do
        o.x = o.x + 1
        o.y = o.health - o.x
      end
      return o.x + o.y
    end },
  { "method calls (SELF)", function()
      local f = setmetatable({ value = 0, shown = true }, Frame)
      for i = 1, 500000 do
        if f:IsShown() then f:SetValue(f:GetValue() + 1) end
      end
      return f.value
    end },
  { "globals", function()
      DucielPerf_LuaVmBenchCounter = 0
      for i = 1, 1000000 do DucielPerf_LuaVmBenchCounter = DucielPerf_LuaVmBenchCounter + 1 end
      return DucielPerf_LuaVmBenchCounter
    end },
  { "closures", function()
      local s = 0
      for i = 1, 200000 do
        local f = function() return i end
        s = s + f()
      end
      return s
    end },
  { "pairs", function()
      local t = {}
      for i = 1, 1000 do t["k" .. i] = i end
      local s = 0
      for r = 1, 200 do for k, v in pairs(t) do s = s + v end end
      return s
    end },
  { "table keys (frames)", function()
      local frames, set = {}, {}
      for i = 1, 500 do frames[i] = {} set[frames[i]] = i end
      local s = 0
      for r = 1, 400 do for i = 1, 500 do s = s + set[frames[i]] end end
      return s
    end },
  { "concat", function()
      local n = 0
      for i = 1, 100000 do
        local s = "unit" .. i .. ":" .. (i * 2)
        n = n + string.len(s)
      end
      return n
    end },
  { "upvalues", function()
      local a, b = 0, 1
      local function step() a, b = b, a + b if b > 1e9 then a, b = 0, 1 end end
      for i = 1, 1000000 do step() end
      return a + b
    end },
  { "C calls", function()
      local t = {}
      for i = 1, 200000 do table.insert(t, i) end
      local s = 0
      for i = 1, 200000 do s = s + math.floor(t[i] / 3) end
      return s + table.getn(t)
    end },
}
)LUA";
