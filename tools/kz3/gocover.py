# gocover.py RUN [NTH]: walks the player of the running test to the nearest (NTH) place for cover (covers.txt of build/nearcover.sh), takes cover, looks over it, aims, uses the knife, lets go; pictures RUN/g.png
import sys,re,time,math,glob,shutil,subprocess
R=sys.argv[1]; nth=int(sys.argv[2]) if len(sys.argv)>2 else 0
L=[l for l in open(R+'/covers.txt') if 'middle' in l][nth]; tx,ty=map(float,re.search(r'middle (\S+) (\S+)',L).groups())
def words(w): open(R+'/kbm.txt','w').write(w)
def st():
    d=open(R+'/log.txt','rb'); d.seek(0,2); d.seek(max(0,d.tell()-60000)); m=re.findall(rb'view yaw (\S+) pitch \S+ .*? at (\S+) (\S+) (\S+)',d.read())[-1]; return tuple(map(float,m))
wrap=lambda a:(a+180)%360-180; n=0; pics=[]
def pic(t=0):
    global n
    time.sleep(t); f=sorted(glob.glob(R+'/shots/*.bmp'))[-2]; n+=1; shutil.copy(f,'%s/q%d.bmp'%(R,n)); pics.append('%s/q%d.bmp'%(R,n))
def turn(c): words('look/%d/0'%c); time.sleep(.12); words(''); time.sleep(.25)
y0=st()[0]; turn(400); y1=st()[0]; k=wrap(y1-y0)/400; print('degrees per count %.4f'%k)
a=st(); words('w'); time.sleep(.5); words(''); time.sleep(.3); b=st(); off=wrap(math.degrees(math.atan2(b[1]-a[1],b[2]-a[2]))-b[0]); sg=1
if abs(wrap(off))>20: sg=-1; off=wrap(math.degrees(math.atan2(b[1]-a[1],b[2]-a[2]))+b[0])
print('walked %.2f, yaw %.1f, offset %.1f sign %d'%(math.dist(a[1:3],b[1:3]),b[0],off,sg)); pic(); end=time.time()+20
while time.time()<end:
    s=st(); d=math.dist(s[1:3],(tx,ty)); want=math.degrees(math.atan2(tx-s[1],ty-s[2])); e=wrap(want-(sg*s[0]+off))
    if abs(e)>4: turn(int(sg*e/k)) ; continue
    if d<.95: break
    words('w'); time.sleep(min(.6,max(.08,(d-.7)/5))); words(''); time.sleep(.2)
    if math.dist(st()[1:3],s[1:3])<.03: break
print('there: %.2f m from it, %.1f degrees off'%(d,e)); pic(); words('c'); pic(1.3); words('c w'); pic(.9); words('c'); time.sleep(.6); words('c w mouse2'); pic(1); words('c'); pic(1); words("c")
subprocess.run([sys.executable,'build/grid.py',R+'/g.png','4','480',*pics])
