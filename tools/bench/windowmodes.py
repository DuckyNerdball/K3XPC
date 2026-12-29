# windowmodes.py RUN: while a test runs (started by build/fastlevel.sh), changes its window in every way a player can: window and full screen by F11, several sizes, minimised and back, twice over; then says how many frames
# went by at each step (KZ_FRAMES=RUN/frames.bin) and what the log says about errors. docs/RENDERER.md, "What the window costs".
import sys, time, ctypes, re, os, struct
from ctypes import wintypes
R = sys.argv[1]; u, k = ctypes.windll.user32, ctypes.windll.kernel32; k.OpenProcess.restype = wintypes.HANDLE; found = []
u.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
here = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..', 'build')).lower()
@ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
def each(h, _):
    pid = wintypes.DWORD(); u.GetWindowThreadProcessId(h, ctypes.byref(pid)); p = k.OpenProcess(0x1000, False, pid.value)
    if p:
        name = ctypes.create_unicode_buffer(400); n = wintypes.DWORD(400); k.QueryFullProcessImageNameW(wintypes.HANDLE(p), 0, name, ctypes.byref(n)); k.CloseHandle(wintypes.HANDLE(p))
        if name.value.lower().startswith(here) and name.value.lower().endswith('kz2.exe') and u.IsWindowVisible(h): found.append(h)   # only a test build's window, never the player's game
    return True
u.EnumWindows(each, 0)
if not found: sys.exit('no window of a test build')
w = found[0]; frames = lambda: os.path.getsize(R + '/frames.bin') // 24
def key(v): u.PostMessageW(w, 0x100, v, 1); time.sleep(.05); u.PostMessageW(w, 0x101, v, 0xC0000001)
def size(x, y): u.SetWindowPos(wintypes.HWND(w), None, 60, 60, x, y, 0x14)
def step(name, f, still=False): # the file grows 64 frames at a time: wait for the second block after the change, so that frames were drawn after it
    f(); time.sleep(.3); a = frames(); t = time.time(); n = 0
    while time.time() - t < (1.5 if still else 12):
        time.sleep(.05); n = frames() - a
        if n >= 128 and not still: break
    r = wintypes.RECT(); u.GetClientRect(wintypes.HWND(w), ctypes.byref(r))
    print('%-22s %4d x %-4d %5.0f frames a second%s' % (name, r.right, r.bottom, n / (time.time() - t), '' if n or still else '   STOPPED'), flush=True); return n
F11 = 0x7A; bad = 0
for i in range(2):
    bad += not step('F11', lambda: key(F11)); 
    for x, y in ((1280, 760), (900, 1000), (2200, 700), (400, 300)): bad += not step('size', lambda: size(x, y))
    step('minimised', lambda: u.ShowWindow(wintypes.HWND(w), 6), still=True); bad += not step('back', lambda: u.ShowWindow(wintypes.HWND(w), 9))
    bad += not step('F11', lambda: key(F11))
    for _ in range(6): key(F11); time.sleep(.08)
    bad += not step('F11 six times fast', lambda: None)
log = open(R + '/log.txt', 'rb').read().decode('latin1')
v = [l for l in log.splitlines() if re.search(r'FATAL|vulkan ERROR|VUID|[Vv]alidation|SYNC-HAZARD|^exit', l)]
print('steps that stood still: %d; lines about errors: %d' % (bad, len(v))); print('\n'.join(x[:300] for x in v[:4]))
