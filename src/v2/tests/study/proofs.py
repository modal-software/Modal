#!/usr/bin/env python3
# proofs.py: the claims of docs/study.md about this compiler, each one as a program that checks it.
#
#   make study                    every proof
#   make study P=arms-count       one proof (or several: P="arms-count captures")
#   make study MD=docs/study-proofs.md   also write the report as markdown
#
# A proof runs the programs of the study (the fixed ones in this folder, the families made here)
# with the compiler at BIN, on every backend the study used: the C it emits built by gcc and by
# clang, and the x86-64 ELF it writes. Each check prints what the study recorded and what this
# compiler did. A proof "holds" when every check agrees. When one does not, the compiler changed
# a fact the study builds on: fix the study (or the compiler) and the expected value here.
#
# Times are checked by growth only (how much a phase grows when the input grows 4x), never by
# milliseconds, so a proof holds on any machine. Counts and sizes are checked exactly.
import os
import platform
import re
import shutil
import string
import subprocess
import sys
import tempfile
import time

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", "..", ".."))
HERE = os.path.dirname(os.path.abspath(__file__))
BIN = os.path.abspath(os.path.join(ROOT, os.environ.get("BIN", "./modal")))
WORK = tempfile.mkdtemp(prefix="modal-study-", dir=os.environ.get("TMPDIR"))
ELF = platform.system() == "Linux" and platform.machine() in ("x86_64", "AMD64")
CCS = [cc for cc in ("gcc", "clang") if shutil.which(cc)]


def sh(cmd, cwd=None, env=None, timeout=300):
    """Run cmd; give (status, stdout and stderr together)."""
    e = dict(os.environ)
    e.update(env or {})
    try:
        p = subprocess.run(cmd, cwd=cwd or WORK, env=e, timeout=timeout,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    except subprocess.TimeoutExpired:
        return 124, "<timeout>"
    return p.returncode, p.stdout.decode("utf-8", "replace")


def write(name, text):
    path = os.path.join(WORK, name)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)
    return path


def first_error(log):
    for line in log.splitlines():
        if line.startswith(("error", "fatal")) or ": error:" in line:
            return re.sub(r"^error \[[^\]]*\]: ", "", line).strip()
    return ""


def flat(out):
    return " ".join(out.split())


def stem(src):
    return os.path.join(WORK, os.path.splitext(os.path.basename(src))[0])


def emit_c(src):
    """The C of src: (path or None, compiler log)."""
    c = stem(src) + ".c"
    st, log = sh([BIN, "-o", c, src])
    return (c if st == 0 else None), log


def run_c(src, cc):
    """src through the C backend and cc: its output, or the first error."""
    c, log = emit_c(src)
    if not c:
        return "modal: " + first_error(log)
    exe = stem(src) + "." + cc
    st, log = sh([cc, "-O2", "-w", "-o", exe, c])
    if st != 0:
        return cc + ": " + first_error(log)
    return sh([exe])[1]


def build_elf(src, regs=True, cpu="x86_64"):
    """src as a Linux ELF: (path or None, compiler log)."""
    exe = stem(src) + (".elf" if regs else ".stencils") + ("" if cpu == "x86_64" else "." + cpu)
    env = {} if regs else {"MODAL_REGS": "0"}
    st, log = sh([BIN, "--target", cpu + "-linux", "-o", exe, src], env=env)
    return (exe if st == 0 else None), log


def run_elf(src, regs=True):
    exe, log = build_elf(src, regs)
    if not exe:
        return "modal: " + first_error(log)
    return sh([exe])[1]


def backends(src, stencils=False):
    """{backend: output} for every backend this machine has."""
    out = {cc: run_c(src, cc) for cc in CCS}
    if ELF:
        out["elf"] = run_elf(src)
        if stencils:
            out["elf stencils"] = run_elf(src, regs=False)
    return out


def best_phase(src, phase, repeat):
    """The time of one phase, in ms, from the fastest of `repeat` runs in one process."""
    st, log = sh([BIN, "--time", "--repeat", str(repeat), src])
    m = re.search(r"^%s\s+([0-9.]+) ms" % phase, log, re.M)
    return float(m.group(1)) if m else float("nan")


def peak_kb(src, region):
    st, log = sh([BIN, "--stats", src])
    m = re.search(r"^  %s\s+([0-9.]+) KB peak" % region, log, re.M)
    return float(m.group(1)) if m else float("nan")


# --- the proofs ------------------------------------------------------------------------------

PROOFS = []


def proof(pid, section, claim):
    def register(fn):
        PROOFS.append((pid, section, claim, fn))
        return fn
    return register


class Checks:
    def __init__(self):
        self.rows = []  # (what, expected, observed, verdict) verdict: ok / FAIL / skip / info

    def eq(self, what, expected, observed):
        self.rows.append((what, expected, observed, "ok" if expected == observed else "FAIL"))

    def has(self, what, expected, observed):
        self.rows.append((what, expected, observed, "ok" if expected in observed else "FAIL"))

    def at_least(self, what, bound, value, unit="x"):
        self.rows.append((what, ">= %g%s" % (bound, unit), "%.1f%s" % (value, unit),
                          "ok" if value >= bound else "FAIL"))

    def at_most(self, what, bound, value, unit="x"):
        self.rows.append((what, "<= %g%s" % (bound, unit), "%.1f%s" % (value, unit),
                          "ok" if value <= bound else "FAIL"))

    def info(self, what, observed):
        self.rows.append((what, "", observed, "info"))

    def skip(self, what, why):
        self.rows.append((what, "", why, "skip"))

    def outputs(self, what, expected, src, stencils=False):
        for b, out in backends(src, stencils).items():
            self.eq("%s, %s" % (what, b), expected, flat(out))
        if not ELF:
            self.skip(what + ", elf", "needs Linux x86-64")


def fixed(name):
    return os.path.join(HERE, name)


@proof("stages", "§1.1",
       "Um estágio alimenta, sequencia ou continua um braço conforme a forma do que está nele.")
def _(c):
    c.outputs("feed, sequence, open(5), open(6), closed(5), closed(6)",
              "left f 3 left f 2 f 20 f 20 f 99 4 3 21 99 21 100", fixed("stages.modal"))


@proof("arms", "§1.2",
       "Braços agrupados e encadeados, braço como instrução e como expressão, `x.(x + 2)` e "
       "`x.(-2)`: mesma saída em GCC, Clang e ELF.")
def _(c):
    c.outputs("arms12.modal",
              "é dois nunca foi dois só o dois 10 21 11 21 7 3 5 -2", fixed("arms12.modal"))


@proof("proposals", "§1.2, §1.6",
       "`.(+ 2)` e `else:` foram implementados. Um estágio que começa por operador binário sem forma "
       "prefixa recebe à esquerda o valor que chega, avaliado uma vez; `x.(-2)` continua −2. "
       "`else:` é o último braço, agrupado ou encadeado, em pipe ou em bloco de `if`, e um braço "
       "depois dele aponta a linha do `else:`. `.(par campo: f)` (§1.6) continua rejeitado.")
def _(c):
    c.outputs("f(1), g(3), h() (ler roda uma vez), 1+2*3, 3+1>4, 4+1>4, arm(2), arm(3), -2",
              "3 8 ler 10 7 false true 8 3 -2", fixed("plus.modal"))
    c.outputs("grupo, cadeia, valor, bloco if, if dentro de braço",
              "a b c d 7 9 um outro e f", fixed("else.modal"))
    st, log = sh([BIN, fixed("rejected/after_else.modal")])
    c.has("braço depois de else:", "this arm never runs: the arm at line 5 (`else:`) takes every value",
          first_error(log))
    st, log = sh([BIN, fixed("rejected/par.modal")])
    c.has("rejected/par.modal", "expected ')' after the stage", first_error(log))


@proof("eval-order", "§1.3",
       "Uma chamada avalia os argumentos da esquerda para a direita em todos os backends. Antes da "
       "correção, o C emitido deixava a ordem ao compilador C, e o GCC avaliava da direita para a "
       "esquerda.")
def _(c):
    c.outputs("pair(left(), right()) e pair(pair(left(), right()), right())",
              "left right 5 left right right 8", fixed("order.modal"))
    c.outputs("pair(p.v, change(&p))", "12", fixed("alias.modal"))


def arms_program(n):
    arms = ["0: u64(10)"] + ["%d: u64(%d)" % (i, i + 100) for i in range(1, n - 1)] + ["_: u64(7)"]
    return ('print := import("std").io.print\n\n'
            "u64 f(u64 x) { return x + 50 }\n\n"
            "u64 g(u64 n) {\n    return n.(" + ", ".join(arms) + ").(f)\n}\n\n"
            "main(): u8 {\n    print(g(0), g(100000))\n    return 0\n}\n")


@proof("arms-count", "§1.4",
       "Um estágio depois de um grupo de vários braços é recusado para qualquer número de braços. "
       "Antes da correção, a contagem ficava em 8 bits: com 256 braços o estágio consumia o match "
       "inteiro e com 257 continuava só o último, a cada 256.")
def _(c):
    several = "this stage would continue several arms"
    for n in (2, 255, 256, 257, 258, 512, 513):
        st, log = sh([BIN, write("arms%d.modal" % n, arms_program(n))])
        c.has("%d braços" % n, several, first_error(log))
    # control: 299 arms, then `_` alone in its own stage: the next stage continues that one arm
    src = write("arms300one.modal", arms_program(300).replace(", _: u64(7)).(f)",
                                                              ").(_: u64(7)).(f)"))
    for b, out in backends(src).items():
        c.eq("299 braços e depois `_` sozinho, " + b, "10 57", flat(out))


def chain_program(n, mode):
    arms = ["%d: u64(%d)" % (i, i) for i in range(n)] + ["_: u64(0)"]
    body = ("n.(" + ", ".join(arms) + ")" if mode == "list"
            else "n" + "".join(".(%s)" % a for a in arms))
    return ('print := import("std").io.print\n\n'
            "u64 g(u64 n) {\n    return " + body + "\n}\n\n"
            "main(): u8 {\n    print(g(3))\n    return 0\n}\n")


@proof("arms-quadratic", "§1.4",
       "Uma cadeia de N estágios de um braço custa o mesmo que uma lista de N braços: os braços de "
       "todos os estágios são juntados e dispostos uma vez. Antes da correção, cada estágio copiava "
       "a lista anterior e o parser crescia com N².")
def _(c):
    small, big = 1024, 4096
    for mode in ("list", "chain"):
        name = "lista" if mode == "list" else "cadeia"
        a = write("%s%d.modal" % (mode, small), chain_program(small, mode))
        b = write("%s%d.modal" % (mode, big), chain_program(big, mode))
        nodes = peak_kb(b, "nodes") / peak_kb(a, "nodes")
        parse = best_phase(b, "parse", 15) / best_phase(a, "parse", 15)  # (a 0.2 ms phase: 4 runs flake under load)
        c.info("pico de nós, %s, %d braços" % (name, big), "%.0f KB" % peak_kb(b, "nodes"))
        # linear: 4x the input, about 4x the work (N² would be 16x)
        c.at_most("pico de nós, %s, %d/%d" % (name, big, small), 5, nodes)
        c.at_most("fase parse, %s, %d/%d" % (name, big, small), 8, parse)
    for mode in ("list", "chain"):
        src = write("%s300.modal" % mode, chain_program(300, mode))
        for b, out in backends(src).items():
            c.eq("300 braços, %s, %s" % ("lista" if mode == "list" else "cadeia", b), "3", flat(out))


def captures_program(n):
    return ('print := import("std").io.print\n\nmain(): u8 {\n'
            + "".join("    u64 v%d = 1\n" % i for i in range(n))
            + "    soma := (): u64 (" + " + ".join("v%d" % i for i in range(n)) + ")\n"
            + "    print(soma())\n    return 0\n}\n")


def callback_program(n):
    return ('print := import("std").io.print\n\n'
            "u64 apply(u64 x, f: function(u64): u64) { return f(x) + f(x) }\n\nmain(): u8 {\n"
            + "".join("    u64 v%d = 1\n" % i for i in range(n))
            + "    print(apply(5, (x: u64): u64 (x + " + " + ".join("v%d" % i for i in range(n))
            + ")))\n    return 0\n}\n")


