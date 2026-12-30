static mut SEED: u64 = 400000000;
fn inc(x: u64) -> u64 { x + 3 }
fn twice(x: u64) -> u64 { x.wrapping_mul(2) }
fn work(n: u64) -> u64 { let (mut t, mut i) = (0u64, 1u64); while i <= n { t = twice(t).wrapping_add(inc(i)); i += 1; } t }
fn main() { println!("{}", work(seed())) }
fn seed() -> u64 { unsafe { std::ptr::read_volatile(&raw const SEED) } }
