-- test_luavm selftest: every opcode and its slow paths, run under the reference VM and
-- the rebuilt one; every out(...) line, the taint words (tw), the owner, and (in the
-- line-hook mode) every hook event must be the same.
-- Helpers from the test program: out(...), mk(v, t) (v with taint word t), tw(v) (the
-- taint word v arrived with), owner(), setowner(n), tainton(b), lookupcheck(t, k).

local function show(tag, ...)
  local t = { tag }
  for i = 1, arg.n do
    local v = arg[i]
    table.insert(t, type(v) == "table" and "table" or type(v) == "function" and "function" or tostring(v))
  end
  out(unpack(t))
end
local function pc(f, ...) -- pcall that reports the error text (with its line number)
  local r = { pcall(f, unpack(arg)) }
  if not r[1] then out("error", r[2]) end
  return unpack(r)
end

-- MOVE LOADK LOADBOOL LOADNIL, NOT, JMP
do
  local a, b, c, d = 1, "x", true, nil
  local e = a
  local f, g, h
  local n1, n2 = not a, not d
  show("load", a, b, c, d, e, f, g, h, n1, n2, not false, not 0)
end

-- arithmetic fast paths and conversions / metamethods (ADD SUB MUL DIV POW UNM)
do
  local x, y = 7.5, -2
  show("arith", x + y, x - y, x * y, x / y, -x, x + 1, 2 - x, x * 0.5, 1 / 3, 0 / 1, -0)
  show("arith-str", "10" + 1, "3" * "4", -"2", "0x10" + 0, " 5 " - 1)
  show("pow", pc(function() return 2 ^ 10 end))
  local mt = { __add = function(a, b) return "add" end, __sub = function() return "sub" end,
               __mul = function() return "mul" end, __div = function() return "div" end,
               __pow = function() return "pow" end, __unm = function() return "unm" end }
  local o = setmetatable({}, mt)
  show("arith-tm", o + 1, 1 - o, o * o, o / 2, o ^ 2, -o)
  pc(function() return {} + 1 end)
  pc(function() return -{} end)
  pc(function() return "a" + 1 end)
  show("big", 1e308 * 10, -1e308 * 10, 2 ^ 53 + 1, 1e-300 * 1e-10)
end

-- globals and tables (GETGLOBAL SETGLOBAL GETTABLE SETTABLE NEWTABLE SETLIST SETLISTO)
do
  G1 = 5
  G1 = G1 + 1
  show("global", G1, G_UNDEFINED)
  local t = { 1, 2, 3, x = 4, ["y z"] = 5, [10] = 6, [1.5] = 7, [true] = 8 }
  show("table", t[1], t[3], t.x, t["y z"], t[10], t[1.5], t[true], t[false], t.nope, t[2.0])
  local big = {}
  for i = 1, 100 do big[i] = i * i end
  local s = 0
  for i = 1, 100 do s = s + big[i] end
  show("big", s, table.getn(big))
  local function three() return 1, 2, 3 end
  local u = { three() }
  local v = { three(), three() }
  local w = { 0, three() }
  show("setlisto", table.getn(u), table.getn(v), table.getn(w))
  local list = {}
  for i = 1, 70 do list[i] = i end
  local copy = { unpack(list) }
  show("unpack70", table.getn(copy), copy[70])
  local long = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27,
    28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40 }
  show("setlist40", table.getn(long), long[33], long[40])
  -- __index / __newindex as tables and functions
  local base = { inherited = "yes" }
  local obj = setmetatable({}, { __index = base })
  local fn = setmetatable({}, { __index = function(t, k) return k .. "!" end })
  local log = {}
  local ni = setmetatable({}, { __newindex = function(t, k, v) table.insert(log, k) rawset(t, k, v) end })
  ni.a = 1 ni.a = 2 ni.b = 3
  show("index", obj.inherited, obj.missing, fn.hello, ni.a, table.getn(log))
  pc(function() local z = nil return z.field end)
  pc(function() local z = 1 z.field = 2 end)
  pc(function() return undefinedglobal.field end)
  -- string indexing goes to the string metatable? (not in 5.0: an error)
  pc(function() local s = "abc" return s.len end)
end

-- the table lookups against luaH_get, every key kind
do
  local keys = { 0, 1, 2, 3, -1, 1.5, -0.5, 1e10, 2 ^ 31, -2 ^ 31, 2 ^ 31 - 1, 1 / 0, -1 / 0, "a", "b", "",
                 "long key long key", true, false, print, {}, function() end, 2 ^ 53, 0.1 + 0.2 }
  local t = {}
  for i = 1, 40 do t[i] = i end
  for i, k in ipairs(keys) do t[k] = i end
  local nan = 0 / 0
  local ok = 0
  for round = 1, 3 do
    for _, k in ipairs(keys) do if lookupcheck(t, k) then ok = ok + 1 end end
    for i = -5, 60 do if lookupcheck(t, i) then ok = ok + 1 end end
    for i = 1, 30 do if lookupcheck(t, i + 0.25) then ok = ok + 1 end end
    if lookupcheck(t, nan) then ok = ok + 1 end
    if lookupcheck(t, "missing") then ok = ok + 1 end
    if lookupcheck(t, {}) then ok = ok + 1 end
    for i = 1, 200 do t["k" .. i] = i t[i * 3.5] = i end -- grow (rehash)
    t[1] = nil t[5] = nil t[true] = nil
  end
  local h = {}
  for i = 1, 500 do h[{}] = i h["s" .. i] = i h[i + 0.5] = i h[-i] = i end
  for k in pairs(h) do if lookupcheck(h, k) then ok = ok + 1 end end
  show("lookups", ok)
