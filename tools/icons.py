#!/usr/bin/env python3
"""Make the three app icons and build/pictures/icons.png from a title run.
The title run is made by tools/icons.sh, which sets PK_TEXDUMP, PK_SHOTS and PK_DRAWLOG.
"""
import struct, zlib, math, os, re, subprocess, sys

def read_png(path):
    d = open(path, 'rb').read(); i = 8; w = h = ct = 0; idat = b''
    while i < len(d):
        n = struct.unpack('>I', d[i:i+4])[0]; t = d[i+4:i+8]; c = d[i+8:i+8+n]; i += 12 + n
        if t == b'IHDR': w, h, bd, ct, _, _, _ = struct.unpack('>IIBBBBB', c)
        elif t == b'IDAT': idat += c
        elif t == b'IEND': break
    bpp = {2: 3, 6: 4}[ct]; raw = zlib.decompress(idat); rows = []; prev = bytearray(w*bpp); p = 0
    for y in range(h):
        f = raw[p]; p += 1; line = bytearray(raw[p:p+w*bpp]); p += w*bpp
        for x in range(len(line)):
            a = line[x-bpp] if x >= bpp else 0; b = prev[x]; c = prev[x-bpp] if x >= bpp else 0
            if f == 1: line[x] = (line[x] + a) & 255
            elif f == 2: line[x] = (line[x] + b) & 255
            elif f == 3: line[x] = (line[x] + ((a + b) >> 1)) & 255
            elif f == 4:
                pa = abs(b-c); pb = abs(a-c); pc = abs(a+b-2*c)
                pr = a if pa <= pb and pa <= pc else (b if pb <= pc else c)
                line[x] = (line[x] + pr) & 255
        rows.append(bytes(line)); prev = line
    out = bytearray()
    for row in rows:
        if bpp == 4: out += row
        else:
            for x in range(0, len(row), 3): out += bytes((row[x], row[x+1], row[x+2], 255))
    return w, h, out

def write_png(path, w, h, rgba):
    raw = bytearray()
    for y in range(h):
        raw.append(0); raw += rgba[y*w*4:(y+1)*w*4]
    def chunk(t, data): return struct.pack('>I', len(data)) + t + data + struct.pack('>I', zlib.crc32(t + data) & 0xffffffff)
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(bytes(raw), 6)) + chunk(b'IEND', b''))

def read_tex(path):
    d = open(path, 'rb').read(); w, h, pitch, fmt = struct.unpack('<4I', d[:16]); px = d[16:]
    if fmt != 21: raise SystemExit('unexpected texture format %d in %s' % (fmt, path))
    out = bytearray(w*h*4)
    for y in range(h):
        row = px[y*pitch:y*pitch+w*4]
        for x in range(w):
            b, g, r, a = row[x*4:x*4+4]
            # the dump's rows are bottom-up; flip them so the logo is upright
            o = ((h - 1 - y) * w + x) * 4
            out[o:o+4] = bytes((r, g, b, a))
    return w, h, out

def read_shot(path):
    d = open(path, 'rb').read(); w, h = struct.unpack('<II', d[:8]); px = d[8:]
    out = bytearray(w*h*4)
    for y in range(h):
        for x in range(w):
            b, g, r, a = px[(y*w+x)*4:(y*w+x)*4+4]
            out[(y*w+x)*4:(y*w+x)*4+4] = bytes((r, g, b, 255))
    return w, h, out

def scaled(src, w, h, dw, dh):
    out = bytearray(dw*dh*4)
    for y in range(dh):
        sy = (y + 0.5) * h / dh - 0.5; y0 = max(0, min(h-1, int(math.floor(sy)))); y1 = min(h-1, y0+1); fy = max(0.0, sy-y0)
        for x in range(dw):
            sx = (x + 0.5) * w / dw - 0.5; x0 = max(0, min(w-1, int(math.floor(sx)))); x1 = min(w-1, x0+1); fx = max(0.0, sx-x0)
            acc = [0.0, 0.0, 0.0, 0.0]
            for yy, wy in ((y0, 1-fy), (y1, fy)):
                for xx, wx in ((x0, 1-fx), (x1, fx)):
                    o = (yy*w+xx)*4; ww = wx*wy; a = src[o+3]
                    acc[0] += src[o]*a*ww; acc[1] += src[o+1]*a*ww; acc[2] += src[o+2]*a*ww; acc[3] += a*ww
            o = (y*dw+x)*4
            if acc[3] > 0:
                out[o] = int(acc[0]/acc[3]+0.5); out[o+1] = int(acc[1]/acc[3]+0.5); out[o+2] = int(acc[2]/acc[3]+0.5)
            out[o+3] = min(255, int(acc[3]+0.5))
    return out

