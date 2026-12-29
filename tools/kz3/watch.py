# watch.py [SECONDS]: once a second, in the running Killzone 3 (read only): who has the controller (the test of the game's joystick update 0x4DC190:
# the owner [0x15FCF80+0x774], or +0x770 when that is 0 or +0x850 is set, against the game's [0x141C030]), and the player profile's motion switch (+0xB6).
import sys, struct, time, os
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'debug'))
from peek import Proc
P = Proc(); u = lambda a: struct.unpack('>I', P.rd(a, 4))[0]; G = 0x15FCF80
for i in range(int(sys.argv[1]) if len(sys.argv) > 1 else 10):
    a, b, c, game = u(G + 0x774), u(G + 0x770), u(G + 0x850), u(0x141C030); top = a if a and not c else b; pr = u(G + 0x77C)
    print('%5ds  owner %08X game %08X -> %s  motion %s' % (i, top, game, 'GAME' if game and top == game else 'menu', P.rd(pr + 0xB6, 1)[0] if pr else '-'), flush=True); time.sleep(1)
