package main
var seed uint64 = 38
func fib(n uint64) uint64 { if n < 2 { return n }; return fib(n-1) + fib(n-2) }
func main() { println(fib(seed)) }
