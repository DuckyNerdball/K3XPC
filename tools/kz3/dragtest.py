# dragtest.py RUN: on PC SETTINGS > MOUSE AND KEYBOARD, just opened: drags the first slider from 200 to 740 in steps and back to 420, meanwhile notes the times at which the menu was updated (its view's clock, +10),
# and compares the value in controls.txt with the place where the button was let go
import sys,os,struct,time,threading; H=os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0,os.path.join(H,'..','debug'))
from peek import Proc
P=Proc(); u=lambda a: struct.unpack('>I',P.rd(a,4))[0]; R=sys.argv[1]
def views():
    p=struct.pack('>I',0xF25A90); out=[]
    for a in range(0x20000000,0x2C000000,0x100000):
        try: d=P.rd(a,0x100000)
        except Exception: continue
        i=d.find(p)
        while i>=0:
            m=a+i; i=d.find(p,i+1)
            if m%4==0:
                c=u(m+4)
                if 0x10000000<c<0x40000000 and u(c+0x60)==m: out.append(u(c+0x70))
    return out
v=views()[0]; gaps=[]; stop=False
def watch():
    last=P.rd(v+0x10,8); t=time.perf_counter()
    while not stop:
        x=P.rd(v+0x10,8)
        if x!=last: n=time.perf_counter(); gaps.append((n-t)*1000); t=n; last=x
        time.sleep(.0005)
w=lambda s: open(R+'/kbm.txt','w').write(s)
def value(): return float(open(R+'/userdata/controls.txt').readline().split()[1])
threading.Thread(target=watch,daemon=True).start(); time.sleep(.5); calm=sorted(gaps); gaps.clear()
for x in list(range(200,741,45))+[600,500,420]: w('cursor/%d/229 mouse1'%x); time.sleep(.08)
w('cursor/420/229'); time.sleep(.4); stop=True; w(''); g=sorted(gaps); want=.1+(420-169)/641*40.9
print('menu updates apart, calm: median %.0f ms, longest %.0f; dragging: median %.0f, longest %.0f, over 100 ms: %d of %d'%(calm[len(calm)//2],calm[-1],g[len(g)//2],g[-1],sum(x>100 for x in g),len(g)))
print('let go at %.1f, the setting is %.1f'%(want,value()))
