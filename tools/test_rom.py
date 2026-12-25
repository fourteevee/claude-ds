#!/usr/bin/env python3
"""ROM patch tools against an independent reader. Makes a small game with a compressed
program and overlay; real games can be given as extra arguments (only read)."""
import json, os, random, struct, subprocess, sys, shutil
tool, tmp = sys.argv[1], sys.argv[2]
root = os.path.join(tmp, 'romtest') + '/'; shutil.rmtree(root, ignore_errors=True); os.makedirs(root + '_nds/claude'); os.makedirs(root + 'roms')
fails = 0
def ok(c, what):
    global fails
    if not c: fails += 1
    print(('PASS ' if c else 'FAIL ') + what)
def run(name, **a):
    r = subprocess.run([tool, root, name, json.dumps(a)], capture_output=True, text=True, errors='replace')
    if 'ERROR: Address' in r.stderr or 'runtime error' in r.stderr or r.returncode not in (0, 1): ok(False, f'{name} crashed: {r.stderr[:800]}')
    return r.returncode, r.stdout
u32 = lambda b, o: struct.unpack_from('<I', b, o)[0]
def crc16(d):
    c = 0xFFFF
    for x in d:
        c ^= x
        for _ in range(8): c = c >> 1 ^ 0xA001 if c & 1 else c >> 1
    return c
def unblz(d):
    d = bytearray(d); a, inc = struct.unpack('<II', d[-8:]); hdr, enc = a >> 24, a & 0xFFFFFF
    body, plain = d[len(d) - enc:len(d) - hdr], d[:len(d) - enc]
    out, i, total = [], len(body), enc + inc           # out is built back to front
    while i > 0:
        i -= 1; f = body[i]
        for b in range(8):
            if i <= 0: break
            if f << b & 0x80:
                v = body[i - 1] << 8 | body[i - 2]; i -= 2
                for _ in range((v >> 12) + 3): out.append(out[-((v & 0xFFF) + 3)])
            else: i -= 1; out.append(body[i])
    assert len(out) == total, (len(out), total)
    return bytes(plain) + bytes(reversed(out))
def blz(d, plain=0):
    """Simple packer: works on the reversed data, first plain bytes left alone."""
    r = d[plain:][::-1]; out = bytearray(); i = 0; best = None; raw = len(d)
    while i < len(r):
        fpos = len(out); out.append(0)
        for b in range(8):
            if i >= len(r): break
            m, md = 0, 0
            for dist in range(3, min(i, 200) + 1):
                n = 0
                while n < 18 and i + n < len(r) and r[i + n] == r[i + n - dist]: n += 1
                if n > m: m, md = n, dist
            if m >= 3: out[fpos] |= 0x80 >> b; v = (m - 3) << 12 | (md - 3); out += bytes([v >> 8, v & 255]); i += m
            else: out.append(r[i]); i += 1
    body = bytes(out)[::-1]; pad = b'\xff' * (-(plain + len(body)) % 4)
    enc = len(body) + len(pad) + 8
    return d[:plain] + body + pad + struct.pack('<II', (8 + len(pad)) << 24 | enc, len(d) - plain - enc)
class Rom:
    def __init__(s, b):
        s.b = b; h = b[:0x200]; s.h = h
        assert crc16(h[:0x15E]) == struct.unpack_from('<H', h, 0x15E)[0], 'header crc'
        s.a9off, s.a9ram, s.a9n = u32(h, 0x20), u32(h, 0x28), u32(h, 0x2C)
        d = b[s.a9off:s.a9off + s.a9n]; ft = b[s.a9off + s.a9n:s.a9off + s.a9n + 12]; s.footer = ft[:4] == b'\x21\x06\xc0\xde'
        s.par = u32(ft, 4) if s.footer else 0; s.packed = bool(s.par and u32(d, s.par + 0x14))
        if s.packed: n = u32(d, s.par + 0x14) - s.a9ram; d = unblz(d[:n])
        s.a9 = d
        s.a7 = b[u32(h, 0x30):u32(h, 0x30) + u32(h, 0x3C)]
        fo, fn = u32(h, 0x48), u32(h, 0x4C) // 8; s.fat = [struct.unpack_from('<II', b, fo + 8 * i) for i in range(fn)]
        s.files = [b[x:y] for x, y in s.fat]; s.fnt = b[u32(h, 0x40):u32(h, 0x40) + u32(h, 0x44)]
        oo, on = u32(h, 0x50), u32(h, 0x54) // 32; s.ov = []
        for i in range(on):
            e = struct.unpack_from('<8I', b, oo + 32 * i); d = s.files[e[6]]; c = e[7] >> 24 & 1
            s.ov.append((e[1], unblz(d) if c else d, c, e[6], e[2]))
        s.banner = b[u32(h, 0x68):u32(h, 0x68) + 0x840]
