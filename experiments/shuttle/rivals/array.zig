var seed: u64 = 200;
fn sum(n: u64) u64 {
    var xs: [100000]u32 = undefined; for (&xs) |*x| x.* = 7;
    var t: u64 = 0; var r: u64 = 1;
    while (r <= n) : (r += 1) { for (xs) |x| { if (x > 3) t +%= r; } }
    return t;
}
pub fn main() void { show(sum(seed)); }
fn show(x: u64) void { @import("std").debug.print("{d}\n", .{x}); }
