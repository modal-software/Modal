local seed = 30000000
local function step(x, m) if x > m then return x / 2 + 1 end return x * 3 + m end
local function row(n, a, b, c, d)
    local s = a
    for i = 1, n do local i = 0ULL + i; s = s + step(i + a, b) * c + d; s = s + step(s, c) + i * b end
    return s
end
print((tostring(row(seed, 3ULL, 5ULL, 7ULL, 11ULL)):gsub("ULL", "")))
