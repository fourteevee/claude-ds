#!/usr/bin/env python3
"""pmd_rescue through tool_cli, on made-up saves. The layout and passwords here are a second
implementation; both were checked against the games in an emulator."""
import json, os, random, re, shutil, struct, subprocess, sys
tool, tmp = sys.argv[1], sys.argv[2]
root = os.path.join(tmp, 'rescuetest') + '/'
fails = 0
def ok(c, what, info=''):
    global fails
    fails += not c
    print(('PASS ' if c else 'FAIL ') + what + ('' if c else '  <<' + str(info)[:700] + '>>'))
def run(env=None, **a):
    r = subprocess.run([tool, root, 'pmd_rescue', json.dumps(a)], capture_output=True, text=True, errors='replace', env={**os.environ, **(env or {})})
    if 'ERROR: Address' in r.stderr or 'runtime error' in r.stderr or r.returncode not in (0, 1): ok(False, 'crashed', r.stderr)
    return r.returncode, r.stdout

# ---- passwords, tables read from the C source, code written separately
src = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../source/rescue.c')).read()
nums = lambda n: [int(x, 0) for x in re.findall(r'0x[0-9A-F]+|\d+', re.search(n + r'\[\d+\] = \{(?:\s*//[^\n]*)?(.*?)\};', src, re.S).group(1))]
PLACE, KEY = nums('PLACE'), nums('KEY'); CHARS = '&67NPR89F0+#STXY45MCHJ-K12=%3Q@W'
assert sorted(PLACE) == list(range(54)) and len(KEY) == 256
def crypt(b, s, sign):
    n = (s & 15) + (s >> 4) + 8; d = 1 if s & 1 else -1
    return bytes((v + sign * KEY[(s + d * (i % n)) & 255]) & 255 for i, v in enumerate(b))
def encode(v):
    b = v.to_bytes(32, 'little'); s = sum(x + i + 1 for i, x in enumerate(b)) & 255
    w = int.from_bytes(bytes([s]) + crypt(b, s, 1), 'little'); out = [''] * 54
    for i in range(54): out[PLACE[i]] = CHARS[w >> 5 * i & 31]
    return ' '.join(''.join(out[i:i + 6]) for i in range(0, 54, 6))
def password(m, typ, sky):
    f = [(typ, 4), (m['dun'], 7), (m['floor'], 7)] + ([(m['client'], 24)] if typ == 1 else [])
    f += [(m['id'], 64), (m['lang'], 4), (m['team'], 80)] + ([(0, 20)] if typ != 1 else []) + [(m['id2'], 64), (m['ver'] & 1, 1), (sky, 1)]
    v = p = 0
    for x, n in f: v |= x << p; p += n
    return encode(v)

# ---- saves
SKY = dict(title=b'POKE_DUN_SORA', ver=0x9011416, len=0xB65C, copy=0xC800, info=0x1EA00, mail=0x9C9E * 8 + 32, item=11, vb=2, size=0x20000)
TD = dict(title=b'POKE_DUN_TOKI_YAMI', ver=0x7071712, len=0xDC7C, copy=0x10000, info=0x2E000, mail=0x9A47 * 8, item=10, vb=1, size=0x80000)
GIFT = {'Sky': 387, 'Time/Darkness': 409}      # helper and reward item of the last A-OK, after the 32 mails
def fields(g): return [('type', 4), ('dun', 8), ('floor', 8), ('client', 24), ('time', 64), ('id', 64), ('lang', 4), ('team', 80), ('t1', 288), ('t2', 576), ('arg', 11), ('it', g['item']), ('id2', 64), ('tries', 8), ('flag', 1), ('ver', g['vb'])]
def bits(b, at, n): return int.from_bytes(b[at >> 3:(at + n + 7) >> 3], 'little') >> (at & 7) & (1 << n) - 1
def setbits(b, at, n, v):
    a, e = at >> 3, (at + n + 7) >> 3; w = int.from_bytes(b[a:e], 'little'); m = (1 << n) - 1 << (at & 7)
    b[a:e] = (w & ~m | v << (at & 7)).to_bytes(e - a, 'little')
def mail(g, b, base, k):
    p = base * 8 + g['mail'] + k * sum(n for _, n in fields(g)); r = {}
    for n, l in fields(g): r[n] = bits(b, p, l); p += l
    return r
