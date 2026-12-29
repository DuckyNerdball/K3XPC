#!/usr/bin/env python3
"""Every module of a folder (KZ_SPV_DUMP) through AMD's own shader compiler, amdllpc of the Radeon GPU Analyzer: does it compile for this chip?

  check_amd.py AMDLLPC FOLDER GFXIP [PARTS PART]      e.g. .../amdllpc.exe build/runs/spv 11.0.0 4 0

Names each module that fails or makes the compiler stop. Game data: neither the modules nor the results may be published.
"""
import concurrent.futures as cf, os, subprocess, sys, tempfile

exe, folder, ip = os.path.abspath(sys.argv[1]), sys.argv[2], sys.argv[3]; parts, part = (int(sys.argv[4]), int(sys.argv[5])) if len(sys.argv) > 5 else (1, 0)
files = sorted(os.listdir(folder))[part::parts]; out = tempfile.mkdtemp()


def one(f):
    o = os.path.join(out, f + '.elf'); p = subprocess.run([exe, '-gfxip=' + ip, '-auto-layout-desc', '-o', o, os.path.join(folder, f)], capture_output=True, text=True, errors='replace'); size = os.path.getsize(o) if os.path.exists(o) else 0
    if size: os.remove(o)
    return f, p.returncode == 0 and size > 1000, (p.stdout + p.stderr)[-300:]


bad = 0
with cf.ThreadPoolExecutor(int(os.environ.get('JOBS', '6'))) as ex:
    for f, ok, text in ex.map(one, files):
        if not ok: bad += 1; print(f, text.replace('\n', ' '))
os.rmdir(out); print('gfxip %s: %d modules, %d failed' % (ip, len(files), bad)); sys.exit(bad > 0)
