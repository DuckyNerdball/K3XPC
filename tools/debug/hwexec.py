# hwexec.py SECONDS OUT name=hostoff,... : up to 4 execute breakpoints on recompiled functions (offsets in k2xpc_game.dll: 0x1000 + the address
# llvm-pdbutil dump --publics gives for ?sub_X) of the running kz2.exe; logs each hit with the guest r3, r4, r5 and lr from the PPUContext in RCX.
# Names with a meaning of their own (Killzone 3, the first-person arms, docs/STATUS.md 20 December 2026): 'reg' = 0x378050 (adds a callback to the
# manager at [0x13D7C18]: logs the callback and its member function), 'free' = 0xF3880 (frees a list node: logged only for the member function 0x0138AB40).
# The value logged as mgr is the word at 0x13D7C18.
import ctypes, ctypes.wintypes as W, sys, time, struct
from peek import Proc, pid
from hwcommon import EXC_REC, DEBUG_EVENT, CONTEXT, ctx_buf, k, psapi
k.ReadProcessMemory.argtypes=[W.HANDLE,ctypes.c_uint64,ctypes.c_void_p,ctypes.c_size_t,ctypes.POINTER(ctypes.c_size_t)]; k.OpenProcess.restype=W.HANDLE
secs=float(sys.argv[1]); out=open(sys.argv[2],'w',buffering=1)
P=Proc(); gb=P.base; p=pid()
hp=k.OpenProcess(0x0410,False,p); mods=(ctypes.c_void_p*1024)(); need=W.DWORD()
psapi.EnumProcessModulesEx(hp,mods,ctypes.sizeof(mods),ctypes.byref(need),3)
dll=None
for m in mods[:need.value//8]:
    nm=ctypes.create_unicode_buffer(260); psapi.GetModuleFileNameExW(hp,ctypes.c_void_p(m),nm,260)
    if nm.value.lower().endswith('k2xpc_game.dll'): dll=m
bps=[]
for a in sys.argv[3:]:
    n,o=a.split('='); bps.append((n,dll+int(o,16)))
dr7=0
for i in range(len(bps)): dr7|=1<<(2*i)
def setdr(tid,clear=False):
    h=k.OpenThread(0x1FFFFF,False,tid)
    if not h: return
    raw,c=ctx_buf(); c.ContextFlags=0x100010
    if k.GetThreadContext(h,ctypes.byref(c)):
        for i,(n,a) in enumerate(bps): setattr(c,'Dr%d'%i,0 if clear else a)
        c.Dr7=0 if clear else dr7; c.Dr6=0; k.SetThreadContext(h,ctypes.byref(c))
    k.CloseHandle(h)
def g32(a): return struct.unpack('>I',P.rd(a,4))[0]
if not k.DebugActiveProcess(p): raise SystemExit('attach failed')
k.DebugSetProcessKillOnExit(False)
threads=set(); ev=DEBUG_EVENT(); t0=time.time(); armed=False; n=0
while time.time()-t0<secs:
    if not k.WaitForDebugEvent(ctypes.byref(ev),100): continue
    cont=0x00010002
    if ev.Code==3: threads.add(ev.Tid)
    elif ev.Code==2:
        threads.add(ev.Tid)
        if armed: setdr(ev.Tid)
    elif ev.Code==4: threads.discard(ev.Tid)
    elif ev.Code==1:
        er=EXC_REC.from_buffer_copy(bytes(ev.u[:ctypes.sizeof(EXC_REC)]))
        if er.Code==0x80000003 and not armed:
            for t in list(threads): setdr(t)
            armed=True
        elif er.Code==0x80000004:
            h=k.OpenThread(0x1FFFFF,False,ev.Tid); raw,c=ctx_buf(); c.ContextFlags=0x10001F|0x100010
            k.GetThreadContext(h,ctypes.byref(c))
            hit=[nm for i,(nm,a) in enumerate(bps) if c.Dr6>>i&1 and a==c.Rip]
            if hit:
                try:
                    cx=c.Regs[1]; b=ctypes.create_string_buffer(0x110); got=ctypes.c_size_t()
                    k.ReadProcessMemory(k.OpenProcess(0x0410,False,p) if False else hp,cx,b,0x110,ctypes.byref(got))
                    r=struct.unpack('<34Q',b.raw[:34*8]); r3,r4,r5,lr=r[3]&0xffffffff,r[4]&0xffffffff,r[5]&0xffffffff,r[32]&0xffffffff
                    extra=''
                    if hit[0]=='reg':
                        cb=g32(r4+4); fn=g32(cb+0x14) if cb else 0; extra=' cb %08X fn %08X target %08X'%(cb,fn,g32(cb+8) if cb else 0)
                    if hit[0]=='free':
                        cb=g32(r3+4) if r3 else 0; fn=g32(cb+0x14) if cb else 0
                        if fn!=0x0138AB40: extra=None
                        else: extra=' node %08X cb %08X fn %08X'%(r3,cb,fn)
                    if extra is not None:
                        n+=1; out.write('%.3f %s tid %d r3 %08X r4 %08X r5 %08X lr %08X mgr %08X%s\n'%(time.time()-t0,hit[0],ev.Tid,r3,r4,r5,lr,g32(0x13D7C18),extra))
                except Exception as e: out.write('err %s\n'%e)
            c.EFlags|=0x10000; c.Dr6=0; c.ContextFlags=0x100011; k.SetThreadContext(h,ctypes.byref(c)); k.CloseHandle(h)
        else: cont=0x80010001
    k.ContinueDebugEvent(ev.Pid,ev.Tid,cont)
for t in list(threads): setdr(t,True)
t1=time.time()
while time.time()-t1<0.5:
    if not k.WaitForDebugEvent(ctypes.byref(ev),50): continue
    if ev.Code==1:
        er=EXC_REC.from_buffer_copy(bytes(ev.u[:ctypes.sizeof(EXC_REC)]))
        if er.Code==0x80000004:
            h=k.OpenThread(0x1FFFFF,False,ev.Tid); raw,c=ctx_buf(); c.ContextFlags=0x100011; k.GetThreadContext(h,ctypes.byref(c)); c.EFlags|=0x10000; c.Dr7=0; k.SetThreadContext(h,ctypes.byref(c)); k.CloseHandle(h); k.ContinueDebugEvent(ev.Pid,ev.Tid,0x00010002); continue
        k.ContinueDebugEvent(ev.Pid,ev.Tid,0x00010002 if er.Code==0x80000003 else 0x80010001); continue
    k.ContinueDebugEvent(ev.Pid,ev.Tid,0x00010002)
k.DebugActiveProcessStop(p); out.write('detached, %d hits\n'%n)