def make():
    rnd = random.Random(5); R = 0x02000000
    code = b''.join(struct.pack('<I', rnd.choice([0xE3A00001, 0xE12FFF1E, 0xE1A00000, 0xE5901000 | rnd.randrange(64) * 4])) for _ in range(0x1800))
    lst = 0x5C00; itcm = 0x5000                      # program, then ITCM part, then list
    a9 = bytearray(code[:0x6000]); par = 0x800
    a9[lst:] = struct.pack('<3I', 0x01FF8000, lst - itcm, 0)
    full = bytearray(a9); struct.pack_into('<7I', full, par, R + lst, R + lst + 12, R + itcm, R + lst, R + 0x9000, 0, 0x4000000)
    struct.pack_into('<II', full, par + 0x1C, 0xDEC00621, 0x2106C0DE); full += b'\0' * (-len(full) % 4)
    p = bytearray(blz(bytes(full), 0x4000)); struct.pack_into('<I', p, par + 0x14, R + len(p)); assert unblz(bytes(p))[0x4000:] == bytes(full)[0x4000:]
    ovs = [bytes(code[0x300:0x1300]), bytes(code[0x1000:0x1800])]
    b = bytearray(0x4000); a9off = len(b); b += p; b += struct.pack('<3I', 0xDEC00621, par, 0)
    def add(d): b.extend(b'\xff' * (-len(b) % 0x200)); o = len(b); b.extend(d); return o
    ovt = add(struct.pack('<8I', 0, R + 0x10000, len(ovs[0]), 0, 0, 0, 0, 1 << 24 | len(blz(ovs[0]))) + struct.pack('<8I', 1, R + 0x10000, len(ovs[1]), 0, 0, 0, 1, 0))
    files = [blz(ovs[0]), ovs[1], b'hello world' * 30, bytes(rnd.randrange(256) for _ in range(5000))]
    a7 = add(code[:0x800]); fnt = add(b'\x08\0\0\0\2\0\1\0\0'); fatpos = add(b'\0' * 32); ban = add(b'\1' * 0x840); fat = b''
    for f in files: o = add(f); fat += struct.pack('<II', o, o + len(f))
    b[fatpos:fatpos + 32] = fat; used = len(b); b += b'\xff' * (0x20000 - len(b))
    h = bytearray(0x200); h[:16] = b'TESTGAME\0\0\0\0ATSE'; h[0x14] = 0
    struct.pack_into('<4I', h, 0x20, a9off, R + 0x800, R, len(p)); struct.pack_into('<4I', h, 0x30, a7, 0x2380000, 0x2380000, 0x800)
    struct.pack_into('<6I', h, 0x40, fnt, 9, fatpos, 32, ovt, 64); struct.pack_into('<I', h, 0x68, ban); struct.pack_into('<II', h, 0x80, used, 0x4000)
    struct.pack_into('<H', h, 0x15E, crc16(h[:0x15E])); b[:0x200] = h
    return bytes(b)
def same(a, b, skip_files=(), a9=None):
    return a.a7 == b.a7 and a.fnt == b.fnt and a.banner == b.banner and all(x == y for i, (x, y) in enumerate(zip(a.files, b.files)) if i not in skip_files) and len(a.files) == len(b.files)
