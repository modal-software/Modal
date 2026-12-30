static mut WIDE: u32 = 640; static mut HIGH: u32 = 480; static mut MANY: u32 = 300;
fn get(p: *const u32) -> u32 { unsafe { std::ptr::read_volatile(p) } }
fn paint(turn: u32, wide: u32, high: u32) -> u32 {
    let (mut sum, mut y) = (0u32, 0u32);
    while y <= high { let mut x = 0u32; while x <= wide { let p = (turn * wide / 7 + y * wide / 3) * 2 + x; sum = sum.wrapping_add(p.wrapping_mul(p)); x += 1; } y += 1; }
    sum
}
fn main() { let (w, h, m) = (get(&raw const WIDE), get(&raw const HIGH), get(&raw const MANY)); let (mut s, mut t) = (0u32, 0u32); while t <= m { s = s.wrapping_add(paint(t, w, h)); t += 1; } println!("{}", s) }
