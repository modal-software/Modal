// the time of each of the first calls of the same small work, in microseconds. With a wasm file, `row` of nest.c; without one, a loop of the same shape on doubles.
const fs = typeof Bun === "undefined" ? require("fs") : require("node:fs"); let f;
if (process.argv[2]) { const row = new WebAssembly.Instance(new WebAssembly.Module(fs.readFileSync(process.argv[2])), {}).exports.row; f = () => row(1000n, 3n, 5n, 7n, 11n); }
else {
    const step = (x, m) => { if (x > m) return x / 2 + 1; return x * 3 + m; };
    const row = (n, a, b, c, d) => { let s = a; for (let i = 1; i <= n; i++) { s = (s + step(i + a, b) * c + d) % 1048576; s = (s + step(s, c) + i * b) % 1048576; } return s; };
    f = () => row(1000, 3, 5, 7, 11);
}
const N = 6000, t = new Float64Array(N); let sum = 0;
for (let i = 0; i < N; i++) { const a = performance.now(); sum += Number(f()) % 7; t[i] = (performance.now() - a) * 1000; }
if (sum < 0) console.log(sum);
console.log(Array.from(t, x => x.toFixed(2)).join("\n"));