def composite(dst, dw, dh, src, sw, sh, center_x, center_y, fitw, fith):
    s = min(fitw / sw, fith / sh); nw = max(1, int(round(sw*s))); nh = max(1, int(round(sh*s)))
    p = scaled(src, sw, sh, nw, nh); ox = int(center_x - nw/2); oy = int(center_y - nh/2)
    for y in range(nh):
        for x in range(nw):
            o = (y*nw+x)*4; a = p[o+3]
            if a == 0: continue
            dx = ox+x; dy = oy+y
            if dx < 0 or dx >= dw or dy < 0 or dy >= dh: continue
            d = (dy*dw+dx)*4; da = dst[d+3]; na = a + da*(255-a)//255
            if na == 0: continue
            for k in range(3): dst[d+k] = (p[o+k]*a + dst[d+k]*da*(255-a)//255)//na
            dst[d+3] = na

def rounded_square(rgb, w=1024, margin=100, radius=185):
    out = bytearray(w*w*4); x0 = margin; x1 = w-margin-1
    for y in range(w):
        for x in range(w):
            if x < x0 or x > x1 or y < x0 or y > x1: continue
            cx = min(max(x, x0+radius), x1-radius); cy = min(max(y, x0+radius), x1-radius)
            if (x-cx)**2 + (y-cy)**2 <= radius*radius:
                o = (y*w+x)*4; out[o:o+4] = bytes((rgb[0], rgb[1], rgb[2], 255))
    return out

def plain_wood(w=1024, h=1024):
    out = bytearray(w*h*4)
    boards = 5; bw = w / boards
    for y in range(h):
        for x in range(w):
            b = int(x / bw); xf = x - b*bw
            seam = min(xf, bw-1-xf); dark = 1.0 if seam < 5 else 0.90 + 0.10*min(1.0, seam/24.0)
            grain = 0.5 + 0.5*math.sin(x*0.055 + y*0.009 + b*1.7) * math.sin(y*0.021 + b*0.8)
            grain = 0.92 + 0.08*grain
            base = (145 + 18*b, 88 + 9*b, 44 + 6*b)
            v = dark * grain
            o = (y*w+x)*4; out[o:o+4] = bytes((min(255,int(base[0]*v)), min(255,int(base[1]*v)), min(255,int(base[2]*v)), 255))
    return out

def title_blue(shot, w, h, rgba):
    # The title's blue prompt bar: take the median of the blue pixels in the lower quarter.
    vals = []
    for y in range(int(h*0.72), int(h*0.86), 3):
        for x in range(int(w*0.18), int(w*0.82), 3):
            o = (y*w+x)*4; r, g, b = rgba[o], rgba[o+1], rgba[o+2]
            if b > r + 20 and b > g + 10 and b > 50: vals.append((r, g, b))
    if not vals: return (48, 64, 120)
    vals.sort(key=lambda c: c[0] + c[1] + c[2]); return vals[len(vals)//2]

def main():
    if len(sys.argv) < 3:
        raise SystemExit('usage: tools/icons.py <title run directory> <output pictures directory>')
    work, outdir = sys.argv[1], sys.argv[2]
    log = open(os.path.join(work, 'title.log'), encoding='utf-8', errors='replace').read()
    # find the 2D logo draw: rhw=1, non-zero texture, square quad
    handle = None
    for line in log.splitlines():
        if not line.startswith('DRAW ') or 'rhw=1' not in line: continue
        m = re.search(r'tex=([0-9a-fA-F]{8})', line)
        if not m or int(m.group(1), 16) == 0: continue
        vs = re.findall(r'\(([-0-9.eE]+),([-0-9.eE]+),0,w\)', line)
        if len(vs) < 3: continue
        xs = [float(a) for a, _ in vs[:4]]; ys = [float(b) for _, b in vs[:4]]
        ww = max(xs) - min(xs); hh = max(ys) - min(ys)
        if ww > 300 and 0.8 < ww/max(hh, 1) < 1.25:
            handle = m.group(1); break
    if not handle: raise SystemExit('could not find the title logo draw in title.log')
    shots = [f for f in os.listdir(os.path.join(work, 'shots')) if f.endswith('.raw')]
    if not shots: raise SystemExit('the title run made no title shot')
    tw, th, shot = read_shot(os.path.join(work, 'shots', sorted(shots)[0]))
    lw, lh, logo = read_tex(os.path.join(work, 'tex', handle + '.raw'))
    blue = title_blue(shot, tw, th, shot)
    os.makedirs(outdir, exist_ok=True)
    idir = os.path.join(outdir, 'icons'); os.makedirs(idir, exist_ok=True)
    for name in ('1', '2', '3'):
        c = bytearray(1024*1024*4)
        if name == '1': c[:] = rounded_square(blue)
        elif name == '2': c[:] = rounded_square((0, 0, 0)); c = bytearray(rounded_square((0, 0, 0)))
        if name == '2':
            # put the wood inside the rounded square
            base = plain_wood(); m = rounded_square((255, 255, 255))
            for i in range(1024*1024):
                if m[i*4+3]: c[i*4:i*4+4] = base[i*4:i*4+4]
        if name in ('1', '2'):
            composite(c, 1024, 1024, logo, lw, lh, 512, 512, 824*0.8, 824*0.8)
        elif name == '3':
            composite(c, 1024, 1024, logo, lw, lh, 512, 512, 1024*0.8, 1024*0.8)
        write_png(os.path.join(idir, name + '.png'), 1024, 1024, c)
        iset = os.path.join(work, 'iconset-' + name + '.iconset'); subprocess.run(['rm', '-rf', iset]); os.makedirs(iset)
        for size, pairs in ((16, ['16x16']), (32, ['16x16@2x', '32x32']), (64, ['32x32@2x']), (128, ['128x128']),
                            (256, ['128x128@2x', '256x256']), (512, ['256x256@2x', '512x512']), (1024, ['512x512@2x'])):
            tmp = os.path.join(work, 'icon-%s-%d.png' % (name, size))
            subprocess.run(['sips', '-z', str(size), str(size), os.path.join(idir, name + '.png'), '--out', tmp],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
            for p in pairs: subprocess.run(['cp', tmp, os.path.join(iset, 'icon_%s.png' % p)], check=True)
        subprocess.run(['iconutil', '-c', 'icns', iset, '-o', os.path.join(idir, name + '.icns')], check=True)
    # icons.png: three icon versions plus the title-screen shot, all at 1024, and the 64 icons below.
    scale_title = scaled(shot, tw, th, 1024, 1024 * th // tw)
    W = 4*1024 + 5*40; H = 1024 + 40 + 64 + 40
    sheet = bytearray(W*H*4)
    for y in range(H):
        for x in range(W): sheet[(y*W+x)*4:(y*W+x)*4+4] = b'\xf2\xf2\xf2\xff'
    for col, name in enumerate(('1', '2', '3')):
        _, _, big = read_png(os.path.join(idir, name + '.png'))
        x0 = 40 + col*(1024+40)
        for y in range(1024): sheet[((y)*W+x0)*4:((y)*W+x0+1024)*4] = big[y*1024*4:(y+1)*1024*4]
        small = scaled(big, 1024, 1024, 64, 64)
        for y in range(64): sheet[((1024+80+y)*W+x0)*4:((1024+80+y)*W+x0+64)*4] = small[y*64*4:(y+1)*64*4]
    x0 = 40 + 3*(1024+40); oy = (1024 - (1024 * th // tw))//2
    for y in range(1024 * th // tw): sheet[((oy+y)*W+x0)*4:((oy+y)*W+x0+1024)*4] = scale_title[y*1024*4:(y+1)*1024*4]
    write_png(os.path.join(outdir, 'icons.png'), W, H, sheet)
    print('made icons %d x %d, logo texture %s, blue %s' % (W, H, handle, blue))

if __name__ == '__main__':
    main()
