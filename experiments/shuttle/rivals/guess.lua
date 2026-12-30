local bit = require("bit")
local seed, which = 300000000, 1
local function near(t, x) return bit.tobit(t + x * 3 + 1) end
local function far(t, x) return bit.tobit(bit.bxor(t, x) * 5) end
local list = {}; for i = 0, 255 do list[i] = which == 1 and near or far end
local function run(n) local t = 0; for i = 0, n - 1 do t = list[bit.band(i, 255)](t, i) end return t end
print(string.format("%d", run(seed) % 4294967296))
