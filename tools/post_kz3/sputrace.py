"""Concrete SPU tracer: runs one function of an SPU program from a local store snapshot (the format tests/post_kz3/mlaa_harness.cpp
writes with MLAA_SNAP, and tools/post/spusym.py reads) and prints every instruction with the value it produced.
It is tools/post/spusym.py with a print after each instruction (patched in at import time, spusym itself is unchanged).
usage: sputrace.py SNAPSHOT [FROM TO]   (hex local store addresses; prints instructions in [FROM, TO), default all)"""
import os, sys, types
HERE = os.path.dirname(os.path.abspath(__file__)); PORT = os.path.join(HERE, '..', '..')
sys.path.insert(0, os.path.join(PORT, 'tools', 'spurecomp'))
src = open(os.path.join(PORT, 'tools', 'post', 'spusym.py')).read()
src = src.replace("            if trace: print('%05X %s' % (pc, n))\n", "")
src = src.replace("            if o is not None: R[T] = o\n",
    "            if o is not None: R[T] = o\n"
    "            if trace and (trace is True or trace[0] <= pc < trace[1]):\n"
    "                from spu_isa import text as _t\n"
    "                print('%05X %-28s %s' % (pc, _t(i), (R[T].b.hex(' ', 4) if o is not None else '')))\n")
assert "R[T].b.hex" in src, 'spusym.py changed: update the patch'
spuconc = types.ModuleType('spuconc'); spuconc.__file__ = os.path.join(PORT, 'tools', 'post', 'spusym.py'); exec(compile(src, 'spusym(trace)', 'exec'), spuconc.__dict__)
Job = spuconc.Job
if __name__ == '__main__':
    lo, hi = (int(sys.argv[2], 16), int(sys.argv[3], 16)) if len(sys.argv) > 3 else (0, 0x40000)
    Job(sys.argv[1], [], trace=(lo, hi))
