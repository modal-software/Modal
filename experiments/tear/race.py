import subprocess, math
names="soma_u32 produto_escalar matrizes crivo hash busca_binaria insercao collatz histograma ramo".split()
S={"Os":"-Os","O2":"-O2","O2 sem vetor":"-O2 -fno-tree-vectorize","O3":"-O3","O3 desenrola":"-O3 -funroll-loops","O3 nativo":"-O3 -march=native","O2 sem ramo":"-O2 -fno-if-conversion -fno-if-conversion2","O3 troca laços":"-O3 -floop-interchange -floop-nest-optimize" }
T={};Z={};chk={}
for k,n in enumerate(names):
    for s,f in S.items():
        r=subprocess.run(["gcc","-std=gnu17",f"-DKER={k}",*f.split(),"race.c","-o","race_bin"],capture_output=True,text=True)
        if r.returncode: print("skip",s,r.stderr.splitlines()[:1]); continue
        out=[subprocess.run(["taskset","-c","1","./race_bin"],capture_output=True,text=True).stdout.split() for _ in range(3)]
        T[n,s]=min(float(o[0]) for o in out); chk.setdefault(n,set()).add(out[0][1])
        nm=subprocess.run("nm -S race_bin | awk '$4==\"kernel\"{print $2}'",shell=True,capture_output=True,text=True).stdout.strip(); Z[n,s]=int(nm,16)
ss=[s for s in S if all((n,s) in T for n in names)]
print("%-16s"%"kernel",*("%14s"%s for s in ss))
for n in names: print("%-16s"%n,*("%8.2f/%4dB"%(T[n,s],Z[n,s]) for s in ss),"  best",min(ss,key=lambda s:T[n,s]),"same" if len(chk[n])==1 else "DIFFERENT RESULTS")
g=lambda f:math.exp(sum(math.log(f(n)) for n in names)/len(names))
best=g(lambda n:min(T[n,s] for s in ss))
for s in ss: print("%-16s geomean %.3f  vs best-per-kernel %+.1f%%  bytes %d"%(s,g(lambda n:T[n,s]),(g(lambda n:T[n,s])/best-1)*100,sum(Z[n,s] for n in names)))
base=[s for s in ss if "nativo" not in s]; bb=g(lambda n:min(T[n,s] for s in base)); fx=min(base,key=lambda s:g(lambda n:T[n,s]))
print("portable strategies only: best fixed",fx,"%+.1f%% over best-per-kernel"%((g(lambda n:T[n,fx])/bb-1)*100))
def pick(n):
    m=min(T[n,s] for s in base); return min((Z[n,s],s) for s in base if T[n,s]<=m*1.03)
print("race, smallest within 3%% of fastest: time %+.1f%% vs -O2, bytes %d vs -O2 %d, -O3 %d"%((g(lambda n:T[n,pick(n)[1]])/g(lambda n:T[n,"O2"])-1)*100,sum(pick(n)[0] for n in names),sum(Z[n,"O2"] for n in names),sum(Z[n,"O3"] for n in names)))
