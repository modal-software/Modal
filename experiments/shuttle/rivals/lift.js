let wide = 640, high = 480, many = 300;
function paint(turn) {
    let sum = 0;
    for (let y = 0; y <= high; y++) for (let x = 0; x <= wide; x++) {
        const p = (Math.imul(((Math.imul(turn, wide) >>> 0) / 7 >>> 0) + ((Math.imul(y, wide) >>> 0) / 3 >>> 0), 2) + x) | 0;
        sum = (sum + Math.imul(p, p)) | 0;
    }
    return sum;
}
let s = 0;
for (let t = 0; t <= many; t++) s = (s + paint(t)) | 0;
console.log(String(s >>> 0));
