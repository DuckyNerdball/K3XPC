# mainmenu.py: exit 0 when the running game shows a page with five or more list entries (the main menu), 1 otherwise
import sys,os,struct; sys.path.insert(0,os.path.join(os.path.dirname(os.path.abspath(__file__)),'..','debug'))
from peek import Proc
P=Proc(); u=lambda a: struct.unpack('>I',P.rd(a,4))[0]
def find(v,lo=0x20000000,hi=0x2C000000):
    p=struct.pack('>I',v); out=[]
    for a in range(lo,hi,0x100000):
        try: b=P.rd(a,0x100000)
        except Exception: continue
        i=b.find(p)
        while i>=0:
            if i%4==0: out.append(a+i)
            i=b.find(p,i+1)
    return out
ok=False
try:
    for m in find(0xF25A90):
        ctx=u(m+4)
        if not 0x10000000<ctx<0x40000000 or u(ctx+0x60)!=m: continue
        v=u(u(ctx+0x70)+8); n=u(v+0x34); L=u(v+0x38); k=sum(u(u(L+4*i))==0xF26AC0 for i in range(min(n,500))); ok|=k>=5
except Exception: pass
sys.exit(0 if ok else 1)
