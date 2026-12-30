var wide: u32 = 640; var high: u32 = 480; var many: u32 = 300;
fn paint(turn: u32) u32 {
    var sum: u32 = 0; var y: u32 = 0;
    while (y <= high) : (y += 1) { var x: u32 = 0; while (x <= wide) : (x += 1) { const p = (turn *% wide / 7 +% y *% wide / 3) *% 2 +% x; sum = sum +% p *% p; } }
    return sum;
}
pub fn main() void { var s: u32 = 0; var t: u32 = 0; while (t <= many) : (t += 1) s = s +% paint(t); show(s); }
fn show(x: u64) void { @import("std").debug.print("{d}\n", .{x}); }
