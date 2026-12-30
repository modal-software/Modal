var seed: u64 = 38;
fn fib(n: u64) u64 { return if (n < 2) n else fib(n - 1) +% fib(n - 2); }
pub fn main() void { show(fib(seed)); }
fn show(x: u64) void { @import("std").debug.print("{d}\n", .{x}); }
