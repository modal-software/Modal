// kernels.zig: the same sum in Zig, another answer to the hole `mean` leaves (foreign.sh).
export fn sum_zig(v: [*]const u32, n: u64) callconv(.c) u64 {
    var s: u64 = 0;
    for (v[0..n]) |x| s +%= @as(u64, x) * x;
    return s;
}
