# rtti.py: the engine's type records and vtables. rtti_by_name(m,'ValveJoystickController') -> (string, record+0x30); real_ctor(m,rec); vtables_from_ctor(m,ctor);
# vt_slots(m,code): the vtable slots that hold a function. m is the eboot module.
def opd_of(m,code):
    return [a for a in m.data_refs(code) if a>=m.segs[1][0]]
def vt_slots(m,code):
    r=[]
    for o in opd_of(m,code):
        for s in m.data_refs(o): r.append((o,s))
    return r
def rtti_by_name(m,name):
    # find string, then data refs
    import re
    o=m.d.find(name.encode()+b'\0')
    res=[]
    while o>=0:
        if m.d[o-1:o]==b'\0':
            va=o+0x10000
            for r in m.data_refs(va): res.append((va,r))
        o=m.d.find(name.encode()+b'\0',o+1)
    return res
def real_ctor(m,rec):
    w=m.u32(rec+0x10); c=m.u32(w)
    # wrapper: find bl
    for p,wd,s in m.dis(c,m.fend(c)):
        if s.startswith('bl '): return int(s.split()[1],16)
    return c
def vtables_from_ctor(m,c):
    # find lis rX,hi ; addic rY,rX,lo and stw to 0(r31): approximate: first lis+addic pair
    ds=m.dis(c,m.fend(c)); hi={}; base=None; out=[]
    for p,w,s in ds:
        op=w>>26; rt=(w>>21)&31; ra=(w>>16)&31; imm=w&0xFFFF; simm=imm-0x10000 if imm&0x8000 else imm
        if op==15 and ra==0: hi[rt]=imm<<16
        elif op in (12,13,14) and ra in hi: hi[rt]=(hi[ra]+simm)&0xFFFFFFFF
        elif op==36 and ra==31 and rt in hi and simm in (0,): out.append(hi[rt])
    return out
