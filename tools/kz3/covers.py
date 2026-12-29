# covers.py [N]: the places for cover of the running level (the engine's own list, 5244B0) nearest to the player: middle, the way it faces, how far and which way from here (KZ_PEEK_PID)
import sys,os,struct,math; H=os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0,os.path.join(H,'..','debug'))
from peek import Proc
P=Proc(); u=lambda a: struct.unpack('>I',P.rd(a,4))[0]; F=lambda a,n: struct.unpack('>%df'%n,P.rd(a,4*n)); ok=lambda a: 0x20000000<=a<0xE0000000
m=u(0x13E0000+6980); nodes,n=u(m+4),u(m+8); items=set()
for i in range(n):
    c=u(nodes+i*16+8)>>16; p=u(nodes+i*16+12)&~3
    if ok(p) and 0<c<4000:
        for q in range(c):
            e=u(p+4*q)
            if ok(e): items.add(e)
pat=struct.pack('>I',0xF584E8); who=0
for a in range(0x20000000,0x2C000000,0x100000):
    try: d=P.rd(a,0x100000)
    except Exception: continue
    i=d.find(pat)
    while i>=0 and not who:
        if i%4==0 and 0x10000<u(a+i+0x20)<0xE0000000: who=u(a+i+0x20)
        i=d.find(pat,i+1)
me=F(who+0xD0,3); out=[]
for e in items:
    try:
        ms,ix=u(e+12),u(e+16); l=u(ms+28)+ix*16; v=u(ms+16); a=F(v+24*u(l+8),3); b=F(v+24*u(l+12),3)
        c=[(x+y)/2 for x,y in zip(a,b)]; out.append((math.dist(c,me),c,a,b))
    except Exception as x: pass
print('%d nodes, %d places, %d read; player at %.2f %.2f %.2f'%(n,len(items),len(out),*me))
for d,c,a,b in sorted(out)[:int(sys.argv[1]) if len(sys.argv)>1 else 8]: print('%.2f m  middle %.2f %.2f %.2f  from %.2f %.2f to %.2f %.2f, %.2f long, bearing %.0f'%(d,*c,a[0],a[1],b[0],b[1],math.dist(a,b),math.degrees(math.atan2(c[0]-me[0],c[1]-me[1]))))
