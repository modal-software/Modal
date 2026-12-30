let seed = 300000;
function steps(n, k) { while (n !== 1) { n = n % 2 === 0 ? n / 2 : n * 3 + 1; k++; } return k; } // a loop: V8 has no tail calls
let best = 0;
for (let i = 1; i <= seed; i++) { const s = steps(i, 0); if (s > best) best = s; }
console.log(String(best));
