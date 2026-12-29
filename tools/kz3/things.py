# things.py CLASS [N]: objects of the running game whose class name matches that have a place (+D0..+D8), nearest to the player first (KZ_PEEK_PID); without a class: which tables are near
import sys,os,struct,math,collections; H=os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0,os.path.join(H,'..','debug'))
from peek import Proc
import numpy as np
import json,re; C={int(k,16):n for k,n in json.load(open('build/classes.json')).items()} # table -> class
P=Proc(); want=[t for t,n in C.items() if re.search(sys.argv[1],n)] if len(sys.argv)>1 and sys.argv[1]!='-' else None; N=int(sys.argv[2]) if len(sys.argv)>2 else 20
B=[]
for a in range(0x20000000,0x2C000000,0x100000):
    try: B.append((a,np.frombuffer(P.rd(a,0x100000),'>u4')))
    except Exception: pass
u=lambda a: struct.unpack('>I',P.rd(a,4))[0]; F=lambda a,n: struct.unpack('>%df'%n,P.rd(a,4*n))
who=0
for a,v in B:
    for i in np.nonzero(v==0xF584E8)[0]:
        w=int(v[i+8]) if i+8<len(v) else 0
        if 0x10000<w<0xE0000000 and not who: who=w
me=F(who+0xD0,3); out=[]
for a,v in B:
    for i in np.nonzero((v>=0xF00000)&(v<0xFC0000)&(v%4==0))[0]:
        if i+0x37>=len(v) or (want and int(v[i]) not in want): continue
        p=np.array(v[i+0x34:i+0x37],dtype='>u4').tobytes(); q=struct.unpack('>3f',p); d=math.dist(q,me) if all(abs(x)<5000 for x in q) else 1e9
        if d<(200 if want else 60) and 0x20000000<=int(v[i+0x39])<0x50000000: out.append((d,int(v[i]),a+int(i)*4,q,int(v[i+0x39])))
print('player %X at %.2f %.2f %.2f'%(who,*me)); seen=set()
def name(r):
    for o in range(0,0x40,4):
        try:
            s=u(r+o)
            if 0x20000000<=s<0x50000000:
                t=P.rd(s,60).split(b'\0')[0]
                if len(t)>5 and all(32<=c<127 for c in t): return t.decode()
        except Exception: pass
    return '?'
for d,t,a,q,r in sorted(out)[:N]: print('%6.2f m  %s (%X) at %X  middle %.2f %.2f %.2f'%(d,C.get(t,'?'),t,a,*q))
