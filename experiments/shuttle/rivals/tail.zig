var seed: u64 = 100000000;
fn tail(n: u64, acc: u64) u64 { if (n == 0) return acc; return @call(.always_tail, tail, .{ n -% 1, acc +% n }); }
pub fn main() void { show(tail(seed, 0)); }
fn show(x: u64) void { @import("std").debug.print("{d}\n", .{x}); }
