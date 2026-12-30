local seed = 7ULL
local function mix(a, b) if a > b then return a - b end return b * 3 + a end
local function work(n, k, p, q)
    local t, u, v = 0ULL, k, p
    for i = 1, n do t = t + mix(u, v) + q; u = u + k; v = v + p + t / 8 end
    return t + u + v
end
print((tostring(work(100000000, seed, seed + 4, seed + 9)):gsub("ULL", "")))
