package main
var seed uint64 = 400000000
func inc(x uint64) uint64 { return x + 3 }
func twice(x uint64) uint64 { return x * 2 }
func work(n uint64) uint64 { t := uint64(0); for i := uint64(1); i <= n; i++ { t = twice(t) + inc(i) }; return t }
func main() { println(work(seed)) }
