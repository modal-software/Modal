let seed = 100000000;
function tail(n, acc) { while (n !== 0) { acc = acc + n; n = n - 1; } return acc; } // a loop: V8 has no tail calls
console.log(String(tail(seed, 0)));
