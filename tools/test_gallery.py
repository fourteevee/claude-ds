#!/usr/bin/env python3
"""JPEG decoder and photo picker (jpeg.c, gallery.c) against Pillow."""
import io, os, random, shutil, subprocess, sys
from PIL import Image, ImageChops, ImageDraw, ImageStat
tool, tmp = sys.argv[1], os.path.join(sys.argv[2], 'gallery')
shutil.rmtree(tmp, ignore_errors=True); os.makedirs(tmp)
fails = 0
def ok(c, what, info=''):
    global fails
    fails += not c
    print(('PASS ' if c else 'FAIL ') + what + ('' if c else '  <<' + str(info)[:600] + '>>'))
def run(*a):
    r = subprocess.run([tool, *map(str, a)], capture_output=True, text=True, errors='replace')
    if 'ERROR: Address' in r.stderr or 'runtime error' in r.stderr or 'LeakSan' in r.stderr or r.returncode not in (0, 1): ok(False, f'{a} crashed', r.stderr)
    return r.returncode, r.stdout
def picture(w, h, seed=1):
    rnd = random.Random(seed)
    im = Image.linear_gradient('L').resize((w, h)); im = Image.merge('RGB', (im, im.transpose(Image.Transpose.FLIP_TOP_BOTTOM), im.point(lambda v: 255 - v // 2)))
    d = ImageDraw.Draw(im)
    for _ in range(25):
        x, y, r = rnd.randrange(w), rnd.randrange(h), rnd.randrange(4, max(5, min(w, h) // 4))
        d.ellipse((x - r, y - r, x + r, y + r), fill=tuple(rnd.randrange(256) for _ in range(3)))
    return im
def diff(a, b, mode='RGB'): return max(ImageStat.Stat(ImageChops.difference(a.convert(mode), b.convert(mode))).mean)
f, out = tmp + '/a.jpg', tmp + '/a.ppm'

for w, h in ((640, 480), (333, 217), (16, 8), (1, 1), (17, 90)):
    for sub in (0, 1, 2):
        for kw in ({'quality': 90}, {'quality': 30, 'restart_marker_blocks': 3}, {'quality': 75, 'optimize': True}):
            picture(w, h).save(f, subsampling=sub, **kw)
            rc, t = run('decode', f, 0, out)
            # Pillow smooths the colours of subsampled pictures, this decoder does not: look at the brightness there.
            e = diff(Image.open(out), Image.open(f), 'L' if sub else 'RGB') if rc == 0 else 999
            ok(e < (0.1 if sub == 0 else 2.5), f'{w}x{h} subsampling {sub} {kw}: mean difference {e:.2f}', t)
im = picture(640, 480); im.save(f, quality=85, subsampling=1)
for s in (1, 2, 3):
    rc, t = run('decode', f, s, out); r = Image.open(out)
    e = diff(r, Image.open(f).reduce(1 << s), 'L')
    ok(r.size == (640 >> s, 480 >> s) and e < 3, f'reduced by {1 << s}: mean difference {e:.2f}', t)
im.convert('L').save(f); run('decode', f, 0, out); e = diff(Image.open(out), Image.open(f)); ok(e < 1.2, f'grey: {e:.2f}')
im.save(f, progressive=True); rc, t = run('decode', f, 0, out); ok(rc == 1 and 'progressive' in t, 'progressive is refused with a reason', t)
im.convert('CMYK').save(f); rc, t = run('decode', f, 0, out); ok(rc == 1 and 'colour' in t, 'CMYK is refused with a reason', t)
open(f, 'wb').write(b'not a picture'); rc, t = run('decode', f, 0, out); ok(rc == 1 and 'not a JPEG' in t, 'other files are refused', t)
im.save(f, quality=85); d = open(f, 'rb').read(); open(f, 'wb').write(d[:len(d) // 2]); rc, t = run('decode', f, 0, out)
top = (0, 0, 640, 150); ok(rc == 0 and diff(Image.open(out).crop(top), im.crop(top)) < 6, 'a cut-off file gives its first part', t)

# As the DSi and phones save them: EXIF data with a preview
def with_exif(im, path, thumb=True, **kw):
    small = io.BytesIO(); im.resize((160, 120)).save(small, 'JPEG'); small = small.getvalue()
    ent = lambda tag, typ, cnt, val: tag.to_bytes(2, 'little') + typ.to_bytes(2, 'little') + cnt.to_bytes(4, 'little') + val.to_bytes(4, 'little')
    ifd1 = 8 + 2 + 12 + 4
    data = b'II*\0' + (8).to_bytes(4, 'little') + b'\1\0' + ent(0x0112, 3, 1, 1) + (ifd1 if thumb else 0).to_bytes(4, 'little')
    at = ifd1 + 2 + 24 + 4
    if thumb: data += b'\2\0' + ent(0x0201, 4, 1, at) + ent(0x0202, 4, 1, len(small)) + b'\0\0\0\0' + small
    im.save(path, exif=b'Exif\0\0' + data + b'SECRETPLACE', comment=b'SECRETNOTE', **kw)
root = tmp + '/sd/'; shots = tmp + '/out'; os.makedirs(shots)
for p in ('DCIM/100NIN02', 'photo', 'pictures/a/b/c/d/e', 'roms', 'downloads'): os.makedirs(root + p)
dsi, big = picture(640, 480, 2), picture(3000, 2000, 3)
with_exif(dsi, root + 'DCIM/100NIN02/HNI_0001.JPG', quality=90, subsampling=1)
with_exif(picture(640, 480, 4), root + 'DCIM/100NIN02/HNI_0002.JPG', quality=90, subsampling=1)
big.save(root + 'photo/phone.jpeg', quality=92)
picture(60, 900, 5).save(root + 'photo/tall.jpg')
im.save(root + 'photo/progressive.jpg', progressive=True)
open(root + 'downloads/broken.jpg', 'wb').write(b'\xff\xd8\xff')
open(root + 'photo/empty.jpg', 'wb').close(); open(root + 'photo/._hidden.jpg', 'wb').write(b'x'); im.save(root + 'roms/other.jpg'); im.save(root + 'photo/a.png')
im.save(root + 'pictures/a/b/c/d/e/deep.jpg')
order = ['photo/phone.jpeg', 'DCIM/100NIN02/HNI_0002.JPG', 'DCIM/100NIN02/HNI_0001.JPG', 'photo/tall.jpg', 'photo/progressive.jpg', 'downloads/broken.jpg']
for i, p in enumerate(order): os.utime(root + p, (2e9 - i * 100,) * 2)
rc, t = run('scan', root, shots); rows = [l.split('|') for l in t.splitlines()]
ok([r[0] for r in rows] == order, 'finds the photos, newest first', t)
if len(rows) == len(order):
    ok([r[1] for r in rows] == ['1', '1', '1', '1', '0', '0'], 'previews', t)
    ok([r[2] != '0' for r in rows] == [True] * 4 + [False] * 2 and 'progressive' in rows[4][3] and rows[5][3], 'loads them, or says why not', t)
    one = open(shots + '/2.jpg', 'rb').read()
    ok(b'SECRET' not in one and b'Exif' not in one, 'EXIF data and comments are not sent')
    ok(ImageChops.difference(Image.open(shots + '/2.jpg'), Image.open(root + order[2])).getbbox() is None, 'a DSi photo is sent as it is')
    s = Image.open(shots + '/0.jpg'); ok(max(s.size) <= 400 and diff(s, big.resize(s.size, Image.Resampling.BOX)) < 6, f'a large photo becomes {s.size}')
    def thumb(k, src):
        px = open(f'{shots}/{k}.thumb', 'rb').read(); a = Image.new('RGB', (72, 54))
        a.putdata([((v - 40) // 36 * 51, (v - 40) // 6 % 6 * 51, (v - 40) % 6 * 51) for v in px])
        w, h = src.size; cw, ch = (h * 4 // 3, h) if w * 3 > h * 4 else (w, w * 3 // 4)
        b = src.crop(((w - cw) // 2, (h - ch) // 2, (w + cw) // 2, (h + ch) // 2)).resize((72, 54), Image.Resampling.BOX)
        return diff(a.reduce(6), b.reduce(6))
    for k, src in ((0, big), (2, dsi), (3, picture(60, 900, 5))): e = thumb(k, src); ok(e < 16, f'preview {k} shows the middle of the picture ({e:.1f})')

# Held sideways or upside down: EXIF orientation 1-8 (the picture shows the same as Pillow makes of it)
from PIL import ImageOps
def oriented(im, path, o, big_endian=False, **kw):
    e = 'big' if big_endian else 'little'
    data = (b'MM\0*' if big_endian else b'II*\0') + (8).to_bytes(4, e) + (1).to_bytes(2, e) + (0x0112).to_bytes(2, e) + (3).to_bytes(2, e) \
        + (1).to_bytes(4, e) + o.to_bytes(2, e) + b'\0\0\0\0\0\0' + b'SECRETPLACE'
    im.save(path, exif=b'Exif\0\0' + data, **kw)
root = tmp + '/turned/'; shots = tmp + '/turned_out'; os.makedirs(root + 'DCIM'); os.makedirs(shots)
names, i = [], 0
for size in ((640, 480), (1600, 1200)):
    for o in range(0, 10):
        n = f'{root}DCIM/{size[0]}_{o}.jpg'; oriented(picture(*size, 7), n, o, o % 2 == 1, quality=92); os.utime(n, (2e9 - i,) * 2); names.append((n, o)); i += 1
rc, t = run('scan', root, shots)
for k, (n, o) in enumerate(names):
    want = ImageOps.exif_transpose(Image.open(n)); got = Image.open(f'{shots}/{k}.jpg'); e = diff(got, want.resize(got.size, Image.Resampling.BOX))
    raw = open(f'{shots}/{k}.jpg', 'rb').read()
    ok(got.width * want.height == got.height * want.width and e < 6 and b'SECRET' not in raw, f'{os.path.basename(n)}: upright, {got.size}, mean difference {e:.2f}')
    e = thumb(k, want); ok(e < 16, f'{os.path.basename(n)}: preview ({e:.1f})')
# More photos than the list holds: the newest stay
root = tmp + '/many/'; shots = tmp + '/many_out'; os.makedirs(root + 'DCIM'); os.makedirs(shots)
for i in range(430):
    n = f'{root}DCIM/{i:04}.jpg'; picture(16, 12, i).save(n); os.utime(n, (1e9 + i // 2 * 10,) * 2)
rc, t = run('scan', root, shots); rows = [l.split('|')[0] for l in t.splitlines()]
ok(rows == [f'DCIM/{i:04}.jpg' for i in range(429, 29, -1)], 'of 430 photos the newest 400 are listed', (len(rows), rows[:3], rows[-3:]))
picture(48, 32).save(f, restart_marker_blocks=2); run('fuzz', f, 4000)
with_exif(picture(48, 32), f, subsampling=2); run('fuzz', f, 4000)
ok(True, 'damaged files')
print(f'gallery: {fails} failures'); sys.exit(bool(fails))