def exercise(name, path):
    src = f'/roms/{name}.nds'; os.symlink(os.path.abspath(path), root + src[1:]); before = open(path, 'rb').read(); a = Rom(before)
    # 1) the unpacked data agrees with the independent reader
    addr = a.a9ram + min(len(a.a9), 0x5000) - 0x400
    rc, t = run('read_rom_code', path=src, address=hex(addr), **{'as': 'hex'}, count=16); ok(a.a9[addr - a.a9ram:addr - a.a9ram + 16].hex(' ') in t, f'{name}: arm9 bytes agree')
    # 2) patch the program (inside the packed part when there is one)
    old = a.a9[addr - a.a9ram:][:8]
    rc, t = run('patch_rom', path=src, output=f'/roms/{name} p1.nds', description='test', patches=[{'address': hex(addr), 'region': 'arm9', 'expect': old.hex(), 'mode': 'arm', 'asm': 'mov r0, #7\nbx lr'}])
    ok(rc == 0, f'{name}: arm9 patch ' + ('' if rc == 0 else t))
    b = Rom(open(root + f'roms/{name} p1.nds', 'rb').read()); want = bytearray(a.a9); want[addr - a.a9ram:addr - a.a9ram + 8] = bytes.fromhex('0700a0e31eff2fe1')
    if a.packed: want[a.par + 0x14:a.par + 0x18] = b'\0' * 4
    ok(bytes(want) == b.a9 and not (a.packed and b.packed) and a.footer == b.footer and same(a, b), f'{name}: only the patch changed ({len(before)} -> {len(b.b)} bytes)')
    # 3) overlays: one packed, one plain, in one go with the program
    packed = [i for i, o in enumerate(a.ov) if o[2]]; plain = [i for i, o in enumerate(a.ov) if not o[2] and len(o[1]) > 64]
    ps, exp = [], {}
    for i in packed[:2] + plain[:1]:
        d = bytearray(a.ov[i][1]); ps.append({'address': hex(a.ov[i][0] + 32), 'region': f'overlay {i}', 'expect': bytes(d[32:34]).hex(), 'hex': '01 02 03 04 05 06'}); d[32:38] = bytes(range(1, 7)); exp[i] = bytes(d)
    ps.append({'address': hex(addr), 'region': 'arm9', 'expect': old.hex(), 'mode': 'thumb', 'asm': 'movs r0, #7\nbx lr'})
    rc, t = run('patch_rom', path=src, output=f'/roms/{name} p2.nds', description='test', patches=ps); ok(rc == 0, f'{name}: overlay patches ' + ('' if rc == 0 else t))
    b = Rom(open(root + f'roms/{name} p2.nds', 'rb').read())
    ok(all((exp.get(i, o[1]) == b.ov[i][1]) and o[0] == b.ov[i][0] for i, o in enumerate(a.ov)) and same(a, b, [a.ov[i][3] for i in exp]), f'{name}: overlays right, everything else unchanged ({len(b.b)} bytes)')
    fe = sorted(x for x in b.fat if x[1] > x[0]); ok(all(p[1] <= q[0] for p, q in zip(fe, fe[1:])) and fe[-1][1] <= len(b.b) and u32(b.h, 0x80) <= len(b.b), f'{name}: files do not overlap')
    # 4) refusals
    rc, t = run('patch_rom', path=src, output=f'/roms/{name} p3.nds', description='x', patches=[{'address': hex(addr), 'region': 'arm9', 'expect': 'ff ff ff ff ff', 'hex': '00 00 00 00 00'}]); ok(rc == 1 and 'expected' in t and not os.path.exists(root + f'roms/{name} p3.nds'), f'{name}: wrong original bytes refused')
    rc, t = run('patch_rom', path=src, output=src, description='x', patches=[{'address': hex(addr), 'hex': '00', 'expect': '00'}]); ok(rc == 1 and 'already exists' in t, f'{name}: cannot overwrite')
    ok(open(path, 'rb').read() == before, f'{name}: original untouched')
    for f in ('p1', 'p2'): os.remove(root + f'roms/{name} {f}.nds')
