static mut SEED: u64 = 200;
fn sum(n: u64) -> u64 {
    let mut xs = [0u32; 100000]; for i in 0..100000 { xs[i] = 7; }
    let (mut t, mut r) = (0u64, 1u64);
    while r <= n { for i in 0..100000 { if xs[i] > 3 { t += r; } } r += 1; }
    t
}
fn main() { println!("{}", sum(seed())) }
fn seed() -> u64 { unsafe { std::ptr::read_volatile(&raw const SEED) } }
