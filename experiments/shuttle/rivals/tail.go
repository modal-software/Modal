package main
var seed uint64 = 100000000
func tail(n, acc uint64) uint64 { for n != 0 { n, acc = n-1, acc+n }; return acc } // a loop: Go has no tail calls
func main() { println(tail(seed, 0)) }
