static mut SEED: u64 = 30000000;
fn step(x: u64, m: u64) -> u64 { if x > m { x / 2 + 1 } else { x.wrapping_mul(3).wrapping_add(m) } }
fn row(n: u64, a: u64, b: u64, c: u64, d: u64) -> u64 {
    let mut s = a; let mut i = 1u64;
    while i <= n { s = s.wrapping_add(step(i + a, b).wrapping_mul(c)).wrapping_add(d); s = s.wrapping_add(step(s, c)).wrapping_add(i.wrapping_mul(b)); i += 1; }
    s
}
fn main() { println!("{}", row(seed(), 3, 5, 7, 11)) }
fn seed() -> u64 { unsafe { std::ptr::read_volatile(&raw const SEED) } }
