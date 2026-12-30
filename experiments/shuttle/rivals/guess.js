let seed = 300000000, which = 1;
const near = (t, x) => (t + Math.imul(x, 3) + 1) | 0, far = (t, x) => Math.imul(t ^ x, 5);
const table = []; for (let i = 0; i < 256; i++) table.push(which ? near : far);
function run(n) { let t = 0; for (let i = 0; i < n; i++) t = table[i & 255](t, i); return t; }
console.log(String(run(seed) >>> 0));
