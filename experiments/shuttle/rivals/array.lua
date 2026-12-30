local ffi = require("ffi")
local seed = 200
local function sum(n)
	local xs = ffi.new("uint32_t[100000]")
	for i = 0, 99999 do
		xs[i] = 7
	end
	local t = 0
	for r = 1, n do
		for i = 0, 99999 do
			if xs[i] > 3 then
				t = t + r
			end
		end
	end
	return t
end
print(string.format("%d", sum(seed)))
