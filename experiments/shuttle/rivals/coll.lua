local seed = 300000
local function steps(n, k) if n == 1 then return k end if n % 2 == 0 then return steps(n / 2, k + 1) end return steps(n * 3 + 1, k + 1) end
local best = 0
for i = 1, seed do local s = steps(i, 0); if s > best then best = s end end
print(string.format("%d", best))
