static mut SEED: u64 = 38;
fn fib(n: u64) -> u64 { if n < 2 { n } else { fib(n - 1) + fib(n - 2) } }
fn main() { println!("{}", fib(seed())) }
fn seed() -> u64 { unsafe { std::ptr::read_volatile(&raw const SEED) } }
