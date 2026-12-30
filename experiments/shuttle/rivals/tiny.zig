var seed: u64 = 400000000;
fn inc(x: u64) u64 { return x +% 3; }
fn twice(x: u64) u64 { return x *% 2; }
fn work(n: u64) u64 { var t: u64 = 0; var i: u64 = 1; while (i <= n) : (i +%= 1) t = twice(t) +% inc(i); return t; }
pub fn main() void { show(work(seed)); }
fn show(x: u64) void { @import("std").debug.print("{d}\n", .{x}); }
