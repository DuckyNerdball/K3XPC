# hwbp.py GUEST_ADDR[,GUEST_ADDR2..] SECONDS [w|rw] [len]: attaches to kz2.exe as a debugger, puts hardware data breakpoints on g_mem+addr in every thread,
# collects the host code addresses that touch them, detaches. Prints module+offset per hit (count).
import ctypes, ctypes.wintypes as W, sys, time, struct, collections, subprocess
from peek import Proc, pid
k=ctypes.WinDLL('kernel32',use_last_error=True); psapi=ctypes.WinDLL('psapi')
class EXC_REC(ctypes.Structure): _fields_=[('Code',W.DWORD),('Flags',W.DWORD),('Rec',ctypes.c_uint64),('Addr',ctypes.c_uint64),('N',W.DWORD),('pad',W.DWORD),('Info',ctypes.c_uint64*15)]
class DEBUG_EVENT(ctypes.Structure): _fields_=[('Code',W.DWORD),('Pid',W.DWORD),('Tid',W.DWORD),('pad',W.DWORD),('u',ctypes.c_ubyte*160)]
class CONTEXT(ctypes.Structure):
    _pack_=16
    _fields_=[('Home',ctypes.c_uint64*6),('ContextFlags',W.DWORD),('MxCsr',W.DWORD),('Seg',ctypes.c_uint16*6),('EFlags',W.DWORD),('Dr0',ctypes.c_uint64),('Dr1',ctypes.c_uint64),('Dr2',ctypes.c_uint64),('Dr3',ctypes.c_uint64),('Dr6',ctypes.c_uint64),('Dr7',ctypes.c_uint64),('Regs',ctypes.c_uint64*16),('Rip',ctypes.c_uint64),('rest',ctypes.c_ubyte*(1232-256))]
k.WaitForDebugEvent.argtypes=[ctypes.POINTER(DEBUG_EVENT),W.DWORD]; k.ContinueDebugEvent.argtypes=[W.DWORD,W.DWORD,W.DWORD]
k.OpenThread.restype=W.HANDLE; k.GetThreadContext.argtypes=[W.HANDLE,ctypes.c_void_p]; k.SetThreadContext.argtypes=[W.HANDLE,ctypes.c_void_p]
def ctx_buf():
    raw=ctypes.create_string_buffer(1232+16); a=(ctypes.addressof(raw)+15)&~15; return raw, CONTEXT.from_address(a)
P=Proc(); gbase=P.base
addrs=[gbase+int(x,16) for x in sys.argv[1].split(',')][:4]; secs=float(sys.argv[2]); mode=sys.argv[3] if len(sys.argv)>3 else 'rw'; ln=int(sys.argv[4]) if len(sys.argv)>4 else 4
rw={'w':1,'rw':3}[mode]; lenc={1:0,2:1,4:3,8:2}[ln]
dr7=0
for i in range(len(addrs)): dr7|=(1<<(2*i))|(rw<<(16+4*i))|(lenc<<(18+4*i))
def set_dr(tid,clear=False):
    h=k.OpenThread(0x1FFFFF,False,tid)
    if not h: return
    raw,c=ctx_buf(); c.ContextFlags=0x100010
    if k.GetThreadContext(h,ctypes.byref(c)):
        for i,a in enumerate(addrs): setattr(c,'Dr%d'%i,0 if clear else a)
        c.Dr7=0 if clear else dr7; c.Dr6=0; c.ContextFlags=0x100010; k.SetThreadContext(h,ctypes.byref(c))
    k.CloseHandle(h)
p=pid()
if not k.DebugActiveProcess(p): raise SystemExit('attach failed %d'%ctypes.get_last_error())
k.DebugSetProcessKillOnExit(False)
threads=set(); hits=collections.Counter(); first={}
ev=DEBUG_EVENT(); t0=time.time(); armed=False
def rip_of(tid):
    h=k.OpenThread(0x1FFFFF,False,tid); raw,c=ctx_buf(); c.ContextFlags=0x100001|0x100010; k.GetThreadContext(h,ctypes.byref(c)); r=c.Rip; k.CloseHandle(h); return r
while time.time()-t0<secs:
    if not k.WaitForDebugEvent(ctypes.byref(ev),100): continue
    cont=0x00010002 # DBG_CONTINUE
    if ev.Code==3: threads.add(ev.Tid)    # create process (main thread)
    elif ev.Code==2: threads.add(ev.Tid); set_dr(ev.Tid) if armed else None
    elif ev.Code==4: threads.discard(ev.Tid)
    elif ev.Code==1:
        er=EXC_REC.from_buffer_copy(bytes(ev.u[:ctypes.sizeof(EXC_REC)])); first_chance=struct.unpack('<I',bytes(ev.u[152:156]))[0]
        if er.Code==0x80000003 and not armed: # the attach breakpoint: all threads are known now
            for t in list(threads): set_dr(t)
            armed=True
        elif er.Code==0x80000004:
            r=er.Addr; hits[(ev.Tid,r)]+=1
        else: cont=0x80010001 # DBG_EXCEPTION_NOT_HANDLED
    k.ContinueDebugEvent(ev.Pid,ev.Tid,cont)
for t in list(threads): set_dr(t,True)
# drain a little so pending single-step events are not lost
t1=time.time()
while time.time()-t1<0.5:
    if not k.WaitForDebugEvent(ctypes.byref(ev),50): continue
    k.ContinueDebugEvent(ev.Pid,ev.Tid,0x00010002 if ev.Code==1 and EXC_REC.from_buffer_copy(bytes(ev.u[:ctypes.sizeof(EXC_REC)])).Code in (0x80000004,0x80000003) else (0x80010001 if ev.Code==1 else 0x00010002))
k.DebugActiveProcessStop(p)
# modules
hp=k.OpenProcess(0x0410,False,p); mods=(ctypes.c_void_p*1024)(); need=W.DWORD()
psapi.EnumProcessModulesEx(hp,mods,ctypes.sizeof(mods),ctypes.byref(need),3)
ml=[]
for m in mods[:need.value//8]:
    if not m: continue
    nm=ctypes.create_unicode_buffer(260); psapi.GetModuleFileNameExW(hp,ctypes.c_void_p(m),nm,260)
    inf=(ctypes.c_uint64*3)(); psapi.GetModuleInformation(hp,ctypes.c_void_p(m),inf,24)
    ml.append((m,m+(inf[1]&0xffffffff),nm.value))
agg=collections.Counter()
for (tid,r),n in hits.items(): agg[r]+=n
for r,n in agg.most_common(40):
    mm=[x for x in ml if x[0]<=r<x[1]]
    print('%6d  %s+%X  tids %s'%(n,(mm[0][2].split('\\')[-1] if mm else '?'),r-(mm[0][0] if mm else 0),sorted({t for (t,rr) in hits if rr==r})[:6]))
