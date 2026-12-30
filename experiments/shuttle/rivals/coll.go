package main
var seed uint64 = 300000
func steps(n, k uint64) uint64 { for { if n == 1 { return k }; if n/2*2 == n { n, k = n/2, k+1 } else { n, k = n*3+1, k+1 } } } // a loop: Go has no tail calls
func main() { best := uint64(0); for i := uint64(1); i <= seed; i++ { if s := steps(i, 0); s > best { best = s } }; println(best) }
