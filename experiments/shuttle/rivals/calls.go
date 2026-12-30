package main
var seed uint64 = 7
func mix(a, b uint64) uint64 { if a > b { return a - b }; return b*3 + a }
func work(n, k, p, q uint64) uint64 {
	t, u, v := uint64(0), k, p
	for i := uint64(1); i <= n; i++ { t = t + mix(u, v) + q; u = u + k; v = v + p + t/8 }
	return t + u + v
}
func main() { println(work(100000000, seed, seed+4, seed+9)) }
