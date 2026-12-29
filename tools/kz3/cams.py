# cams.py [VTABLE]: the camera records (CameraEntityResource, F34BC0) in the running game, wherever they are: +68 zoom, +70 the world's horizontal angle, +74 the weapon's, +78 near plane; and who points at each
import sys,struct; sys.path.insert(0,'tools/debug')
from peek import Proc,k,MBI
import ctypes, numpy as np
P=Proc(); V=int(sys.argv[1],16) if len(sys.argv)>1 else 0xF34BC0; a=P.base; i=MBI(); parts=[]
while a<P.base+(1<<32) and k.VirtualQueryEx(P.h,a,ctypes.byref(i),ctypes.sizeof(i)):
    e=min(i.BaseAddress+i.RegionSize,P.base+(1<<32))
    if i.State==0x1000 and not i.Protect&0x101: # the renderer guards some pages: read what can be read
        for x in range(a,e,1<<24):
            try: parts.append((x-P.base,np.frombuffer(P.raw(x,min(1<<24,e-x)),'>u4')))
            except OSError: pass
    a=e
print('%d MB read'%(sum(len(p) for _,p in parts)>>18))
for at0,u in parts:
    for q in np.nonzero(u==V)[0]:
        at=at0+int(q)*4
        try: w=struct.unpack('>I25xx',P.rd(at,31)) if 0 else P.rd(at,0xE0)
        except OSError: continue
        g=lambda o:struct.unpack('>f',w[o:o+4])[0]
        refs=[b+int(r)*4 for b,v in parts for r in np.nonzero(v==at)[0][:8]]
        print('%X zoom %.2f shake %.2f world %.2f weapon %.2f near %.3f  refs %s'%(at,g(0x68),g(0x6C),g(0x70),g(0x74),g(0x78),' '.join('%X'%r for r in refs[:10])))
