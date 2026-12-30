const u = x => BigInt.asUintN(64, x);
let seed = 30000000n;
function step(x, m) { if (x > m) return u(x / 2n + 1n); return u(x * 3n + m); }
function row(n, a, b, c, d) {
    let s = a;
    for (let i = 1n; i <= n; i = u(i + 1n)) { s = u(s + u(step(u(i + a), b) * c) + d); s = u(s + step(s, c) + u(i * b)); }
    return s;
}
console.log(String(row(seed, 3n, 5n, 7n, 11n)));
