# open.py MODAL3 FILE.modal [EDITS]: how long an answer of `--open --run` takes: one number of FILE is
# changed EDITS times (60), in a copy of it. The whole answer is until the status of the program is
# known; "until it may run" is what the compiler itself says. The status is printed: look at it, a
# program that dies is fast. (from the root, after `make v3`)
import os, pathlib, re, subprocess, sys, tempfile, time

v3, path, n = os.path.abspath(sys.argv[1]), sys.argv[2], int(sys.argv[3]) if len(sys.argv) > 3 else 60
src = open(path).read()
with tempfile.TemporaryDirectory() as d:
    p = pathlib.Path(d, 'edited.modal')
    p.write_text(src)
    env = dict(os.environ, MODAL_STD=os.environ.get('MODAL_STD', os.getcwd() + '/std'), MODAL_JOBS='4')
    q = subprocess.Popen([v3, '--open', '--run', str(p)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, env=env)

    def answer():
        while b'\x01== ' not in (line := q.stdout.readline()):
            assert line, 'it ended'
        return line

    answer()
    places = list(re.finditer(r'\+ (\d+)', src))
    at = places[len(places) // 2]
    whole, ready = [], []
    for i in range(n):
        p.write_text(src[:at.start(1)] + str(10 + i % 80) + src[at.end(1):])
        t = time.perf_counter()
        q.stdin.write(b'\n')
        q.stdin.flush()
        line = answer()
        whole.append((time.perf_counter() - t) * 1e3)
        ready.append(int(re.search(rb'us=(\d+)', line)[1]) / 1e3)
    q.stdin.close()
    q.wait()
print(line.decode().strip('\x01\n'))
for name, x in ('whole answer', whole), ('until it may run', ready):
    print('%-17s median %.2f ms, least %.2f' % (name, sorted(x)[n // 2], min(x)))
