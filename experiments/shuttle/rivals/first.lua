-- the time of each of the first calls of `row` of nest.lua, in microseconds
local ffi = require("ffi"); ffi.cdef("typedef struct { long s, n; } ts; int clock_gettime(int, ts *);"); local q = ffi.new("ts")
local function now() ffi.C.clock_gettime(1, q); return tonumber(q.s) * 1e6 + tonumber(q.n) / 1e3 end
local function step(x, m) if x > m then return x / 2 + 1 end return x * 3 + m end
local function row(n, a, b, c, d) local s = a; for i = 1, n do local i = 0ULL + i; s = s + step(i + a, b) * c + d; s = s + step(s, c) + i * b end return s end
local t, sum = {}, 0ULL
for i = 1, 6000 do local a = now(); sum = sum + row(1000, 3ULL, 5ULL, 7ULL, 11ULL); t[i] = now() - a end
for i = 1, #t do print(string.format("%.2f", t[i])) end
