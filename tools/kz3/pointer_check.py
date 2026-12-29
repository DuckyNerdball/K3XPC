# pointer_check.py RUN SECONDS: plays a little and pauses, again and again, in the running test (KZ_KBM_LIVE). At each pause it notes whether the page's layouts are kept right behind its view (where code that reads past
# the view finds them by luck) or elsewhere, points at OPTIONS and looks whether the engine's focus went there, then clicks RESUME and looks whether the game goes on.
import sys,os,struct,time,random; H=os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0,os.path.join(H,'..','debug'))
from peek import Proc
P=Proc(); u=lambda a: struct.unpack('>I',P.rd(a,4))[0]; R=sys.argv[1]; end=time.time()+float(sys.argv[2])
def words(w,hold,after): open(R+'/kbm.txt','w').write(w); time.sleep(hold); open(R+'/kbm.txt','w').write(''); time.sleep(after)
def playing(): G=0x15FCF80; a=u(G+0x774); top=a if a and not u(G+0x850) else u(G+0x770); return top==u(0x141C030)
def page():
    p=struct.pack('>I',0xF25A90)
    for a in range(0x20000000,0x2C000000,0x100000):
        try: d=P.rd(a,0x100000)
        except Exception: continue
        i=d.find(p)
        while i>=0:
            m=a+i; i=d.find(p,i+1)
            if m%4==0:
                c=u(m+4)
                if 0x10000000<c<0x40000000 and u(c+0x60)==m: return m,u(c+0x70)
    return None
random.seed(3); n=dict(lucky=[0,0,0],elsewhere=[0,0,0]); lost=0
while time.time()<end:
    for i in range(random.randint(1,4)): words(random.choice(['mouse2','mouse1','w','s','q','look/500/0','look/-500/0','c','r','2','1']),.12,random.uniform(.05,.35))
    words('escape',.08,.95)
    if playing(): lost+=1; continue
    g=page()
    if not g: lost+=1; continue
    m,v=g; k='lucky' if u(v+8)==v+0x1B0 else 'elsewhere'; n[k][0]+=1; foc=lambda: u(u(m+0xC))
    first=foc(); x=random.randint(200,560); words('cursor/%d/315'%x,.08,.22); el=foc(); items=[u(u(u(el+0x10)+8)+4*i) for i in range(u(u(el+0x10)+4))]; n[k][1]+=el!=first and items.index(el)==3+items.index(first)
    words('cursor/%d/190 mouse1'%x,.08,.55); n[k][2]+=playing()
    if not playing(): words('escape',.08,.6)
for k,(a,b,c) in n.items(): print('%-9s %2d pauses, pointer reached OPTIONS %d, RESUME resumed %d'%(k,a,b,c))
print('not paused or no page: %d'%lost)