end

-- SELF and methods
do
  local Class = {}
  Class.__index = Class
  function Class.new(n) return setmetatable({ n = n }, Class) end
  function Class:get() return self.n end
  function Class:add(d) self.n = self.n + d return self end
  local o = Class.new(3)
  show("self", o:add(4):get(), o.get(o))
  pc(function() local z return z:get() end)
  pc(function() local s = "x" return s:upper() end)
end

-- comparisons (EQ LT LE) and TEST, with metamethods
do
  local a, b = 1, 2
  show("cmp", a == b, a ~= b, a < b, a <= b, a > b, a >= b, "a" < "b", "b" <= "a", "abc" < "abd")
  local t1, t2 = {}, {}
  show("eq", t1 == t2, t1 == t1, nil == false, 1 == "1")
  local mt = { __eq = function() return true end, __lt = function() return true end, __le = function() return false end }
  local x, y = setmetatable({}, mt), setmetatable({}, mt)
  show("cmp-tm", x == y, x < y, x <= y, x > y)
  pc(function() return {} < {} end)
  pc(function() return 1 < "2" end)
  local v = nil or false or 0
  local w = 1 and nil
  local z = false or "s"
  show("test", v, w, z, a and b, nil and 1, a or b)
end

-- calls: varargs, multiple results, tail calls, recursion, C functions
do
  local function va(...) return arg.n, unpack(arg) end
  show("vararg", va(), va(1), va(1, nil, 3))
  local function count(n) if n == 0 then return "done" end return count(n - 1) end
  show("tail", count(10000))
  local function fib(n) if n < 2 then return n end return fib(n - 1) + fib(n - 2) end
  show("fib", fib(20))
  show("cfunc", string.len("hello"), math.floor(3.7), tostring(nil), select and "select" or "noselect")
  local function multi() return 1, 2, 3 end
  local a, b, c, d = multi()
  show("multi", a, b, c, d, (multi()))
  show("deep", pc(function() local function r(n) return 1 + r(n + 1) end return r(1) end))
  local mtc = { __call = function(self, x) return "called " .. x end }
  local callable = setmetatable({}, mtc)
  show("__call", callable(5))
  pc(function() local notf = 1 notf() end)
  pc(function() error("custom error") end)
  pc(function() error({ code = 1 }) end)
  pc(function() error("no position", 0) end)
end

-- upvalues and closures (GETUPVAL SETUPVAL CLOSURE CLOSE)
do
  local function counter()
    local c = 0
    return function() c = c + 1 return c end, function() return c end
  end
  local inc, get = counter()
  inc() inc()
  show("upval", get(), inc(), get())
  local fs = {}
  for i = 1, 5 do
    local j = i * 10
    fs[i] = function() return i, j end
  end
  show("close", fs[1](), fs[5]())
  local acc = {}
  local k = 1
  while k <= 3 do
    local kk = k
    acc[k] = function() return kk end
    k = k + 1
  end
  show("while-close", acc[1](), acc[3]())
end

-- loops: numeric for (FORLOOP, conversions, errors), generic for (TFORLOOP, TFORPREP)
do
  local s = 0
  for i = 1, 10 do s = s + i end
  for i = 10, 1, -2 do s = s + i end
  for i = 1, 0 do s = s + 1000 end
  for i = 0.5, 2.5, 0.5 do s = s + i end
  for i = "1", "3" do s = s + i end
  show("for", s)
  pc(function() for i = "a", 2 do end end)
  pc(function() for i = 1, "b" do end end)
  pc(function() for i = 1, 2, {} do end end)
  local t = { a = 1, b = 2, c = 3, 10, 20, 30 }
  local keys = {}
  for k, v in pairs(t) do table.insert(keys, tostring(k) .. "=" .. v) end
  table.sort(keys)
  show("pairs", table.concat(keys, ","))
  local n = 0
  for i, v in ipairs(t) do n = n + i * v end
  show("ipairs", n)
  local old = 0
  for k, v in t do old = old + 1 end -- 5.0 compatibility form (TFORPREP)
  show("tforprep", old)
  local function iter(st, c) if c < st then return c + 1, c * 2 end end
  local m = 0
  for a, b in iter, 4, 0 do m = m + a + b end
  show("iter", m)
end

