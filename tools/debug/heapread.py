# heapread.py DUMPDIR [ADDR ..]: the dump of a stop: where the job's cache held the wrong node, and the history of each block that held ADDR
import sys,struct,bisect,os
d=sys.argv[1]; ls=open(d+'/ls_dump.bin','rb').read(); regs=[struct.unpack_from('<4I',ls,0x40000+16*i)[::-1] for i in range(128)]
f=open(d+'/heap.bin','rb').read(); now=struct.unpack_from('<I',f)[0]; S=struct.Struct('<20I'); EV=[S.unpack_from(f,4+80*i) for i in range((len(f)-4)//80)]
idx={}
with open(d+'/mem.bin','rb') as m:
    m.seek(0,2); n=m.tell()//65540
    for i in range(n): m.seek(i*65540); idx[struct.unpack('<I',m.read(4))[0]]=i*65540+4
M=open(d+'/mem.bin','rb')
def rd(a,n):
    o=b''
    while n:
        p=a&~0xFFFF; k=min(n,p+0x10000-a)
        if p not in idx: return o
        M.seek(idx[p]+a-p); o+=M.read(k); a+=k; n-=k
    return o
def w(a,n=1): b=rd(a,4*n); return struct.unpack('>%dI'%(len(b)//4),b)
def history(a,k=8):
    out=[e for e in EV if e[0] in(1,2) and e[3]<=a<e[3]+max(e[4],16)]
    for e in out[-k:]: print('  %-10s %9.1f ms ago thread %d block %X +%X (size %X) first %08X by %s'%({1:'handed out',2:'freed'}[e[0]],(now-e[1])%2**32/1000,e[2],e[3],a-e[3],e[4],e[5],' '.join('%X'%x for x in e[6:] if x)))
    if not out: print('  no event')
if __name__=='__main__':
    print(len(EV),'events over %.1f s'%(((now-EV[0][1])%2**32)/1e6)); print('regs 76',['%08X'%x for x in regs[76]],'70',['%08X'%x for x in regs[70]],'80 %08X'%regs[80][0],'108 %08X'%regs[108][0], '12 %08X'%regs[12][0])
    c=struct.unpack_from('>4I',ls,0x258c0)[0]; print('cache object %X'%c, ' '.join('%X'%x for x in struct.unpack_from('>32I',ls,c)) if c<0x40000 else '')
    for a in sys.argv[2:]: a=int(a,16); print('%X'%a,' '.join('%08X'%x for x in w(a&~15,16))); history(a)
