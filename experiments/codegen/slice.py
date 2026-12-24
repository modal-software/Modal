# the least time of each n over the runs, against the better of the two fixed orders: slice.py NAME...
import collections,sys
def load(f):
    d=collections.defaultdict(lambda:9e9); tr=collections.defaultdict(lambda:9e9); vs=collections.defaultdict(str); ck={}
    for l in open(f):
        r,n,v,dt,s,t=map(int,l.split())
        if dt/1e6<d[n]: d[n]=dt/1e6; tr[n]=t/1e6
        vs[n]+='ab'[v]; ck[n]=s
    return d,tr,vs,ck
for h in sys.argv[1:]:
    D={k:load(f'{h}_{k}.runs') for k in ('ijk','ikj','s2x1','s2x2','s1x2')}
    ns=sorted(D['ijk'][0]); assert all(D[k][3]==D['ijk'][3] for k in D),'checksum'
    print(h,'   n    ijk    ikj | 2x1 2x2 1x2')
    for n in ns: print('%8d %6.0f %6.0f | '%(n,D['ijk'][0][n],D['ikj'][0][n])+'  '.join('%6.0f%s'%(D[k][0][n],D[k][2][n]) for k in ('s2x1','s2x2','s1x2')))
    T=lambda k:sum(D[k][0].values()); o=sum(min(D['ijk'][0][n],D['ikj'][0][n]) for n in ns); b=min(T('ijk'),T('ikj'))
    print('total ijk %.0f ikj %.0f best per n %.0f'%(T('ijk'),T('ikj'),o))
    for k in ('s2x1','s2x2','s1x2'): print('  %s %.0f: %+.1f%% over the best per n, %+.1f%% over the best fixed; trials %.1f%%'%(k,T(k),100*(T(k)/o-1),100*(T(k)/b-1),100*sum(D[k][1].values())/T(k)))