-- string concatenation (CONCAT), with numbers and metamethods
do
  local a = "x" .. 1 .. 2.5 .. "y"
  local parts = {}
  for i = 1, 20 do parts[i] = "p" .. i end
  local mt = { __concat = function(a, b) return "cat" end }
  local o = setmetatable({}, mt)
  show("concat", a, table.concat(parts), o .. "s", "s" .. o, 1 .. "")
  pc(function() return "a" .. {} end)
  pc(function() return nil .. "a" end)
end

-- coroutines: yield from Lua and across pcall/C boundaries, resume errors
do
  local co = coroutine.create(function(a, b)
    local c = coroutine.yield(a + b)
    local d, e = coroutine.yield(c * 2)
    return d + e
  end)
  show("co", coroutine.resume(co, 1, 2))
  show("co", coroutine.resume(co, 10))
  show("co", coroutine.resume(co, 3, 4))
  show("co", coroutine.resume(co))
  local gen = coroutine.wrap(function() for i = 1, 3 do coroutine.yield(i) end end)
  show("wrap", gen(), gen(), gen())
  local bad = coroutine.create(function() error("inside") end)
  show("coerr", coroutine.resume(bad))
  local y2 = coroutine.create(function() local t = {} for k in pairs({ a = 1 }) do coroutine.yield(k) end return "end" end)
  show("coiter", coroutine.resume(y2))
  show("coiter", coroutine.resume(y2))
end

-- taint: values carry words; copies, new values, stores and the owner
do
  setowner(0)
  local clean = 5
  local dirty = mk(6, 85)
  show("tw-arg", tw(clean), tw(dirty), owner())
  local moved = dirty -- MOVE of a tainted value: owner becomes 85 if tainting is on
  show("tw-move", tw(moved), owner())
  setowner(153)
  local fresh = 1 + 2 -- new value: stamped with the owner
  local t = {}
  t.a = dirty
  t.b = fresh
  t[1] = clean
  show("tw-store", tw(t.a), tw(t.b), tw(t[1]), owner())
  setowner(0)
  local up = mk("u", 119)
  local function g() return up end
  show("tw-upval", tw(g()), owner())
  local list = { mk(1, 17), mk(2, 34), 3 }
  show("tw-setlist", tw(list[1]), tw(list[2]), tw(list[3]), owner())
  setowner(0)
  for i = 1, 3 do local x = i end
  show("tw-for", owner())
  local s = 0
  for k, v in pairs({ mk(1, 49), mk(2, 50) }) do s = s + v end
  show("tw-pairs", s, owner())
  tainton(false)
  local q = mk(1, 68)
  local r = q
  show("tw-off", tw(r), owner())
  tainton(true)
  setowner(0)
  local cat = mk("a", 102) .. "b"
  show("tw-concat", tw(cat), owner())
  local n = not mk(nil, 103)
  show("tw-not", tw(n), owner())
  local self = { m = function(self) return self end }
  local ms = mk(self, 104)
  show("tw-self", tw(ms:m()), owner())
end

-- errors with line numbers from deep inside expressions (the pc slot for ldebug)
do
  local t = {}
  pc(function()
    local a = 1
    local b = 2
    return t.x.y + a + b
  end)
  pc(function() local f = 1 return f.x.y end)
  pc(function() return ("x"):nomethod() end)
  pc(function() local a = {} a[nil] = 1 end)
end

-- metamethods that grow (move) the stack before the VM writes their result
do
  local function deep(n) if n == 0 then return 0 end return 1 + deep(n - 1) end
  local mt = {
    __index = function(t, k) return deep(3000) + k end,
    __add = function(a, b) return deep(2000) end,
    __eq = function() return deep(2500) > 0 end,
    __lt = function() return deep(1500) > 0 end,
    __le = function() return deep(1600) > 0 end,
    __concat = function() return "c" .. deep(2200) end,
    __unm = function() return deep(1700) end,
    __call = function(self, x) return deep(1800) + x end,
  }
  local a, b = setmetatable({}, mt), setmetatable({}, mt)
  local r1 = a[5]
  local r2 = a + 1
  local r3 = (a == b)
  local r4 = (a < b)
  local r5 = (a <= b)
  local r6 = a .. "x"
  local r7 = -a
  local r8 = a(2)
  local r9 = G_UNSET_GLOBAL_WITH_INDEX
  show("stackmove", r1, r2, r3, r4, r5, r6, r7, r8, r9)
  setmetatable(_G, { __index = function(t, k) return deep(2600) end })
  local g1 = SOME_MISSING_GLOBAL
  setmetatable(_G, nil)
  local s = 0
  for k, v in function(st, c) if c < 3 then deep(2000) return c + 1, c end end, nil, 0 do s = s + k + v end
  show("stackmove2", g1, s)
end

-- garbage collection during the run (luaC_checkGC from NEWTABLE / CLOSURE / CONCAT)
do
  local keep = {}
  for i = 1, 20000 do
    local t = { i, tostring(i) .. "x" }
    if math.mod(i, 1000) == 0 then table.insert(keep, t) end
    local f = function() return i end
  end
  collectgarbage()
  show("gc", table.getn(keep), keep[20][1], gcinfo() > 0)
end

out("done")
