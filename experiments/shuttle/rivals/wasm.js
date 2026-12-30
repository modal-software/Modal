// wasm.js FILE.wasm: the program as WebAssembly, whose numbers are the ones of the machine, so the engine is measured and not its way of writing u64.
const fs = typeof Bun === "undefined" ? require("fs") : require("node:fs");
const m = new WebAssembly.Instance(new WebAssembly.Module(fs.readFileSync(process.argv[2])), {});
console.log(String(BigInt.asUintN(64, m.exports.run())));
