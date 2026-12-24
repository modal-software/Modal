"""Differential checks for EXP-05 on x86-64 Linux. Run with python3 -I."""
import os
from pathlib import Path
import subprocess
import tempfile

binary = Path(__file__).resolve().parents[4] / "modal"


def cases():
    decl = ['print := import("std").io.print']
    calls, answers = [], []
    for bits in (8, 16, 32, 64):
        for signed in (False, True):
            ty = ("i" if signed else "u") + str(bits)
            low = -(1 << (bits - 1)) if signed else 0
            high = low + (1 << bits) - 1
            c = min(high, 32767)
            expr = "x"
            for _ in range(8):
                expr = f"(({expr} + {c}) * 3 - 7)"
            decl.append(f"{ty} f{ty}({ty} x) {{ return {expr} }}")
            for i, x in enumerate((low, high, 0, 1)):
                name = f"v{ty}_{i}"
                decl.append(f"{ty} {name} = {x}")
                calls.append(f"    print(f{ty}({name}))")
                for _ in range(8):
                    x = ((x + c) * 3 - 7 - low) % (1 << bits) + low
                answers.append(str(x))
    # Unsupported last operation after a long eligible prefix.
    prefix = "x"
    value = 1
    for _ in range(8):
        prefix = f"(({prefix} + 5) * 3 - 7)"
        value = (value + 5) * 3 - 7
    decl.append(f"u64 divend(u64 x) {{ return {prefix} / 3 }}")
    calls.append("    print(divend(vu64_3))")
    answers.append(str(value // 3))
    source = [*decl, "main(): u8 {", *calls, "    return 0", "}"]
    return "\n".join(source) + "\n", ("\n".join(answers) + "\n").encode()


def main():
    source, expected = cases()
    base = {k: v for k, v in os.environ.items() if not k.startswith("MODAL_")}
    with tempfile.TemporaryDirectory() as folder:
        src = Path(folder) / "main.modal"
        src.write_text(source)
        exe = src.with_suffix("")
        for mode in ("0", "1", "leaf"):
            env = dict(base, MODAL_REGS=mode)
            cmd = [binary, "-b", "native", "--stats", "-o", exe, src]
            stats = subprocess.check_output(cmd, env=env, timeout=20)
            if mode == "leaf" and b"leaf emitted 8" not in stats.splitlines():
                raise RuntimeError(stats)
            for run in ([exe], [binary, "-b", "native", "--run", src]):
                result = subprocess.check_output(run, env=env, timeout=20)
                if result != expected:
                    raise RuntimeError((mode, result, expected))
            print(mode, "OK")


if __name__ == "__main__":
    main()
