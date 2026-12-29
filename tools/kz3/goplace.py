# goplace.py RUN "X Y;X Y .." NEAR "KEYS SECONDS;KEYS SECONDS;.." : walks the player of the running test over these places to within NEAR m of the last and holds keys one after another; a picture after each; RUN/g.png
import sys,re,time,math,glob,shutil,subprocess
R=sys.argv[1]; way=[tuple(map(float,p.split())) for p in sys.argv[2].split(';')]; near=float(sys.argv[3]); acts=[a.rsplit(' ',1) for a in sys.argv[4].split(';')]
def words(w): open(R+'/kbm.txt','w').write(w)
def st():
    d=open(R+'/log.txt','rb'); d.seek(0,2); d.seek(max(0,d.tell()-60000)); m=re.findall(rb'view yaw (\S+) pitch \S+ .*? at (\S+) (\S+) (\S+)',d.read())[-1]; return tuple(map(float,m))
wrap=lambda a:(a+180)%360-180; n=0; pics=[]
def pic():
    global n
    f=sorted(glob.glob(R+'/shots/*.bmp'))[-2]; n+=1; shutil.copy(f,'%s/q%d.bmp'%(R,n)); pics.append('%s/q%d.bmp'%(R,n))
def turn(c): words('look/%d/0'%c); time.sleep(.12); words(''); time.sleep(.2)
end=time.time()+25; k=0
while time.time()<end: # until the player has control
    y0=st()[0]; turn(400); k=wrap(st()[0]-y0)/400
    if abs(k)>.002: break
    time.sleep(.5)
print('degrees per count %.4f, at %.2f %.2f %.2f'%((k,)+st()[1:])); pic(); t0=time.time()
for w,(tx,ty) in enumerate(way):
    end=time.time()+14; stuck=0
    while time.time()<end:
        s=st(); d=math.dist(s[1:3],(tx,ty)); e=wrap(math.degrees(math.atan2(tx-s[1],ty-s[2]))-s[0])
        if d<(near if w==len(way)-1 else .7): break
        if abs(e)>4: turn(int(e/k)); continue
        words('w'); time.sleep(min(.8,max(.08,(d-near+.15)/4))); words(''); time.sleep(.15)
        if math.dist(st()[1:3],s[1:3])<.03:
            stuck+=1; words('w space' if stuck<3 else 'w a' if stuck%2 else 'w d'); time.sleep(.6); words(''); time.sleep(.2)
            if stuck>5: break
    print('%.2f m from %.2f %.2f, height %.2f, %.1f s'%(d,tx,ty,s[3],time.time()-t0))
pic()
for a,t in acts: words('' if a=='-' else a); time.sleep(float(t)); pic()
words(''); time.sleep(.2); subprocess.run([sys.executable,'build/grid.py',R+'/g.png','4','480',*pics])
