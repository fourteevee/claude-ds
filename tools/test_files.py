#!/usr/bin/env python3
"""download_file and extract_zip through tool_cli (network answers come from fixtures)."""
import hashlib, io, json, os, random, shutil, struct, subprocess, sys, zipfile
tool, tmp = sys.argv[1], sys.argv[2]
fixtures = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'fixtures')
root = os.path.join(tmp, 'filetest') + '/'; shutil.rmtree(root, ignore_errors=True)
os.makedirs(root + '_nds/claude'); os.makedirs(root + 'zips'); open(root + '_nds/claude/config.ini', 'w').write('api_key=secret\n')
fails = 0
def ok(c, what, info=''):
    global fails
    fails += not c
    print(('PASS ' if c else 'FAIL ') + what + ('' if c else '  <<' + str(info)[:600] + '>>'))
def run(name, /, env=None, **a):
    r = subprocess.run([tool, root, name, json.dumps(a)], capture_output=True, text=True, errors='replace', env={**os.environ, **(env or {})})
    if 'ERROR: Address' in r.stderr or 'runtime error' in r.stderr or r.returncode not in (0, 1): ok(False, name + ' crashed', r.stderr)
    return r.returncode, r.stdout
def tree(): return sorted(os.path.relpath(os.path.join(d, f), root) for d, _, fs in os.walk(root) for f in fs)
want = open(fixtures + '/PixelDoodle.nds', 'rb').read(); U = 'https://files.example.org/a/PixelDoodle.nds'

rc, t = run('download_file', url=U, reason='A drawing app\nSITE: github.com')
ok(rc == 0 and open(root + 'downloads/PixelDoodle.nds', 'rb').read() == want, 'download to /downloads', t)
ok('[confirm] RISKY' in t and 'SITE: files.example.org' in t and 'PROGRAM nobody' in t, 'red warning names the site', t)
ok('\nSITE: github.com' not in t, "Claude's reason cannot add lines to the warning", t)
ok(hashlib.sha256(want).hexdigest() in t, 'SHA-256 is reported')
rc, t = run('download_file', url=U); ok(rc and 'already exists' in t and 'confirm' not in t, 'never overwrites', t)
before = tree()
rc, t = run('download_file', url=U, filename='x.nds', env={'DECLINE_RISKY': '1'}); ok(rc and 'declined' in t and tree() == before, 'declined: nothing saved', t)
for u in ('http://files.example.org/PixelDoodle.nds', 'https://localhost/PixelDoodle.nds', 'https://user@a.org/PixelDoodle.nds', 'https://a.org:8443/PixelDoodle.nds', 'ftp://a.org/PixelDoodle.nds', 'https://a.org/'):
    rc, t = run('download_file', url=u); ok(rc and 'confirm' not in t, 'refused: ' + u, t)
for f in ('/_nds/claude', '/title/x', '/sys', '../x', '/hiya'):
    rc, t = run('download_file', url=U, folder=f); ok(rc and 'confirm' not in t, 'refused folder ' + f, t)
rc, t = run('download_file', url=U, folder='/', filename='boot.nds'); ok(tree().count('boot.nds') == 0, 'cannot become /boot.nds', t)
rc, t = run('download_file', url=U, filename='../../_nds/claude/config.ini', folder='/downloads'); ok(open(root + '_nds/claude/config.ini').read() == 'api_key=secret\n', 'file name cannot leave the folder', t)
rc, t = run('download_file', url=U, filename='h.nds', sha256='0' * 64); ok(rc and 'mismatch' in t and not os.path.exists(root + 'downloads/h.nds'), 'wrong SHA-256 removes the file', t)
rc, t = run('download_file', url=U, filename='h.nds', sha256=hashlib.sha256(want).hexdigest()); ok(rc == 0 and 'matches' in t, 'right SHA-256', t)
rc, t = run('download_file', url='https://redirect.example.org/r.nds'); ok(rc == 0 and 'cdn.elsewhere.net' in t, 'redirect to another site asks again', t)
rc, t = run('download_file', url='https://a.org/' + 'x' * 300 + '/PixelDoodle.nds?' + 'd' * 500, filename='long.nds'); ok('more characters' in t, 'long address: says how much is hidden', t)
ok(not any('.part' in f for f in tree()), 'no partial files left')

def dialog(t): return t[t.index('[confirm]') + 10:].split('\nFinished')[0].split('\nERROR')[0].split('\nUnpacked')[0] if '[confirm]' in t else ''
def mk(name, items, method=zipfile.ZIP_DEFLATED):
    with zipfile.ZipFile(root + 'zips/' + name, 'w', method) as z:
        for n, d in items: z.writestr(n, d)
