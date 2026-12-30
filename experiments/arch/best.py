# best.py N NAME=CMD ...: interleaved runs, least user+sys CPU ms of each and the median
import sys,os,shlex,statistics,resource,time
n=int(sys.argv[1]); jobs=[a.split('=',1) for a in sys.argv[2:]]
t={k:[] for k,_ in jobs}; st={}
for _ in range(n):
    for k,c in jobs:
        a=shlex.split(c); env=dict(os.environ)
        while '=' in a[0]: kv=a.pop(0).split('=',1); env[kv[0]]=kv[1]
        pid=os.fork()
        if not pid:
            f=os.open('/dev/null',os.O_WRONLY); os.dup2(f,1); os.dup2(f,2); os.execvpe(a[0],a,env)
        w0=time.perf_counter(); _,s,ru=os.wait4(pid,0); w=time.perf_counter()-w0
        t[k].append(((ru.ru_utime+ru.ru_stime)*1e3,w*1e3)); st[k]=s
for k,_ in jobs:
    c=[x[0] for x in t[k]]; w=[x[1] for x in t[k]]
    print(f"{k:12} cpu {min(c):8.1f} (med {statistics.median(c):8.1f})  wall {min(w):8.2f} (med {statistics.median(w):8.2f})  status {st[k]}")
