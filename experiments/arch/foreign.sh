#!/usr/bin/env bash
# foreign.sh: kernels.{c,cpp,rs,zig} compiled by whichever compilers are here, taken as pieces by foreign.c.
set -u
cd "$(dirname "$0")"; w=$(mktemp -d); trap 'rm -rf "$w"' EXIT
gcc -O2 -Wall -Wextra foreign.c -o "$w/foreign" || exit 1
plain="-O3 -c -fno-stack-protector -mno-red-zone -ffunction-sections"
gcc $plain kernels.c -o "$w/gcc.o" || exit 1
command -v clang > /dev/null && clang $plain kernels.c -o "$w/clang.o"
command -v g++ > /dev/null && g++ $plain -fno-exceptions kernels.cpp -o "$w/cpp.o"
command -v rustc > /dev/null && rustc --crate-type=lib --emit=obj -C opt-level=3 -C panic=abort -C no-redzone=yes \
    -C relocation-model=static kernels.rs -o "$w/rust.o"
command -v zig > /dev/null && zig build-obj -OReleaseFast -fno-stack-check -fno-stack-protector -mno-red-zone -ffunction-sections \
    -target x86_64-linux-none -mcpu=baseline --cache-dir "$w/z" --global-cache-dir "$w/zg" -femit-bin="$w/zig.o" kernels.zig
run() { echo "== $*"; (cd "$w" && ./foreign "$@"); }
run mean sum=sum_any gcc.o
run mean sum=sum_avx2 gcc.o
[ -f "$w/clang.o" ] && run mean sum=sum_avx2 clang.o
[ -f "$w/cpp.o" ] && run mean sum=sum_cpp gcc.o cpp.o
[ -f "$w/rust.o" ] && run mean sum=sum_rust gcc.o rust.o
[ -f "$w/zig.o" ] && run mean sum=sum_zig gcc.o zig.o
run mean gcc.o
true
