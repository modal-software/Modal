# touched.py: over the last 400 commits that changed .modal files, how many pieces (a piece begins at a line that opens a body) lie between the two ends of a change, and how many are really new
import os,subprocess,re
os.chdir(subprocess.run(["git","rev-parse","--show-toplevel"],capture_output=True,text=True).stdout.strip())
def g(*a): return subprocess.run(['git',*a],capture_output=True).stdout
head=re.compile(rb'^[A-Za-z_][^\n]*\{',re.M)
rows=[]
for c in g('log','--format=%h','-400','--','*.modal').split():
    c=c.decode()
    for l in g('diff-tree','--no-commit-id','-r','--diff-filter=M','--name-only',c,'--','*.modal').split(b'\n'):
        if not l: continue
        p=l.decode(); a=g('show',f'{c}~:{p}'); b=g('show',f'{c}:{p}')
        if a==b or not b: continue
        i=0; m=min(len(a),len(b))
        while i<m and a[i]==b[i]: i+=1
        j=0
        while j<m-i and a[-1-j]==b[-1-j]: j+=1
        cut=[0]+[x.start() for x in head.finditer(b) if x.start()]+[len(b)]
        parts=list(zip(cut,cut[1:]))
        ca=[0]+[x.start() for x in head.finditer(a) if x.start()]+[len(a)]
        old={a[x:y] for x,y in zip(ca,ca[1:])}
        if len(parts)<4: continue
        span=sum(1 for x,y in parts if x<len(b)-j and y>i) or 1
        real=sum(1 for x,y in parts if b[x:y] not in old) or 1
        rows.append((len(parts),span,real))
n=len(rows); print(n,'changed files;',sum(r[0] for r in rows),'pieces; between the two ends',sum(r[1] for r in rows),'; really changed',sum(r[2] for r in rows))