def setmail(g, b, base, k, m):
    p = base * 8 + g['mail'] + k * sum(n for _, n in fields(g))
    for n, l in fields(g): setbits(b, p, l, m.get(n, 0)); p += l
def seal(b, at, n): struct.pack_into('<I', b, at, sum(struct.unpack_from(f'<{n // 4 - 1}I', b, at + 4)) & 0xffffffff)
def sealed(b, at, n): return struct.unpack_from('<I', b, at)[0] == sum(struct.unpack_from(f'<{n // 4 - 1}I', b, at + 4)) & 0xffffffff
def sos(g, **k): return {**dict(type=1, dun=17, floor=9, client=0xABCDEF, id=0x0123456789ABCDEF, lang=8, team=int.from_bytes(b'Testers'.ljust(10, b'\0'), 'little'), tries=10, ver=g['vb'] == 2 and 2 or 1, id2=0), **k}
def save(g, seed=1, mode=2, state=0xF1207, mails=None, size=None):
    r = random.Random(seed); b = bytearray(r.randbytes(size or g['size']))
    for base in (0, g['copy']):
        if base: b[base:base + g['len']] = b[:g['len']]
        b[base + 4:base + 0x24] = g['title'].ljust(32, b'\0')
        struct.pack_into('<II', b, base + 0x24, g['ver'], 0x11111111); struct.pack_into('<I', b, base + 0x2C, mode)
        for k in range(32): setmail(g, b, base, k, (mails if mails is not None else {0: sos(g)}).get(k, {}))
        seal(b, base, g['len'])
    i = g['info']; b[i + 4:i + 0x24] = g['title'].ljust(32, b'\0'); struct.pack_into('<II', b, i + 0x24, g['ver'], state); seal(b, i, 0x100)
    return b
def put(name, b): p = root + name; os.makedirs(os.path.dirname(p), exist_ok=True); open(p, 'wb').write(b)
def get(name): return open(root + name, 'rb').read()
def fresh():
    shutil.rmtree(root, ignore_errors=True); os.makedirs(root + '_nds/claude'); open(root + '_nds/claude/config.ini', 'w').write('api_key=secret\n')
def backups(): d = root + '_nds/claude/recycle'; return sorted(os.listdir(d)) if os.path.isdir(d) else []
def expect(g, old):         # what the game itself makes of the save
    b = bytearray(old); a = 0 if sealed(old, 0, g['len']) else g['copy']; b[:g['len']] = b[a:a + g['len']]
    m = mail(g, b, 0, 0); setmail(g, b, 0, 0, {**m, 'type': 7})
    setmail(g, b, 0, 1, {**{k: m[k] for k in ('dun', 'floor', 'id', 'lang', 'team', 'id2', 'tries', 'ver')}, 'type': 5, 'flag': 1})
    setbits(b, g['mail'] + 32 * sum(l for _, l in fields(g)), GIFT['Sky' if g is SKY else 'Time/Darkness'], 0)
    seal(b, 0, g['len']); b[g['copy']:g['copy'] + g['len']] = b[:g['len']]
    return bytes(b)

