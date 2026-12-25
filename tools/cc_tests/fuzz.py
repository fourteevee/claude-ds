#!/usr/bin/env python3
"""Random programs: the on-device compiler (run in the ARM emulator) must agree with GCC."""
import random, subprocess, sys, os
run, shim, tmp, n, seed = sys.argv[1], sys.argv[2], sys.argv[3], int(sys.argv[4]), int(sys.argv[5])
rnd = random.Random(seed)
T = ['int', 'unsigned', 'signed char', 'unsigned char', 'short', 'unsigned short', 'bool']
def const():
    v = rnd.choice([rnd.randint(-5, 300), rnd.getrandbits(32), rnd.getrandbits(16), 1 << rnd.randint(0, 31), 255, 65535, 0xFFFFFFFF, 0x80000000])
    if v < 0: return f'(-{-v})'
    return f'{v}u' if rnd.random() < .5 or v > 0x7fffffff else str(v)
def e(d, lv=True):
    if d <= 0 or rnd.random() < .1:
        return rnd.choice([const(), f'v{rnd.randint(0,6)}', f'g{rnd.randint(0,6)}', f'a[(v{rnd.randint(0,6)}) & 7]', f'b[(g{rnd.randint(0,6)}) & 7]', f'p->f{rnd.randint(0,6)}', f's.f{rnd.randint(0,6)}'])
    k = rnd.random()
    x = lambda: e(d - 1)
    if k < .5: return f'({x()} {rnd.choice(["+","-","*","&","|","^"])} {x()})'
    if k < .58: return f'({x()} {rnd.choice(["<<",">>"])} ({x()} & 31))'
    if k < .64: return f'({x()} {rnd.choice(["/","%"])} (({x()} & 0xffff) | 1))'
    if k < .74: return f'({x()} {rnd.choice(["<",">","<=",">=","==","!="])} {x()})'
    if k < .80: return f'({x()} {rnd.choice(["&&","||"])} {x()})'
    if k < .86: return f'({rnd.choice(["-","~","!"])}{x()})'
    if k < .91: return f'({x()} ? {x()} : {x()})'
    if k < .96: return f'(({rnd.choice(T)}){x()})'
    return f'f({x()}, {x()})'
def lval(): return rnd.choice([f'v{rnd.randint(0,6)}', f'g{rnd.randint(0,6)}', f'a[{e(1)} & 7]', f'b[{e(1)} & 7]', f'p->f{rnd.randint(0,6)}', f's.f{rnd.randint(0,6)}'])
def stmt(d):
    k = rnd.random()
    if k < .45: return f'{lval()} = {e(4)};'
    if k < .7: return f'{lval()} {rnd.choice(["+=","-=","*=","&=","|=","^="])} {e(3)};'
    if k < .74: return f'{lval()} {rnd.choice(["<<=",">>="])} ({e(2)} & 31);'
    if k < .8: return rnd.choice(['{0}++;', '++{0};', '{0}--;', 'v0 = {0}++;', 'g1 = --{0};']).format(lval()) if False else f'{lval()}{rnd.choice(["++","--"])};'
    if d <= 0: return f'v1 ^= {e(3)};'
    if k < .9: return f'if ({e(3)}) {{ {stmt(d-1)} {stmt(d-1)} }} else {{ {stmt(d-1)} }}'
    i = f'i{rnd.randint(0,9999)}'
    return f'for (int {i} = 0; {i} < {rnd.randint(1,6)}; {i}++) {{ {stmt(d-1)} {stmt(d-1)} }}'
def program():
    f = ' '.join(f'{T[i]} f{i};' for i in range(len(T)))
    s = f'typedef struct {{ {f} }} S;\nS gs = {{ 1, 2, 3, 4, 5, 6, 7 }};\nint a[8] = {{ 5, -9, 77 }}; short b[8] = {{ -1, 2, 30000 }};\n'
    s += ''.join(f'{T[i]} g{i} = {rnd.randint(-100,100)};\n' for i in range(len(T)))
    s += 'int f(int x, unsigned y) { return (x ^ (int)(y >> 3)) + (x < 5 ? 3 : (int)y); }\n'
    s += 'int main(void) {\n S s = gs; S *p = &gs;\n' + ''.join(f' {T[i]} v{i} = {const()};\n' for i in range(len(T)))
    s += ''.join(' ' + stmt(2) + '\n' for _ in range(14))
    s += ''.join(f' printf("%d %d %d %d\\n", (int)v{i}, (int)g{i}, (int)s.f{i}, (int)gs.f{i});\n' for i in range(len(T)))
    s += ' for (int i = 0; i < 8; i++) printf("%d %d\\n", a[i], b[i]);\n return 0;\n}\n'
    return s
bad = skipped = 0
for i in range(n):
    src = program(); p = os.path.join(tmp, 'fuzz.c'); open(p, 'w').write(src)
    g = subprocess.run(['gcc', '-w', '-O1', '-fwrapv', '-fsigned-char', '-include', shim, '-o', os.path.join(tmp, 'fuzz_gcc'), p], capture_output=True, text=True)
    if g.returncode: print(g.stderr[:500]); sys.exit('gcc failed')
    want = subprocess.run([os.path.join(tmp, 'fuzz_gcc')], capture_output=True, text=True).stdout + 'exit 0\n'
    got = subprocess.run([run, p], capture_output=True, text=True).stdout
    if 'too complicated' in got: skipped += 1; continue
    if got != want:
        bad += 1; open(os.path.join(tmp, f'fuzz_bad{bad}.c'), 'w').write(src); print('MISMATCH', i, got[-200:] if 'ERROR' in got or 'ARMEMU' in got else '')
        if bad > 3: break
print(f'compiler fuzz: {n} programs, {bad} mismatches, {skipped} skipped')
sys.exit(bad != 0)
