static mut SEED: u64 = 7;
fn mix(a: u64, b: u64) -> u64 { if a > b { a - b } else { b.wrapping_mul(3).wrapping_add(a) } }
fn work(n: u64, k: u64, p: u64, q: u64) -> u64 {
    let (mut t, mut u, mut v, mut i) = (0u64, k, p, 1u64);
    while i <= n { t = t.wrapping_add(mix(u, v)).wrapping_add(q); u = u.wrapping_add(k); v = v.wrapping_add(p).wrapping_add(t / 8); i += 1; }
    t.wrapping_add(u).wrapping_add(v)
}
fn main() { let s = seed(); println!("{}", work(100000000, s, s + 4, s + 9)) }
fn seed() -> u64 { unsafe { std::ptr::read_volatile(&raw const SEED) } }