fresh()
sky, td = save(SKY), save(TD, 2, mails={0: sos(TD, dun=3, floor=4, ver=0), 1: dict(type=5, id=5, t1=(1 << 288) - 1, t2=(1 << 576) - 1), 9: dict(type=2, id=77)})
put('PMD/saves/Sky hack.sav', sky); put('Favorites/saves/Dark.sav', td); put('PMD/saves/slot.sav2', save(SKY, 3, size=0x80000))
put('PMD/saves/normal.sav', save(SKY, 4, mode=1, state=0xF1206, mails={})); put('PMD/saves/done.sav', save(SKY, 5, mails={0: sos(SKY, type=7)}))
put('PMD/saves/broken.sav', sky[:0x100] + b'\1' + sky[0x101:0xD000] + b'\1' + sky[0xD001:]); put('Save Backups/old/x.sav', sky)
put('roms/nds/saves/other.sav', random.Random(9).randbytes(0x20000)); put('roms/nds/saves/tiny.sav', b'x'); put('roms/nds/saves/none.sav', b'')
put('roms/nds/saves/short.sav', sky[:0x15000]); put('title/00030004/y.sav', sky); put('a/b/c/d/e/f/g/deep.sav', sky); put('PMD/saves/notes.savx', sky)
before = {n: get(n) for n in ('PMD/saves/normal.sav', 'PMD/saves/done.sav', 'PMD/saves/broken.sav', 'Save Backups/old/x.sav', 'title/00030004/y.sav', 'roms/nds/saves/short.sav')}
rc, t = run(action='list')
line = lambda n: next((l for l in t.split('\n') if l.startswith('/' + n + ' ')), '')
ok(rc == 0 and '8 PMD Explorers saves, 4 waiting' in t and 'confirm' not in t and not backups(), 'list: counts, changes nothing', t)
ok('Explorers of Sky' in line('PMD/saves/Sky hack.sav') and 'team Testers, dungeon number 17, floor 9.' in line('PMD/saves/Sky hack.sav') and password(sos(SKY), 4, 1) in t, 'list: details and password (Sky)', t)
ok('Time/Darkness' in line('Favorites/saves/Dark.sav') and password(sos(TD, dun=3, floor=4, ver=0), 4, 0) in line('Favorites/saves/Dark.sav'), 'list: details and password (Time/Darkness)', t)
ok('no rescue' in line('PMD/saves/normal.sav') and 'already rescued' in line('PMD/saves/done.sav') and 'damaged' in line('PMD/saves/broken.sav') and 'damaged' in line('roms/nds/saves/short.sav') and 'WAITING' in line('PMD/saves/slot.sav2'), 'list: states', t)
ok('backup folder' in line('Save Backups/old/x.sav') and not any(x in t for x in ('other.sav', 'tiny', 'none.sav', 'title/', 'deep.sav', 'savx')), 'list: backups marked, other files left out', t)
rc, t = run(action='solve', env={'DECLINE': '1'}); ok(rc and 'declined' in t and get('PMD/saves/Sky hack.sav') == sky and not backups(), 'declined: nothing changed', t)
rc, t = run(action='solve', path='/PMD/saves/Sky hack.sav')
ok(rc == 0 and '1 save will be changed' in t and get('PMD/saves/Sky hack.sav') == expect(SKY, sky) and get('Favorites/saves/Dark.sav') == td, 'one save: exactly the change of the game', t)
ok(len(backups()) == 1 and get('_nds/claude/recycle/' + backups()[0]) == sky and '/_nds/claude/recycle/' + backups()[0] in t, 'backup is the old save', t)
rc, t = run(action='solve', path='PMD/saves/Sky hack.sav'); ok(rc and 'already rescued' in t and 'confirm' not in t, 'second time: already rescued', t)
s2 = get('PMD/saves/slot.sav2'); rc, t = run(action='solve')
ok(rc == 0 and '2 saves will be changed' in t and get('Favorites/saves/Dark.sav') == expect(TD, td) and get('PMD/saves/slot.sav2') == expect(SKY, s2), 'all: both waiting saves', t)
ok(all(get(n) == d for n, d in before.items()) and len(backups()) == 3, 'all: everything else untouched, backup folder too', t)
rc, t = run(action='solve'); ok(rc and 'No rescue in progress' in t and 'backup folders' in t, 'all again: nothing left', t)
rc, t = run(action='solve', path='/Save Backups'); ok(rc == 0 and get('Save Backups/old/x.sav') == expect(SKY, sky), 'a backup folder that was named is solved', t)
rc, t = run(action='solve', path='/title/00030004/y.sav'); ok(rc and 'Refused' in t and get('title/00030004/y.sav') == sky, 'system folder refused', t)
for a, w in ((dict(action='solve', path='/nope.sav'), 'not exist'), (dict(action='list', path='/roms/nds/saves/other.sav'), 'not a save'), (dict(action='list', path='../x'), 'Invalid'), (dict(action='x'), 'action must'), ({}, 'action must'), (dict(action=3, path=[]), 'action must'), (dict(action='code'), 'required')):
    rc, t = run(**a); ok(rc and w in t, f'refused: {a}', t)

