# elfq.py: questions to the game's EBOOT.elf. names NAME.. : the places that point at a string that is exactly NAME, with the words around them. words ADDR [N]: words there. refs VALUE..: addresses of a word
import struct,sys
d=open('../BCUS98234/USRDIR/EBOOT.elf','rb').read(); ph=struct.unpack('>Q',d[32:40])[0]; n=struct.unpack('>H',d[56:58])[0]; seg=[]
for i in range(n):
    t,f,o,v,pa,fs,ms,al=struct.unpack('>IIQQQQQQ',d[ph+i*56:ph+i*56+56])
    if t==1: seg.append((v,o,fs))
def w(a):
    for v,o,s in seg:
        if v<=a<=v+s-4: return struct.unpack('>I',d[o+a-v:o+a-v+4])[0]
def text(a,most=60):
    for v,o,s in seg:
        if v<=a<v+s:
            e=d.find(b'\0',o+a-v); b=d[o+a-v:e]
            if 1<len(b)<=most and all(32<=c<127 for c in b): return b.decode()
def find(b,align=1):
    r=[]
    for v,o,s in seg:
        i=d.find(b,o,o+s)
        while i>=0:
            if (v+i-o)%align==0: r.append(v+i-o)
            i=d.find(b,i+1,o+s)
    return r
if __name__=='__main__':
    c=sys.argv[1]
    if c=='words':
        a=int(sys.argv[2],16); 
        for i in range(int(sys.argv[3]) if len(sys.argv)>3 else 16): x=w(a+i*4); print('%08X: %08X %s'%(a+i*4,x or 0,text(x or 0) or ''))
    if c=='refs':
        for x in sys.argv[2:]: print(x,['%X'%a for a in find(struct.pack('>I',int(x,16)),4)])
    if c=='names':
        for name in sys.argv[2:]:
            for s in find(b'\0'+name.encode()+b'\0'):
                for r in find(struct.pack('>I',s+1),4): print(name,'at %X:'%r,' '.join('%s'%(text(w(r+k*4) or 0) or '%X'%(w(r+k*4) or 0)) for k in range(-3,8)))
