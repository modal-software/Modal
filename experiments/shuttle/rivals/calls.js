const u = x => BigInt.asUintN(64, x);
let seed = 7n;
function mix(a, b) { if (a > b) return u(a - b); return u(b * 3n + a); }
function work(n, k, p, q) {
    let t = 0n, w = k, v = p;
    for (let i = 1n; i <= n; i = u(i + 1n)) { t = u(t + mix(w, v) + q); w = u(w + k); v = u(v + p + t / 8n); }
    return u(t + w + v);
}
console.log(String(work(100000000n, seed, seed + 4n, seed + 9n)));
