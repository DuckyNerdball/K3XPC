# fn.py ADDR ..: the recompiled function at (or around) ADDR, shortened for reading. fn.py -c ADDR ..: who calls it directly.
import re,sys,glob,bisect
FILES=sorted(glob.glob('generated/ppu/ppu_[0-9]*.cpp')); R=re.compile(r'^PPU_FUNC\(\w+?_(\w{8})\)',re.M)
T={}; I=[]
for f in FILES:
    t=open(f,encoding='latin1').read(); T[f]=t
    for m in R.finditer(t): I.append((int(m.group(1),16),f,m.start()))
I.sort()
def fn(a):
    i=bisect.bisect_right([x[0] for x in I],a)-1; s,f,o=I[i]; t=T[f]; e=t.find('\nPPU_FUNC(',o+1); return s,t[o:e if e>0 else len(t)]
def short(b):
    b=re.sub(r'\{ (?:ctx\.\S+ = L\.[^;]*; )*(?:ctx\.lr = 0x(\w+); )?(sub_\w+\(ctx, base\)|KZ_CALL_INDIRECT\([^;]*\));.*',r'CALL \2  // \1',b)
    b=re.sub(r'L\.(r|f|v)\[(\d+)\](\.d|\.u|\.i)?',r'\1\2',b); b=re.sub(r'\(u64\)|\(s64\)|\(u32\)|\(s32\)','',b); b=b.replace('base + ','').replace(' | 0x0ull','').replace('addc(L, ','add('); return '\n'.join(l[:150] for l in b.split('\n') if l.strip())
if __name__=='__main__':
    if sys.argv[1]=='-c':
        for a in sys.argv[2:]:
            n='sub_%08X(ctx, base)'%int(a,16); r=set()
            for f,t in T.items():
                i=t.find(n)
                while i>=0:
                    j=t.rfind('\nPPU_FUNC(',0,i); g=R.match(t,j+1); r.add(g.group(1)); i=t.find(n,i+1)
            print(a,'called by',sorted(r))
    else:
        for a in sys.argv[1:]: s,b=fn(int(a,16)); print('=== %X'%s); print(short(b))
