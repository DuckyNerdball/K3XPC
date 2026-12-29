# Shared by hwbp.py and hwexec.py: Windows debugging structures (x64 CONTEXT with the debug registers).
# hwbp.py GUEST_ADDR[,GUEST_ADDR2..] SECONDS [w|rw] [len]: attaches to kz2.exe as a debugger, puts hardware data breakpoints on g_mem+addr in every thread,
# collects the host code addresses that touch them, detaches. Prints module+offset per hit (count).
import ctypes, ctypes.wintypes as W, sys, time, struct, collections, subprocess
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
