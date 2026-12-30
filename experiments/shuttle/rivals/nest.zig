var seed: u64 = 30000000;
fn step(x: u64, m: u64) u64 { if (x > m) return x / 2 +% 1; return x *% 3 +% m; }
fn row(n: u64, a: u64, b: u64, c: u64, d: u64) u64 {
    var s = a; var i: u64 = 1;
    while (i <= n) : (i +%= 1) { s = s +% step(i +% a, b) *% c +% d; s = s +% step(s, c) +% i *% b; }
    return s;
}
pub fn main() void { show(row(seed, 3, 5, 7, 11)); }
fn show(x: u64) void { @import("std").debug.print("{d}\n", .{x}); }
