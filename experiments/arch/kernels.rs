// kernels.rs: the same sum in Rust, another answer to the hole `mean` leaves (foreign.sh).
#![no_std]
#[no_mangle]
pub unsafe extern "C" fn sum_rust(v: *const u32, n: u64) -> u64 {
    let mut s = 0u64;
    for i in 0..n as usize {
        let x = *v.add(i) as u64;
        s = s.wrapping_add(x * x);
    }
    s
}
