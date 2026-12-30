package main
var seed uint64 = 30000000
func step(x, m uint64) uint64 { if x > m { return x/2 + 1 }; return x*3 + m }
func row(n, a, b, c, d uint64) uint64 {
	s := a
	for i := uint64(1); i <= n; i++ { s = s + step(i+a, b)*c + d; s = s + step(s, c) + i*b }
	return s
}
func main() { println(row(seed, 3, 5, 7, 11)) }
