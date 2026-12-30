static mut SEED: u64 = 300000;
fn steps(n: u64, k: u64) -> u64 { if n == 1 { return k; } if n / 2 * 2 == n { return steps(n / 2, k + 1); } steps(n * 3 + 1, k + 1) }
fn main() { let (mut best, mut i) = (0, 1); while i <= seed() { let s = steps(i, 0); if s > best { best = s; } i += 1; } println!("{}", best) }
fn seed() -> u64 { unsafe { std::ptr::read_volatile(&raw const SEED) } }
