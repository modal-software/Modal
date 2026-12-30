# gen.py DIR: the two big programs of the measures. `reached`: 54,000 functions of one line. `k32`: 4,000 functions of 32 names.
import sys
def write(name, n, names):
    with open(f"{sys.argv[1]}/{name}.modal", "w") as o:
        o.write('print := import("std").io.print\nu64 seed = 1\n')
        for i in range(n):
            o.write(f"f{i}(a: u64, b: u64): u64 {{\n" + "".join(f"    x{k} := ({f'x{k - 1}' if k else 'a'} + b) * 3 - a\n" for k in range(names)))
            v = f"x{names - 1}" if names else "a"
            o.write(f"    return {f'f{i - 1}(b, {v} + {i % 7}) + 1' if i % 100 else v if names else '(a + b) * 3 - a'}\n}}\n")
        o.write("main(): u8 {\n    u64 t = 0\n" + "".join(f"    t = t + f{i}(seed, 2)\n" for i in range(99, n, 100)) + '    print("all", t)\n    return 0\n}\n')
write("reached", 54000, 0)
write("k32", 4000, 32)