syn = os.path.join(tmp, 'synthetic.nds'); open(syn, 'wb').write(make()); exercise('syn', syn)
rc, t = run('search_rom', path='/roms/syn.nds', hex='1e ff 2f e1', region='overlay 0'); ok('overlay 0 0x0201' in t, 'search finds code in packed parts')
rc, t = run('search_rom', path='/roms/syn.nds', text='hello world', region='file'); ok('68 65 6c 6c 6f' in t, 'search in the raw file')
rc, t = run('read_rom_code', path='/roms/syn.nds', address='0x01ff8010'); ok(rc == 0 and '01ff8010' in t, 'code copied to ITCM is found by its run-time address')
rc, t = run('patch_rom', path='/roms/syn.nds', output='/_nds/x.nds', description='x', patches=[{'address': '0x02000000', 'hex': '00', 'expect': '00'}]); ok(rc == 1 and 'Refused' in t, 'system folder refused')
# the approval dialog: paths first, Claude's words on one line
d = open(syn, 'rb').read(); long = 'g' * 150; shutil.copy(syn, root + f'roms/{long}.nds')
pad = {'address': '0x1F000', 'region': 'file', 'expect': 'ff ff ff ff', 'hex': '11 22 33 44'}
rc, t = run('patch_rom', path=f'/roms/{long}.nds', output=f'/roms/{long} 2.nds', description='x\n/roms/other.nds\n(harmless)' + '\n' * 20, patches=[pad])
q = t[t.index('[confirm]') + 10:].split('\nCreated')[0].split('\n')
ok(rc == 0 and q == ['PATCH GAME (makes a new copy)', '1 change, the original stays as it is', f'/roms/{long}.nds', f'-> /roms/{long} 2.nds', 'Claude says: x /roms/other.nds (harmless)'], 'dialog of patch_rom cannot be forged')
# a patch in the padding behind the game, together with parts that have to be rebuilt
o = Rom(d); ovp = {'address': '0x02010020', 'region': 'overlay 0', 'hex': '01 02 03 04', 'expect': bytes(o.ov[0][1][32:36]).hex()}
a9p = {'address': '0x02004c00', 'region': 'arm9', 'hex': '05 06 07 08', 'expect': bytes(o.a9[0x4c00:0x4c04]).hex()}
for i, ps in enumerate(([pad], [pad, ovp], [pad, a9p], [a9p, ovp, pad], [{**pad, 'address': hex(len(d) - 4)}, a9p, ovp])):
    rc, t = run('patch_rom', path='/roms/syn.nds', output=f'/roms/pad{i}.nds', description='x', patches=ps)
    n = open(root + f'roms/pad{i}.nds', 'rb').read() if rc == 0 else b''
    p = Rom(n) if n else None
    ok(p and n.count(bytes.fromhex('11223344')) == 1 and (ovp not in ps or bytes(p.ov[0][1][32:36]) == b'\1\2\3\4') and (a9p not in ps or bytes(p.a9[0x4c00:0x4c04]) == b'\5\6\7\x08'), f'patch in the padding is kept ({i})' + ('' if rc == 0 else t))
# damaged games must give errors, not crashes
rnd = random.Random(1); base = bytearray(open(syn, 'rb').read())
for i in range(150):
    d = bytearray(base)
    for _ in range(rnd.randint(1, 6)):
        p = rnd.choice([rnd.randrange(0x20, 0x90), rnd.randrange(0x4000, 0x9000), rnd.randrange(len(d))]); d[p] = rnd.randrange(256)
    if i % 5 == 0: d = d[:rnd.randrange(0x200, len(d))]
    struct.pack_into('<H', d, 0x15E, crc16(d[:0x15E])); open(root + 'roms/bad.nds', 'wb').write(d)
    f0 = fails; run('rom_info', path='/roms/bad.nds'); run('search_rom', path='/roms/bad.nds', hex='1e ff 2f e1')
    run('patch_rom', path='/roms/bad.nds', output=f'/roms/bad_out{i}.nds', description='x', patches=[{'address': '0x02004c00', 'region': 'arm9', 'hex': '00 00', 'expect': bytes(Rom(bytes(base)).a9[0x4c00:0x4c02]).hex()}, {'address': '0x02010020', 'region': 'overlay 0', 'hex': '00 00', 'expect': bytes(Rom(bytes(base)).ov[0][1][32:34]).hex()}])
    if fails > f0: break
print('damaged games: no crashes' if fails == 0 else 'see above')
for p in sys.argv[3:]: exercise(os.path.basename(p)[:8].replace(' ', '_'), p)
print(f'ROM tools: {fails} failures'); sys.exit(fails != 0)