for which, hurt in (('first', 0x500), ('second', 0xC800 + 0x500)):     # power lost while the game saved
    fresh(); b = bytearray(sky); b[hurt] ^= 1; put('s/half.sav', b); rc, t = run(action='solve')
    ok(rc == 0 and get('s/half.sav') == expect(SKY, b), f'{which} copy damaged: works from the other one, both good after', t)
fresh(); b = bytearray(sky); setmail(SKY, b, SKY['copy'], 0, sos(SKY, floor=2)); seal(b, SKY['copy'], SKY['len']); put('s/two.sav', b); rc, t = run(action='solve')
ok(rc == 0 and 'floor 9' in t and get('s/two.sav') == expect(SKY, b), 'copies differ: the one the game loads counts', t)
for n, k in (('quicksave being written', dict(state=0xF1209)), ('normal save with an old SOS', dict(mode=1)), ('SOS not in its place', dict(mails={3: sos(SKY)})), ('SOS and answer', dict(mails={0: sos(SKY), 4: sos(SKY, type=7)}))):
    fresh(); put('a.sav', save(SKY, 6, **k)); rc, t = run(action='solve'); ok(rc and 'No rescue' in t and 'confirm' not in t, 'not solvable: ' + n, t)
b = bytearray(sky); struct.pack_into('<I', b, 0x24, 0x9011417); seal(b, 0, SKY['len']); struct.pack_into('<I', b, 0xC824, 0x9011417); seal(b, 0xC800, SKY['len'])
fresh(); put('a.sav', b); rc, t = run(action='solve'); ok(rc and get('a.sav') == bytes(b), 'unknown save version is not touched', t)
if os.getuid():
    fresh(); put('a.sav', sky); os.chmod(root + 'a.sav', 0o444); rc, t = run(action='solve')
    ok(rc and 'FAILED' in t and 'as it was before' in t and get('a.sav') == sky, 'write error is reported, save as before', t)
    fresh(); put('a.sav', sky); os.makedirs(root + '_nds/claude/recycle'); os.chmod(root + '_nds/claude/recycle', 0o555); rc, t = run(action='solve'); os.chmod(root + '_nds/claude/recycle', 0o755)
    ok(rc and 'backup could not be made' in t and get('a.sav') == sky, 'no backup, no change', t)
fresh()
for i in range(11): put(f'many/{"long name " * 15}{i:02}.sav', save(SKY, 20 + i))
rc, t = run(action='solve'); ok(rc == 0 and '8 saves will be changed' in t and '3 more waiting' in t and t.count('Solved') == 8 and t.count('  team Testers') == 8, 'more than 8: the rest next time, question complete', t)
rc, t = run(action='solve'); ok(rc == 0 and '3 saves will' in t and len(backups()) == 11, 'the rest', t)
fresh(); put('a.sav', save(SKY, 7, mails={0: sos(SKY, team=int.from_bytes(b'\nOK: /x\xe9\x01', 'little') | 0x41 << 72)})); rc, t = run(action='solve')
ok(rc == 0 and '\nOK' not in t, 'a team name cannot add lines to the question', t)

r = random.Random(11); good = 0
for i in range(60):         # SOS password in, A-OK out
    m = dict(dun=r.randrange(128), floor=r.randrange(1, 100), client=r.getrandbits(24), id=r.getrandbits(64), lang=r.randrange(16), team=int.from_bytes(bytes(r.randrange(65, 90) for _ in range(9)) + b'\0', 'little'), id2=0, ver=r.randrange(2)); z = r.randrange(2)
    p = password(m, 1, z); p = r.choice((p, p.replace(' ', ''), p.lower().replace('0', 'o').replace('1', 'i'), p.replace(' ', '\n')))
    rc, t = run(action='code', sos_password=p); good += rc == 0 and password(m, 4, z) in t and f'floor {m["floor"]} ' in t and ('(Sky)' in t) == bool(z)
ok(good == 60, 'SOS password to A-OK password, 60 random ones', good)
p = password(sos(SKY), 1, 1)
for q, w in ((p[:-1], 'shorter'), (p + '7', 'longer'), (p[:-1] + ('7' if p[-1] != '7' else '6'), 'checksum'), (p[:-1] + '!', 'never use'), (p[:-1] + 'é', 'never use'), (password(sos(SKY), 4, 1), 'not an SOS')):
    rc, t = run(action='code', sos_password=q); ok(rc and w in t, 'wrong password: ' + w, t)
