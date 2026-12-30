let seed = 200;
function sum(n) {
    const xs = new Uint32Array(100000);
    for (let i = 0; i <= 99999; i++) xs[i] = 7;
    let t = 0;
    for (let r = 1; r <= n; r++) for (let i = 0; i <= 99999; i++) if (xs[i] > 3) t = t + r;
    return t;
}
console.log(String(sum(seed)));
