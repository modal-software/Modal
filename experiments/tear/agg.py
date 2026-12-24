import re,sys,collections
d=collections.defaultdict(dict)
for l in open(sys.argv[1],errors='replace'):
    m=re.match(r'(\S+) tear (\w) (.*)',l)
    if m:
        t=m[3].split(); d[m[1]][m[2]]={t[i]:float(t[i+1]) for i in range(0,len(t)-1,2)}
d={k:v for k,v in d.items() if len(v)==5}
print(len(d),'programs')
for L in 'ABPOJ': print(L,{k:round(sum(v[L][k] for v in d.values()),1) for k in d[next(iter(d))][L]})
def cmp(x,y,k): 
    w=[(v[x][k]-v[y][k],f) for f,v in d.items()]; return sum(a>0 for a,_ in w),sum(a<0 for a,_ in w),sorted(w,reverse=True)[:8]
for x,y in('AB','BP','PJ','OJ'):
  for k in('funcs','insts'): print(x,'->',y,k,*cmp(x,y,k))
r=sorted((v['A']['insts']-v['J']['insts'])/v['A']['insts'] for v in d.values()); n=len(r)
print('A->J insts saving: median %.3f p75 %.3f p90 %.3f max %.3f; >=1%% in %d/%d'%(r[n//2],r[3*n//4],r[9*n//10],r[-1],sum(x>=.01 for x in r),n))
r=sorted((v['P']['insts']-v['J']['insts'])/v['P']['insts'] for v in d.values())
print('P->J: median %.3f max %.3f; >=1%% in %d'%(r[n//2],r[-1],sum(x>=.01 for x in r)))
print('evals per function J', sum(v['J']['evals'] for v in d.values())/sum(v['J']['funcs'] for v in d.values()))
