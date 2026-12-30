const u = x => BigInt.asUintN(64, x);
let seed = 400000000n;
function inc(x) { return u(x + 3n); }
function twice(x) { return u(x * 2n); }
function work(n) { let t = 0n; for (let i = 1n; i <= n; i = u(i + 1n)) t = u(twice(t) + inc(i)); return t; }
console.log(String(work(seed)));
