# coverstate.py [SECONDS]: what the engine asks before a player takes cover (69D310), in the running test (KZ_PEEK_PID)
import sys,os,struct,time; H=os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0,os.path.join(H,'..','debug'))
from peek import Proc
P=Proc(); u=lambda a: struct.unpack('>I',P.rd(a,4))[0]; f=lambda a: struct.unpack('>f',P.rd(a,4))[0]; b=lambda a: P.rd(a,1)[0]
ctls=[]; pat=struct.pack('>I',0xF584E8)
for a in range(0x20000000,0x2C000000,0x100000):
    try: d=P.rd(a,0x100000)
    except Exception: continue
    i=d.find(pat)
    while i>=0:
        if i%4==0 and 0x10000<u(a+i+0x20)<0xE0000000: ctls.append(a+i)
        i=d.find(pat,i+1)
print('controllers',[(hex(c),hex(u(c+0x20)),b(c+1000),u(c+1016)) for c in ctls]); ctl=max(ctls,key=lambda c:(u(c+1016)!=0,b(c+1000))); who=u(ctl+0x20); t=u(u(0x13E0000+6980)); g=u(0x1600000-12416+1916); last=None; e=time.time()+float(sys.argv[1] if len(sys.argv)>1 else 1)
print('controller %X soldier %X; button must be held %.2f s, again after %.2f s; cover in this level (+D0) %d'%(ctl,who,f(t+56),f(t+48),b(g+0xD0)))
while time.time()<e:
    s='crouched %d, standing-crouch flag %d, may stay %d; press kind %d held %.1f; flags %X; soldier may (+689) %d; found %08X; +310 %016X'%(b(ctl+1000),b(ctl+1001),b(ctl+1003),u(ctl+1016),f(ctl+1012),u(ctl+36),b(who+1673),u(ctl+416),struct.unpack('>Q',P.rd(ctl+312,8))[0])
    if s!=last: print(s); last=s
    time.sleep(.02)
