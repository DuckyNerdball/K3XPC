# ab.py RUN place|ab: the stretches of a build/ab.sh run. From the log's "placement: 'x' from flip n" or "ab: n from flip n" lines and RUN/frames.bin: fps, 1 % low and GPU use of each
# stretch without its first 100 frames (the first stretch, which begins while the level loads, is left out), then the mean of each setting and the difference.
import sys, re, struct, statistics as st
R = sys.argv[1]; kind = sys.argv[2]; d = open(R + '/frames.bin', 'rb').read(); n = len(d) // 24; fr = [struct.unpack_from('<QQQ', d, i * 24) for i in range(n)]
pat = r"placement: '([^']*)' from flip (\d+)" if kind == 'place' else r"ab: (-?\d+) from flip (\d+)"
sw = [(int(m[2]), m[1]) for m in re.finditer(pat, open(R + '/log.txt', errors='replace').read())]
flip0 = None
for l in open(R + '/log.txt', errors='replace'):
    m = re.search(r'gpu: flip (\d+),', l)
    if m: flip0 = int(m[1])
# frames.bin begins with the first flip of the run, so its index is the flip number less a constant: taken from the last flip the log names against the file's length
res = {}; rows = []
for i in range(len(sw) - 1):
    a, b = sw[i][0] + 100, sw[i + 1][0]
    if b - a < 200 or b > n or i == 0: continue
    dt = sorted((fr[k][0] - fr[k - 1][0]) / 1e6 for k in range(a, b)); avg = sum(dt) / len(dt); low = dt[int(len(dt) * 0.99):]; gpu = (fr[b - 1][1] - fr[a][1]) / (fr[b - 1][0] - fr[a][0])
    draws = sum(fr[k][2] & 0xFFFFFFFF for k in range(a, b)) / (b - a)
    rows.append((sw[i][1], 1000 / avg, 1000 / (sum(low) / len(low)), gpu * 100, draws)); res.setdefault(sw[i][1], []).append(rows[-1])
for r in rows: print("  '%s': %.1f fps, 1%% low %.1f, GPU %.0f %%, %d draws" % r)
ks = list(res)
for k in ks: v = res[k]; print("'%s': %.1f fps on average (%s), 1%% low %.1f, GPU %.0f %%, over %d stretches" % (k, st.mean(x[1] for x in v), ' '.join('%.0f' % x[1] for x in v), st.mean(x[2] for x in v), st.mean(x[3] for x in v), len(v)))
if len(ks) == 2: a, b = (st.mean(x[1] for x in res[k]) for k in ks); print("'%s' against '%s': %+.1f %%" % (ks[1], ks[0], (b / a - 1) * 100))
