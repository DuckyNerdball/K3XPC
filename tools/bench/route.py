# route.py RUN [SECONDS]: plays the plaza of Evacuation Orders from the checkpoint in the running test (KZ_KBM_LIVE=RUN/kbm.txt, KZ_TEST_GOD=1): the same legs, turns and bursts of fire every time, for SECONDS
# (default 100) from the moment the player can walk. Where the player is comes from the log's "me" lines (twice a second). Prints when the run began (s after the level's first "me" line) and how far it got.
import sys, time, re, math
# Which window is in front decides how pictures reach the monitor: behind another window everything goes through the Windows compositor, which costs frames (21 December 2026).
def _front(seen, stop):
    import ctypes; from ctypes import wintypes; u, k = ctypes.windll.user32, ctypes.windll.kernel32; k.OpenProcess.restype = wintypes.HANDLE; u.GetForegroundWindow.restype = wintypes.HWND
    while not stop.wait(0.5):
        pid = wintypes.DWORD(); u.GetWindowThreadProcessId(u.GetForegroundWindow(), ctypes.byref(pid)); h = k.OpenProcess(0x1000, False, pid.value); name = ctypes.create_unicode_buffer(260); n = wintypes.DWORD(260)
        if h: k.QueryFullProcessImageNameW(wintypes.HANDLE(h), 0, name, ctypes.byref(n)); k.CloseHandle(wintypes.HANDLE(h))
        seen.append(name.value.rsplit(chr(92), 1)[-1].lower() == 'kz2.exe')
import threading; _seen, _stop = [], threading.Event(); threading.Thread(target=_front, args=(_seen, _stop), daemon=True).start()
import atexit; atexit.register(lambda: (_stop.set(), print('the game was the window in front %d %% of the time' % (100 * sum(_seen) / max(1, len(_seen))))))
R = sys.argv[1]; total = float(sys.argv[2]) if len(sys.argv) > 2 else 100.0
def me():
    b = open(R + '/log.txt', 'rb'); b.seek(0, 2); n = b.tell(); b.seek(max(0, n - 30000)); m = re.findall(rb'\] me (\S+) (\S+) (\S+) looking (\S+) at (\d+)', b.read()); b.close()
    return tuple(float(x) for x in m[-1]) if m else None
def words(w): open(R + '/kbm.txt', 'w').write(w)
def leg(x, y, limit, extra=''):
    words('goto/%g/%g %s' % (x, y, extra)); t = time.time()
    while time.time() - t < limit:
        time.sleep(.25); p = me()
        if p and math.hypot(p[0] - x, p[1] - y) < .9: return True
    return False
def hold(w, s): words(w); time.sleep(s); words('')
# wait until the player answers to the keys: the level opens with a walk of its own
t = time.time(); p0 = me()
while time.time() - t < 40:
    words('goto/-46/262'); time.sleep(.5); p = me()
    if p and p0 and p[1] > 251.5: break
begin = time.time(); first = me(); done = 0
A = [(-46, 262, 5), (-37.6, 271.2, 5), (-37.8, 277.6, 4), (-33.7, 278.7, 4), (-32.5, 286.5, 5), (-35, 288.5, 3)]
plan = []
for lap in range(20):
    plan += [('leg',) + a for a in A] + [('hold', 'look/700/0', 1.2), ('hold', 'mouse1', 1.0), ('hold', 'look/-700/0 mouse1', 1.2), ('hold', 'mouse2', 1.0), ('hold', 'look/0/150', .4), ('hold', 'look/0/-150', .4)]
    plan += [('leg',) + a for a in reversed(A[:-1])] + [('hold', 'look/-900/0', 1.0), ('hold', 'mouse1', .8), ('hold', 'look/900/0', 1.0), ('leg', -46, 255, 4), ('hold', 'r', .2)]
for step in plan:
    if time.time() - begin > total: break
    if step[0] == 'leg': done += leg(*step[1:])
    else: hold(step[1], step[2])
words(''); p = me(); print('route: began %.1f s after loading, %d legs reached in %.0f s, ended at %.1f %.1f' % (0 if not first else 0, done, time.time() - begin, p[0], p[1]))
print('BEGIN_NS %d END_NS %d' % (first[4], p[4]))