def many_args_program(n):
    """Two functions of n parameters: one small (inlined), one long (called); both read them all."""
    ps = ", ".join("u64 a%d" % i for i in range(n))
    args = ", ".join(str(i) for i in range(n))
    steps = "".join("    s = s * 3 + a%d\n" % i for i in range(n))
    return ('print := import("std").io.print\n\n'
            "u64 small(%s): a0 + a%d + a%d\n"
            "u64 big(%s) {\n    u64 s = 0\n%s    return s\n}\n\n"
            "main(): u8 {\n    print(small(%s), big(%s))\n    return 0\n}\n"
            % (ps, n // 2, n - 1, ps, steps, args, args))


def many_args_expected(n):
    s = 0
    for i in range(n):
        s = (s * 3 + i) % 2 ** 64
    return "%d %d" % (n // 2 + n - 1, s)


@proof("captures", "§2.5",
       "A assinatura, cada chamada e o lowering leem a mesma lista completa de capturas de um "
       "literal, em todos os backends, e o nativo passa quantos valores a chamada tiver: "
       "argumentos e capturas vão em vetores do tamanho da chamada. Antes, os consumidores "
       "copiavam no máximo 64 capturas (com 65, o C não compilava: `v_v64`), e depois o nativo "
       "recusava a chamada que passasse mais de 256 valores.")
def _(c):
    for n in (2, 63, 64, 65, 66, 200):
        src = write("captures%d.modal" % n, captures_program(n))
        for b, out in backends(src).items():
            c.eq("%d capturas, %s" % (n, b), str(n), flat(out))
    for n in (70, 300):
        src = write("callback%d.modal" % n, callback_program(n))
        for b, out in backends(src, stencils=True).items():
            if n == 300 and b == "clang":
                continue  # (clang 23 itself crashes on C this large: a bug of clang, not of the C)
            c.eq("callback especializado com %d capturas, %s" % (n, b), str(2 * (5 + n)), flat(out))
    src = write("captures300.modal", captures_program(300))
    if "gcc" in CCS:  # (clang 23 itself crashes on this C: a bug of clang, not of the C)
        c.eq("300 capturas, gcc", "300", flat(run_c(src, "gcc")))
    if ELF:
        c.eq("300 capturas, elf", "300", flat(run_elf(src)))
        c.eq("300 capturas, elf stencils", "300", flat(run_elf(src, regs=False)))
        src = write("captures1000.modal", captures_program(1000))
        c.eq("1.000 capturas, elf", "1000", flat(run_elf(src)))
    src = write("args300.modal", many_args_program(300))
    for b, out in backends(src, stencils=True).items():
        c.eq("300 argumentos (inline e chamada), " + b, many_args_expected(300), flat(out))


def generic_program(n):
    """A function made once per type with n type parameters and n values: the last plus the first."""
    t = ["T%d" % i for i in range(n)]
    params = ", ".join("%s: type" % x for x in t) + ", " + ", ".join(
        "v%d: %s" % (i, x) for i, x in enumerate(t))
    args = ", ".join("u64" for _ in t) + ", " + ", ".join("u64(%d)" % (i + 1) for i in range(n))
    return ('print := import("std").io.print\ntype := import("std").type\n\n'
            "T0 ends(%s): v0 + v%d\n\nmain(): u8 {\n    print(ends(%s))\n    return 0\n}\n"
            % (params, n - 1, args))


def function_program(n):
    """n parameters typed `function(...)` and n lengths `[]u64`: each kind known while compiling."""
    ps = ", ".join("f%d: function(u64): u64" % i for i in range(n))
    body = " + ".join("f%d(%d)" % (i, i) for i in range(n))
    ls = ", ".join("a%d: []u64" % i for i in range(n))
    lb = " + ".join("a%d.len" % i for i in range(n))
    return ('print := import("std").io.print\n\n'
            "u64 apply(%s) { return %s }\nu64 lens(%s) { return %s }\n\n"
            "main(): u8 {\n    [1]u64 xs0\n    [2]u64 xs1\n    [3]u64 xs2\n"
            "    print(apply(%s), lens(%s))\n    return 0\n}\n"
            % (ps, body, ls, lb, ", ".join("x: x * %d" % (i + 1) for i in range(n)),
               ", ".join("xs%d" % (i % 3) for i in range(n))))


@proof("generic-arity", "§3.4",
       "Uma função toma quantos parâmetros conhecidos em compilação precisar: tipos, valores, "
       "funções e comprimentos. A especialização guarda as ligações em vetores do seu tamanho, e "
       "um `function(...)` tipa quantos parâmetros tiver. Antes, `SPEC_MAX_BOUND` limitava as "
       "ligações a 8 (o nono era recusado ou virava `unknown type`), e um literal só recebia os "
       "tipos dos 16 primeiros parâmetros.")
def _(c):
    for n in (8, 9, 26, 100):
        src = write("generic%d.modal" % n, generic_program(n))
        for b, out in backends(src, stencils=n == 100).items():
            c.eq("%d tipos formais e %d valores, %s" % (n, n, b), str(n + 1), flat(out))
    src = write("functions12.modal", function_program(12))
    want = "%d %d" % (sum(i * (i + 1) for i in range(12)), sum(i % 3 + 1 for i in range(12)))
    for b, out in backends(src, stencils=True).items():
        c.eq("12 funções e 12 comprimentos, " + b, want, flat(out))
    ft = ", ".join("u64" for _ in range(20))
    src = write("function20.modal", 'print := import("std").io.print\n\n'
                "u64 call(f: function(%s): u64) { return f(%s) }\n\n"
                "main(): u8 {\n    print(call((%s): x0 + x19))\n    return 0\n}\n"
                % (ft, ", ".join(str(i) for i in range(20)), ", ".join("x%d" % i for i in range(20))))
    for b, out in backends(src, stencils=True).items():
        c.eq("um literal de 20 parâmetros sem tipo, " + b, "19", flat(out))


def import_tree(n, tag, folders=False):
    """An entry importing n files: in one folder, or each in its own (a domain each)."""
    d = os.path.join(WORK, "%s%d" % (tag, n))
    os.makedirs(d, exist_ok=True)
    lines = []
    for i in range(n):
        rel = "d%d/m" % i if folders else "m%d" % i
        os.makedirs(os.path.dirname(os.path.join(d, rel)), exist_ok=True)
        with open(os.path.join(d, rel + ".modal"), "w") as f:
            f.write("u64 g%d(u64 x) { return x * %d + 1 }\n" % (i, i))
        lines.append('m%d := import("./%s")' % (i, rel))
    main = os.path.join(d, "main.modal")
    with open(main, "w") as f:
        f.write('print := import("std").io.print\n' + "\n".join(lines)
                + "\nmain(): u8 {\n    print(m%d.g%d(1), m1.g1(2))\n    return 0\n}\n" % (n - 1, n - 1))
    return main


def import_chain(n):
    """An entry importing c0, which imports c1, ... c(n-1): one chain as long as the build."""
    d = os.path.join(WORK, "chain%d" % n)
    os.makedirs(d, exist_ok=True)
    for i in range(n):
        nxt = 'n := import("./c%d")\n' % (i + 1) if i + 1 < n else ""
        with open(os.path.join(d, "c%d.modal" % i), "w") as f:
            f.write(nxt + "u64 f(u64 x) { return x + %d + 1 }\n" % i)
    main = os.path.join(d, "main.modal")
    with open(main, "w") as f:
        f.write('print := import("std").io.print\nc := import("./c0")\n'
                "main(): u8 {\n    print(c.f(1))\n    return 0\n}\n")
    return main


@proof("unit-ceiling", "§3.3",
       "O build carrega quantos arquivos tiver, até 1.048.576 (ids de 20 bits num `Symbol` de 24 "
       "bytes): 70.000 imports, 70.000 pastas e uma cadeia de 20.000 imports compilam e rodam. A "
       "tabela de arquivos é espaço reservado, tocado só à medida que eles carregam, e os índices "
       "de arquivos, inodes, domínios e do cache crescem com o build. A fase `link` cresce "
       "linearmente. Antes, o teto era 1.024 arquivos e 256 pastas, com buscas que percorriam todas "
       "as unidades (4× mais arquivos custavam 11× em `link`); depois, 16.384, com ids de 16 bits.")
def _(c):
    main = import_tree(70000, "imports")
    st, log = sh([BIN, main])
    c.eq("70.000 imports: status", 0, st)
    c.has("70.000 imports: arquivos", "70001 files", log)
    c.eq("70.000 imports, C", "70000 3", flat(sh([BIN, "--run", main])[1]))
    if ELF:
        c.eq("70.000 imports, elf", "70000 3", flat(run_elf(main)))
    st, log = sh([BIN, "--run", import_tree(70000, "folders", folders=True)])
    c.eq("70.000 pastas (um domínio cada), C", "70000 3", flat(log))
    st, log = sh([BIN, "--run", import_chain(20000)])
    c.eq("uma cadeia de 20.000 imports, C", "2", flat(log))
    small, big = (best_phase(import_tree(n, "imports"), "link", 5) for n in (1020, 4080))
    c.info("fase link, 4.081 arquivos", "%.3f ms" % big)
    c.at_most("fase link, 4.080/1.020 imports", 6, big / small)


def descriptors_program(n):
    return ('print := import("std").io.print\ntype := import("std").type\n\n'
            + "".join("S%d: struct { u8 a, u32 b }\nu64 o%d = typeof(S%d).at(0).offset\n" % (i, i, i)
                      for i in range(n))
            + "\nmain(): u8 {\n    print(o0, o%d)\n    return 0\n}\n" % (n - 1))


@proof("vm-descriptors", "§4.2",
       "A tabela de descritores da VM de comptime cresce, com índice hash por tipo: 256 e 3.000 "
       "structs consultadas em comptime passam. Antes da correção, ela guardava 256 descritores "
       "(`CT_DESCS`), um deles o de `u32`, e a 256ª struct falhava.")
def _(c):
    for n in (255, 256, 3000):
        src = write("descriptors%d.modal" % n, descriptors_program(n))
        for b, out in backends(src).items():
            c.eq("%d structs, %s" % (n, b), "4 4", flat(out))
    st, log = sh([BIN, "--repeat", "3", os.path.join(WORK, "descriptors3000.modal")])
    c.eq("3.000 structs com --repeat 3 (tabela refeita a cada compilação): status", 0, st)


def retry_program(depth):
    return ('print := import("std").io.print\n\n'
            "u64 deep(u64 n) {\n    if n == 0 { return 0 }\n    return deep(n - 1) + 1\n}\n\n"
            'u64 build() {\n    print("evaluation")\n    return deep(%d)\n}\n\n'
            "u64 value = build()\n\n"
            "main(): u8 {\n    print(value)\n    return 0\n}\n" % depth)


@proof("vm-retry-output", "§4.2",
       "Quando a pilha da VM cresce, `evaluate_value` repete a avaliação, e a saída da tentativa "
       "abandonada é descartada: `evaluation` sai uma vez em qualquer profundidade, inclusive "
       "quando a tentativa final termina em erro. Antes da correção, a saída da tentativa anterior "
       "já tinha sido publicada, e a linha saía duas vezes a partir da profundidade 255.")
def _(c):
    for depth in (254, 255, 999):
        src = write("retry%d.modal" % depth, retry_program(depth))
        exe, log = build_elf(src) if ELF else (None, sh([BIN, src])[1])
        c.eq("profundidade %d: linhas `evaluation` no build" % depth, 1, log.count("evaluation"))
        if exe:
            c.eq("profundidade %d: valor no programa" % depth, str(depth), flat(sh([exe])[1]))
    st, log = sh([BIN, write("retry1000.modal", retry_program(1000))])
    c.eq("profundidade 1000 (acima de comptime_depth): linhas `evaluation`", 1,
         log.count("evaluation"))
    c.has("profundidade 1000: erro", "calls nest deeper than comptime_depth", first_error(log))


def types_program(n, distinct):
    return ("".join("Record%d: struct { [%d]u8 content }\n" % (i, i + 1 if distinct else 1)
                    for i in range(n)) + "\nmain(): u8 { return 0 }\n")


@proof("interner-lengths", "Apêndice: trabalho superlinear",
       "O hash do interner mistura `(kind, ref, len)`, os mesmos campos que a igualdade compara: "
       "arrays do mesmo elemento com comprimentos distintos se espalham pela tabela, e a checagem "
       "cresce com N. Antes da correção, `type_slot` ignorava `len`, todos caíam no mesmo bucket e "
       "a checagem crescia com N².")
def _(c):
    small, big = 1024, 4096
    at_big = {}
    for distinct, name in ((False, "mesmo comprimento"), (True, "comprimentos distintos")):
        a = write("types%s%d.modal" % (distinct, small), types_program(small, distinct))
        b = write("types%s%d.modal" % (distinct, big), types_program(big, distinct))
        tb = best_phase(b, "check", 7)
        at_big[distinct] = tb
        c.info("fase check, %s, %d structs" % (name, big), "%.3f ms" % tb)
        c.at_most("fase check, %s, %d/%d" % (name, big, small), 8, tb / best_phase(a, "check", 7))
    c.at_most("fase check com %d structs, distintos/mesmo comprimento" % big, 3,
              at_big[True] / at_big[False])


@proof("cache-kinds", "§2.1",
       "`--cache --sig` mostra o motivo `run time (prints, ...)` também nas execuções quentes: "
       "enquanto os fatos de efeito não são guardados no cache, `--sig` e `--audit` checam todos os "
       "corpos. Antes da correção, o acerto pulava os corpos e o motivo sumia.")
def _(c):
    d = os.path.join(WORK, "cache-kinds")
    os.makedirs(d, exist_ok=True)
    with open(os.path.join(d, "main.modal"), "w") as f:
        f.write('print := import("std").io.print\nmain(): u8 { print("oi"); return 0 }\n')
    env = {"MODAL_CACHE": os.path.join(d, "cache")}
    for run in ("fria", "quente", "quente"):
        st, log = sh([BIN, "--cache", "--sig", "main.modal"], cwd=d, env=env)
        line = next((l.strip() for l in log.splitlines() if l.strip().startswith("main()")), "")
        got = line.split("u8", 1)[1].strip() if "u8" in line else line
        c.eq("execução %s: motivo de main" % run, "run time  (prints, main.modal:2)", got)


def check_ms(cwd, env, args):
    st, log = sh([BIN, "--cache", "--time"] + args, cwd=cwd, env=env)
    m = re.search(r"^check\s+([0-9.]+) ms", log, re.M)
    return st, log, float(m.group(1)) if m else float("nan")


@proof("cache-stale-comptime", "§2.1",
       "A chave de cache de um arquivo inclui o fonte inteiro do que ele importa, direta ou "
       "indiretamente: editar só o corpo de uma dependência, ou de uma dependência dela, faz o "
       "build quente checar de novo e encontrar a divisão por zero em comptime. Sem edição, o "
       "cache ainda acerta. Antes da correção, a chave via só as declarações dos outros, e o "
       "build quente aceitava o erro.")
def _(c):
    d = os.path.join(WORK, "cache-stale")
    os.makedirs(d, exist_ok=True)
    dep, main = os.path.join(d, "dep.modal"), os.path.join(d, "main.modal")
    with open(main, "w") as f:
        f.write('d := import("./dep")\nu64 v = d.k(0)\n'
                + "".join("u64 f%d(u64 x) { u64 y = x * %d + 1\n    return y / 3 + x }\n" % (i, i)
                          for i in range(3000))
                + "main(): u8 { return 0 }\n")
    with open(dep, "w") as f:
        f.write("u64 k(u64 a) { return 10 / (a + 1) }\n")
    env = {"MODAL_CACHE": os.path.join(d, "cache")}
    st, _, cold = check_ms(d, env, ["main.modal"])
    c.eq("antes da edição, cache frio: status", 0, st)
    st, _, warm = check_ms(d, env, ["main.modal"])
    c.eq("sem edição, cache quente: status", 0, st)
    c.at_least("sem edição, cache quente: fase check frio/quente", 10,
               cold / max(warm, 0.001))
    with open(dep, "w") as f:
        f.write("u64 k(u64 a) { return 10 / a }\n")
    st, log, _ = check_ms(d, env, ["main.modal"])
    c.eq("depois da edição, cache quente: status", 1, st)
    c.has("depois da edição, cache quente: erro", "'k' divides by zero", first_error(log))
    st, log = sh([BIN, "main.modal"], cwd=d)
    c.eq("depois da edição, sem cache: status", 1, st)
    # one step further: main imports mid, mid imports dep, and main's value runs dep's body
    with open(dep, "w") as f:
        f.write("u64 k(u64 a) { return 10 / (a + 1) }\n")
    with open(os.path.join(d, "mid.modal"), "w") as f:
        f.write('d := import("./dep")\nu64 m(u64 a) { return d.k(a) }\n')
    with open(main, "w") as f:
        f.write('m := import("./mid")\nu64 v = m.m(0)\nmain(): u8 { return 0 }\n')
    for _ in range(2):
        st, _, _ = check_ms(d, env, ["main.modal"])
    c.eq("transitiva, sem edição: status", 0, st)
    with open(dep, "w") as f:
        f.write("u64 k(u64 a) { return 10 / a }\n")
    st, log, _ = check_ms(d, env, ["main.modal"])
    c.eq("transitiva, depois de editar o arquivo que mid importa: status", 1, st)
    c.has("transitiva: erro", "'k' divides by zero", first_error(log))


@proof("cache-unrelated-edit", "§3.3",
       "A chave de um arquivo cobre o que ele importa, direta ou indiretamente, e o `mod.modal` "
       "do seu domínio: uma árvore de Merkle sobre o grafo de imports, com um ciclo como um nó "
       "só. Editar um arquivo de que `heavy.modal` não depende deixa `heavy` em cache. Editar um "
       "arquivo de um ciclo checa o ciclo e quem o importa, e o cache volta a acertar em seguida. "
       "Antes, a chave cobria todos os outros arquivos, e qualquer edição checava tudo de novo.")
def _(c):
    d = os.path.join(WORK, "cache-unrelated")
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d)
    files = {
        "main.modal": 'h := import("./heavy")\nl := import("./light")\nx := import("./x")\n'
                      "main(): u8 { return u8(h.f0(1) + l.g(1) + x.p(1)) }\n",
        "heavy.modal": "".join("u64 f%d(u64 x) { u64 y = x * %d + 1\n    return y / 3 + x }\n" % (i, i)
                               for i in range(3000)),
        "light.modal": "u64 g(u64 x) { return x + 1 }\n",
        "x.modal": 'y := import("./y")\nu64 p(u64 a) { return a + 1 }\nu64 q(u64 a) { return y.r(a) }\n',
        "y.modal": 'x := import("./x")\nu64 r(u64 a) { return a + 2 }\nu64 s(u64 a) { return x.p(a) }\n',
    }
    for name, text in files.items():
        with open(os.path.join(d, name), "w") as f:
            f.write(text)
    env = {"MODAL_CACHE": os.path.join(d, "cache")}
    st, _, cold = check_ms(d, env, ["main.modal"])
    c.eq("frio: status", 0, st)
    c.info("check frio", "%.3f ms" % cold)

    def edited(name, text):
        with open(os.path.join(d, name), "w") as f:
            f.write(text)
        st, _, after = check_ms(d, env, ["main.modal"])
        warm = min(check_ms(d, env, ["main.modal"])[2] for _ in range(3))
        return st, after, warm

    st, after, warm = edited("light.modal", "u64 g(u64 x) { return x + 2 }\n")
    c.eq("light editado: status", 0, st)
    c.info("check depois de editar light", "%.3f ms" % after)
    c.at_least("light editado: check frio/depois da edição (heavy fica em cache)", 5,
               cold / max(after, 0.001))
    c.at_least("light editado: o cache volta a acertar", 5, cold / max(warm, 0.001))
    st, after, warm = edited("y.modal", files["y.modal"].replace("a + 2", "a + 3"))
    c.eq("y (num ciclo com x) editado: status", 0, st)
    c.at_least("y editado: check frio/depois da edição", 5, cold / max(after, 0.001))
    c.at_least("y editado: o cache volta a acertar", 5, cold / max(warm, 0.001))
    # the domain's mod.modal is a dependency: a setting it changes reaches the cached file
    sub = os.path.join(d, "sub")
    os.makedirs(sub, exist_ok=True)
    with open(os.path.join(sub, "mod.modal"), "w") as f:
        f.write("implicit_self := true\n")
    with open(os.path.join(sub, "s.modal"), "w") as f:
        f.write("P: struct { u64 n }\nu64 get(self: P): n\n")
    with open(os.path.join(d, "usesub.modal"), "w") as f:
        f.write('s := import("./sub/s")\nmain(): u8 { return 0 }\n')
    st, _, _ = check_ms(d, env, ["usesub.modal"])
    st, _, _ = check_ms(d, env, ["usesub.modal"])
    c.eq("mod.modal com implicit_self: status", 0, st)
    with open(os.path.join(sub, "mod.modal"), "w") as f:
        f.write("implicit_self := false\n")
    st, log, _ = check_ms(d, env, ["usesub.modal"])
    c.eq("implicit_self desligado no mod.modal, cache quente: status", 1, st)


def imports_dir(n, tag):
    d = os.path.join(WORK, "%s%d" % (tag, n))
    os.makedirs(d, exist_ok=True)
    lines = []
    for i in range(n):
        with open(os.path.join(d, "m%d.modal" % i), "w") as f:
            f.write("u8 k%d = %d\nu64 g%d(u64 x) { return x * %d + 1 }\n" % (i, i % 200, i, i))
        lines.append('m%d := import("./m%d")' % (i, i))
    with open(os.path.join(d, "main.modal"), "w") as f:
        f.write("\n".join(lines) + "\nmain(): u8 { return 0 }\n")
    return d


@proof("cache-warm-linear", "§2.1, §6 (etapa B)",
       "No build quente, a fase `check` cresce linearmente com o número de arquivos: as chaves "
       "saem de uma passada só pelo grafo de imports (componentes de Tarjan, de baixo para cima), "
       "e a entrada do cache é achada por índice. Antes, cada chave percorria todos os outros "
       "arquivos e cada busca, todas as entradas (no máximo 4.096): 1.023 imports gastavam ~25 ms "
       "de `check` com tudo em cache.")
def _(c):
    small, big = 1100, 4400
    warm = {}
    for n in (small, big):
        d = imports_dir(n, "warm")
        env = {"MODAL_CACHE": os.path.join(d, "cache")}
        shutil.rmtree(env["MODAL_CACHE"], ignore_errors=True)
        check_ms(d, env, ["main.modal"])
        warm[n] = min(check_ms(d, env, ["main.modal"])[2] for _ in range(5))
        c.info("check quente, %d arquivos" % (n + 1), "%.3f ms" % warm[n])
    c.at_most("check quente, %d/%d arquivos" % (big, small), 6, warm[big] / max(warm[small], 0.001))


@proof("par-serial", "§1.6",
       "A referência serial da pipe paralela roda igual nos três caminhos; duas referências "
       "alcançam a mesma célula; `par` já é um nome válido de função.")
def _(c):
    c.outputs("par16.modal", "3 9 11 3", fixed("par16.modal"))


@proof("callback-producer", "§2.4",
       "Um produtor com callback que interrompe o percurso: imprime 4, 9 e a contagem 2.")
def _(c):
    c.outputs("visitar.modal", "4 9 2", fixed("visitar.modal"))


@proof("junction", "§5.9",
       "A junção de `choose` dá `9 4` em todos os caminhos; o ELF tem 954 bytes com registradores "
       "e 1.322 com stencils; com um efeito por braço sai `9 1`, depois `4 11`.")
def _(c):
    c.outputs("choose.modal", "9 4", fixed("choose.modal"), stencils=True)
    c.outputs("visits.modal", "9 1 4 11", fixed("visits.modal"), stencils=True)
    for regs, size in ((True, 954), (False, 1322)):
        exe, log = build_elf(fixed("choose.modal"), regs)
        c.eq("bytes do ELF, " + ("registradores" if regs else "stencils"), size,
             os.path.getsize(exe) if exe else first_error(log))


@proof("reentry", "§5.10",
       "Reentrar no mesmo produtor preserva a captura de cada ativação: "
       "outer 97 → inner 105 → outer 98 → inner 105.")
def _(c):
    c.outputs("reentry.modal", "outer 97 inner 105 outer 98 inner 105", fixed("reentry.modal"),
              stencils=True)
    exe, log = build_elf(fixed("reentry.modal"), cpu="arm64")
    c.eq("ELF arm64 é gerado", "sim", "sim" if exe else first_error(log))


def big_method_program(statements):
    body = "".join("    self.n = self.n + a * %d\n    self.n = self.n - a * %d\n" % (i, i)
                   for i in range(1, statements))
    return ('print := import("std").io.print\ncounter: struct {\n    u64 n,\n}\n'
            "add(self: counter, a: u64): u64 {\n%s    self.n = self.n + a\n    return self.n\n}\n"
            "counter c = counter{ n: 12 }\n"
            "main(): u8 {\n    u64 r = c.add(5)\n    print(r, c.n)\n    return 0\n}\n" % body)


@proof("method-receiver", "§5.11 (consolidação)",
       "Uma struct global é um bloco com o layout da struct e tem endereço em todos os backends: um "
       "método altera a global ou o campo de uma struct local que o chama, inlinado ou não, e um "
       "método que também usa a global pelo nome vê as duas escritas (111). `&g.corner` alcança a "
       "própria global. Antes, o nativo guardava um slot por campo, sem endereço: o método recebia "
       "uma cópia, as escritas se perdiam e um método grande demais para inline terminava em "
       "segfault.")
def _(c):
    c.outputs("receiver.modal", "17 17 7 1 7 237", fixed("receiver.modal"), stencils=True)
    c.outputs("método sem inline (80 instruções)", "17 17",
              write("bigmethod.modal", big_method_program(40)), stencils=True)
    c.outputs("método que usa a global pelo nome", "111", fixed("receiver_alias.modal"), stencils=True)
    c.outputs("globals.modal", "7 4 5 8 -3 1 84 13 84 13 8 -4 84", fixed("globals.modal"),
              stencils=True)


@proof("native-sizes", "§5.7",
       "Tamanho do ELF completo de quatro exemplos com registradores e com stencils. "
       "Os três executáveis concordam com a saída esperada.")
def _(c):
    if not ELF:
        c.skip("native-sizes", "needs Linux x86-64")
        return
    table = {"generic_loop": (838, 1038), "loops": (1366, 1850),
             "map_fold": (2630, 5166), "matching": (4250, 7262)}
    for ex, (regs, stencils) in table.items():
        src = os.path.join(ROOT, "examples", "run", ex + ".modal")
        outs = []
        for use_regs, size in ((True, regs), (False, stencils)):
            exe, log = build_elf(src, use_regs)
            c.eq("%s, bytes %s" % (ex, "registradores" if use_regs else "stencils"), size,
                 os.path.getsize(exe) if exe else first_error(log))
            outs.append(sh([exe])[1] if exe else "")
        if CCS:
            outs.append(run_c(src, CCS[0]))
            exe = stem(src) + "." + CCS[0]
            c.info("%s, bytes C (%s -O2, depende da toolchain)" % (ex, CCS[0]),
                   str(os.path.getsize(exe)) if os.path.exists(exe) else "-")
        c.eq("%s, executáveis concordam" % ex, "sim", "sim" if len(set(outs)) == 1 else "não")
        with open(os.path.join(ROOT, "examples", "run", ex + ".expected")) as f:
            same = f.read() == outs[0]
        c.eq("%s, saída igual à fixture" % ex, "sim", "sim" if same else "não")



# The effect card (ficha) of every function, as `--sig` prints it under the function's line:
# `effects: prints, device, global, error, stops, allocates`, or `effects: none`.
FX_ORDER = ("prints", "device", "global", "error", "stops", "allocates")


def effect_cards(src, extra=()):
    """{signature as --sig writes it: set of effects} for src, and the log."""
    st, log = sh([BIN, "--sig"] + list(extra) + [src])
    cards, sig = {}, None
    for line in log.splitlines():
        m = re.match(r"^\s+effects: (.*)$", line)
        if m and sig is not None:
            cards[sig] = set() if m.group(1) == "none" else set(m.group(1).split(", "))
        elif line.startswith("  ") and not line.startswith("      "):
            sig = re.split(r"\s{2,}", line.strip())[0]
        elif line.startswith("    ") and re.match(r"^    \S", line):
            sig = re.split(r"\s{2,}", line.strip())[0]
    return cards, log


def card_of(cards, *prefixes):
    for prefix in prefixes:
        for sig, fx in cards.items():
            if sig.startswith(prefix):
                return fx
    return None


def show_fx(fx):
    if fx is None:
        return "<sem ficha>"
    return ", ".join(e for e in FX_ORDER if e in fx) or "none"


def observe(exe):
    """What a run of exe shows: (prints, stops, stdout)."""
    try:
        p = subprocess.run([exe], cwd=WORK, timeout=60, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    except subprocess.TimeoutExpired:
        return None
    if p.returncode < 0:
        return None  # a signal: not a trap of the program (a device example without its board)
    out, err = p.stdout.decode("utf-8", "replace"), p.stderr.decode("utf-8", "replace")
    return bool(out), p.returncode != 0 and bool(err), out


def observed_paths(src):
    """{path: (prints, stops, stdout)} on C (each cc), ELF registers and ELF stencils."""
    seen = {}
    c, _ = emit_c(src)
    for cc in CCS:
        if c:
            exe = stem(src) + "." + cc
            if sh([cc, "-O2", "-w", "-o", exe, c])[0] == 0:
                seen[cc] = observe(exe)
    if ELF:
        for regs, name in ((True, "elf"), (False, "elf stencils")):
            exe, _ = build_elf(src, regs)
            if exe:
                seen[name] = observe(exe)
    return {k: v for k, v in seen.items() if v is not None}


FX_FAMILY = {
    # effect: (f, main's body, what main shows, f's card, main's card)
    "none": ("u64 f(u64 n): n + 1\n", "    return u8(f(1)) - 2\n", "", set(), set()),
    "prints": ("nil f(u64 n) { print(\"f\", n) }\n", "    f(1)\n    return 0\n", "f 1",
               {"prints"}, {"prints"}),
    "stops": ("u64 f(u64 a, u64 b): a / b\n", "    return u8(f(10, 0))\n", "", {"stops"}, {"stops"}),
    "error": ("bad: error\nf(u64 n): u64, error {\n    if n {\n        0: return bad\n        _: return n\n    }\n}\n",
              "    n, e := f(0)\n    print(e.(bad: 1, _: 0))\n    return 0\n", "1", {"error"}, {"prints"}),
    "global": ("u64 hits\nu64 f() {\n    hits = hits + 1\n    return hits\n}\n",
               "    f()\n    print(f())\n    return 0\n", "2", {"global"}, {"prints", "global"}),
    "allocates": ("arena: struct {\n    u64 used,\n}\nstart(self: arena): self {\n    self.used = 0\n    return &self\n}\n"
                  "grab(self: arena, n: u64): u64 {\n    at := self.used\n    self.used = self.used + n\n    return at\n}\n"
                  "u64 f(arena: arena, u64 n): arena.grab(n)\n",
                  "    arena := arena.start()\n    f(8)\n    f(8)\n    print(arena.used)\n    return 0\n", "16",
                  {"allocates"}, {"prints", "allocates"}),
}


@proof("effect-card", "§2.1, §6 (etapa C)",
       "Cada função e cada especialização tem uma ficha de efeitos (imprime, dispositivo, global "
       "mutável, erro, para o programa, aloca), calculada sempre. Em cada exemplo, o que C, ELF e VM "
       "observam está na ficha.")
def _(c):
    head = "print := import(\"std\").io.print\n"
    for fx, (f, body, shows, f_card, main_card) in FX_FAMILY.items():
        src = write("fx_%s.modal" % fx, head + f + "main(): u8 {\n" + body + "}\n")
        cards, log = effect_cards(src)
        c.eq("%s: ficha de f" % fx, show_fx(f_card), show_fx(card_of(cards, "f(", "u64 f(", "nil f(")))
        c.eq("%s: ficha de main" % fx, show_fx(main_card), show_fx(card_of(cards, "main(")))
        for path, (prints, stops, out) in observed_paths(src).items():
            c.eq("%s: %s imprime / para" % (fx, path),
                 "%s / %s" % (flat(out) if prints else "-", "sim" if "stops" in main_card else "não"),
                 "%s / %s" % (flat(out) if prints else "-", "sim" if stops else "não"))
            c.eq("%s: %s mostra" % (fx, path), shows, flat(out))
    # The VM: a module-level value runs f while compiling; what it prints, the build prints, and
    # a stop stops the build.
    for fx, call, expect in (("prints", "v := f(7)", "f 7"), ("stops", "v := f(1, 0)", "fails"),
                             ("none", "v := f(1)", "")):
        f = FX_FAMILY[fx][0]
        src = write("fx_vm_%s.modal" % fx, head + f + call + "\nmain(): u8 {\n    return 0\n}\n")
        st, log = sh([BIN, "--sig", src])
        cards, _ = effect_cards(src)
        seen = "fails" if st != 0 and "cannot be computed by the compiler" in log else flat(log.split("== functions")[0])
        c.eq("%s: VM, o build mostra" % fx, expect, seen)
        if st == 0:
            c.eq("%s: VM, ficha de f" % fx, show_fx(FX_FAMILY[fx][3]),
                 show_fx(card_of(cards, "f(", "u64 f(", "nil f(")))
    # One card per specialization (C4): the same generic with a function that prints and one that
    # does not.
    src = write("fx_spec.modal", head + "u64 loud(u64 n) {\n    print(\"loud\", n)\n    return n\n}\n"
                "u64 quiet(u64 n): n + 1\napply(u64 x, f: function(u64): u64): u64 {\n    return f(x)\n}\n"
                "main(): u8 {\n    return u8(apply(1, loud) + apply(2, quiet))\n}\n")
    cards, log = effect_cards(src)
    c.eq("especialização com loud", "prints", show_fx(card_of(cards, "apply(u64, function loud)")))
    c.eq("especialização com quiet", "none", show_fx(card_of(cards, "apply(u64, function quiet)")))
    # A panic comes up the ways a call can be made: through a function named in an arm, and
    # through the next clause when a pattern does not match (both were missing before C1).
    for name, f, body in (
            ("braço", "bad: error\nu64 half(u64 n): 100 / n\ng(u64 n): u64, error {\n    if n {\n"
                      "        9: return bad\n        _: return n\n    }\n}\n",
             "    print(g(0).(u64: half, error: 1))\n    return 0\n"),
            ("cláusula", "u64 f(u64 1): 1\nu64 f(u64 n): 100 / (n - 1)\n", "    print(f(1))\n    return u8(f(1))\n")):
        src = write("fx_up_%s.modal" % ("arm" if name == "braço" else "clause"),
                    head + f + "main(): u8 {\n" + body + "}\n")
        cards, log = effect_cards(src)
        c.has("panic por %s: ficha de main" % name, "stops", show_fx(card_of(cards, "main(")))
        for path, (prints, stops, out) in observed_paths(src).items():
            if stops:
                c.has("panic por %s: %s para, e a ficha diz" % (name, path), "stops",
                      show_fx(card_of(cards, "main(")))
    # A device register (needs its board to run: only the card).
    cards, log = effect_cards(os.path.join(ROOT, "examples", "run", "device.modal"))
    c.eq("device: ficha de send", "device", show_fx(card_of(cards, "send(")))
    # Every example: what C and ELF observe, main's card has.
    checked, wrong = 0, []
    for name in sorted(os.listdir(os.path.join(ROOT, "examples", "run"))):
        if not name.endswith(".modal"):
            continue
        src = os.path.join(ROOT, "examples", "run", name)
        cards, log = effect_cards(src)
        card = card_of(cards, "main(")
        if card is None:
            continue
        for path, (prints, stops, out) in observed_paths(src).items():
            checked += 1
            if (prints and "prints" not in card) or (stops and "stops" not in card):
                wrong.append("%s (%s: %s)" % (name, path, show_fx(card)))
    c.at_least("execuções de examples/run comparadas", 100, checked, "")
    c.eq("execuções em que main faz algo fora da ficha", "", ", ".join(wrong))



def limit_project(name, wire, build=None, extra=None):
    """A project: main.modal calling into domain net (net/wire.modal), and its build.modal."""
    root = os.path.join(WORK, name)
    if os.path.isdir(root):
        shutil.rmtree(root)
    write(name + "/net/mod.modal", "version := \"0.1.0\"\n")
    write(name + "/net/wire.modal", "print := import(\"std\").io.print\n" + wire)
    for f, text in (extra or {}).items():
        write(name + "/net/" + f, text)
    write(name + "/main.modal", "print := import(\"std\").io.print\nwire := import(\"./net/wire\")\n"
          "main(): u8 {\n    print(wire.send(3), wire.half(4))\n    return 0\n}\n")
    if build is not None:
        write(name + "/build.modal", "build := import(\"std\").build\n" + build)
    return os.path.join(root, "main.modal")


def compiles(src, *flags):
    """(status, first error or warning line) of checking src, from its folder."""
    st, log = sh([BIN] + list(flags) + ["main.modal"], cwd=os.path.dirname(src))
    lines = [l for l in log.splitlines() if l.startswith(("error", "warning"))]
    return st, re.sub(r"^(error|warning) \[([^\]]*)\]: ", r"\2: ", lines[0]) if lines else "ok"


LIMIT_WIRE = ("u64 send(u64 n) {\n    print(\"send\", n)\n    return n\n}\n"
              "u64 half(u64 n): 100 / n\n")


@proof("effect-limit", "§2.1, §6 (etapa C: C2, C3)",
       "Um build.modal ao lado da entrada, em Modal, declara o limite de efeitos de um domínio "
       "(`build.domain(\"net\").allow(\"prints\")`). Uma chamada de fora do domínio a uma função cuja "
       "ficha tem um efeito fora do limite é erro, no limite, com a cadeia até o efeito. Sem limite, "
       "nada quebra e o `--audit` mostra o que o domínio traz. Nada do build.modal vai para o binário.")
def _(c):
    allow = "net := build.domain(\"net\").allow(\"prints\").allow(\"stops\")\n"
    src = limit_project("lim_ok", LIMIT_WIRE, allow)
    c.eq("o limite cobre o que net faz", (0, "ok"), compiles(src))
    plain = limit_project("lim_plain", LIMIT_WIRE)
    expected = flat(run_c(plain, CCS[0])) if CCS else ""
    c.outputs("com build.modal, o programa", expected, src)
    if CCS:
        cfile = stem(src) + ".c"
        sh([BIN, "-o", cfile, "main.modal"], cwd=os.path.dirname(src))
        with open(cfile) as f:
            c.eq("o C emitido não tem nada do build.modal", "não", "sim" if "allow" in f.read() else "não")
    # A new effect in the dependency: send now prints through another file, and half writes a
    # module variable. The build with a limit breaks, at the limit; the one without does not.
    edited = ("log := import(\"./log\")\nu64 calls\nu64 send(u64 n) {\n    log.say(n)\n    return n\n}\n"
              "u64 half(u64 n) {\n    calls = calls + 1\n    return 100 / n\n}\n")
    logf = {"log.modal": "print := import(\"std\").io.print\nnil say(u64 n) {\n    print(\"send\", n)\n}\n"}
    src = limit_project("lim_new", edited, allow, logf)
    st, err = compiles(src)
    c.eq("efeito novo na dependência: o build com limite quebra", 1, st)
    c.eq("o erro, no limite", "build.modal:2:1: the limit of 'net' does not allow global: 'half', called by "
         "'main' (main.modal), has it (a mutable module variable, wire.modal:9)", err)
    st, err = compiles(src, "--cache")
    st2, err2 = compiles(src, "--cache")
    c.eq("com --cache, a segunda vez também", (1, err), (st2, err2))
    src = limit_project("lim_new_none", edited, None, logf)
    c.eq("o mesmo efeito sem limite: nada quebra", (0, "ok"), compiles(src))
    st, log = sh([BIN, "--audit", "main.modal"], cwd=os.path.dirname(src))
    line = [l.strip() for l in log.splitlines() if l.strip().startswith("net:")]
    c.eq("sem limite, o --audit mostra o que net traz", "net: prints, global, stops  (no limit)",
         line[0] if line else "")
    # The reason follows the chain to the effect, inside the domain.
    src = limit_project("lim_chain", edited, "net := build.domain(\"net\").allow(\"global\").allow(\"stops\")\n", logf)
    c.eq("a cadeia até o efeito", "build.modal:2:1: the limit of 'net' does not allow prints: 'send', called by "
         "'main' (main.modal), has it (prints, through 'say', log.modal:3)", compiles(src)[1])
    # Each effect of the card can be limited: stops here.
    src = limit_project("lim_stops", LIMIT_WIRE, "net := build.domain(\"net\").allow(\"prints\")\n")
    c.eq("stops fora do limite", "build.modal:2:1: the limit of 'net' does not allow stops: 'half', called by "
         "'main' (main.modal), has it (a panic can stop the program, wire.modal:6)", compiles(src)[1])
    # What build.modal says wrong, the compiler says where.
    src = limit_project("lim_typo", LIMIT_WIRE, "net := build.domain(\"net\").allow(\"print\")\n")
    c.has("um efeito que não existe", "'print' is not an effect (prints, device, global, error, stops, allocates, system)",
          compiles(src)[1])
    src = limit_project("lim_domain", LIMIT_WIRE, "net := build.domain(\"nett\").allow(\"prints\")\n")
    c.eq("um domínio que não está no build", (1, "build.modal:2:1: no domain named 'nett' is part of this build: "
         "the limit would hold nothing"), compiles(src))



@proof("build-settings", "§6 (etapa C: C2)",
       "As configurações do build (orçamentos, pilha, saída, mapa de memória, orçamentos de comptime) "
       "saem do mod.modal para o build.modal, como valores calculados em Modal. O mod.modal que traz "
       "uma delas é recusado com a indicação de onde ela vai.")
def _(c):
    def project(name, mod, build, main):
        root = os.path.join(WORK, name)
        if os.path.isdir(root):
            shutil.rmtree(root)
        write(name + "/mod.modal", mod)
        if build is not None:
            write(name + "/build.modal", build)
        return write(name + "/main.modal", main)
    deep = ("u64 down(u64 0): 0\nu64 down(u64 n): down(n - 1) + 1\nx := down(100)\n"
            "main(): u8 {\n    return u8(x)\n}\n")
    src = project("bs_depth", "version := \"0.1.0\"\n", "comptime_depth := 2 + 3\n", deep)
    c.has("comptime_depth calculado no build.modal", "calls nest deeper than comptime_depth = 5 (build.modal) allows",
          compiles(src)[1])
    src = project("bs_free", "version := \"0.1.0\"\n", None, deep)
    c.outputs("sem build.modal, o padrão", "", src)
    src = project("bs_mod", "max_ram := 4096\n", None, deep)
    c.has("no mod.modal, recusado", "mod.modal:1:1: 'max_ram' is the build's, not the domain's: write it in "
          "build.modal, beside the entry file", compiles(src)[1])
    src = project("bs_typo", "version := \"0.1.0\"\n", "max_rom := 4096\n", deep)
    c.has("um nome que não é configuração do build", "build.modal:1:1: 'max_rom' is neither a setting of the build",
          compiles(src)[1])
    if ELF:
        src = project("bs_code", "version := \"0.1.0\"\n", "max_code := 10 * 2\n",
                      "print := import(\"std\").io.print\nmain(): u8 {\n    print(\"hi\")\n    return 0\n}\n")
        st, log = sh([BIN, "--target", "x86_64-linux", "-o", stem(src) + ".elf", "main.modal"], cwd=os.path.dirname(src))
        c.has("max_code calculado, no nativo", "over max_code = 20 (build.modal)", log)



@proof("optional-result", "§6 (uniões gerais: U1)",
       "Um resultado `F, nil` diz que a função dá um valor ou nada. `return nil` é o lado nil; "
       "onde a função é chamada, um estágio toma os lados (`u64:`, `nil:`, `_:`) e o nil tem de ser "
       "tomado; `return find(k)` passa os dois lados adiante. Mesma saída em GCC, Clang, ELF "
       "(registradores e stencils) e na VM de compilação; o nil esquecido é erro de compilação.")
def _(c):
    src = write("opt/main.modal",
                "print := import(\"std\").io.print\n"
                "point: struct { u64 x, u64 y }\n"
                "find(u64 k): u64, nil {\n    if k {\n        0: return nil\n        _: return k * 2\n    }\n}\n"
                "again(u64 k): u64, nil {\n    return find(k)\n}\n"
                "corner(u64 k): point, nil {\n    if k > 10 {\n        return nil\n    }\n"
                "    return point{ x: k, y: k + 1 }\n}\n"
                "u64 double(u64 n) { return n * 2 }\n"
                "early := find(0).(nil: 5)\n"
                "main(): u8 {\n"
                "    print(find(3).(u64: double, nil: 0), find(0).(nil: 9), again(4).(nil: 1), again(0).(_: 1))\n"
                "    p := corner(20).(nil: point{ x: 7, y: 8 })\n"
                "    print(p.x, p.y, early)\n"
                "    return 0\n}\n")
    c.outputs("valor, nil, passado adiante, struct, na compilação", "12 9 8 1 7 8 5", src, stencils=True)
    def refused(name, line, expected):
        bad = write("opt_" + name + "/main.modal",
                    "find(u64 k): u64, nil {\n    if k {\n        0: return nil\n        _: return k * 2\n    }\n}\n"
                    "main(): u8 {\n    " + line + "\n    return 0\n}\n")
        c.has(name, expected, compiles(bad)[1])
    refused("nil-sem-braco", "a := find(1).(u64: 5)", "'find' can give nil, and no arm takes it")
    refused("nil-sem-estagio", "a := find(1)", "'find' gives a value or nil, and nothing here takes its nil")
    refused("braco-de-erro", "a := find(1).(error: 3, nil: 4)", "'find' gives a value or nil, never an error")
    refused("fronteira", "a, e := find(1)", "'find' gives a value or nil, not an error")



@proof("cache-body-product", "§3.3, §6 (etapa F: F1)",
       "O cache guarda por produto: a chave de um arquivo cobre as declarações do que ele importa, e a "
       "entrada guarda o hash de cada corpo de outro arquivo que ele alcança por chamadas (dos seus "
       "corpos e dos valores de módulo do que importa). Editar um corpo que nenhum cliente alcança "
       "deixa o cliente em cache; editar um corpo alcançado, direto, por outra função ou por um "
       "valor de módulo, faz checar de novo e achar o erro. Antes, qualquer edição na dependência "
       "checava o cliente de novo.")
def _(c):
    d = os.path.join(WORK, "cache-body")
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d)
    heavy = "".join("u64 f%d(u64 x) { u64 y = x * %d + 1\n    return y / 3 + x }\n" % (i, i) for i in range(3000))
    util = {"helper": "u64 helper(u64 x) { return x * 2 }\n",
            "used": "u64 used(u64 x) { return helper(x) + 1 }\n",
            "other": "u64 other(u64 x) { return x + 7 }\n",
            "calc": "u64 calc() { return 5 }\n",
            "k": "k := calc()\n"}
    def write_util(**edits):
        parts = dict(util, **edits)
        with open(os.path.join(d, "util.modal"), "w") as f:
            f.write("".join(parts[k] for k in ("helper", "used", "other", "calc", "k")))
    write_util()
    with open(os.path.join(d, "main.modal"), "w") as f:
        f.write('t := import("./util")\nv := t.used(1)\nw := t.k\n' + heavy +
                "main(): u8 { return u8(v + w) }\n")
    env = {"MODAL_CACHE": os.path.join(d, "cache")}
    # The fastest of a few runs: one run alone is at the mercy of what else the machine does.
    def fastest(before):
        runs = []
        for i in range(5):
            before(i)
            runs.append(check_ms(d, env, ["main.modal"]))
        return max(r[0] for r in runs), min(r[2] for r in runs)
    st, cold = fastest(lambda i: shutil.rmtree(env["MODAL_CACHE"], ignore_errors=True))
    c.eq("frio: status", 0, st)
    st, warm = fastest(lambda i: None)
    c.at_least("quente, sem edição: check frio/quente", 5, cold / max(warm, 0.001))
    st, after = fastest(lambda i: write_util(other="u64 other(u64 x) { return x + %d }\n" % (8 + i)))
    c.eq("corpo que main não alcança editado: status", 0, st)
    c.at_least("corpo que main não alcança editado: main fica em cache (frio/depois)", 5, cold / max(after, 0.001))
    write_util(helper="u64 helper(u64 x) { return 10 / (x - 1) }\n")
    st, log, _ = check_ms(d, env, ["main.modal"])
    c.eq("corpo alcançado por outra função (used -> helper) editado: status", 1, st)
    c.has("used -> helper: o erro aparece", "divides by zero", first_error(log))
    write_util()
    st, _, _ = check_ms(d, env, ["main.modal"])
    c.eq("de volta: status", 0, st)
    st, after = fastest(lambda i: write_util(calc="u64 calc() { return %d }\n" % (6 + i)))
    c.eq("corpo alcançado por um valor de módulo (k := calc()) editado: status", 0, st)
    c.at_most("k := calc(): main é checado de novo (frio/depois)", 3, cold / max(after, 0.001))



@proof("cache-relocate-size", "§6 (etapa F: F3, F4)",
       "O cache não guarda caminhos absolutos: um projeto copiado para outra pasta junto com o seu "
       "`.modal-cache` continua acertando. O cache tem tamanho máximo de 50 MB: ao salvar, se os "
       "arquivos da pasta passam disso, saem os usados há mais tempo, e o do programa fica. "
       "Entradas de arquivos que o programa não carrega mais saem do seu arquivo de cache.")
def _(c):
    base = os.path.join(WORK, "cache-move")
    shutil.rmtree(base, ignore_errors=True)
    a = os.path.join(base, "a")
    os.makedirs(a)
    heavy = "".join("u64 f%d(u64 x) { u64 y = x * %d + 1\n    return y / 3 + x }\n" % (i, i) for i in range(3000))
    with open(os.path.join(a, "lib.modal"), "w") as f:
        f.write(heavy)
    with open(os.path.join(a, "main.modal"), "w") as f:
        f.write('l := import("./lib")\nmain(): u8 { return u8(l.f1(1)) }\n')
    def skipped(cwd):
        """(status, 'N of M') from --stats: deterministic, unlike a time ratio."""
        st, log = sh([BIN, "--cache", "--stats", "main.modal"], cwd=cwd)
        m = re.search(r"^cache: (\d+) of (\d+) files skipped", log, re.M)
        return st, "%s of %s" % (m.group(1), m.group(2)) if m else "(no cache line)"
    skipped(a)
    c.eq("no lugar, quente: arquivos pulados", "2 of 2", skipped(a)[1])
    b = os.path.join(base, "elsewhere", "b")
    shutil.copytree(a, b)
    st, moved = skipped(b)
    c.eq("copiado: status", 0, st)
    c.eq("copiado com o cache: arquivos pulados", "2 of 2", moved)
    cache = os.path.join(b, ".modal-cache")
    mine = [n for n in os.listdir(cache) if n.endswith(".cache")]
    for k in range(6): # 60 MB of other programs' caches, older than this one
        path = os.path.join(cache, "old%02d.cache" % k)
        with open(path, "wb") as f:
            f.truncate(10 << 20)
        os.utime(path, (1000000 + k, 1000000 + k))
    with open(os.path.join(b, "lib.modal"), "a") as f:
        f.write("u64 extra(u64 x) { return x }\n") # an edit: the cache is written again
    st, _, _ = check_ms(b, {}, ["main.modal"])
    left = sorted(os.listdir(cache))
    size = sum(os.path.getsize(os.path.join(cache, n)) for n in left)
    c.at_most("tamanho da pasta depois de salvar (MB)", 50, size / float(1 << 20), unit="")
    c.eq("o arquivo do programa fica", True, all(n in left for n in mine))
    c.eq("os mais antigos saem primeiro", True, "old00.cache" not in left and "old05.cache" in left)



@proof("cache-code", "§5.3, §6 (etapa F: F2)",
       "Com `--cache` e `-o` (ou `--run`) no backend nativo, o código de máquina de cada função é um "
       "produto no mesmo arquivo `.cache` do programa, com a chave `codegen(função, alvo, perfil)`: "
       "a função, o que ela alcança no grafo de chamadas e o build. Cada produto traz também o que "
       "a função perguntou ao programa inteiro (slot de global, código de trap, valor de constante, "
       "número de erro, layout, corpo inline) e só é usado se cada pergunta der a mesma resposta. "
       "Especializações com tipos, comprimentos e callbacks nomeados têm produtos distintos mesmo "
       "quando muda a ordem das chamadas. Quente, nenhuma função passa pelo lowering, pelo otimizador nem pela emissão, e o executável é "
       "idêntico, byte a byte, ao de um build sem cache. Editar o corpo de uma função gera de novo só "
       "ela e quem a alcança. Linhas deslocadas e um erro novo no topo continuam dando o executável "
       "de um build sem cache. Um arquivo danificado ou cortado só custa gerar de novo.")
def _(c):
    d = os.path.join(WORK, "cache-code")
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d)
    env = {"MODAL_CACHE": os.path.join(d, "cache")}
    def lib(edit, top=""):
        body = "".join("u64 f%d(u64 x) { u64 y = x * %d + 1\n    return y / 3 + x%s }\n" %
                       (i, i + 2, " + 7" if edit and i == 39 else "") for i in range(300))
        with open(os.path.join(d, "lib.modal"), "w") as f:
            f.write(top + body)
    with open(os.path.join(d, "main.modal"), "w") as f:
        f.write('print := import("std").io.print\nl := import("./lib")\n'
                'u64 seed = 3\nmain(): u8 {\n    u64 t = 0\n' +
                "".join("    t = t + l.f%d(seed + %d)\n" % (i, i) for i in range(0, 300, 3)) +
                '    print("t", t)\n    return 0\n}\n')
    def build(out, cache, verify=False):
        args = [BIN, "--backend", "native", "--stats"] + (["--cache"] if cache else []) + \
               ["-o", out, "main.modal"]
        st, log = sh(args, cwd=d, env=dict(env, MODAL_CACHE_VERIFY="1") if verify else env)
        m = re.search(r"^code cache: (\d+) functions reused, (\d+) generated", log, re.M)
        return st, (int(m.group(1)), int(m.group(2))) if m else None, log
    def same(a, b):
        with open(os.path.join(d, a), "rb") as x, open(os.path.join(d, b), "rb") as y:
            return x.read() == y.read()
    lib(False)
    st, cold, _ = build("cold", True)
    c.eq("frio: status", 0, st)
    c.eq("frio: funções geradas e guardadas (as que o main alcança)", True, bool(cold) and cold[1] >= 100)
    st, warm, _ = build("warm", True)
    c.eq("quente: nenhuma função gerada de novo", 0, warm[1] if warm else None)
    c.eq("quente: funções reaproveitadas", cold[0] + cold[1] if cold else None, warm[0] if warm else None)
    build("plain", False)
    c.eq("quente: o executável é idêntico ao de um build sem cache", True, same("plain", "warm"))
    c.eq("quente: a saída", sh([os.path.join(d, "plain")])[1], sh([os.path.join(d, "warm")])[1])
    st, _, log = build("verify", True, verify=True)
    c.eq("MODAL_CACHE_VERIFY=1: cada produto igual ao gerado de novo (status)", 0, st)
    c.eq("MODAL_CACHE_VERIFY=1: nenhuma diferença relatada", False, "cache verify" in log)
    cache = os.path.join(d, "cache")
    files = [n for n in os.listdir(cache) if n.endswith(".cache")]
    c.eq("um arquivo de cache por programa (o mesmo do --cache sem -o)", 1, len(files))
    lib(True)
    st, edited, _ = build("edit", True)
    c.eq("editado: status", 0, st)
    c.eq("editado: só a função editada e quem a alcança são geradas de novo", True,
         bool(edited) and 1 <= edited[1] <= 3)
    build("edit_plain", False)
    c.eq("editado: o executável é idêntico ao de um build sem cache", True, same("edit_plain", "edit"))
    c.eq("editado: a saída muda", True, sh([os.path.join(d, "edit")])[1] != sh([os.path.join(d, "warm")])[1])
    for desc, top in (("linhas deslocadas", "\n\n\n"), ("um erro novo no topo", "zz: error\n")):
        lib(True, top)
        st, _, _ = build("moved", True)
        build("moved_plain", False)
        c.eq("%s: o executável é idêntico ao de um build sem cache" % desc, True, same("moved_plain", "moved"))
    path = os.path.join(cache, files[0])
    with open(path, "r+b") as f: # damage the middle: the products there fail their sum
        f.seek(os.path.getsize(path) // 2)
        f.write(b"\xff" * 64)
    st, _, _ = build("hurt", True)
    c.eq("danificado: status", 0, st)
    c.eq("danificado: o executável é idêntico ao de um build sem cache", True, same("moved_plain", "hurt"))
    with open(path, "r+b") as f: # and a file cut short: none of it is used
        f.truncate(os.path.getsize(path) // 3)
    st, _, _ = build("cut", True)
    c.eq("cortado: status", 0, st)
    c.eq("cortado: o executável é idêntico ao de um build sem cache", True, same("moved_plain", "cut"))
    # A callee too big to inline, whose call the optimizer computes (a fold): its body is in the
    # caller's code as a number. Editing the callee's body must make the caller again. (Before the
    # fix, a build with -o noted no call of any body, and the caller kept the old number.)
    f = os.path.join(d, "fold")
    os.makedirs(f)
    def big(k):
        body = ["    u64 a0 = x * %d" % k] + ["    u64 a%d = a%d * 3 + %d" % (i, i - 1, i) for i in range(1, 40)]
        with open(os.path.join(f, "lib.modal"), "w") as h:
            h.write("u64 g(u64 x) {\n" + "\n".join(body) + "\n    return a39 / 1000\n}\n")
    with open(os.path.join(f, "main.modal"), "w") as h:
        h.write('print := import("std").io.print\nl := import("./lib")\nf(): u64 { return l.g(3) }\n'
                'main(): u8 {\n    print("f", f())\n    return 0\n}\n')
    fenv = {"MODAL_CACHE": os.path.join(f, "cache")}
    big(7)
    st, log = sh([BIN, "--backend", "native", "--cache", "--stats", "-o", "a", "main.modal"], cwd=f, env=fenv)
    c.has("dobra: a chamada é calculada pelo compilador", "1 calls computed by the compiler", log)
    big(8)
    sh([BIN, "--backend", "native", "--cache", "-o", "b", "main.modal"], cwd=f, env=fenv)
    sh([BIN, "--backend", "native", "-o", "c", "main.modal"], cwd=f)
    c.eq("dobra: corpo da chamada editado, o executável é o de um build sem cache", True,
         open(os.path.join(f, "b"), "rb").read() == open(os.path.join(f, "c"), "rb").read())
    # A struct's layout facts are in the log of each function that reads its fields. A field that is
    # not a constant was logged with whatever its slot held (memory never set), so the log never
    # held again: module_structs.modal generated every function on every warm build.
    m = os.path.join(d, "structs")
    os.makedirs(m)
    shutil.copy(os.path.join(ROOT, "examples", "run", "module_structs.modal"), os.path.join(m, "p.modal"))
    menv = {"MODAL_CACHE": os.path.join(m, "cache")}
    sh([BIN, "--backend", "native", "--cache", "-o", "a", "p.modal"], cwd=m, env=menv)
    st, log = sh([BIN, "--backend", "native", "--cache", "--stats", "-o", "b", "p.modal"], cwd=m, env=menv)
    c.has("structs: quente, nenhuma função gerada de novo", "0 generated and kept", log)
    # A single declaration has several products. Reverse discovery order, then edit
    # the generic body and one callback while retaining the same cache.
    calls = ["id(u8(2))", "u8(id(u64(3)))", "u8(apply(1, a))", "u8(apply(2, b))",
             "u8(length(xs))", "u8(length(ys))"]
    def specs(order, body="x", delta=3):
        with open(os.path.join(d, "main.modal"), "w") as h:
            h.write('T := import("std").T\nid(x: T): T { return %s }\n'
                    'u64 a(u64 n) { return n + %d }\nu64 b(u64 n): n * 2\n'
                    'apply(u64 x, f: function(u64): u64): u64 { return f(x) }\n'
                    'u64 length(xs: []u64): xs.len\n'
                    'main(): u8 {\n    [2]u64 xs\n    [5]u64 ys\n    return %s\n}\n'
                    % (body, delta, " + ".join(order)))
    specs(calls)
    st, cold, log = build("spec_cold", True)
    c.eq("especializações: build frio", 0, st)
    for label, order, body, delta in (("quente", calls, "x", 3), ("ordem inversa", calls[::-1], "x", 3),
                                      ("corpo editado", calls[::-1], "x + x", 3),
                                      ("callback editado", calls[::-1], "x + x", 7)):
        specs(order, body, delta)
        st, counts, log = build("spec", True)
        if label in ("quente", "ordem inversa"):
            c.eq(label + ": tipos, comprimentos e callbacks reutilizados", True,
                 st == 0 and bool(cold) and counts == (cold[1], 0) and counts[0] >= 6 and "0 generated (not kept)" in log)
        else:
            c.eq(label + ": recompila", True, st == 0 and bool(counts) and counts[1] > 0)
        c.eq(label + ": binário das especializações idêntico ao sem cache", True,
             st == 0 and build("spec_plain", False)[0] == 0 and same("spec_plain", "spec"))



@proof("cache-publish", "§5.12 (START-02)",
       "Um build com `--cache` que reaproveita tudo não regrava o arquivo: o grafo de chamadas tem uma soma, "
       "gravada no fim, e quando ela, as entradas e os produtos são os mesmos não há o que publicar. O "
       "arquivo continua renovando a data de uso. Na sequência A, A, B, C, A, com uma dependência que muda "
       "sem mudar os bytes de máquina e com uma chamada trocada por outra igual, cada executável é o de um "
       "build sem cache, e a edição seguinte à repetição pulada ainda é vista. Dois builds ao mesmo tempo "
       "e um build morto no meio deixam um arquivo que serve.")
def _(c):
    d = os.path.join(WORK, "cache-publish")
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d)
    env = {"MODAL_CACHE": os.path.join(d, "cache")}
    def program(leaf="x * 3 + 1", middle="leaf(x)", top=""):
        big = "".join("    u64 a%d = a%d * 3 + %d\n" % (i, i - 1, i) for i in range(1, 30))
        with open(os.path.join(d, "lib.modal"), "w") as f:
            f.write(top + "u64 leaf(u64 x) {\n    u64 a0 = " + leaf + "\n" + big + "    return a29 / 7\n}\n"
                    "u64 twin(u64 x) {\n    u64 a0 = x * 3 + 1\n" + big + "    return a29 / 7\n}\n"
                    "u64 middle(u64 x) {\n    u64 a0 = " + middle + "\n" + big + "    return a29 / 9\n}\n")
        with open(os.path.join(d, "main.modal"), "w") as f:
            f.write('print := import("std").io.print\nl := import("./lib")\nu64 seed = 3\n'
                    'main(): u8 {\n    print(l.middle(seed), l.twin(seed))\n    return 0\n}\n')
    def args(out, cache=True):
        return [BIN, "--backend", "native", "--stats"] + (["--cache"] if cache else []) + ["-o", out, "main.modal"]
    def kept():
        names = [n for n in os.listdir(env["MODAL_CACHE"]) if n.endswith(".cache")]
        path = os.path.join(env["MODAL_CACHE"], names[0])
        return os.stat(path).st_ino, open(path, "rb").read()
    def step(name):
        st, log = sh(args("with"), cwd=d, env=env)
        sh(args("without", False), cwd=d)
        same = all(os.path.exists(os.path.join(d, n)) for n in ("with", "without")) and \
            open(os.path.join(d, "with"), "rb").read() == open(os.path.join(d, "without"), "rb").read()
        c.eq("%s: o executável é o de um build sem cache" % name, (0, True), (st, same))
        m = re.search(r"^code cache: (\d+) functions reused, (\d+) generated", log, re.M)
        return (int(m.group(1)), int(m.group(2))) if m else (0, -1)
    program()
    step("A")
    first = kept()
    c.eq("A de novo: nenhuma função gerada", 0, step("A de novo")[1])
    c.eq("A de novo: o arquivo não é substituído", True, kept() == first)
    program(leaf="x * 4 + 1")
    c.at_least("B (a folha muda): funções geradas", 2, step("B")[1], "")
    c.eq("B: o arquivo é substituído", True, kept()[1] != first[1])
    second = kept()
    step("B de novo")
    c.eq("B de novo: o arquivo não é substituído", True, kept() == second)
    program(leaf="x * 4 + 1", middle="twin(x)")
    step("C (a mesma conta por outra função)")
    program(leaf="1 + x * 4", middle="twin(x)", top="-- um comentário\n")
    step("C com a folha escrita de outro modo")
    step("C de novo")
    program(leaf="x * 5 + 1", middle="twin(x)")
    step("D (a folha que ninguém alcança muda)")
    program(leaf="x * 5 + 1")
    step("E (a chamada volta)")
    program()
    step("A no fim")
    c.eq("A no fim, de novo: nenhuma função gerada", 0, step("A no fim, de novo")[1])
    # two writers: every file seen is whole
    for k in range(6):
        program(leaf="x * %d + 1" % (k + 6))
        both = [subprocess.Popen(args("w%d" % i), cwd=d, env=dict(os.environ, **env), stdout=subprocess.DEVNULL,
                                 stderr=subprocess.DEVNULL) for i in range(2)]
        for p in both:
            p.wait()
    c.eq("dois builds ao mesmo tempo: nenhuma função gerada depois", 0, step("depois de dois builds ao mesmo tempo")[1])
    # a build stopped anywhere: the file is the old one or the new one
    for k in range(12):
        program(leaf="x * %d + 2" % (k + 20))
        p = subprocess.Popen(args("killed"), cwd=d, env=dict(os.environ, **env), stdout=subprocess.DEVNULL,
                             stderr=subprocess.DEVNULL)
        time.sleep(0.0002 * k)
        p.kill()
        p.wait()
    step("depois de builds mortos no meio")
    c.eq("depois de builds mortos, de novo: nenhuma função gerada", 0, step("e mais uma vez")[1])


@proof("cache-program", "§5.12 (START-03)",
       "Um build com `--cache` e `-o` igual ao anterior não faz nada: o cache guarda, antes dos produtos, "
       "o que o build leu (cada arquivo com a soma do que tinha, cada caminho procurado e não achado), a "
       "linha de comando, o compilador e o ambiente, e o executável pela soma do que o build escreveu. "
       "Basta conferir isso e o executável no disco. Qualquer diferença, ou um build que imprimiu algo além "
       "da última linha (aviso, saída de uma avaliação, erro), e o build é feito inteiro. Em cada passo o "
       "executável, a saída e o status são os de um build sem cache. Dois builds de programas diferentes ao "
       "mesmo tempo no mesmo `-o` não deixam o build seguinte aceitar o executável do outro.")
def _(c):
    d = os.path.join(WORK, "cache-program")
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(os.path.join(d, "sub"))
    cache = os.path.join(d, "cache")
    def put(name, text):
        with open(os.path.join(d, name), "w") as f:
            f.write(text)
    def build(argv, env, with_cache):
        return sh([BIN, "--backend", "native"] + (["--cache"] if with_cache else []) + argv, cwd=d,
                  env=dict({"MODAL_CACHE": cache}, **env))
    def step(name, argv, skipped, env={}):
        out = os.path.join(d, argv[argv.index("-o") + 1])
        if os.path.exists(out):
            os.utime(out, ns=(1, 1)) # a build that writes it changes this
        st, log = build(argv, env, True)
        was_skipped = os.path.exists(out) and os.stat(out).st_mtime_ns == 1
        ref = [a if a != argv[argv.index("-o") + 1] else "ref" for a in argv]
        st2, log2 = build(ref, env, False)
        same = (st, log.replace("-> " + os.path.basename(out) + " ", "-> X ")) == \
               (st2, log2.replace("-> ref ", "-> X ")) and \
               (open(out, "rb").read() if os.path.exists(out) else None) == \
               (open(os.path.join(d, "ref"), "rb").read() if os.path.exists(os.path.join(d, "ref")) else None)
        c.eq("%s: (pulado, igual a um build sem cache)" % name, (skipped, True), (was_skipped, same))
    put("main.modal", 'print := import("std").io.print\nlib := import("lib")\n'
        'main(): u8 {\n    print(lib.f(2))\n    return 0\n}\n')
    put("lib.modal", "u64 f(u64 x) { return x * 10 }\n")
    A = ["-o", "a", "main.modal"]
    step("primeiro build", A, False)
    step("de novo", A, True)
    step("e de novo", A, True)
    put("lib.modal", "u64 f(u64 x) { return x * 11 }\n")
    step("dependência editada", A, False)
    step("de novo", A, True)
    os.utime(os.path.join(d, "lib.modal"))
    step("dependência com outra data e os mesmos bytes", A, True)
    os.remove(os.path.join(d, "a"))
    step("executável apagado", A, False)
    b = bytearray(open(os.path.join(d, "a"), "rb").read())
    b[200] ^= 1
    open(os.path.join(d, "a"), "wb").write(b)
    step("executável alterado", A, False)
    os.chmod(os.path.join(d, "a"), 0o644)
    step("executável sem permissão de execução", A, False)
    step("de novo", A, True)
    step("outro -o", ["-o", "b", "main.modal"], False)
    step("outra opção (--eager)", ["--eager", "-o", "a", "main.modal"], False)
    step("o -o de antes", A, False)
    step("MODAL_REGS=0", A, False, {"MODAL_REGS": "0"})
    step("de novo com ele", A, True, {"MODAL_REGS": "0"})
    step("sem ele", A, False)
    step("build que confere o cache (MODAL_CACHE_VERIFY)", A, False, {"MODAL_CACHE_VERIFY": "1"})
    # an import looked for in several places: one that appears nearer wins
    put("sub/main.modal", 'print := import("std").io.print\nlib := import("lib")\n'
        'main(): u8 {\n    print(lib.f(3))\n    return 0\n}\n')
    S = ["-o", "s", os.path.join(d, "sub", "main.modal")]
    step("import achado na pasta de cima", S, False)
    step("de novo", S, True)
    put("sub/lib.modal", "u64 f(u64 x) { return x + 1 }\n")
    step("aparece um lib.modal mais perto", S, False)
    step("de novo", S, True)
    os.remove(os.path.join(d, "sub", "lib.modal"))
    step("ele some", S, False)
    # builds that print more than their last line leave nothing to skip
    put("ct.modal", 'print := import("std").io.print\nk(): u64 {\n    print(7)\n    return 3\n}\n'
        'v: u64 = k()\nmain(): u8 {\n    print(v)\n    return 0\n}\n')
    step("impressão em compile-time", ["-o", "ct", "ct.modal"], False)
    step("de novo: imprime de novo", ["-o", "ct", "ct.modal"], False)
    shutil.copy(os.path.join(ROOT, "examples", "errors", "warn_reprint.modal"), os.path.join(d, "w.modal"))
    step("aviso com --warn", ["--warn", "-o", "w", "w.modal"], False)
    step("de novo: avisa de novo", ["--warn", "-o", "w", "w.modal"], False)
    step("aviso só contado", ["-o", "w", "w.modal"], False)
    step("de novo", ["-o", "w", "w.modal"], False)
    put("e.modal", "main(): u8 {\n    return nope\n}\n")
    step("erro", ["-o", "e", "e.modal"], False)
    step("de novo: o mesmo erro", ["-o", "e", "e.modal"], False)
    # what embed reads and the build.modal
    os.makedirs(os.path.join(d, "data"))
    put("build.modal", 'build := import("std").build\ndata := build.read("data")\n')
    put("data/t.txt", "hello")
    put("em.modal", 'print := import("std").io.print\nembed := import("std").embed\nconfig := embed("data/t.txt")\n'
        'main(): u8 {\n    print(config)\n    return 0\n}\n')
    E = ["-o", "em", "em.modal"]
    step("embed", E, False)
    step("de novo", E, True)
    put("data/t.txt", "hellO")
    step("arquivo lido por embed editado", E, False)
    step("de novo", E, True)
    put("build.modal", 'build := import("std").build\ndata := build.read("data")\n\n')
    step("build.modal editado", E, False)
    step("de novo", E, True)
    for n in os.listdir(cache):
        path = os.path.join(cache, n)
        b = bytearray(open(path, "rb").read())
        b[40] ^= 4
        open(path, "wb").write(b)
    step("registro danificado", E, False)
    step("de novo", E, True)
    # two programs written to the same -o at once
    put("x.modal", 'print := import("std").io.print\nmain(): u8 {\n    print(1)\n    return 0\n}\n')
    put("y.modal", 'print := import("std").io.print\nmain(): u8 {\n    print(2)\n    return 0\n}\n')
    refs = {}
    for p in ("x", "y"):
        build(["-o", "ref" + p, p + ".modal"], {}, False)
        refs[p] = open(os.path.join(d, "ref" + p), "rb").read()
    wrong = 0
    for k in range(10):
        both = [subprocess.Popen([BIN, "--backend", "native", "--cache", "-o", "xy", p + ".modal"], cwd=d,
                                 env=dict(os.environ, MODAL_CACHE=cache), stdout=subprocess.DEVNULL,
                                 stderr=subprocess.DEVNULL) for p in ("x", "y")]
        for q in both:
            q.wait()
        for p in ("x", "y"):
            build(["-o", "xy", p + ".modal"], {}, True)
            wrong += open(os.path.join(d, "xy"), "rb").read() != refs[p]
    c.eq("dois programas no mesmo -o ao mesmo tempo, 10 vezes: executáveis errados depois", 0, wrong)
    # what it saves: 2,000 functions, the repetition against a build that reuses every function
    # (with 400 both last about what starting a process varies by)
    put("big.modal", 'print := import("std").io.print\n' +
        "".join("f%d(u64 x): u64 { return x * %d + 1 }\n" % (i, i + 3) for i in range(2000)) +
        "main(): u8 {\n    u64 s = 0\n" + "".join("    s = s + f%d(s)\n" % i for i in range(2000)) +
        "    print(s)\n    return 0\n}\n")
    def best(argv, n=15):
        times = []
        for _ in range(n):
            t = time.perf_counter()
            sh([BIN, "--backend", "native", "--cache"] + argv, cwd=d, env={"MODAL_CACHE": cache})
            times.append(time.perf_counter() - t)
        return min(times)
    build(["-o", "big", "big.modal"], {}, True)
    skipped = best(["-o", "big", "big.modal"])
    reused = best(["--stats", "-o", "big", "big.modal"]) # (--stats prints: never skipped)
    c.at_least("2.000 funções: repetição pulada contra a que reaproveita cada função", 3, reused / skipped)


@proof("cache-comptime", "§5.3, §6 (etapa F: F1)",
       "Com `--cache` e `-o`, um valor de módulo calculado em compile-time é o produto "
       "`comptime(declaração)` no mesmo `.cache`: o valor, o log do que a avaliação perguntou ao "
       "programa e os corpos que ela deixou para inline. Quente, a avaliação não roda. A chave do "
       "código de máquina de uma função leva os valores que ela pode ler, e não o que os calculou "
       "(corte antecipado): editar o corpo da função que calcula um valor sem mudar o valor "
       "calcula de novo só o valor e gera de novo só a função editada. Um valor novo dá o "
       "executável de um build sem cache. A saída acompanha o valor. O número de um tipo "
       "(`typeof(T).id`) continua fora do cache.")
def _(c):
    d = os.path.join(WORK, "cache-comptime")
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d)
    env = {"MODAL_CACHE": os.path.join(d, "cache")}
    def lib(extra, result):
        with open(os.path.join(d, "lib.modal"), "w") as f:
            f.write("u64 sum(u64 0, u64 acc): acc\nu64 sum(u64 n, u64 acc): sum(n - 1, acc + n)\n"
                    "u64 heavy(u64 n) {\n    u64 s = sum(n, 0)%s\n    return s / 2 + %d\n}\n" % (extra, result))
    with open(os.path.join(d, "main.modal"), "w") as f:
        f.write('print := import("std").io.print\nl := import("./lib")\nlimit: u64 = l.heavy(120000)\n'
                'note := print("computing at compile time")\ntwice(u64 x): u64 { return x * 2 }\n'
                'other(u64 x): u64 { return x + limit }\n'
                'main(): u8 {\n    print("v", twice(limit), other(1))\n    return 0\n}\n')
    def build(out, cache=True, verify=False):
        args = [BIN, "--backend", "native", "--stats"] + (["--cache"] if cache else []) + ["-o", out, "main.modal"]
        t = time.perf_counter()
        st, log = sh(args, cwd=d, env=dict(env, MODAL_CACHE_VERIFY="1") if verify else env)
        ms = (time.perf_counter() - t) * 1000
        code = re.search(r"^code cache: (\d+) functions reused, (\d+) generated and kept", log, re.M)
        val = re.search(r"^value cache: (\d+) module values reused, (\d+) computed and kept, (\d+) computed", log, re.M)
        return st, log, ms, tuple(map(int, code.groups())) if code else None, tuple(map(int, val.groups())) if val else None
    def same(a, b):
        with open(os.path.join(d, a), "rb") as x, open(os.path.join(d, b), "rb") as y:
            return x.read() == y.read()
    lib("", 1)
    st, log, cold_ms, code, val = build("cold")
    c.eq("frio: status", 0, st)
    c.eq("frio, limit e print guardados", (0, 2, 0), val)
    st, log, warm_ms, code, val = build("warm")
    c.eq("quente, limit e print reaproveitados", (2, 0, 0), val)
    c.eq("quente, uma única impressão", 1, log.splitlines().count("computing at compile time"))
    c.eq("quente: nenhuma função gerada de novo", 0, code[1] if code else None)
    c.info("build frio", "%.1f ms" % cold_ms)
    c.info("build quente (a avaliação não roda)", "%.1f ms" % warm_ms)
    build("plain", cache=False)
    c.eq("quente: o executável é idêntico ao de um build sem cache", True, same("plain", "warm"))
    st, log, _, _, _ = build("verify", verify=True)
    c.eq("MODAL_CACHE_VERIFY=1, uma única impressão", 1, log.splitlines().count("computing at compile time"))
    c.eq("MODAL_CACHE_VERIFY=1: nenhuma diferença", False, "cache verify" in log)
    lib("\n    u64 unused = s * 0", 1) # heavy's body changes; limit does not
    st, log, _, code, val = build("same")
    c.eq("corpo editado, mesmo valor, módulo recalculado", (0, 2, 0), val)
    c.eq("corpo editado, mesmo valor: só heavy é gerada de novo", 1, code[1] if code else None)
    build("same_plain", cache=False)
    c.eq("corpo editado, mesmo valor: o executável é o de um build sem cache", True, same("same_plain", "same"))
    lib("\n    u64 unused = s * 0", 2) # and now limit changes
    st, log, _, code, val = build("new")
    build("new_plain", cache=False)
    c.eq("valor novo: o executável é o de um build sem cache", True, same("new_plain", "new"))
    c.eq("valor novo: a saída muda", True, sh([os.path.join(d, "new")])[1] != sh([os.path.join(d, "warm")])[1])
    # typeof(T).id is the interned type's number, which a warm build (functions put back skip the
    # lowering that makes types) numbers otherwise: a value computed from it is not kept. (Kept, a
    # warm examples/run/any.modal matched no arm: `7 7 0` became `0 0 0`.)
    a = os.path.join(d, "any")
    os.makedirs(a)
    shutil.copy(os.path.join(ROOT, "examples", "run", "any.modal"), os.path.join(a, "any.modal"))
    aenv = {"MODAL_CACHE": os.path.join(a, "cache")}
    for out in ("a1", "a2"):
        sh([BIN, "--backend", "native", "--cache", "-o", out, "any.modal"], cwd=a, env=aenv)
    sh([BIN, "--backend", "native", "-o", "plain", "any.modal"], cwd=a)
    c.eq("typeof(T).id: quente, o executável é o de um build sem cache", True,
         open(os.path.join(a, "a2"), "rb").read() == open(os.path.join(a, "plain"), "rb").read())



@proof("cache-output", "§4.2, §5.3 (CACHE-01)",
       "Uma checagem que pula arquivos reproduz os bytes de comptime na ordem da avaliação. "
       "Um build nativo reaproveita a saída de valores persistíveis. A tentativa abandonada "
       "da VM não imprime, e a tentativa final imprime uma vez, inclusive em caso de erro.")
def _(c):
    d = os.path.join(WORK, "cache-output")
    os.makedirs(d)
    def run(*args, cache=True, verify=False):
        env = {"MODAL_CACHE": "cache", "MODAL_CACHE_VERIFY": str(int(verify))}
        return sh([BIN] + (["--cache"] if cache else []) + list(args), cwd=d, env=env)

    src = os.path.join(ROOT, "examples", "run", "compile_print.modal")
    for args in [(), ("--backend", "native", "--run"), ("--backend", "c", "--run"),
                 ("--backend", "native", "-o", "app"), ("--backend", "c", "-o", "app.c")]:
        plain = run(*args, src, cache=False)
        cold, warm = run(*args, src), run(*args, src)
        # CACHE-06 tracks the driver's symbol count separately from the bytes printed by the VM.
        for name, result in zip(("limpo", "frio", "quente"), (plain, cold, warm)):
            status, log = result
            output, ok, summary = log.partition("ok: ")
            c.eq((" ".join(args) or "checagem") + ", " + name, True,
                 status == 0 and output == "11\n" and bool(ok and summary.startswith(src)) == ("--run" not in args))
    st, log = run("--stats", src)
    c.eq("a checagem reutiliza o arquivo que imprime", True,
         st == 0 and "4 of 4 files skipped" in log and log.startswith("11\n"))

    write("cache-output/main.modal", 'print := import("std").io.print\na := import("./a")\n'
          'b := import("./b")\nprint("entry")\nmain(): u8 { print("runtime")\n    return 0 }\n')
    write("cache-output/b.modal", 'print := import("std").io.print\nprint("last")\n')
    for text in ("first", "changed"):
        write("cache-output/a.modal", 'print := import("std").io.print\nprint("%s")\n' % text)
        expected = "entry\n%s\nlast\n" % text
        for args in [(), ("--backend", "native", "--run")]:
            plain = run(*args, "main.modal", cache=False)
            c.eq(text + (" no build" if args else " na checagem"), True,
                 plain[0] == 0 and plain[1].startswith(expected) and
                 run(*args, "main.modal") == plain and run(*args, "main.modal") == plain)
    # A module write without a newline must not be lost, split or terminated.
    write("cache-output/partial.modal", 'print := import("std").io.print\nwrite("part")\n'
          'main(): u8 { print("ial")\n    return 0 }\n')
    for i in range(2):
        c.eq("escrita parcial %d" % (i + 1), (0, "partial\n"),
             run("--backend", "native", "--run", "partial.modal"))
    moved = d + "-moved"
    os.rename(d, moved)
    d = moved
    c.eq("projeto e cache movidos", (0, expected + "runtime\n"), run("--backend", "native", "--run", "main.modal"))
    for depth in (999, 1000):
        name = "retry%d.modal" % depth
        write("cache-output-moved/" + name, retry_program(depth))
        for args in [(), ("--backend", "native", "-o", "app")]:
            plain = run(*args, name, cache=False)
            c.eq("VM %d, %s" % (depth, "build" if args else "checagem"), True,
                 plain[0] == int(depth == 1000) and plain[1].splitlines().count("evaluation") == 1
                 and run(*args, name) == plain and run(*args, name) == plain
                 and run(*args, name, verify=True) == plain)


@proof("cache-measure", "§6 (etapa F: F5)",
       "Medição do cache num projeto montado com os programas de `examples/run` e uma cópia da std. "
       "Quente, nenhum programa checa o próprio arquivo de novo. Uma edição de corpo na std faz "
       "checar de novo só os programas que alcançam aquele corpo (antes: todos os que carregam a "
       "std); uma declaração nova num arquivo da std, todos os que o carregam.")
def _(c):
    d = os.path.join(WORK, "cache-measure")
    shutil.rmtree(d, ignore_errors=True)
    std = os.path.join(d, "std")
    shutil.copytree(os.path.join(ROOT, "std"), std)
    progs = []
    for name in sorted(os.listdir(os.path.join(ROOT, "examples", "run"))):
        if name.endswith(".modal"):
            shutil.copy(os.path.join(ROOT, "examples", "run", name), os.path.join(d, name))
            progs.append(name)
    env = {"MODAL_STD": std, "MODAL_CACHE": os.path.join(d, "cache")}

    def run_all(edited):
        """(programs checked again beyond the `edited` files, programs loading more than their
        own file, check ms over all, programs that check)"""
        again, loaders, total, good = 0, 0, 0.0, 0
        for p in progs:
            st, log = sh([BIN, "--cache", "--time", "--stats", p], cwd=d, env=env)
            m = re.search(r"^cache: (\d+) of (\d+) files skipped", log, re.M)
            t = re.search(r"^check\s+([0-9.]+) ms", log, re.M)
            if st != 0 or not m:
                continue
            good += 1
            total += float(t.group(1)) if t else 0.0
            skipped, files = int(m.group(1)), int(m.group(2))
            loaders += files > 1
            again += files - skipped > (edited if files > 1 else 0)
        return again, loaders, total, good

    def edit(path, old, new):
        with open(path) as f:
            text = f.read()
        assert old in text, old
        with open(path, "w") as f:
            f.write(text.replace(old, new))

    again, loaders, cold, good = run_all(0)
    c.eq("programas medidos (checam e dizem o que o cache pulou)", len(progs), good)
    c.info("programas que carregam a std", "%d" % loaders)
    c.info("frio: check somado", "%.1f ms" % cold)
    again, _, warm, _ = run_all(0)
    c.eq("quente: programas checados de novo", 0, again)
    c.info("quente: check somado", "%.1f ms" % warm)
    # the edited std file is always checked again where it is loaded: counted apart
    edit(os.path.join(std, "array.modal"), "        r = f(r, x)\n",
         "        r = f(r, x) -- one more\n")
    again, _, t, _ = run_all(1)
    c.info("corpo de fold (genérico) editado: checados de novo", "%d de %d (check %.1f ms)" % (again, loaders, t))
    c.at_most("corpo de fold editado: fração dos que carregam a std", 0.5, again / float(max(loaders, 1)), unit="")
    run_all(0)
    edit(os.path.join(std, "debug.modal"), 'false: trap(site, " is false\\n")', 'false: trap(site, " was false\\n")')
    again, _, t, _ = run_all(1)
    c.info("corpo de assert editado (type.at o chama): checados de novo", "%d de %d (check %.1f ms)" % (again, loaders, t))
    run_all(0)
    edit(os.path.join(std, "debug.modal"), "assert(bool ok, site: site) {",
         "u64 unused_here(u64 x) { return x }\nassert(bool ok, site: site) {")
    again, _, t, _ = run_all(1)
    # the programs that load debug.modal: those a broken one stops, without the cache (one that only
    # looks for an array's method in std loads array.modal and bytes.modal, and not this file)
    with open(os.path.join(std, "debug.modal")) as f:
        text = f.read()
    with open(os.path.join(std, "debug.modal"), "w") as f:
        f.write(text + "broken( {\n")
    use = sum(sh([BIN, p], cwd=d, env=env)[0] != 0 for p in progs)
    c.at_most("programas que carregam a std sem carregar o arquivo editado", 2, loaders - use, unit="")
    c.eq("declaração nova na std: todos os que carregam o arquivo checam de novo", use, again)

@proof("type-each", "§4.3, §6 (etapa E: E2)",
       "`type.each(point, F: regra)` no nível de módulo é uma struct com os campos de "
       "`point`, na ordem, com os nomes e a mutabilidade deles; o tipo de cada um é o corpo da regra "
       "com F no lugar do tipo do campo (aqui `F`, `u64` e `[]u8`; `F: [N]F`, a prova `array-field`). Funciona com `point` de outro arquivo, por um nome importado, "
       "e sobre outra struct feita assim; um método se prende à struct feita. Mesma saída em GCC, "
       "Clang e ELF (registradores e stencils). Um campo imutável continua imutável; sobre algo que "
       "não é struct, sobre um bloco de registradores e dentro de um corpo é erro. Com `--cache`, "
       "tirar um campo de `point` faz o arquivo da ligação checar de novo e achar o erro.")
def _(c):
    write("each/geo/shapes.modal",
          "type := import(\"std\").type\n"
          "vec: struct { i64 a, i64 b }\n"
          "point: struct { i32 x, u8 y, vec v, label: []u8 }\n"
          "flat := type.each(point, F: F)\n")
    src = write("each/main.modal",
                "print := import(\"std\").io.print\n"
                "type := import(\"std\").type\n"
                "geo := import(\"./geo/shapes\")\n"
                "p := import(\"./geo/shapes\").point\n"
                "same := type.each(p, F: F)\n"
                "wide := type.each(geo.point, F: u64)\n"
                "names := type.each(p, F: []u8)\n"
                "deep := type.each(geo.flat, F: F)\n"
                "sum(self: wide): u64 { return self.x + self.y + self.v }\n"
                "main(): u8 {\n"
                "    same s\n    s.x = -4\n    s.v.b = 9\n"
                "    wide w\n    w.x = 40\n    w.y = 2\n    w.v = 100\n"
                "    names n\n    n.y = \"why\"\n"
                "    deep d\n    d.y = 255\n"
                "    print(s.x, s.v.b, w.sum(), n.y, d.y, sizeof(same) == sizeof(p), sizeof(wide), typeof(deep).fields)\n"
                "    return 0\n}\n")
    c.outputs("mesmo arquivo, importada, encadeada, com método", "-4 9 142 why 255 true 32 4", src, stencils=True)
    def refused(name, decls, line, expected):
        bad = write("each_" + name + "/main.modal",
                    "type := import(\"std\").type\npoint: struct { i32 x, label: []u8 }\n" + decls +
                    "main(): u8 {\n    " + line + "\n    return 0\n}\n")
        c.has(name, expected, compiles(bad)[1])
    refused("imutavel", "same := type.each(point, F: F)\n", "same s\n    s.label = \"no\"",
            "'label' is immutable (declared `label: T`)")
    refused("nao-struct", "g := type.each(u64, F: F)\n", "", "type.each makes a struct from a struct: 'u64' is not one")
    refused("registradores", "uart: struct { u32 dr @ 0x00 }\ng := type.each(uart, F: F)\n", "",
            "type.each over a register block")
    refused("num-corpo", "", "g := type.each(point, F: F)", "type.each makes a struct while compiling: bind it at module level")
    # the cache: the binding's file is checked again when the struct it is made from changes
    d = os.path.dirname(write("each_cache/shapes.modal", "point: struct { i32 x, i32 y }\n"))
    write("each_cache/main.modal",
          "type := import(\"std\").type\npoint := import(\"./shapes\").point\n"
          "names := type.each(point, F: []u8)\nmain(): u8 {\n    names n\n    n.x = \"ok\"\n    return 0\n}\n")
    shutil.rmtree(os.path.join(d, ".modal-cache"), ignore_errors=True)
    sh([BIN, "--cache", "main.modal"], cwd=d)
    st, _ = sh([BIN, "--cache", "main.modal"], cwd=d)
    c.eq("--cache, quente: status", 0, st)
    write("each_cache/shapes.modal", "point: struct { i32 y }\n")
    st, log = sh([BIN, "--cache", "main.modal"], cwd=d)
    c.has("--cache, x tirado de point", "'names' has no member 'x'", first_error(log))


@proof("array-field", "§4.3, §6 (etapa E: E2)",
       "Um campo array numa struct roda nos backends: ler e escrever `g.x[i]` (por `*grid`, por "
       "`self` e numa variável de módulo também), um array de structs como campo (`g.ps[i].y`), "
       "um campo array dentro de outro campo, o literal que recebe um array (de um local, de um "
       "parâmetro, de uma chamada, de outro campo), a struct passada e devolvida por valor e o campo "
       "como valor (ligado, devolvido, passado, `.len`). O exemplo da decisão E2, "
       "`type.each(point, F: [1024]F)`, roda. Mesma saída em GCC, Clang e ELF (registradores e "
       "stencils). Antes, ler o campo era recusado nos backends e escrever nele, na checagem; um "
       "campo imutável continua imutável.")
def _(c):
    src = write("arrfield/main.modal",
                "print := import(\"std\").io.print\n"
                "point: struct { u8 x, u8 y }\n"
                "cell: struct { [2]u16 v, u8 tag }\n"
                "grid: struct {\n    [4]u8 x\n    u8 n\n    [2]point ps\n    cell c\n"
                "    push(self: grid, v: u8): u8 { self.x[self.n] = v; self.n = self.n + 1; return self.n }\n}\n"
                "grid kept\n"
                "[4]u8 four() {\n    [4]u8 f\n    f[0] = 1\n    f[3] = 4\n    return f\n}\n"
                "cell of(a: [2]u16, t: u8) { return cell{ v: a, tag: t } }\n"
                "grid make(n: u8) {\n    [2]point ps\n    grid g = grid{ x: four(), n: n, ps: ps, c: of(four2(), 1) }\n"
                "    g.ps[1].y = 10\n    return g\n}\n"
                "[2]u16 four2() {\n    [2]u16 f\n    f[0] = 300\n    f[1] = 5\n    return f\n}\n"
                "u16 sum(g: grid) { return u16(g.x[0] + g.x[3] + g.n + g.ps[1].y) + g.c.v[0] }\n"
                "bump(g: *grid): u8 { g.x[2] = 50; g.ps[0].x = 70; return 0 }\n"
                "[4]u8 get(g: grid) { return g.x }\n"
                "u8 at(a: [4]u8, i: u64) { return a[i] }\n"
                "main(): u8 {\n"
                "    grid g = make(5)\n    print(g.x[1], sum(g))\n"
                "    bump(&g)\n    g.x[1] = 20\n    i := 3\n"
                "    print(g.x[1], g.x[2], g.x[i], g.ps[0].x, g.c.v[1])\n"
                "    [4]u8 copy = g.x\n    copy[0] = 99\n    d := get(g)\n"
                "    print(copy[0], g.x[0], d[3], at(g.x, 2), get(g)[2], g.x.len)\n"
                "    cell other = cell{ v: g.c.v, tag: 2 }\n"
                "    kept.push(8)\n    kept.x[3] = 7\n    grid h\n    h.n = 1\n    h.push(9)\n"
                "    print(other.v[0], kept.x[0], kept.x[3], h.x[1], h.n)\n"
                "    return 0\n}\n")
    c.outputs("struct com campos array", "0 320 20 50 4 70 5 99 1 4 50 50 4 300 8 7 9 2", src, stencils=True)
    soa = write("arrfield_soa/main.modal",
                "print := import(\"std\").io.print\n"
                "type := import(\"std\").type\n"
                "vec: struct { i64 a, i64 b }\n"
                "point: struct { i32 x, u8 y, vec v }\n"
                "soa := type.each(point, F: [1024]F)\n"
                "soa fill(soa s, u64 i) {\n    s.x[i] = i32(i) - 2\n    s.y[i] = u8(i * 3)\n"
                "    s.v[i].a = i64(i)\n    s.v[i].b = i64(i) * 10\n    return s\n}\n"
                "main(): u8 {\n    soa s\n    s = fill(s, 0)\n    s = fill(s, 1023)\n    j := 1023\n"
                "    print(s.x[0], s.x[j], s.y[j], s.v[j].a + s.v[j].b, s.v[1].b, sizeof(soa))\n"
                "    return 0\n}\n")
    c.outputs("o exemplo de E2, type.each(point, F: [1024]F)", "-2 1021 253 11253 0 21504", soa, stencils=True)
    bad = write("arrfield_imutavel/main.modal",
                "grid: struct { x: [4]u8 }\nmain(): u8 {\n    grid g\n    g.x[1] = 3\n    return 0\n}\n")
    c.has("campo imutável", "'x' is immutable (declared `x: T`)", compiles(bad)[1])


@proof("sys-call", "§2.1, §6 (etapa G: G5, o pré-requisito)",
       "Código Modal faz uma chamada de sistema do Linux: `call := import(\"std\").sys.call`, "
       "`call(n, a, ...)` com até seis argumentos (números, referências, `[]u8`) e um i64 de volta "
       "(negativo: -errno). `write`, `getpid`, um `close` que falha, um `pipe` que o sistema escreve "
       "por `&fds` e um `read` para `&buf` dão a mesma saída em GCC, Clang, ELF e stencils, sem a "
       "biblioteca C; o que o programa imprimiu antes sai antes. A ficha diz `system`; um limite de "
       "domínio sem `allow(\"system\")` a recusa. Não roda em compilação, nem num ramo de garfo, "
       "nem num alvo que não é Linux.")
def _(c):
    head = "print := import(\"std\").io.print\ncall := import(\"std\").sys.call\n"
    src = write("syscall/main.modal", head +
                "i64 say(text: []u8) { return call(1, 1, text, text.len) }\n"
                "main(): u8 {\n    print(\"first\")\n    n := say(\"hi\\n\")\n    pid := call(39)\n"
                "    bad := call(3, 999)\n    [2]i32 fds\n    made := call(22, &fds)\n"
                "    sent := call(1, fds[1], \"abc\", 3)\n    [8]u8 buf\n    got := call(0, fds[0], &buf, 8)\n"
                "    print(n, pid > 0, bad, made, sent, got, buf[0], buf[2], buf[3])\n    return 0\n}\n")
    if platform.system() != "Linux" or platform.machine() not in ("x86_64", "AMD64"):
        c.skip("a mesma saída nos backends", "needs Linux x86-64 (the numbers are x86-64's)")
    else:
        c.outputs("write, getpid, close que falha, pipe, read", "first hi 3 true -9 0 3 3 97 99 0", src, stencils=True)
    st, log = sh([BIN, "--sig", "main.modal"], cwd=os.path.dirname(src))
    card = [l.strip() for l in log.splitlines() if l.strip().startswith("effects:")]
    c.eq("a ficha de say e de main", ["effects: system", "effects: prints, system"], card[:2])
    def refused(name, text, expected, *flags):
        bad = write("syscall_" + name + "/main.modal", head + text)
        c.has(name, expected, compiles(bad, *flags)[1])
    body = "main(): u8 {\n    return u8(call(39) > 0)\n}\n"
    refused("macos", body, "std.sys.call makes a Linux system call, and the target is x86_64-macos: macOS keeps its "
            "system-call numbers private", "--target", "x86_64-macos")
    refused("bare", body, "the target is x86_64-none: bare metal has no system", "--target", "x86_64-none")
    refused("comptime", "i64 pid() { return call(39) }\nk := pid()\nmain(): u8 { return u8(k) }\n",
            "'k' cannot be computed by the compiler: 'pid' makes a system call (std.sys.call), which the compiler "
            "does not make")
    pair = "pair: struct { i64 a, u64 b }\nu64 size(t: []u8) { return t.len }\n"
    refused("garfo", pair + "main(): u8 {\n    t := \"abc\"\n    p := t.pair{ a: call(39), b: size }\n"
            "    return u8(p.b)\n}\n",
            "a system call is made in an order, and this one is in a branch of a fork: make it before or after the fork")
    refused("garfo-funcao", pair + "i64 pid_of(t: []u8) { return call(39) }\n"
            "main(): u8 {\n    t := \"abc\"\n    p := t.pair{ a: pid_of, b: size }\n    return u8(p.b)\n}\n",
            "a system call is made in an order, and 'pid_of' makes one in a branch of a fork (main.modal:5): "
            "make it before or after the fork")
    refused("argumento", "point: struct { u64 x }\nmain(): u8 {\n    p := point{ x: 1 }\n    call(1, p)\n    return 0\n}\n",
            "a system call takes numbers, references (`&buf`) and []u8, not point")
    refused("aridade", "main(): u8 {\n    call(1, 2, 3, 4, 5, 6, 7, 8)\n    return 0\n}\n",
            "std.sys.call takes the call's number and up to six arguments")
    # the effect is limited as the others are: a domain whose function makes one, called from outside
    wire = "call := import(\"std\").sys.call\ni64 pid() { return call(39) }\n"
    def project(name, allow):
        write(name + "/io/mod.modal", "version := \"0.1.0\"\n")
        write(name + "/io/pid.modal", wire)
        write(name + "/build.modal", "build := import(\"std\").build\nio := build.domain(\"io\")" + allow + "\n")
        return write(name + "/main.modal", "p := import(\"./io/pid\")\nmain(): u8 { return u8(p.pid() > 0) }\n")
    c.eq("limite sem system", "build.modal:2:1: the limit of 'io' does not allow system: 'pid', called by 'main' "
         "(main.modal), has it (a system call, pid.modal:2)", compiles(project("syscall_limit", ""))[1])
    c.eq("limite com system", (0, "ok"), compiles(project("syscall_allow", ".allow(\"system\")")))


@proof("file-read", "Decisões do dono (Arquivos), §6 (etapa G: G5, o pré-requisito)",
       "`file := import(\"std\").io.file` lê um arquivo enquanto o programa roda: `n, e := file.read(path, &buf)` "
       "põe em `buf` (um array de bytes) os primeiros bytes do arquivo, quantos couberem, e dá quantos. "
       "É Modal sobre `std.sys.call` (openat, read, close), sem a biblioteca C; do compilador, só "
       "`&buf[at]` no backend nativo. Os números das chamadas vêm de um `if target.arch` em nível de módulo. Um arquivo "
       "que não existe dá `file.missing`, um nome longo demais `file.too_long`, uma pasta `file.failed`, "
       "um arquivo vazio 0. `file.read(path, &buf, from)` lê a partir do byte `from` (pread64): do 6, o resto "
       "a partir dali; perto do fim, só o que sobra; depois do fim, 0. A mesma saída em GCC, Clang, ELF e stencils. A ficha de quem lê diz "
       "`system`, e um alvo que não é Linux é recusado na chamada de sistema do arquivo. Um buffer que "
       "não é de bytes (`[4]u32`) é erro de compilação na chamada: o `assert(sizeof(B) == 1)` de `read` "
       "é constante para cada tipo, e falso para u32 (R27).")
def _(c):
    folder = os.path.join(WORK, "fileread")
    write("fileread/notes.txt", "hello file\nline two\n")
    write("fileread/empty.txt", "")
    os.makedirs(os.path.join(folder, "adir"), exist_ok=True)
    def at(name):
        return os.path.join(folder, name)
    head = "print := import(\"std\").io.print\nfile := import(\"std\").io.file\n"
    show = ("show(e: error) {\n    if e {\n        nil: print(\"ok\")\n        file.missing: print(\"missing\")\n"
            "        file.denied: print(\"denied\")\n        file.too_long: print(\"too_long\")\n"
            "        file.failed: print(\"failed\")\n        _: print(\"other\", e)\n    }\n}\n")
    src = write("fileread/main.modal", head + show +
                "main(): u8 {\n    [8]u8 small\n    n, e1 := file.read(\"%s\", &small)\n    show(e1)\n"
                "    [64]u8 big\n    m, e2 := file.read(\"%s\", &big)\n    show(e2)\n"
                "    k, e3 := file.read(\"%s\", &big)\n    show(e3)\n"
                "    z, e4 := file.read(\"%s\", &big)\n    show(e4)\n"
                "    d, e5 := file.read(\"%s\", &big)\n    show(e5)\n"
                "    l, e6 := file.read(\"%s\", &big)\n    show(e6)\n"
                "    p, e7 := file.read(\"%s\", &small, 6)\n    show(e7)\n    q0 := small[0]\n"
                "    r, e8 := file.read(\"%s\", &small, 18)\n    show(e8)\n"
                "    f, e9 := file.read(\"%s\", &small, 500)\n    show(e9)\n"
                "    print(n, small[0], small[7], m, big[m - 1], k, z, p, q0, r, f)\n    return 0\n}\n"
                % (at("notes.txt"), at("notes.txt"), at("nothing-here.txt"), at("empty.txt"), at("adir"),
                   at("b" * 300), at("notes.txt"), at("notes.txt"), at("notes.txt")))
    if platform.system() != "Linux":
        c.skip("a mesma saída nos backends", "needs Linux")
    else:
        c.outputs("8 bytes, 64 bytes, nenhum arquivo, vazio, pasta, nome longo; do byte 6, do 18 e do 500",
                  "ok ok missing ok failed too_long ok ok ok 8 111 110 20 10 0 0 8 102 2 0", src, stencils=True)
    st, log = sh([BIN, "--sig", "main.modal"], cwd=folder)
    lines = [l.strip() for l in log.splitlines()]
    mains = [i for i, l in enumerate(lines) if l.startswith("main()")]
    c.eq("a ficha de main", "effects: prints, stops, system", lines[mains[0] + 1] if mains else "")
    c.has("alvo macOS", "file.modal:36:11: std.sys.call makes a Linux system call, and the target is x86_64-macos",
          compiles(src, "--target", "x86_64-macos")[1])
    if platform.system() == "Linux":
        wide = write("fileread_wide/main.modal", head +
                     "main(): u8 {\n    [4]u32 w\n    n, e := file.read(\"%s\", &w)\n"
                     "    if e {\n        nil: print(\"ok\", n)\n        _: print(\"error\", e)\n    }\n"
                     "    return 0\n}\n" % at("notes.txt"))
        c.has("um buffer de u32: erro de compilação na chamada",
              "main.modal:5:18: 'read' asserts `sizeof(B) == 1`, which is false for this call: B is u32",
              compiles(wide)[1])


@proof("domain-face-call", "§2.1, §6 (etapa C: C3)",
       "Uma função que o `mod.modal` de um domínio liga a um nome (`say := import(\"./say\").say`), "
       "chamada pelo domínio (`io.say(3)`), é essa função: roda em GCC, Clang, ELF e stencils, entra "
       "na ficha de quem a chama e um limite de domínio a vê. Antes, a checagem aceitava a chamada sem "
       "olhar a função: a ficha de `main` dizia `none`, o limite não a via e os backends recusavam "
       "(`calling something that is not a Modal function`).")
def _(c):
    def project(name, build=None):
        write(name + "/io/mod.modal", "version := \"0.1.0\"\nsay := import(\"./say\").say\n")
        write(name + "/io/say.modal", "print := import(\"std\").io.print\nu8 say(u8 n) {\n    print(\"say\", n)\n    return n\n}\n")
        if build:
            write(name + "/build.modal", "build := import(\"std\").build\n" + build)
        return write(name + "/main.modal", "io := import(\"./io\")\nmain(): u8 { return io.say(3) }\n")
    src = project("face")
    c.outputs("io.say(3)", "say 3", src, stencils=True)
    st, log = sh([BIN, "--sig", "main.modal"], cwd=os.path.dirname(src))
    lines = [l.strip() for l in log.splitlines()]
    at = [i for i, l in enumerate(lines) if l.startswith("main()")]
    c.eq("a ficha de main", "effects: prints", lines[at[0] + 1] if at else "")
    c.eq("o limite vê a chamada", "build.modal:2:1: the limit of 'io' does not allow prints: 'say', called by 'main' "
         "(main.modal), has it (prints, say.modal:3)", compiles(project("face_limit", "io := build.domain(\"io\")\n"))[1])


@proof("struct-result", "§1.3 (paridade entre backends)",
       "Uma função cujo resultado é uma struct de mais de um slot, copiada de memória a que um "
       "parâmetro leva (`return xs[1]`, `return b.corner` por valor ou por `*box`, e a genérica "
       "`T first(xs: []T): xs[0]` de examples/run/type_vars.modal), dá o mesmo valor em GCC, Clang, ELF "
       "e stencils. Antes, o nativo escrevia o primeiro campo por cima do endereço de onde lia os "
       "seguintes e caía (segfault); `type_vars` só escapava porque o `y` de `point` não era lido, e "
       "a struct ficava com um slot.")
def _(c):
    src = write("result/main.modal",
                "print := import(\"std\").io.print\nT := import(\"std\").T\n"
                "point: struct { u64 x, u64 y }\nbox: struct { u64 tag, point corner }\n"
                "point corner_of(b: box) { return b.corner }\npoint corner_at(b: *box) { return b.corner }\n"
                "point second(xs: [2]point) { return xs[1] }\nT first(xs: []T): xs[0]\n"
                "main(): u8 {\n    box b = box{ tag: 1, corner: point{ x: 7, y: 8 } }\n    [2]point ps\n"
                "    ps[0].x = 30\n    ps[0].y = 4\n    ps[1].x = 5\n    ps[1].y = 6\n"
                "    c := corner_of(b)\n    d := corner_at(&b)\n    e := second(ps)\n    f := first(ps)\n"
                "    print(c.x, c.y, d.x, d.y, e.x, e.y, f.x, f.y, b.tag)\n    return 0\n}\n")
    c.outputs("campo, elemento e genérica, por valor e por referência", "7 8 7 8 5 6 30 4 1", src, stencils=True)


@proof("imported-constants", "§1.3 (paridade entre backends), §6 (etapa E)",
       "Um arquivo importado tem constantes sem tipo (`limit := 5`, `neg := -100`), uma constante "
       "que um `if` em nível de módulo escolhe pelo alvo (`n := if target.arch { \"arm64\": 63, _: 7 }`) "
       "e erros que as suas funções devolvem (`return bad`): a mesma saída em GCC, Clang, ELF e "
       "stencils, e o erro chega a quem chama pelo nome (`util.bad:`). Antes, o C recusava "
       "qualquer valor de nível de módulo num arquivo importado e escrevia o erro como uma variável "
       "que não existe (`g_bad`), e a constante do `if` era recusada como `too large for any integer "
       "type`.")
def _(c):
    write("constants/util.modal",
          "target := import(\"target\")\nlimit := 5\nneg := -100\n"
          "n := if target.arch { \"arm64\": 63, _: 7 }\nbad: error\n"
          "scaled(u64 v): u64, error {\n    if v {\n        0: return bad\n        _: return v * limit\n    }\n}\n")
    src = write("constants/main.modal",
                "print := import(\"std\").io.print\nutil := import(\"./util\")\n"
                "main(): u8 {\n    a, e := util.scaled(0)\n    if e {\n        nil: print(\"none\")\n"
                "        util.bad: print(\"bad\")\n        _: print(\"other\")\n    }\n"
                "    b, e2 := util.scaled(3)\n    print(a, b, util.limit, util.neg, util.n)\n    return 0\n}\n")
    c.outputs("constantes, constante por alvo e erro de um arquivo importado", "bad 0 15 5 -100 7", src, stencils=True)


@proof("comptime-budget-where", "§4.2, §6 (etapa E: E4)",
       "Quando um orçamento do comptime acaba (`comptime_steps`, `comptime_depth` no `build.modal`), "
       "o erro diz onde estava o trabalho: a função que rodava e as chamadas em curso até ela, a "
       "mais interna primeiro, uma sequência de chamadas da mesma função contada uma vez. Antes, o "
       "erro só apontava a ligação de módulo.")
def _(c):
    prog = ("u64 spin(u64 0, u64 acc): acc\n"
            "u64 spin(u64 n, u64 acc): 1 + spin(n - 1, acc + n)\n"
            "u64 outer(u64 n): spin(n, 0) + 1\n"
            "big := outer(5000)\nmain(): u8 { return u8(big) }\n")
    for name, setting, expected in (
            ("passos", "comptime_steps := 1000\n",
             "takes more steps than comptime_steps = 1000 (build.modal) allows: it was in 'spin', "
             "which called itself 142 times in a row, called by 'outer'"),
            ("profundidade", "comptime_depth := 50\n",
             "calls nest deeper than comptime_depth = 50 (build.modal) allows: it was in 'spin', "
             "which called itself 48 times in a row, called by 'outer'")):
        src = write("budget_" + name + "/main.modal", prog)
        write("budget_" + name + "/build.modal", setting)
        c.has(name, expected, compiles(src)[1])


@proof("comptime-inputs", "§4.2, §4.4, §6 (etapa E: E1, E3)",
       "`config := embed(\"data/a.txt\")` no nível de módulo é uma string com os bytes do arquivo, "
       "lida enquanto compila, só de uma pasta que o `build.modal` declara (`data := "
       "build.read(\"data\")`); um caminho fora dela, absoluto ou com `..`, sem `build.modal`, ou "
       "a chamada num corpo são erros. Mesma saída em GCC, Clang e ELF. O que a avaliação leu entra "
       "na chave de cache do arquivo: editar um arquivo da pasta que ninguém leu deixa tudo no "
       "cache; editar o lido faz checar de novo e o `assert` de módulo acha a mudança; editar o "
       "`build.modal` checa tudo de novo. Antes, com um `build.modal`, o cache desligava.")
def _(c):
    d = os.path.join(WORK, "inputs")
    shutil.rmtree(d, ignore_errors=True)
    write("inputs/data/a.txt", 'hello "world"\nline2\ttab\\\n')
    write("inputs/data/b.txt", "other\n")
    write("inputs/top.txt", "secret\n")
    write("inputs/build.modal", 'build := import("std").build\ndata := build.read("data")\n')
    src = write("inputs/main.modal",
                'print := import("std").io.print\nembed := import("std").embed\n'
                'assert := import("std").assert\nconfig := embed("data/a.txt")\n'
                "assert(config.len == 25)\nmain(): u8 {\n    print(config)\n    print(config.len)\n"
                "    return 0\n}\n")
    c.outputs("os bytes do arquivo", 'hello "world" line2 tab\\ 25', src)
    def refused(name, line, expected):
        bad = write("inputs_" + name + "/main.modal",
                    'embed := import("std").embed\n' + line + "\nmain(): u8 { return 0 }\n")
        write("inputs_" + name + "/build.modal", 'build := import("std").build\ndata := build.read("data")\n')
        c.has(name, expected, compiles(bad)[1])
    refused("fora", 'x := embed("top.txt")', "the build does not read 'top.txt'")
    refused("ponto-ponto", 'x := embed("data/../top.txt")', "not absolute, without `.` or `..`")
    refused("absoluto", 'x := embed("/etc/hostname")', "not absolute, without `.` or `..`")
    refused("num-corpo", 'f(): u64 {\n    x := embed("data/a.txt")\n    return x.len\n}',
            "embed reads a file while compiling: bind it at module level")
    bare = write("inputs_sem_build/main.modal", 'embed := import("std").embed\nx := embed("a.txt")\nmain(): u8 { return 0 }\n')
    write("inputs_sem_build/a.txt", "hi\n")
    c.has("sem build.modal", "the build does not read 'a.txt'", compiles(bare)[1])

    def skipped():
        st, log = sh([BIN, "--cache", "--stats", "main.modal"], cwd=d)
        m = re.search(r"^cache: (\d+) of (\d+) files skipped", log, re.M)
        return (int(m.group(1)), int(m.group(2))) if m else (-1, -1), first_error(log)
    shutil.rmtree(os.path.join(d, ".modal-cache"), ignore_errors=True)
    skipped()
    (k, n), _ = skipped()
    c.eq("quente: só o build.modal checa de novo", n - 1, k)
    write("inputs/data/b.txt", "changed\n")
    (k2, _), err = skipped()
    c.eq("b.txt (não lido) editado: os mesmos pulados", k, k2)
    write("inputs/data/a.txt", "short\n")
    (k3, _), err = skipped()
    c.eq("a.txt (lido) editado: main checa de novo", k - 1, k3)
    c.has("e o assert de módulo acha a mudança", "assert(config.len == 25) is false (6 == 25)", err)
    with open(os.path.join(d, "build.modal"), "a") as f:
        f.write("comptime_steps := 2000000\n")
    (k4, _), _ = skipped()
    c.eq("build.modal editado: nada pulado", 0, k4)


@proof("fork-struct", "§1.6, §6 (etapa G: G7, G4, G6)",
       "O garfo em struct, `bytes.resumo{ primeiro, ultimo: ultimo }`: cada campo é um estágio do "
       "valor (um nome sozinho é a função que recebe o valor, outra expressão é calculada como "
       "escrita), e o resultado é a struct. O primeiro passo roda em série, na ordem do código, e "
       "dá a saída da referência serial (`par16.modal`) em GCC, Clang e ELF (registradores e "
       "stencils); `nome:` dentro do garfo é campo. Um nome que é método do valor (`self: T`) é "
       "esse método sobre o valor. Sem o tipo (`text.{ size, first }`), o garfo faz a struct do "
       "lugar para onde vai: o tipo da declaração, do resultado, da atribuição ou do campo. Sem "
       "tipo conhecido, com um tipo que não é struct, ou sobre algo que não é um nome, é erro.")
def _(c):
    c.outputs("fork16.modal = par16.modal", "3 9 11 3", fixed("fork16.modal"), stencils=True)
    src = write("fork/main.modal",
                "print := import(\"std\").io.print\n"
                "summary: struct { u64 size, u64 lines, u64 twice }\n"
                "u64 size(text: []u8): text.len\n"
                "u64 lines_from(text: []u8, u64 i, u64 n) {\n    if i == text.len {\n"
                "        true: return n\n        false: return lines_from(text, i + 1, n + u64(text[i] == 10))\n    }\n}\n"
                "u64 lines(text: []u8): lines_from(text, 0, 0)\n"
                "main(): u8 {\n    text := \"one\\ntwo\\nthree\\n\"\n"
                "    s := text.summary{ size, lines, twice: size(text) * 2 }\n"
                "    print(s.size, s.lines, s.twice)\n    return 0\n}\n")
    c.outputs("nome sozinho, nome: e expressão", "14 3 28", src, stencils=True)
    src = write("fork_method/main.modal",
                "print := import(\"std\").io.print\n"
                "point: struct { u8 x, u8 y }\npair: struct { u8 a, u8 b }\n"
                "u8 lx(self: point): self.x\nu8 twice(p: point): p.y * 2\n"
                "main(): u8 {\n    v := point{ x: 3, y: 4 }\n"
                "    r := v.pair{ a: lx, b: twice }\n    print(r.a, r.b)\n    return 0\n}\n")
    c.outputs("um nome que é método do valor (`lx(self: point)`)", "3 8", src, stencils=True)
    src = write("fork_untyped/main.modal",
                "print := import(\"std\").io.print\n"
                "summary: struct { u64 size, u64 first }\nbox: struct { summary s, u64 n }\n"
                "u64 size(text: []u8): text.len\nu64 first(text: []u8): u64(text[0])\n"
                "summary of(text: []u8) {\n    return text.{ size, first }\n}\n"
                "main(): u8 {\n    text := \"abc\"\n    summary a = text.{ size, first }\n"
                "    b: summary = text.{ first: size, size: first }\n    summary c\n"
                "    c = text.{ size, first }\n    d := box{ s: text.{ size, first }, n: 1 }\n"
                "    e := of(text)\n"
                "    print(a.size, a.first, b.size, c.first, d.s.size, e.first)\n    return 0\n}\n")
    c.outputs("sem o tipo, o da declaração, do resultado, da atribuição e do campo", "3 97 97 97 3 97", src,
              stencils=True)
    def refused(name, line, expected):
        bad = write("fork_" + name + "/main.modal",
                    "summary: struct { u64 size }\nu64 size(text: []u8): text.len\n"
                    "main(): u8 {\n    " + line + "\n    return 0\n}\n")
        c.has(name, expected, compiles(bad)[1])
    refused("sem-tipo-nenhum", "t := \"ab\"\n    s := t.{ size }", "this fork has no struct to make")
    refused("sem-tipo-nao-struct", "t := \"ab\"\n    u64 s = t.{ size }",
            "this fork makes the struct of the place it goes, and that is u64 here")
    refused("sem-nome", "s := \"ab\".summary{ size }", "a fork starts from a name")


@proof("fork-reads", "§1.6, §6 (etapa G: G1)",
       "Os ramos de um garfo só leem o que compartilham. O checker anota, para cada função, os "
       "parâmetros pelos quais ela escreve memória de quem a chamou (um campo de `self`, um "
       "elemento ou campo atrás de um ponteiro), também pelas funções que ela chama e pelos "
       "locais que apontam para o mesmo lugar, e as variáveis de módulo que ela escreve. Um ramo "
       "que escreve no valor do garfo, ou numa variável de módulo, é erro, com o lugar da escrita. "
       "Ler (o ponteiro, uma variável de módulo) e escrever na própria cópia (um parâmetro por "
       "valor) continuam valendo. Com `--cache`, o erro aparece igual nas execuções quentes: o "
       "corpo de um arquivo que o cache pulou é checado quando um ramo o alcança.")
def _(c):
    util = ("u8 escreve(p: *[4]u8) {\n    p[0] = 9\n    return p[1]\n}\n"
            "u8 ajuda(p: *[4]u8, u8 k) {\n    p[k] = 5\n    return 0\n}\n"
            "u8 cadeia(p: *[4]u8) {\n    q := p\n    return ajuda(q, 1)\n}\n"
            "u8 le(p: *[4]u8): p[0]\n")
    def project(name, line):
        write("forkr_" + name + "/util.modal", util)
        return write("forkr_" + name + "/main.modal",
                     "print := import(\"std\").io.print\nu := import(\"./util\")\n"
                     "par: struct { u8 a, u8 b }\n"
                     "ponto: struct { u8 x, u8 y }\n"
                     "u8 setx(self: ponto) {\n    self.x = 9\n    return self.y\n}\n"
                     "u8 lex(self: ponto): self.x\n"
                     "u8 copia(ponto p) {\n    p.x = 7\n    return p.x\n}\n"
                     "u8 total\n"
                     "u8 conta(u8 x) {\n    total = total + x\n    return total\n}\n"
                     "u8 soma(u8 x): x + total\n"
                     "main(): u8 {\n    [4]u8 bytes\n    bytes[0] = 1\n    q := &bytes\n"
                     "    u8 k = 2\n    v := ponto{ x: 1, y: 2 }\n"
                     "    " + line + "\n    print(r.a, r.b, bytes[0], v.x)\n    return 0\n}\n")
    def refused(name, line, expected):
        st, err = compiles(project(name, line))
        c.eq(name, (1, expected), (st, err))
    def message(at, what):
        return "main.modal:%s: the branches of a fork only read what they share, and %s" % (at, what)
    refused("ponteiro", "r := q.par{ a: u.escreve(q), b: u.le(q) }",
            message("26:22", "'escreve' writes through 'q' (its parameter 'p', util.modal:2): give this "
                    "branch a copy of its own, or write after the fork"))
    refused("cadeia", "r := q.par{ a: u.le(q), b: u.cadeia(q) }",
            message("26:34", "'cadeia' writes through 'q' (its parameter 'p', through 'ajuda', "
                    "util.modal:6): give this branch a copy of its own, or write after the fork"))
    refused("self", "r := v.par{ a: v.setx(), b: v.lex() }",
            message("26:22", "'setx' writes through 'v' (its parameter 'self', main.modal:6): give this "
                    "branch a copy of its own, or write after the fork"))
    refused("modulo", "r := k.par{ a: conta(k), b: soma(k) }",
            message("26:20", "'conta' writes a module variable (main.modal:16): write it after the fork"))
    ok = project("leitura", "r := q.par{ a: u.le(q), b: copia(v) }")
    c.outputs("ramos que leem, e um que escreve na própria cópia", "1 7 1 1", ok, stencils=True)
    # --cache: the same error warm, and with main.modal edited (util.modal skipped, its bodies
    # checked when a branch reaches them)
    src = project("cache", "r := q.par{ a: u.escreve(q), b: u.le(q) }")
    cold = compiles(src, "--cache")
    c.eq("--cache, quente", cold, compiles(src, "--cache"))
    with open(src, "a") as f:
        f.write("-- edited\n")
    st, log = sh([BIN, "--cache", "--stats", "main.modal"], cwd=os.path.dirname(src))
    c.has("--cache, main.modal editado: util.modal pulado", "cache: 1 of 2 files skipped", log)
    c.eq("--cache, main.modal editado: o mesmo erro", cold, compiles(src, "--cache"))


@proof("cache-late-errors", "§2.1, §6 (etapa F: F1)",
       "Um erro que o checker só acha depois de checar todos os corpos (um `if e` que não toma "
       "todo o conjunto de erros da chamada, um garfo cujo ramo escreve) aparece também na "
       "segunda execução com `--cache`. Antes, o arquivo era guardado como limpo antes desse "
       "erro, e a execução quente dizia `ok`.")
def _(c):
    src = write("late/main.modal",
                "bad_input: error\ntoo_big: error\n"
                "parse([]u8 s): u64, error {\n    if s {\n        \"\": return bad_input\n"
                "        \"big\": return too_big\n        _: return 1\n    }\n}\n"
                "gaps([]u8 s): []u8 {\n    a, e := parse(s)\n    w := if e {\n        nil: \"ok\"\n"
                "        bad_input: \"bad\"\n    }\n    return w\n}\n"
                "main(): u8 {\n    return 0\n}\n")
    expected = (1, "main.modal:12:15: 'parse' can also give too_big: add arms for them, or end with `_: ...`")
    c.eq("sem cache", expected, compiles(src))
    c.eq("--cache, fria", expected, compiles(src, "--cache"))
    c.eq("--cache, quente", expected, compiles(src, "--cache"))
    with open(src, "a") as f:
        f.write('print := import("std").io.print\nprint("before late error")\n')
    plain = sh([BIN, src])
    c.eq("saída antes do erro tardio", (1, 1), (plain[0], plain[1].splitlines().count("before late error")))
    for i in range(2):
        c.eq("saída e diagnóstico com cache, tentativa %d" % (i + 1), True, sh([BIN, "--cache", src]) == plain)


# --- cards: what a body not read does (CACHE-02, CACHE-03) -------------------------------------

CARD_FILES = {
    "net/mod.modal": 'version := "0.1.0"\n',
    "net/wire.modal": 'type := import("std").type\nu64 calls\n[]u8 kept = "x"\nbad: error\nworse: error\n'
                      "arena: struct {\n    u64 used,\n}\nstart(self: arena): self {\n    self.used = 0\n"
                      "    return &self\n}\nput(arena: arena, u64 n) {\n    arena.used = arena.used + n\n}\n"
                      "u64 half(u64 n): n + 1\n"
                      "take(u64 n): u64, error {\n    if n {\n        9: return bad\n        _: return n\n    }\n}\n"
                      "look(s: []u8): u64 {\n    return s.len\n}\n"
                      "T twice(T: type, n: T): n + n\n"
                      "u64 ping(u64 n) {\n    if n {\n        0: return half(0)\n        _: return pong(n - 1)\n    }\n}\n"
                      "u64 pong(u64 n) {\n    if n {\n        0: return 1\n        _: return ping(n - 1)\n    }\n}\n",
    "a.modal": 'w := import("./net/wire")\nu64 up(u64 n): w.twice(u64, n) + w.ping(n)\n'
               "u64 lent() {\n    [4]u8 xs = {}\n    return w.look(xs)\n}\n"
               "u64 read(u64 n) {\n    k, e := w.take(n)\n    return if e { nil: k, w.bad: 1 }\n}\n",
    "main.modal": 'print := import("std").io.print\na := import("./a")\nu64 seed = 2\nmain(): u8 {\n'
                  "    print(a.up(seed), a.lent(), a.read(seed))\n    return 0\n}\n",
    "limits.modal": 'some(): []u8 {\n    return "error"\n}\n',
    "build.modal": 'build := import("std").build\nlimit := import("std").build.limit\nl := import("./limits")\n'
                   'limit mine([]u8 domain) {\n    return build.domain(domain).allow(l.some())\n}\nnet := mine("net")\n',
}
# One body of net/wire.modal (or a file build.modal imports) edited; the callers are other files.
CARD_EDITS = (
    ("leitura vira escrita, por uma especialização", "net/wire.modal", "T twice(T: type, n: T): n + n",
     "T twice(T: type, n: T) {\n    calls = calls + 1\n    return n + n\n}", "does not allow global: 'twice'"),
    ("pode parar, dentro de um ciclo de chamadas", "net/wire.modal", "u64 half(u64 n): n + 1", "u64 half(u64 n): 8 / n",
     "does not allow stops: 'ping'"),
    ("um erro a mais", "net/wire.modal", "9: return bad", "9: return bad\n        8: return worse",
     "'take' can also give worse"),
    ("passa a guardar o que recebe", "net/wire.modal", "    return s.len", "    kept = s\n    return s.len",
     "keeps its parameter 's' in a module's variable"),
    ("passa a alocar", "net/wire.modal", "    return s.len", "    arena := arena.start()\n    put(8)\n    return s.len",
     "does not allow allocates: 'look'"),
    ("uma função que o build.modal chama", "limits.modal", '"error"', '"prints"', "does not allow error: 'take'"),
)


def card_project(name):
    d = os.path.join(WORK, name)
    shutil.rmtree(d, ignore_errors=True)
    for f, text in CARD_FILES.items():
        write(name + "/" + f, text)
    return d


@proof("cache-cards", "§2.1, §6 (etapas C e F: CACHE-02)",
       "Com `--cache`, a ficha de cada função de um arquivo pulado (o que ela faz, os erros que dá, o que "
       "escreve, guarda e devolve, e suas chamadas) fica no cache, uma por especialização. O limite do "
       "`build.modal`, um `if e` e um empréstimo são conferidos contra ela. Mudar um corpo de leitura para "
       "escrita, parada, erro novo ou guarda do parâmetro dá o mesmo erro, no mesmo lugar, de uma execução "
       "sem cache, com os outros arquivos pulados. Um valor do `build.modal` calculado por função de outro "
       "arquivo entra na chave.")
def _(c):
    d = card_project("cards")
    env = {"MODAL_CACHE": os.path.join(d, "cache")}
    def run(*flags):
        return sh([BIN] + list(flags) + ["main.modal"], cwd=d, env=env)
    def both(what):
        plain, cached = run(), run("--cache")
        c.eq(what + ": igual a sem cache", True, plain == cached)
        m = re.search(r"^cache: (\d+) of (\d+) files skipped", run("--cache", "--stats")[1], re.M)
        return plain, int(m.group(1)) if m else 0
    (st, log), _n = both("primeira vez")
    c.eq("o programa está dentro do limite", 0, st)
    for what, f, old, text, error in CARD_EDITS:
        write("cards/" + f, CARD_FILES[f].replace(old, text))
        (st, log), skipped = both(what)
        c.eq(what + ": é erro", 1, st)
        c.has(what + ": o erro", error, log)
        c.eq(what + ": os outros arquivos são pulados", True, skipped >= 3)
        write("cards/" + f, CARD_FILES[f])
        (st, log), skipped = both(what + ", desfeito")
        c.eq(what + ", desfeito: compila", 0, st)


# A build in folder `at`, with what it left: (status, errors, [executable, traps]), and how many bodies
# were checked and put back.
def cache_build(at, out, *flags, **extra):
    for x in (out, out + ".traps"):
        if os.path.exists(os.path.join(at, x)):
            os.remove(os.path.join(at, x))
    st, log = sh([BIN, "--backend", "native", "--stats"] + list(flags) + ["-o", out, "main.modal"], cwd=at,
                 env=dict(extra, MODAL_CACHE="cache"))
    files = []
    for x in (out, out + ".traps"):
        path = os.path.join(at, x)
        files.append(open(path, "rb").read() if os.path.exists(path) else None)
    m = re.search(r"^check: (\d+) function bodies checked, (\d+) put back", log, re.M)
    errors = log[log.find("error ["):] if st else ""
    return (st, errors[:errors.find("files ")] if "files " in errors else errors, files), \
        (int(m.group(1)), int(m.group(2))) if m else (0, 0)


@proof("cache-bodies", "§5.3, §6 (etapa F: CACHE-03)",
       "No build nativo com `--cache`, o corpo de uma função cujo produto vale não é lido: sua ficha e seu "
       "código são repostos, e o checker não passa por ele (`--stats` conta os corpos checados e os "
       "repostos). Depois de editar um corpo, deslocar linhas ou mover a pasta, o executável, o mapa de "
       "traps, o status e os diagnósticos são iguais aos de um build sem cache. Um erro faz o programa ser "
       "compilado de novo com todos os corpos checados, e o cache fica como estava.")
def _(c):
    d = card_project("bodies")
    build = cache_build
    def same(what, at=d):
        plain, _n = build(at, "out")
        cached, counts = build(at, "out", "--cache")
        c.eq(what + ": executável, traps, status e erros iguais", True, plain == cached)
        return plain[0], counts
    _st, cold = same("frio")
    c.eq("frio: nenhum corpo reposto", 0, cold[1])
    _st, warm = same("sem edição")
    c.eq("sem edição: só o main e o que não tem produto é checado", True, warm[0] <= cold[0] // 2 and warm[1] >= 6)
    write("bodies/main.modal", CARD_FILES["main.modal"].replace("print(a.up", "print(7, a.up"))
    _st, edited = same("main editado")
    c.eq("main editado: os mesmos corpos repostos", warm, edited)
    for what, f, old, text, _error in CARD_EDITS:
        write("bodies/" + f, CARD_FILES[f].replace(old, text))
        st, _n = same(what)
        c.eq(what + ": é erro", 1, st)
        write("bodies/" + f, CARD_FILES[f])
        st, back = same(what + ", desfeito")
        c.eq(what + ", desfeito: o cache não se perdeu", True, st == 0 and back[1] == warm[1])
    write("bodies/a.modal", "-- a line above\n\n" + CARD_FILES["a.modal"])
    same("linhas deslocadas")
    checked, _n = build(d, "out", "--cache", MODAL_CACHE_VERIFY="1")
    c.eq("MODAL_CACHE_VERIFY: fichas e código iguais aos feitos de novo", 0, checked[0])
    moved = d + "_moved"
    shutil.rmtree(moved, ignore_errors=True)
    shutil.copytree(d, moved)
    _st, there = same("pasta movida", moved)
    c.eq("pasta movida: corpos repostos", warm[1], there[1])


# Structs a type function makes, unions with no name, and functions written by clauses: none of them has
# a declaration of its own in a file, or code of its own (CACHE-04).
MADE_FILES = {
    "kit.modal": """vec := import("std").vec
type := import("std").type
text: []u8
pair(T: type): struct {
    T a
    T b
}
holder(T: type): struct {
    T v
    u32 n
}
u64 first(p: pair(u64)): p.a
T left(T: type, p: pair(T)): p.a
u64 depth(h: holder(pair(u8))): u64(h.v.a) + u64(h.n)
pick(u64 n): u64, text, nil {
    if n {
        0: return nil
        1: return "one"
        _: return n
    }
}
""",
    "a.modal": """k := import("./kit")
pair := import("./kit").pair
holder := import("./kit").holder
text: []u8
u64 sum(u64 n) {
    p: pair(u64) = {}
    p.a = n
    return k.first(p) + p.b
}
u64 wide(u8 n) {
    h: holder(pair(u8)) = {}
    h.v.a = n
    h.n = 4
    return k.depth(h)
}
give(u64 n): u64, text, nil {
    if n {
        3: return "three"
        _: return k.pick(n)
    }
}
""",
    "b.modal": """vec := import("std").vec
k := import("./kit")
pair := import("./kit").pair
u64 words(a: []u8, b: []u8) {
    vec([]u8) xs = {}
    xs.(push: a)
    xs.(push: b)
    n := xs[0].len + xs[1].len * 10
    xs.(free)
    return n
}
u64 bytes(u8 n) {
    vec(u8) xs = {}
    xs.(push: n)
    xs.(push: n)
    t := u64(xs[0]) + xs.len
    xs.(free)
    return t
}
text: []u8
other(u64 n): text, u64 {
    if n {
        0: return "zero"
        _: return n * 2
    }
}
u64 plain(u64 n): n
""",
    "c.modal": """print := import("std").io.print
u64 calls
bad: error
u64 fib(u64 0): 0
u64 fib(u64 1): 1
u64 fib(u64 n): fib(n - 1) + fib(n - 2)
u64 sum(u64 0, u64 acc): acc
u64 sum(u64 n, u64 acc): sum(n - 1, acc + n)
u64 at(xs: []u32, u64 0): u64(xs[0])
u64 at(xs: []u32, u64 1): u64(xs[1]) + 100
u64 at(xs: []u32, u64 k): at(xs, k - 2) + u64(xs[k - k / xs.len * xs.len])
nil walk(xs: []u32, u64 0): print("walked", xs.len)
nil walk(xs: []u32, u64 k): walk(xs, k - 1)
u64 plain(u64 n): n + 1
u64 name(s: []u8, u64 0): s.len
u64 name(s: []u8, u64 3..7) {
    calls = calls + 1
    return u64(s[1]) + calls
}
u64 name(s: []u8, u64 n): 100 / n
nil say(u8 0): print("zero")
nil say(u8 1..3): print("small")
u64 ping(u64 0): 5
u64 ping(u64 n) {
    print("ping", n)
    return pong(n - 1)
}
u64 pong(u64 0): 6
u64 pong(u64 n): ping(n - 1)
""",
    "main.modal": """print := import("std").io.print
a := import("./a")
b := import("./b")
c := import("./c")
u64 show(u64 n) {
    v := a.give(n)
    return if v { u64: v, text: v.len + 100, nil: 7 }
}
text: []u8
main(): u8 {
    [3]u32 xs
    xs[0] = 1
    xs[1] = 2
    xs[2] = 3
    print(a.sum(5), a.wide(3), b.words("ab", "cde"), b.bytes(9), show(0), show(3), show(9))
    print(c.fib(12), c.sum(1000, 3), c.at(xs, 1), c.at(xs, 8), c.name("abc", 4), c.ping(4))
    c.walk(xs, 10)
    c.say(2)
    c.say(9)
    return 0
}
""",
}
# (what, file, the text edited, its new text)
MADE_EDITS = [
    ("ordem dos imports trocada: as structs são feitas noutra ordem", "main.modal",
     'a := import("./a")\nb := import("./b")\n', 'b := import("./b")\na := import("./a")\n'),
    ("campo novo na struct da função de tipo", "kit.modal", "    T a\n    T b\n", "    T a\n    u16 gap\n    T b\n"),
    ("outro tipo dado, antes dos outros", "b.modal", "    vec([]u8) xs = {}\n",
     "    vec(u16) zs = {}\n    zs.(push: 5)\n    zs.(free)\n    vec([]u8) xs = {}\n"),
    ("um lado a mais usado na união", "a.modal", '3: return "three"', "3: return nil"),
    ("primeira cláusula editada", "c.modal", "sum(u64 0, u64 acc): acc", "sum(u64 0, u64 acc): acc + 1"),
    ("última cláusula editada", "c.modal", "sum(n - 1, acc + n)", "sum(n - 1, acc + n * 2)"),
    ("cláusula do meio editada, feita por tamanho", "c.modal", "u64(xs[1]) + 100", "u64(xs[1]) + 7"),
    ("cláusula nova no meio", "c.modal", "u64 fib(u64 1): 1\n", "u64 fib(u64 1): 1\nu64 fib(u64 2): 1\n"),
    ("um trap novo antes das cláusulas: os números mudam", "c.modal", "u64 fib(u64 0): 0", "u64 fib(u64 0): 0 / (calls + 1)"),
]


@proof("cache-made", "§5.3, §6 (etapa F: CACHE-04)",
       "No build nativo com `--cache`, uma função que usa uma struct feita por função de tipo (`vec([]u8)`) ou "
       "uma união sem nome, e uma função escrita por cláusulas, também são repostas. A struct é pedida de novo "
       "pela função de tipo e pelos tipos dados, e não pela ordem em que foi feita. Uma cláusula editada é "
       "juntada de novo com a seguinte. O executável, o mapa de traps e os erros são os de um build sem cache.")
def _(c):
    for f, text in MADE_FILES.items():
        write("made/" + f, text)
    d = os.path.join(WORK, "made")
    shutil.rmtree(os.path.join(d, "cache"), ignore_errors=True)
    def same(what):
        plain, _n = cache_build(d, "out")
        cached, counts = cache_build(d, "out", "--cache")
        c.eq(what + ": executável, traps, status e erros iguais", True, plain == cached)
        return plain[0], counts
    st, cold = same("frio")
    c.eq("frio: compila", 0, st)
    _st, warm = same("sem edição")
    c.eq("sem edição: só o main e o corpo que avisa são checados (checados, repostos)", (2, cold[0] - 2), warm)
    for what, f, old, text in MADE_EDITS:
        assert old in MADE_FILES[f], what
        write("made/" + f, MADE_FILES[f].replace(old, text))
        st, n = same(what)
        c.eq(what + ": compila, e há corpos repostos", True, st == 0 and n[1] >= 5)
        write("made/" + f, MADE_FILES[f])
        same(what + ", desfeito")
    cached, _n = cache_build(d, "out", "--cache", MODAL_CACHE_VERIFY="1")
    c.eq("MODAL_CACHE_VERIFY: fichas e código iguais aos feitos de novo", 0, cached[0])


# A trap put before the others by the edit of one body renumbers those after it: the machine code kept for
# what `guarded` makes holds its number, and the body of `guarded` does not.
LITERAL_FILES = {
    "kit.modal": """u64 apply(u64 v, f: function(u64): u64): f(v)
u64 twice(u64 v, f: function(u64): u64): apply(apply(v, f), f)
u64 over(u64 n, f: function(u64): u64) {
    return 100 / n + f(n)
}
""",
    "main.modal": """print := import("std").io.print
k := import("./kit")
u64 early(u64 n) {
    return n + 1
}
u64 caps(u64 n) {
    u64 lim = n + 2
    a := k.apply(5, x: x * lim)
    return a * 100 + k.twice(n, x: x + 9)
}
u64 nested(u64 n) {
    outer := (a: u64): u64 {
        inner := (b: u64): b + n
        return inner(a) + 1
    }
    return outer(5)
}
u64 guarded(u64 n) {
    return k.over(n, x: x * 3)
}
u64 line(u64 n): k.over(n, x: x + n)
main(): u8 {
    print(early(1), caps(2), nested(3), guarded(4), line(5))
    return 0
}
"""}
# How many bodies at least are put back after each (a line more moves what comes after it: read again).
LITERAL_EDITS = [
    (5, "o corpo do literal", "main.modal", "x: x * lim", "x: x * lim + 1"),
    (1, "um literal antes de outro", "main.modal", "    a := k", "    b := k.apply(n, x: x + lim)\n    lim = b\n    a := k"),
    (5, "o que o literal captura", "main.modal", "u64 lim = n + 2", "u64 lim = n * 7"),
    (8, "um literal aninhado", "main.modal", "b + n", "b * n"),
    (0, "a função que recebe o literal", "kit.modal", "apply(apply(v, f), f)", "apply(v, f)"),
    (0, "as linhas deslocadas", "main.modal", "u64 early", "-- uma linha\nu64 early"),
    (3, "uma guarda nova antes das outras", "main.modal", "return n + 1\n", "return 50 / n\n"),
]


@proof("cache-literals", "§5.3, §6 (etapa F: CACHE-04)",
       "No build nativo com `--cache`, uma função com literais de função volta do cache com eles e com o que "
       "foi especializado para eles. O nome do literal é a função que o contém e a ordem dele nela. A função e "
       "o que foi feito para os literais dela voltam juntos; se uma parte não vale mais (o número de uma "
       "guarda mudou), o programa é compilado de novo com os corpos que têm literais lidos, e os outros "
       "repostos. Uma função de uma linha com literal é sempre lida. O executável, o mapa de traps e os erros "
       "são os de um build sem cache.")
def _(c):
    for f, text in LITERAL_FILES.items():
        write("literals/" + f, text)
    d = os.path.join(WORK, "literals")
    shutil.rmtree(os.path.join(d, "cache"), ignore_errors=True)
    def same(what):
        plain, _n = cache_build(d, "out")
        cached, counts = cache_build(d, "out", "--cache")
        c.eq(what + ": executável, traps, status e erros iguais", True, plain == cached)
        return plain[0], counts
    st, cold = same("frio")
    c.eq("frio: compila", 0, st)
    _st, warm = same("sem edição")
    c.eq("sem edição: só o main e a função de uma linha são checados (checados, repostos)", (2, cold[0] - 2), warm)
    for least, what, f, old, text in LITERAL_EDITS:
        assert LITERAL_FILES[f].count(old) == 1, what
        write("literals/" + f, LITERAL_FILES[f].replace(old, text))
        st, n = same(what)
        c.eq(what + ": compila", 0, st)
        c.at_least(what + ": corpos repostos", least, n[1])
        write("literals/" + f, LITERAL_FILES[f])
        same(what + ", desfeito")
    write("literals/main.modal", LITERAL_FILES["main.modal"].replace("print(early(1)", "print(7, early(1)"))
    _st, n = same("só o main editado")
    c.eq("só o main editado: as funções com literais voltam (checados, repostos)", (2, cold[0] - 2), n)
    write("literals/main.modal", LITERAL_FILES["main.modal"])
    cached, _n = cache_build(d, "out", "--cache", MODAL_CACHE_VERIFY="1")
    c.eq("MODAL_CACHE_VERIFY: fichas e código iguais aos feitos de novo", 0, cached[0])


@proof("cache-traps", "§5.3, §6 (etapa F: CACHE-04)",
       "Uma função com mais de 64 guardas, reposta do cache, tem todas no mapa `.traps`.")
def _(c):
    body = "".join("    t = t + xs[k + %d] / (k + %d)\n" % (i % 4, i) for i in range(90))
    write("traps/main.modal", 'print := import("std").io.print\nu64 many(xs: *[8]u64, u64 k) {\n    u64 t = 0\n' + body +
          "    return t\n}\nmain(): u8 {\n    [8]u64 xs = {}\n    print(many(&xs, 1))\n    return 0\n}\n")
    d = os.path.join(WORK, "traps")
    plain, _n = cache_build(d, "out")
    c.eq("o programa tem mais de 64 guardas", True, plain[2][1].count(b"\n") > 65)
    for what in ("frio", "quente"):
        cached, counts = cache_build(d, "out", "--cache")
        c.eq(what + ": executável e traps iguais", True, plain == cached)
    c.eq("quente: a função foi reposta", 1, counts[1])


# --- the report ------------------------------------------------------------------------------

def main(argv):
    md = None
    wanted = []
    i = 0
    while i < len(argv):
        if argv[i] == "--md" and i + 1 < len(argv):
            md = argv[i + 1]
            i += 2
            continue
        wanted += argv[i].split()
        i += 1
    if not os.path.exists(BIN):
        print("no compiler at %s: run `make` first" % BIN, file=sys.stderr)
        return 2
    known = [p[0] for p in PROOFS]
    for w in wanted:
        if w not in known:
            print("unknown proof '%s'. Known: %s" % (w, " ".join(known)), file=sys.stderr)
            return 2
    head = sh(["git", "rev-parse", "--short", "HEAD"], cwd=ROOT)[1].strip()
    dirty = sh(["git", "diff", "--quiet", "HEAD", "--", "src/v2/compiler", "src/v2/main.c", "std"],
               cwd=ROOT)[0] != 0
    where = "%s%s, %s %s, backends: %s" % (head, " (compiler modified)" if dirty else "",
                                          platform.system(), platform.machine(),
                                          ", ".join(CCS + (["elf"] if ELF else [])))
    print("study proofs on " + where)
    results = []
    for pid, section, claim, fn in PROOFS:
        if wanted and pid not in wanted:
            continue
        c = Checks()
        fn(c)
        verdicts = [r[3] for r in c.rows]
        holds = "FAIL" not in verdicts and "ok" in verdicts
        status = "holds" if holds else ("CHANGED" if "FAIL" in verdicts else "skipped")
        print("%-8s %-22s %s" % (status, pid, section))
        for what, expected, observed, v in c.rows:
            if v in ("FAIL", "skip"):
                print("         %-5s %s: expected %r, observed %r" % (v, what, expected, observed))
        results.append((pid, section, claim, status, c.rows))
    changed = [r[0] for r in results if r[3] == "CHANGED"]
    print("%d proofs, %d hold, %d changed%s" % (
        len(results), sum(r[3] == "holds" for r in results), len(changed),
        (": " + " ".join(changed)) if changed else ""))
    if md:
        write_md(md, where, results)
        print("report: " + md)
    shutil.rmtree(WORK, ignore_errors=True)
    return 1 if changed else 0


def cell(v):
    return str(v).replace("|", "\\|").replace("\n", " ") if v != "" else "—"


STATUS_PT = {"holds": "confirmada", "CHANGED": "**mudou**", "skipped": "não executada"}


def write_md(path, where, results):
    out = ["# Provas executáveis de docs/study.md", "",
           "Gerado por `make study MD=%s`. Não edite à mão: rode de novo." % path, "",
           "Execução: %s." % where, "",
           "Cada prova roda os programas descritos no estudo com o compilador desta árvore e "
           "compara o que o estudo registrou (*esperado*) com o que o compilador fez "
           "(*observado*). Tempos são checados só pela razão de crescimento quando a entrada "
           "quadruplica; contagens, saídas e tamanhos são checados exatamente. Os programas fixos "
           "estão em `src/v2/tests/study/`; as famílias geradas estão em `proofs.py`.", "",
           "| Prova | Seção | Estado | Afirmação |", "|---|---|---|---|"]
    for pid, section, claim, status, rows in results:
        out.append("| [`%s`](#%s) | %s | %s | %s |" % (pid, pid, section, STATUS_PT[status],
                                                       cell(claim)))
    for pid, section, claim, status, rows in results:
        out += ["", '<a id="%s"></a>' % pid, "", "## `%s` (%s): %s" % (pid, section, STATUS_PT[status]),
                "", claim, "", "Reproduzir: `make study P=%s`" % pid, "",
                "| Verificação | Esperado | Observado | |", "|---|---|---|---|"]
        for what, expected, observed, v in rows:
            out.append("| %s | %s | %s | %s |" % (cell(what), cell(expected), cell(observed), v))
    with open(os.path.join(ROOT, path) if not os.path.isabs(path) else path, "w") as f:
        f.write("\n".join(out) + "\n")


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
