local seed = 100000000
local function tail(n, acc) if n == 0 then return acc end return tail(n - 1, acc + n) end
print(string.format("%d", tail(seed, 0)))
