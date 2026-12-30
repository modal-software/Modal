static mut SEED: u64 = 100000000;
fn tail(n: u64, acc: u64) -> u64 { if n == 0 { return acc; } tail(n - 1, acc + n) }
fn main() { println!("{}", tail(seed(), 0)) }
fn seed() -> u64 { unsafe { std::ptr::read_volatile(&raw const SEED) } }
