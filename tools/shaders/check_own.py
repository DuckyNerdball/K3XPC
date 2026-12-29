#!/usr/bin/env python3
"""The port's own shaders (runtime/src/gpu/glsl) in each variant of their constants, through spirv-val and AMD's amdllpc.  check_own.py AMDLLPC VULKAN_SDK_BIN BUILD_DIR GFXIP.."""
import concurrent.futures as cf, glob, os, re, struct, subprocess, sys, tempfile

llpc, sdk, build = os.path.abspath(sys.argv[1]), sys.argv[2], sys.argv[3]; ips = sys.argv[4:]; out = tempfile.mkdtemp(); jobs = []; seen = set()
f32 = lambda f: str(f)
for path in glob.glob(build + '/**/*.h', recursive=True) + glob.glob(build + '/**/*.inc', recursive=True):
    for name, words in re.findall(r'static const uint32_t (\w+)\[\] = \{([^}]*)\}', open(path, encoding='utf-8', errors='replace').read()):
        w = [int(x, 0) for x in re.findall(r'0x[0-9a-fA-F]+|\d+', words)]
        if name in seen or not w or w[0] != 0x07230203: continue
        seen.add(name); spv = os.path.join(out, name + '.spv'); open(spv, 'wb').write(struct.pack('<%dI' % len(w), *w))
        ops = {'post_comp': 16, 'post_kz3_comp': 3, 'post_kz3_fx_comp': 18, 'post_kz3_hi_comp': 10}.get(name, 1)  # post.cpp, post_kz3.cpp, post_kz3_plan.h
        for op in range(ops):
            base = ['0:%d' % op] if ops > 1 else []
            if name.startswith('mlaa'): v = [['0:%d' % a, '1:%d' % b] for a in (0, 1) for b in (0, 1)]
            elif name == 'post_kz3_hi_comp': v = [base + ['1:' + f32(s), '2:%d' % n, '3:%d' % d] for s in (1.0, .75) for n in range(1, 7) for d in (0, 1)]
            elif name == 'post_kz3_fx_comp': v = [base + ['1:' + f32(s)] for s in (1.0, .75)]
            elif name == 'post_kz3_comp': v = [base + ['1:%d' % n] for n in (0, 1)]
            elif name == 'post_comp': v = [base + ['1:%d' % n] for n in range(1, 7)]
            else: v = [base]
            for k in v: jobs.append((name, spv, k))


def one(j):
    n, (name, spv, k) = j; o = os.path.join(out, '%d.spv' % n); bad = []
    if k: r = subprocess.run([sdk + '/spirv-opt.exe', '--set-spec-const-default-value=' + ' '.join(k), '--freeze-spec-const', '--fold-spec-const-op-composite', '-O', spv, '-o', o], capture_output=True, text=True); bad += [r.stderr] if r.returncode else []
    else: o = spv
    r = subprocess.run([sdk + '/spirv-val.exe', '--target-env', 'vulkan1.2', '--scalar-block-layout', o], capture_output=True, text=True); bad += ['val: ' + r.stdout + r.stderr] if r.returncode else []
    for ip in ips:
        e = o + '.' + ip; r = subprocess.run([llpc, '-gfxip=' + ip, '-auto-layout-desc', '-o', e, o], capture_output=True, text=True)
        if r.returncode or not os.path.exists(e) or os.path.getsize(e) < 1000: bad.append(ip + ': ' + (r.stdout + r.stderr)[-300:])
    return name, k, bad


n = 0
with cf.ThreadPoolExecutor(int(os.environ.get('JOBS', '10'))) as ex:
    for name, k, bad in ex.map(one, enumerate(jobs)):
        if bad: n += 1; print(name, k, ' | '.join(bad).replace('\n', ' ')[:400])
print('%d own shaders (%s), %d variants, %d failed' % (len(seen), ', '.join(sorted(seen)), len(jobs), n)); sys.exit(n > 0)
