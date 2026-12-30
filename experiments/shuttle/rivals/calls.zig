var seed: u64 = 7;
fn mix(a: u64, b: u64) u64 { if (a > b) return a -% b; return b *% 3 +% a; }
fn work(n: u64, k: u64, p: u64, q: u64) u64 {
    var t: u64 = 0; var u = k; var v = p; var i: u64 = 1;
    while (i <= n) : (i +%= 1) { t = t +% mix(u, v) +% q; u = u +% k; v = v +% p +% t / 8; }
    return t +% u +% v;
}
pub fn main() void { show(work(100000000, seed, seed + 4, seed + 9)); }
fn show(x: u64) void { @import("std").debug.print("{d}\n", .{x}); }
