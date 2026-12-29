# peek.py ADDR [SIZE]: reads guest memory of the running kz2.exe (read only). Finds the guest memory as the region whose bytes at guest 0x10200 are the
# executable's (KZ_EBOOT, default Killzone 3 1.14). Proc().rd(addr, n) for scripts.
import os
EBOOT = os.environ.get('KZ_EBOOT', os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..', 'BCUS98234', 'USRDIR', 'EBOOT.elf'))
import ctypes, ctypes.wintypes as W, subprocess, struct, sys
k=ctypes.WinDLL('kernel32',use_last_error=True)
class MBI(ctypes.Structure):
    _fields_=[('BaseAddress',ctypes.c_uint64),('AllocationBase',ctypes.c_uint64),('AllocationProtect',W.DWORD),('PartitionId',W.WORD),('RegionSize',ctypes.c_uint64),('State',W.DWORD),('Protect',W.DWORD),('Type',W.DWORD)]
k.VirtualQueryEx.argtypes=[W.HANDLE,ctypes.c_uint64,ctypes.POINTER(MBI),ctypes.c_size_t]
k.ReadProcessMemory.argtypes=[W.HANDLE,ctypes.c_uint64,ctypes.c_void_p,ctypes.c_size_t,ctypes.POINTER(ctypes.c_size_t)]
k.OpenProcess.restype=W.HANDLE
def pid():
    if os.environ.get('KZ_PEEK_PID'): return int(os.environ['KZ_PEEK_PID']) # one of several games
    out=subprocess.check_output(['tasklist','/FI','IMAGENAME eq kz2.exe','/FO','CSV','/NH']).decode()
    return int(out.split(',')[1].strip('"'))
class Proc:
    def __init__(s):
        s.h=k.OpenProcess(0x0410,False,pid())
        elf=open(EBOOT,'rb').read(); want=elf[0x200:0x240]
        a=0; m=MBI(); s.base=None
        while k.VirtualQueryEx(s.h,a,ctypes.byref(m),ctypes.sizeof(m)):
            if m.State==0x1000 and m.RegionSize>=0x1000:
                buf=ctypes.create_string_buffer(0x40); got=ctypes.c_size_t()
                if k.ReadProcessMemory(s.h,m.BaseAddress+0x200,buf,0x40,ctypes.byref(got)) and buf.raw==want: s.base=m.BaseAddress-0x10000; break
            a=m.BaseAddress+m.RegionSize
            if a>=1<<47: break
        if s.base is None: raise SystemExit('g_mem not found')
    def raw(s,a,n):
        buf=ctypes.create_string_buffer(n); got=ctypes.c_size_t()
        if not k.ReadProcessMemory(s.h,a,buf,n,ctypes.byref(got)): raise OSError(ctypes.get_last_error())
        return buf.raw
    def rd(s,ga,n): return s.raw(s.base+ga,n)
if __name__=='__main__':
    p=Proc(); print(hex(p.base))
    ga=int(sys.argv[1],16); n=int(sys.argv[2],16) if len(sys.argv)>2 else 0x100
    b=p.rd(ga,n)
    for i in range(0,n,16): print('%08X  %s'%(ga+i,' '.join(b[i+j:i+j+4].hex() for j in range(0,16,4))))
