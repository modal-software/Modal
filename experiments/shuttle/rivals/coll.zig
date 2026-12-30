var seed: u64 = 300000;
fn steps(n: u64, k: u64) u64 { if (n == 1) return k; if (n / 2 *% 2 == n) return steps(n / 2, k +% 1); return steps(n *% 3 +% 1, k +% 1); }
pub fn main() void { var best: u64 = 0; var i: u64 = 1; while (i <= seed) : (i += 1) { const s = steps(i, 0); if (s > best) best = s; } show(best); }
fn show(x: u64) void { @import("std").debug.print("{d}\n", .{x}); }
