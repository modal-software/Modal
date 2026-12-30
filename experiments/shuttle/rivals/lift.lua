local wide, high, many = 640, 480, 300
local M = 4294967296
local function paint(turn)
    local sum = 0ULL
    for y = 0, high do for x = 0, wide do local p = ((0ULL + turn * wide) / 7 + (0ULL + y * wide) / 3) * 2 + x; sum = sum + p * p end end
    return sum % M
end
local s = 0ULL
for t = 0, many do s = (s + paint(t)) % M end
print((tostring(s):gsub("ULL", "")))
