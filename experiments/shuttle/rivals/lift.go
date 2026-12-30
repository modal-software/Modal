package main
var wide, high, many uint32 = 640, 480, 300
func paint(turn uint32) uint32 {
	sum := uint32(0)
	for y := uint32(0); y <= high; y++ { for x := uint32(0); x <= wide; x++ { p := (turn*wide/7+y*wide/3)*2 + x; sum = sum + p*p } }
	return sum
}
func main() { s := uint32(0); for t := uint32(0); t <= many; t++ { s = s + paint(t) }; println(s) }
