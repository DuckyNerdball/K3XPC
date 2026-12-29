# eboot.py: helpers for reading an EBOOT next to its recompiled code (read only). Default Killzone 3 1.14; for Killzone 2 1.29 set
#   KZ_EBOOT=../../KILLZONE\ 2\ ORGINAL\ ENGINE\ PC\ PORT/BCES00081/USRDIR/EBOOT.elf KZ_GEN=<that port>/generated/ppu KZ_TEXT_END=0
# fn(a) containing function, dis(a,e) disassembly, refs(addr) code that builds or loads addr (lis+addi/addic, TOC slot), callers(a) direct bl,
# data_refs(v) where the word v is stored in the image, cstr(a), u32(a).
import struct,re,glob,bisect,os,sys
HERE=os.path.dirname(os.path.abspath(__file__)); PORT=os.path.join(HERE,'..','..')
import capstone as C
EB=os.environ.get('KZ_EBOOT',os.path.join(PORT,'..','BCUS98234','USRDIR','EBOOT.elf'))
GEN=os.environ.get('KZ_GEN',os.path.join(PORT,'generated','ppu'))
d=open(EB,'rb').read()
ph,n=struct.unpack('>Q',d[32:40])[0],struct.unpack('>H',d[56:58])[0]
segs=[]
for i in range(n):
    t,fl,off,va,pa,fsz,msz,al=struct.unpack('>IIQQQQQQ',d[ph+i*56:ph+i*56+56])
    if t==1 and msz: segs.append((va,off,fsz,msz))
def off(a):
    for va,o,fsz,msz in segs:
        if va<=a<va+fsz: return o+a-va
    return None
def u32(a):
    o=off(a); return struct.unpack('>I',d[o:o+4])[0] if o is not None else None
def cstr(a,n=200):
    o=off(a); 
    if o is None: return None
    e=d.find(b'\0',o,o+n); return d[o:e].decode('latin1')
entry=struct.unpack('>Q',d[24:32])[0]; TOC=u32(entry+4)
TVA,TOFF,TFSZ,_=segs[0]
TEXT_END=int(os.environ.get('KZ_TEXT_END','E753F4'),16) or TVA+TFSZ-TFSZ%4
W=struct.unpack('>%dI'%((TEXT_END-TVA)//4),d[TOFF:TOFF+TEXT_END-TVA])
def word(a): return W[(a-TVA)//4]
_F=None
def funcs():
    global _F
    if _F is None:
        import hashlib; cache=os.path.join(PORT,'build','funcs_%s.txt'%hashlib.md5(GEN.encode()).hexdigest()[:8])
        if os.path.exists(cache): _F=[int(x,16) for x in open(cache).read().split()]
        else:
            s=set()
            for f in glob.glob(GEN+'/*table*.cpp'):
                s|={int(x,16) for x in re.findall(r'sub_([0-9A-Fa-f]{8})',open(f).read())}
            _F=sorted(s); open(cache,'w').write('\n'.join('%X'%x for x in _F))
    return _F
def fn(a):
    F=funcs(); return F[bisect.bisect_right(F,a)-1]
def fend(a):
    F=funcs(); i=bisect.bisect_right(F,a); return F[i] if i<len(F) else TEXT_END
md=C.Cs(C.CS_ARCH_PPC,C.CS_MODE_64|C.CS_MODE_BIG_ENDIAN)
def dis(a,e):
    out=[]
    for p in range(a,e,4):
        w=word(p); t=next(md.disasm(struct.pack('>I',w),p),None)
        out.append((p,w,(t.mnemonic+' '+t.op_str) if t else '.long 0x%08x'%w))
    return out
def toc_slots(target,span=0):
    # TOC slots (within +-0x8000 of TOC) holding target..target+span
    r=[]
    for dd in range(-0x8000,0x8000,4):
        v=u32(TOC+dd)
        if v is not None and target<=v<=target+span: r.append((dd,v))
    return r
def refs_toc(dd):
    # instructions loading from d(r2)
    r=[]
    for i,w in enumerate(W):
        op=w>>26
        if op in (32,58) and (w>>16)&31==2:
            disp=w&0xFFFF; disp-= 0x10000 if disp&0x8000 else 0
            if op==58: disp&=~3
            if disp==dd: r.append(TVA+i*4)
    return r
def refs_abs(target):
    # lis rX,hi ; addi/ori/lwz rY,lo(rX) within 16 instr
    r=[]
    hi=(target+0x8000)>>16; lo=target&0xFFFF
    for i,w in enumerate(W):
        if w>>26==15 and (w>>16)&31==0 and (w&0xFFFF)==(hi&0xFFFF):
            rt=(w>>21)&31
            for j in range(i+1,min(i+24,len(W))):
                v=W[j]; op=v>>26
                if (v>>16)&31==rt and op in (12,13,14,32,34,36,38,40,42,44,48,50,52,58) and (v&0xFFFF)==lo: r.append(TVA+j*4); break
            # also hi without +0x8000 for ori
        if w>>26==15 and (w>>16)&31==0 and (w&0xFFFF)==(target>>16)&0xFFFF:
            rt=(w>>21)&31
            for j in range(i+1,min(i+24,len(W))):
                v=W[j]
                if v>>26==24 and (v>>21)&31==rt and (v&0xFFFF)==lo: r.append(TVA+j*4); break
    return r
def refs(target,span=0):
    out=[]
    for dd,v in toc_slots(target,span):
        for a in refs_toc(dd): out.append((a,'toc%+X=%X'%(dd,v)))
    for a in refs_abs(target): out.append((a,'abs'))
    return out
def callers(t):
    r=[]
    for i,w in enumerate(W):
        if w>>26==18:
            o=w&0x3fffffc; o-=(o&0x2000000)<<1
            if not w&2 and TVA+i*4+o==t: r.append(TVA+i*4)
    return r
def data_refs(val):
    # where in data segments the 32-bit value occurs
    b=struct.pack('>I',val); r=[]
    for va,o,fsz,msz in segs:
        p=d.find(b,o,o+fsz)
        while p>=0:
            if (p-o)%4==0: r.append(va+p-o)
            p=d.find(b,p+1,o+fsz)
    return r
