package main
var seed uint64 = 200
func sum(n uint64) uint64 {
	var xs [100000]uint32
	for i := range xs { xs[i] = 7 }
	t := uint64(0)
	for r := uint64(1); r <= n; r++ { for i := 0; i <= 99999; i++ { if xs[i] > 3 { t = t + r } } }
	return t
}
func main() { println(sum(seed)) }
