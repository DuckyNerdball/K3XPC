# switches.py [RUN]: AIM, SPRINT and CROUCH in the running test, as the engine has them, before and after short presses of the keys (KZ_KBM_LIVE). Prints aiming, sprinting, the eye's height above the
# feet, the speed on the ground and the degrees per count of the mouse. The player has to stand free, with some metres ahead. With TOGGLE a tap switches, with HOLD it ends with the key.
import sys,os,struct,math,time; H=os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0,os.path.join(H,'..','debug'))
from peek import Proc
P=Proc(); u=lambda a: struct.unpack('>I',P.rd(a,4))[0]; f=lambda a: struct.unpack('>f',P.rd(a,4))[0]; b=lambda a: P.rd(a,1)[0]
R=sys.argv[1] if len(sys.argv)>1 else os.environ.get('K3RUN','build/runs/opt')
def find(v,lo=0x20000000,hi=0x2C000000):
    out=[]; p=struct.pack('>I',v)
    for a in range(lo,hi,0x100000):
        try: d=P.rd(a,0x100000)
        except Exception: continue
        i=d.find(p)
        while i>=0:
            if i%4==0: out.append(a+i)
            i=d.find(p,i+1)
    return out
ctl=[c for c in find(0xF584E8) if 0x10000<u(c+0x20)<0xE0000000][0]; who=u(ctl+0x20); cams=[c for c in find(0xF46BF8) if 0x10000<u(c+0x12C)<0xE0000000]
pos=lambda: (f(who+0xD0),f(who+0xD4),f(who+0xD8))
cam=min(cams,key=lambda c: math.dist((f(c+0x90),f(c+0x94),f(c+0x98)),pos()))
yaw=lambda: math.degrees(math.atan2(f(cam+0x70),f(cam+0x74)))
def weapon(): a=u(who+0x630); c=u(a-8+0x3C) if a else 0; return c-0xC if c else 0
def aiming(): w=weapon(); return u(w+0x1D8) if w else 0 # which of the weapon's sights is in use, 0 none
def words(w): open(R+'/kbm.txt','w').write(w)
def state(): return dict(aim=aiming(),sprint=b(ctl+0x40A),crouch=b(ctl+0x3E8),eye=round(f(cam+0x98)-f(who+0xD8),2))
def tap(k,base='',hold=.12,after=.7): words((base+' '+k).strip()); time.sleep(hold); words(base); time.sleep(after)
def speed(t=.3): a=pos(); s=time.time(); time.sleep(t); c=pos(); return round(math.hypot(c[0]-a[0],c[1]-a[1])/(time.time()-s),1)
def per_count(n=300,t=.5):
    a=yaw(); m0=float(n); words('look/%d/0'%n); s=time.time(); time.sleep(t); words(''); took=time.time()-s; time.sleep(.3); d=(yaw()-a+180)%360-180; words('look/%d/0'%-n); time.sleep(t); words(''); time.sleep(.3); return round(d/(n*took),3)
def say(what,**k): print('%-34s'%what,state(),*('%s %s'%x for x in k.items()),flush=True)
say('standing'); g=per_count(); say('mouse, standing',degrees_per_count=g)
tap('mouse2'); say('right button tapped'); g=per_count(); say('mouse, then',degrees_per_count=g); tap('mouse2'); say('right button tapped again')
words('mouse2'); time.sleep(.7); say('right button held'); words(''); time.sleep(.7); say('right button let go')
if aiming(): tap('mouse2'); say('(tapped once more to end it)')
tap('c'); say('C tapped'); tap('c'); say('C tapped again')
words('c'); time.sleep(.7); say('C held'); words(''); time.sleep(.7); say('C let go')
if state()['eye']<1.3: tap('c'); say('(tapped once more to end it)')
words('w'); time.sleep(.5); say('W held',speed=speed()); tap('lshift','w',after=.35); say('W, Shift tapped',speed=speed()); tap('lshift','w',after=.35); say('W, Shift tapped again',speed=speed()); words(''); time.sleep(.5); say('all let go',speed=speed())