rnd = random.Random(5)
big = b''.join(rnd.choice([b'pattern %d ' % rnd.randrange(50), rnd.randbytes(40), b'\0' * 300]) for _ in range(90000))
far = rnd.randbytes(32768)
mk('good.zip', [('app/a.nds', b'A' * 100), ('app/data/big.bin', big), ('empty.txt', b''), ('app/far.bin', far * 5), ('__MACOSX/x', b'1')])
rc, t = run('extract_zip', path='/zips/good.zip')
g = root + 'zips/good/'
ok(rc == 0 and open(g + 'app/data/big.bin', 'rb').read() == big and open(g + 'app/far.bin', 'rb').read() == far * 5 and os.path.getsize(g + 'empty.txt') == 0 and not os.path.exists(g + '__MACOSX'), f'unpacks ({len(big) >> 20} MB member, 32 KB distances)', t)
rc, t = run('extract_zip', path='/zips/good.zip'); ok(rc and '4 already there' in t, 'second time: nothing to do', t)
mk('long.zip', [('a.txt', b'hi'), ('n' * 300 + '.txt', b'left out')])
rc, t = run('extract_zip', path='/zips/long.zip', to='/long'); ok(rc == 0 and '1 left out' in dialog(t) and 'too long' in dialog(t) and '1 left out' in t[t.rindex('Unpacked'):], 'a member with a name that is too long is reported', t)
rc, t = run('extract_zip', path='/zips/long.zip', to='/long2', only='zzz'); ok(rc and '2 files in the zip' in t and '1 refused' in t, 'also when nothing is unpacked', t)
mk('cut.zip', [('a.txt', b'one'), ('b.txt', b'two'), ('c.txt', b'three')]); d = bytearray(open(root + 'zips/cut.zip', 'rb').read())
d[d.rfind(b'PK\1\2')] ^= 1; open(root + 'zips/cut.zip', 'wb').write(d)
rc, t = run('extract_zip', path='/zips/cut.zip', to='/cut'); ok(rc and 'Damaged zip directory' in t and not os.path.exists(root + 'cut'), 'a damaged file list is an error, not a smaller zip', t)
mk('stored.zip', [('s.bin', big)], zipfile.ZIP_STORED)
rc, t = run('extract_zip', path='/zips/stored.zip', to='/out'); ok(rc == 0 and open(root + 'out/s.bin', 'rb').read() == big, 'stored member', t)
rc, t = run('extract_zip', path='/zips/good.zip', to='/only', only='*.nds'); ok(rc == 0 and [f for f in tree() if f.startswith('only')] == ['only/app/a.nds'], 'only=*.nds', t)
before = tree()
mk('evil.zip', [('../../_nds/claude/config.ini', b'x'), ('..\\up.txt', b'x'), ('_nds/claude/config.ini', b'x'), ('title/00030004/x', b'x'), ('BOOT.NDS', b'x'), ('a/../../b', b'x'), ('c:evil', b'x'), ('_nds /x', b'x')])
rc, t = run('extract_zip', path='/zips/evil.zip', to='/'); ok(rc and tree() == sorted(before + ['zips/evil.zip']), 'paths that leave the folder or hit system files are refused', t)
rc, t = run('extract_zip', path='/zips/good.zip', to='/_nds/TWiLightMenu'); ok(rc and 'confirm' not in t, 'system destination refused', t)
d = bytearray(open(root + 'zips/stored.zip', 'rb').read()); d[5000] ^= 1; open(root + 'zips/crc.zip', 'wb').write(d)
rc, t = run('extract_zip', path='/zips/crc.zip'); ok(rc and 'CRC' in t and not os.path.exists(root + 'zips/crc/s.bin'), 'bad CRC: file removed', t)
rc, t = run('extract_zip', path='/downloads/PixelDoodle.nds', to='/q'); ok(rc and 'zip' in t.lower(), 'not a zip', t)
# a member that unpacks to more than it says
mk('bomb.zip', [('b.bin', b'\0' * 5000000)]); d = bytearray(open(root + 'zips/bomb.zip', 'rb').read())
i = d.rfind(b'PK\1\2'); struct.pack_into('<I', d, i + 24, 1000); open(root + 'zips/bomb.zip', 'wb').write(d)
rc, t = run('extract_zip', path='/zips/bomb.zip'); ok(rc and not os.path.exists(root + 'zips/bomb/b.bin'), 'member larger than declared is stopped', t)
mk('small.zip', [('a.txt', b'hello ' * 200), ('b/c.bin', rnd.randbytes(300)), ('d.txt', b'xyz' * 99)]); base = open(root + 'zips/small.zip', 'rb').read()
f0 = fails; esc = [f for f in tree()]
for k in range(300):
    d = bytearray(base)
    for _ in range(rnd.randrange(1, 6)): d[rnd.randrange(len(d))] = rnd.randrange(256)
    open(root + 'zips/fz.zip', 'wb').write(d); run('extract_zip', path='/zips/fz.zip', to='/fz'); shutil.rmtree(root + 'fz', ignore_errors=True)
ok(fails == f0 and [f for f in tree() if f != 'zips/fz.zip'] == esc, '300 damaged zips: no crash, nothing outside the folder', [f for f in tree() if f not in esc])
# run_program: what the approval dialog says
SRC = 'int main(void) { char b[4]; int n = in_read(0, 0, b, 4); out_write(0, b, n); printf("%d bytes\\n", n); return 0; }'
fake = 'hash\n/downloads/hash.txt\n(only new files; it can touch nothing else)' + '\n' * 12
rc, t = run('run_program', source=SRC, name=fake, input_files=['/downloads/PixelDoodle.nds'], output_files=['/other.bin'])
ok(rc == 0 and open(root + 'other.bin', 'rb').read() == want[:4], 'run_program writes its file', t)
ok(dialog(t).split('\n')[:4] == ['RUN PROGRAM written by Claude', 'It creates:', '/other.bin', '(only new files; it can touch nothing else)'] and '/downloads/hash.txt' not in dialog(t), 'a program name cannot add lines to the dialog', t)
ok(os.path.exists(root + '_nds/claude/programs/hashdownloadshashtxtonlynewfilesitcantou.c') and 'Name: hashdownloads' in t, 'the dialog shows the name the source is saved under', t)
outs = ['/out/' + 'n' * 200 + f'{i}.bin' for i in range(8)]
rc, t = run('run_program', source='int main(void) { return 0; }', output_files=outs)
ok(all(o + '\n' in dialog(t) for o in outs), 'the dialog lists every output file in full', t)
rc, t = run('run_program', source='int main(void) { return 0; }'); ok(rc == 0 and 'confirm' not in t, 'a program without output files needs no approval', t)

print(f'File tools: {fails} failures'); sys.exit(fails != 0)
