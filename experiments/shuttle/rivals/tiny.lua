local seed = 400000000
local function inc(x) return x + 3 end
local function twice(x) return x * 2 end
local function work(n) local t = 0ULL; for i = 1, n do t = twice(t) + inc(0ULL + i) end return t end
print((tostring(work(seed)):gsub("ULL", "")))
