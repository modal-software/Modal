# gen_modules.py: a random tree of .modal files with imports (crossed, cyclic, missing, internal
# folders, mod.modal configuration) in <root>; prints the file to compile.
#   for s in $(seq 1 500); do python3 src/v3/tests/gen_modules.py $s /tmp/t$s; done > /tmp/list
#   ALL=1 src/v3/tests/resolve_diff.sh $(cat /tmp/list)
import random, os, sys, shutil
seed=int(sys.argv[1]); root=sys.argv[2]
random.seed(seed)
shutil.rmtree(root, ignore_errors=True)
dirs=['']
for i in range(random.randint(1,4)):
    d=random.choice(dirs); n=random.choice(['a','b','c','inner','lib'])
    p=(d+'/' if d else '')+n
    if p not in dirs: dirs.append(p)
files=[]
for d in dirs:
    for i in range(random.randint(1,3)):
        n=random.choice(['x','y','z','util','geo'])
        f=(d+'/' if d else '')+n+'.modal'
        if f not in files: files.append(f)
    if random.random()<0.5: files.append((d+'/' if d else '')+'mod.modal')
clean = seed % 2 == 0
stems=sorted(set(os.path.basename(f)[:-6] for f in files if not f.endswith('mod.modal'))|set(os.path.basename(d) for d in dirs if d))
names=['p','q','r','geo','util','x','y','z','a','b','c','inner','lib','missing','std','target']
if clean: names=stems or ['x']
def imp():
    k=random.random()
    pick=random.choice
    if clean:
        k=min(k,0.6)
        if k>=0.5: k=0.1
    if k<0.25: return 'import("./%s")'%pick(names)
    if k<0.4: return 'import(%s)'%pick(names)
    if k<0.5: return 'import("../%s")'%pick(names)
    if k<0.6: return 'import("./%s.modal")'%pick(names)
    if k<0.7: return 'import("%s/%s")'%(pick(['a','b','c','inner','lib','..']),pick(names))
    if k<0.8: return 'import("std")'+pick(['','.type','.assert','.io','.io.file','.sys','.vec','.*','.(type, assert)','.nothing'])
    if k<0.85: return 'import("target").ptr_size'
    if k<0.9: return 'import("")'
    return 'import("./%s")'%pick(names)+pick(['','.p','.q','.p.x','.*','.(p, q as r)','.secret'])
def decl(i):
    k=random.random(); pick=random.choice
    if k<0.2: return 'b%d := %s'%(i,imp())
    if k<0.3: return 'b%d := b%d.%s'%(i,random.randint(0,i),pick(['p','q','x','y']))
    if k<0.4: return 'p%d: struct {\n    u8 x,\n    y: u8,\n}'%i
    if k<0.5: return 'q%d(): u8 {\n    return b0.p\n}'%i
    if k<0.58: return 'p: struct {\n    u8 x,\n}'
    if k<0.65: return 'q := 5'
    if k<0.7: return 'text: []u8'
    if k<0.75: return 'u8 f(u8 1): 1\nu8 f(u8 n): 2'
    if k<0.8: return imp()
    if k<0.85: return 'w%d := b%d.p.x'%(i,random.randint(0,i))
    if k<0.9: return 'val (p, q) = %s'%imp()
    return 'show(self: p): u8 {\n    return 1\n}'
for f in files:
    path=os.path.join(root,f)
    os.makedirs(os.path.dirname(path),exist_ok=True)
    if f.endswith('mod.modal'):
        lines=[]
        for i in range(random.randint(0,4)):
            k=random.random()
            if k<0.3: lines.append('version := "1.0"')
            elif k<0.4: lines.append('implicit_self := %s'%random.choice(['true','false','1','"x"']))
            elif k<0.5: lines.append('stack := 4096')
            elif k<0.6: lines.append('bogus := 1')
            elif k<0.7: lines.append('f%d(): u8 {\n    return 1\n}'%i)
            else: lines.append('m%d := import("./%s")'%(i,random.choice(['x','y','z','util','geo','a','b'])))
        src='\n'.join(lines)+'\n'
    else:
        src='\n'.join(decl(i) for i in range(random.randint(1,6)))+'\n'
    open(path,'w').write(src)
if random.random()<0.2:
    open(os.path.join(root,'build.modal'),'w').write(random.choice(['stack := 4096\n','bogus := 1\n','x := import("./nothing")\n']))
print(os.path.join(root, files[0]))
