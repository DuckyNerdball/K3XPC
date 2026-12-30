#!/bin/sh
# The SPU recompiler (ppurecomp --spu, tools/spurecomp/spu_*.cpp) against the Python scripts it was written from: every file it writes, byte for byte. A change to the recompiler goes into both.
# Usage: same.sh [EBOOT.elf] [options of both: --no-flow, --poison, --verify ...]     EXE=another ppurecomp.exe
# (report.json: the order of its lists and counts comes from a Python set, so it is compared by content)
cd "$(dirname "$0")/../.." || exit 1; X=${EXE:-build/tools/ppurecomp.exe}; case "$1" in ""|--*) E=../BCUS98234/USRDIR/EBOOT.elf;; *) E=$1; shift;; esac
A=build/spu_same_py; B=build/spu_same; mkdir -p $A $B; rm -f $A/* $B/*; python -B tools/spurecomp/spurecomp.py "$E" $A --jobs 8 "$@" > $A.log 2>&1 & "$X" --spu "$E" $B --jobs 8 "$@" > $B.log 2>&1; b=$?; wait $! && [ $b = 0 ] || { tail -3 $A.log $B.log; exit 1; }
python - $A $B <<'P'
import filecmp, json, os, sys
a, b = sys.argv[1:]; x, y = sorted(os.listdir(a)), sorted(os.listdir(b)); bad = sorted(set(x) ^ set(y)) + [f for f in x if f in y and f != 'report.json' and not filecmp.cmp(os.path.join(a, f), os.path.join(b, f), False)]
report = lambda d: [{k: sorted(v) if k == 'unresolved' else v for k, v in p.items()} for p in json.load(open(os.path.join(d, 'report.json')))]; bad += ['report.json'] if report(a) != report(b) else []; print(len(x), 'files,', len(bad), 'different', *bad[:10]); sys.exit(bool(bad))
P
