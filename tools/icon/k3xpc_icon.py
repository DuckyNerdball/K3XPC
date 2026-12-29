# K3XPC's icon from the lettering: icon.py LETTERING OUTDIR. 48 and up: K3 over XPC with the rust; 40 and below: the same in plain orange, larger in its square
import sys, numpy as np
from collections import deque
from PIL import Image, ImageDraw, ImageFilter
src, out = sys.argv[1:3]; im = Image.open(src).convert('RGBA'); a = np.asarray(im).copy()
# the letters' pieces: parts that hang together (K's leg and the 3 overlap in columns, and so do 3 and X)
q = 2; m = a[::q, ::q, 3] > 60; lab = np.zeros(m.shape, int); boxes = []
for y, x in zip(*np.where(m)):
    if lab[y, x]: continue
    n = len(boxes) + 1; lab[y, x] = n; d = deque([(y, x)]); b = [x, y, x, y, 0]
    while d:
        v, u = d.popleft(); b = [min(b[0], u), min(b[1], v), max(b[2], u), max(b[3], v), b[4] + 1]
        for s, t in ((v+1, u), (v-1, u), (v, u+1), (v, u-1)):
            if 0 <= s < m.shape[0] and 0 <= t < m.shape[1] and m[s, t] and not lab[s, t]: lab[s, t] = n; d.append((s, t))
    boxes.append(b)
big = [i + 1 for i, b in enumerate(boxes) if b[4] > 400]; print([(i, [v * q for v in boxes[i-1][:4]]) for i in big])
def pieces(keep):
    k = Image.fromarray((np.isin(lab, keep) * 255).astype('u1')).resize(im.size, Image.NEAREST).filter(ImageFilter.MaxFilter(5))
    r = a.copy(); r[..., 3] = np.where(np.asarray(k) > 0, r[..., 3], 0); r = Image.fromarray(r); return r.crop(r.getchannel('A').point(lambda v: 255 * (v > 60)).getbbox())
cx = lambda i: (boxes[i-1][0] + boxes[i-1][2]) * q / 2
k3 = pieces([i for i in big if cx(i) < 790]); xpc = pieces([i for i in big if cx(i) >= 790]); print(k3.size, xpc.size)
def plate(n, r, edge):
    s = 4; p = Image.new('L', (n*s, n*s), 0); ImageDraw.Draw(p).rounded_rectangle((0, 0, n*s-1, n*s-1), r*n*s, fill=255); p = p.resize((n, n), Image.LANCZOS)
    g = np.linspace(0, 1, n)[:, None]; c = np.zeros((n, n, 3)); c[:] = (1-g[..., None])*np.array([34, 32, 32]) + g[..., None]*np.array([13, 12, 12]); t = Image.fromarray(c.astype('u1')).convert('RGBA'); t.putalpha(p)
    if edge: # a thin orange frame
        f = Image.new('L', (n*s, n*s), 0); ImageDraw.Draw(f).rounded_rectangle((n*s*.022,)*2 + (n*s*.978,)*2, r*.86*n*s, outline=255, width=int(n*s*.011)); f = f.resize((n, n), Image.LANCZOS); l = Image.new('RGBA', (n, n), (255, 102, 0, 0)); l.putalpha(f.point(lambda v: v*150//255)); t = Image.alpha_composite(t, l)
    return t
def full(n=1024):
    t = plate(n, .15, True); w = int(n*.84); A = k3.resize((w, round(w*k3.height/k3.width)), Image.LANCZOS); B = xpc.resize((w, round(w*xpc.height/xpc.width)), Image.LANCZOS); gap = int(n*.036); y = (n - A.height - gap - B.height)//2
    for p, v in ((A, y), (B, y + A.height + gap)):
        l = Image.new('RGBA', (n, n)); l.paste(p, ((n-w)//2, v)); t = Image.alpha_composite(t, l)
    return t
def small(n): # the whole name as well, but plain orange and nearly from edge to edge; both rows begin and end on whole pixels
    N = n*16; t = plate(N, .14, False); pad = max(1, round(n*.07)); gap = 1 if n < 28 else 2; w = n - 2*pad; h = n - 2*pad - gap - (0 if n < 20 else 2); a1 = round(h*.56); y = (n - h - gap)//2
    l = Image.new('RGBA', (N, N), (255, 106, 8, 0)); g = Image.new('L', (N, N))
    for p, v, k in ((k3, y, a1), (xpc, y + a1 + gap, h - a1)): g.paste(p.getchannel('A').point(lambda c: 255*(c > 60)).resize((w*16, k*16), Image.LANCZOS), (pad*16, v*16))
    l.putalpha(g); return Image.alpha_composite(t, l).resize((n, n), Image.BOX)
F = full(); F.save(out + '/K3XPC_icon_1024.png'); sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256]
def at(n): return small(n) if n <= 40 else F.resize((n, n), Image.LANCZOS).filter(ImageFilter.UnsharpMask(.6, 60, 0) if n < 100 else ImageFilter.UnsharpMask(.5, 20, 0))
imgs = {n: at(n) for n in sizes}; imgs[256].save(out + '/K3XPC.ico', sizes=[(n, n) for n in sizes], append_images=[imgs[n] for n in sizes[:-1]])
s = Image.new('RGB', (1500, 760)); d = ImageDraw.Draw(s); d.rectangle((0, 0, 1500, 380), fill=(32, 32, 32)); d.rectangle((0, 380, 1500, 760), fill=(243, 243, 243))
for y0 in (0, 380):
    x = 20
    for n in (256, 128, 64, 48): s.paste(imgs[n], (x, y0+60), imgs[n]); x += n+24
    for n in (32, 24, 16): s.paste(imgs[n], (x, y0+60), imgs[n]); x += n+16
    x = 660
    for n, z in ((48, 4), (32, 6), (16, 10)): p = imgs[n].resize((n*z, n*z), Image.NEAREST); s.paste(p, (x, y0+130), p); x += n*z+20
s.save(out + '/sheet.png')