fresh()
# a folder that was named: backups below it stay as they are; what was left out is said
fresh(); put('roms/a.sav', sky); put('roms/My Backup/b.sav', sky); put('_nds/claude/recycle/c.sav', sky); rc, t = run(action='solve', path='/roms')
ok(rc == 0 and get('roms/a.sav') == expect(SKY, sky) and get('roms/My Backup/b.sav') == sky, 'folder named: a backup folder in it is left alone', t)
rc, t = run(action='solve', path='/_nds'); ok(rc and get('_nds/claude/recycle/c.sav') == sky and 'confirm' not in t, 'recycle folder is left alone', t)
rc, t = run(action='solve', path='/roms/My Backup/b.sav'); ok(rc == 0 and get('roms/My Backup/b.sav') == expect(SKY, sky), 'a backup named itself is solved', t)
bad = sky[:0x100] + b'\1' + sky[0x101:0xD000] + b'\1' + sky[0xD001:]
fresh(); put('bad.sav', bad); put('a/b/c/d/e/f/g/h/deep.sav', sky); rc, t = run(action='solve'); ok(rc and '1 save is damaged' in t and 'folders were not searched' in t, 'nothing found: says what was not checked', t)
rc, t = run(action='list'); ok(rc == 0 and '1 save is damaged' in t and 'folders were not searched' in t, 'list says it too', t)
rc, t = run(action='solve', path='/a/b/c/d/e/f/g'); ok(rc == 0 and get('a/b/c/d/e/f/g/h/deep.sav') == expect(SKY, sky) and 'not searched' not in t, 'the deep folder can be named', t)
if os.getuid():
    fresh(); put('x/a.sav', sky); os.chmod(root + 'x', 0); rc, t = run(action='solve'); os.chmod(root + 'x', 0o755); ok(rc and 'folders were not searched' in t, 'unreadable folder is mentioned', t)
fresh()
for i in range(41): put(f's/{i:02}.sav', save(SKY, 200 + i, mode=1, state=0, mails={}))
rc, t = run(action='solve'); ok(rc and 'stopped at 40' in t, 'more than 40 saves is mentioned', t)
for g, n in ((SKY, 'Sky'), (TD, 'Time/Darkness')):      # a gift from an earlier rescue
    fresh(); b = save(g, 8); a = g['mail'] + 32 * sum(l for _, l in fields(g)); k = GIFT[n]
    for base in (0, g['copy']): setbits(b, base * 8 + a, k, (1 << k) - 1); seal(b, base, g['len'])
    put('a.sav', b); rc, t = run(action='solve'); c = get('a.sav')
    ok(rc == 0 and c == expect(g, b) and bits(c, a, k) == 0 and bits(c, a + k, 64) == bits(b, a + k, 64) != 0, f'old helper and reward item are cleared, nothing behind them ({n})', t)
for n, k in (('floor 0', dict(floor=0)), ('floor 200', dict(floor=200)), ('no team name', dict(team=0)), ('no ID', dict(id=1))):
    fresh(); b = bytes(save(SKY, 9, mails={0: sos(SKY, **k)})); put('a.sav', b); rc, t = run(action='solve'); ok(rc and get('a.sav') == b and 'confirm' not in t, 'not an SOS of these games: ' + n, t)
fresh()
for i in range(120):        # damaged contents with good checksums, cut files
    g = r.choice((SKY, TD)); b = save(g, 100 + i); base = r.choice((0, g['copy']))
    for _ in range(r.randrange(1, 400)): b[r.choice((base, base + 0x9A00)) + r.randrange(0x20, 0x1c00)] = r.randrange(256)
    if r.random() < .8: seal(b, base, g['len'])
    if r.random() < .2: b = b[:r.randrange(len(b))]
    put(f'f{i // 30}/{i}.sav', b)
for d in range(4): rc, t = run(action='list', path=f'/f{d}'); rc2, t2 = run(action='solve', path=f'/f{d}'); ok(rc == 0 and rc2 in (0, 1), f'random damage, folder {d}', t)
shutil.rmtree(root, ignore_errors=True)
print('rescue:', fails, 'failures'); sys.exit(fails > 0)
