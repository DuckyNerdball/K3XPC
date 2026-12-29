"""Writes the MLAA jobs' images (wws30.bin, wws31.bin: the programs as tools/spurecomp/programs.py cuts them from the EBOOT) into
build/post_kz3, where tests/post_kz3/mlaa_harness.exe and check_mlaa.py look for them. Game data: stays in build/, never in git.
usage: extract_images.py [EBOOT.elf]"""
import os, sys
HERE = os.path.dirname(os.path.abspath(__file__)); PORT = os.path.join(HERE, '..', '..')
sys.path.insert(0, os.path.join(PORT, 'tools', 'spurecomp'))
from programs import scan
eboot = sys.argv[1] if len(sys.argv) > 1 else os.path.join(PORT, '..', 'BCUS98234', 'USRDIR', 'EBOOT.elf')
out = os.path.join(PORT, 'build', 'post_kz3'); os.makedirs(out, exist_ok=True)
for p in scan(eboot):
    if p.name in ('wws30', 'wws31'):
        open(os.path.join(out, p.name + '.bin'), 'wb').write(p.image); print(p.name, hex(len(p.image)))
