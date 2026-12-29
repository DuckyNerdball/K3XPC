# k3passcmp.py A B [ROWS]: two files of tools/bench/k3passes.sh side by side, ms per frame and times begun per frame
import re,sys
R='build/runs/k3'
def rd(f):
    d={}
    for l in open(R+'passes_'+f+'.txt').read().split('\n')[1:]:
        m=re.match(r'\s*([\d.]+) ms\s+x([\d.]+)\s+(.*)',l)
        if m:
            k=re.sub(r', line \d+','',m.group(3)); k=re.sub(r'^\s*[\d.]+ draws\s+','',k); o=d.get(k,(0,0)); d[k]=(o[0]+float(m.group(1)),o[1]+float(m.group(2)))
    return d
a=rd(sys.argv[1]); b=rd(sys.argv[2]); n=int(sys.argv[3]) if len(sys.argv)>3 else 24
ks=sorted(set(a)|set(b),key=lambda k:-max(a.get(k,(0,0))[0],b.get(k,(0,0))[0]))
for k in ks[:n]: print('%7.3f x%-6.2f -> %7.3f x%-6.2f  %s'%(a.get(k,(0,0))+b.get(k,(0,0))+(k[:80],)))
print('sum %.3f -> %.3f ms per frame'%(sum(v[0] for v in a.values()),sum(v[0] for v in b.values())))
