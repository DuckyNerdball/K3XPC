# chase.py RUN SECONDS: runs after the soldiers of the running test, nearest first, and uses the knife on them until a brutal melee comes; pictures of it RUN/g.png (KZ_PEEK_PID)
import sys,re,time,math,glob,shutil,subprocess,struct,os; sys.path.insert(0,'tools/debug')
from peek import Proc
R=sys.argv[1]; T=float(sys.argv[2]); P=Proc(); F=lambda a,n: struct.unpack('>%df'%n,P.rd(a,4*n)); u=lambda a: struct.unpack('>I',P.rd(a,4))[0]
def words(w): open(R+'/kbm.txt','w').write(w)
def tail(n=60000): d=open(R+'/log.txt','rb'); d.seek(0,2); d.seek(max(0,d.tell()-n)); return d.read()
def st(): return tuple(map(float,re.findall(rb'view yaw (\S+) pitch \S+ .*? at (\S+) (\S+) (\S+)',tail())[-1]))
wrap=lambda a:(a+180)%360-180
def scan():
    out=[]; pat=struct.pack('>I',0xF571E8)
    for a in range(0x22000000,0x26000000,0x100000):
        try: d=P.rd(a,0x100000)
        except Exception: continue
        i=d.find(pat)
        while i>=0:
            if i%4==0: out.append(a+i)
            i=d.find(pat,i+1)
    return out

for _ in range(40):
    try: st(); break
    except IndexError: time.sleep(.5)
S=scan(); s0=st(); tried={a:9 for a in S if math.dist(F(a+0xD0,2),s0[1:3])<14}; end=time.time()+T; last=time.time(); pics=[]; print(len(S),'soldiers')
def takes(): return re.findall(rb'takes record (\w+) \(table \w+\): (.*?), before',open(R+'/log.txt','rb').read())
n0=len(takes()); known={a for a,_ in takes()}
while time.time()<end:
    if time.time()-last>8: S=scan(); last=time.time()
    s=st(); c=[]
    for a in S:
        try:
            if u(a)!=0xF571E8: continue
            p=F(a+0xD0,3); d=math.dist(p[:2],s[1:3])
        except Exception: continue
        if .3<d<60 and abs(p[2]-s[3]+1.5)<3 and tried.get(a,0)<3: c.append((d,a,p))
    if not c: words('w'); time.sleep(.5); continue
    d,a,p=min(c); e=wrap(math.degrees(math.atan2(p[0]-s[1],p[1]-s[2]))-s[0]); look='look/%d/0'%int(max(-90,min(90,e))/.006)
    if d<1.9:
        words(look); time.sleep(.1); words('w v'); time.sleep(.15); words(''); tried[a]=tried.get(a,0)+1; time.sleep(.45)
        t=takes(); new=[x for x in t[n0:] if x[0] not in known]
        if new:
            print('camera',new); 
            for k in range(8):
                f=sorted(glob.glob(R+'/shots/*.bmp'))[-2]; shutil.copy(f,'%s/c%d.bmp'%(R,k)); pics.append('%s/c%d.bmp'%(R,k)); time.sleep(.3)
            break
    else: words('w shift '+look if abs(e)<30 else look); time.sleep(.1); words('w shift' if abs(e)<40 else ''); time.sleep(.12)
words(''); print('tried',sum(tried.values()),'times,',len(tried),'soldiers; last at',st())
if pics: subprocess.run([sys.executable,'build/grid.py',R+'/g.png','4','480',*pics])
