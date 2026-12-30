"""job_tables.py: writes linux/src/job_tables.inc from generated/spu: for each job program of the EBOOT and each of the sound's (all that are linked for 0x4000), the places among its instructions that hold none (jump tables, padding), as pairs of words {offset from the first instruction / 4, length}.
What the recompiler translated carries its address in a comment. Run again whenever generated/spu was made anew (linux/src/block_copy.cpp)."""
import glob, os, re
o = ['// Made by linux/tools/job_tables.py: {program, instructions, {{place, words} ..}}, in words of 4 bytes']; num = lambda x: int(x.rstrip('uUlL'), 0)
for f in sorted(glob.glob('generated/spu/*_table.cpp')):
    n = os.path.basename(f)[:-10]; m = re.search(r'extern const SpuProgram kSpuProgram_\w+ = \{(.*?)\};', open(f).read(), re.S)[1]; p = [x.strip() for x in re.sub(r'\{[^}]*\}', 'GUID', m).split(',')]
    if num(p[3]) != 0x4000: continue
    at, words = num(p[9]), num(p[10]); code = set()
    for g in glob.glob('generated/spu/%s_[0-9]*.cpp' % n): code |= {(int(x[1], 16) - at) // 4 for x in re.finditer(r'// ([0-9a-f]{5}) \w+', open(g).read())}
    gaps = []
    for w in range(words):
        if w in code: continue
        if gaps and gaps[-1][0] + gaps[-1][1] == w: gaps[-1][1] += 1
        else: gaps.append([w, 1])
    o.append('{ "%s", %d, { %s } },' % (n, words, ', '.join('{ %d, %d }' % tuple(g) for g in gaps)))
open('linux/src/job_tables.inc', 'w', newline='\n').write('\n'.join(o) + '\n'); print(len(o) - 1, 'programs')
