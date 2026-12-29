# camyaw.py WORDS HOLD: holds keyboard and mouse words in the running test (K3RUN) and prints how the camera of the player turned: before, with them, and meanwhile without them
import sys,os,struct,math,time; H=os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0,os.path.join(H,'..','debug'))
from peek import Proc
P=Proc(); u=lambda a: struct.unpack('>I',P.rd(a,4))[0]; f=lambda a: struct.unpack('>f',P.rd(a,4))[0]
def find(vs,lo=0x20000000,hi=0x2C000000):
    out=[]; ps=[struct.pack('>I',v) for v in vs]
    for a in range(lo,hi,0x100000):
        try: b=P.rd(a,0x100000)
        except Exception: continue
        for p in ps:
            i=b.find(p)
            while i>=0:
                if i%4==0: out.append(a+i)
                i=b.find(p,i+1)
    return out
cams=[c for c in find([0xF46BF8,0xF487A8]) if 0x10000<u(c+0x12C)<0xE0000000]
def ang(c): x,y,z=f(c+0x70),f(c+0x74),f(c+0x78); return math.degrees(math.atan2(x,y)),math.degrees(math.asin(max(-1,min(1,z))))
def d(a,b): return (b-a+180)%360-180
R=os.environ.get('K3RUN','build/runs/opt'); w=sys.argv[1]; h=float(sys.argv[2])
a=[ang(c) for c in cams]; time.sleep(h); b=[ang(c) for c in cams]; open(R+'/kbm.txt','w').write(w); time.sleep(h); open(R+'/kbm.txt','w').write(''); time.sleep(.15); e=[ang(c) for c in cams]
for i,c in enumerate(cams): print('%X (%X) alone %.2f %.2f, with "%s" %.2f %.2f'%(c,u(c),d(a[i][0],b[i][0]),b[i][1]-a[i][1],w,d(b[i][0],e[i][0]),e[i][1]-b[i][1]))
