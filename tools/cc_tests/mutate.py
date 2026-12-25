#!/usr/bin/env python3
"""Damaged source must give an error or a sandboxed run, never a crash (ASan, UBSan and the strict emulator watch)."""
import random, subprocess, sys, os, glob
run, tmp, n, seed = sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4])
rnd = random.Random(seed)
srcs = [open(f).read() for f in sorted(glob.glob(os.path.join(os.path.dirname(__file__), '*.c')))]
frag = ['(', ')', '{', '}', '[', ']', '*', '&', '"', "'", '\\', '#define A A\n', 'A', 'struct', 'struct x', 'int', 'unsigned', ';', ',', '->', '.', '=', '0', '4294967295', '-1', '?', ':', 'sizeof', 'case 1:', 'static', '/*', 'typedef', 'main', '[]', '((((((((', '<<', '1000000000', 'void', '%s', 'while(1)', 'enum {', 'return', 'break;', 'continue;', '*(int*)0=1;', 'a[-1]', 'malloc(-1)', 'memset(0,0,-1)']
bad = 0; ran = 0
p = os.path.join(tmp, 'mut.c')
for i in range(n):
    s = rnd.choice(srcs)
    for _ in range(rnd.randint(1, 4)):
        a = rnd.randrange(len(s)); k = rnd.random()
        if k < .4: s = s[:a] + ' ' + rnd.choice(frag) + ' ' + s[a:]
        elif k < .7: s = s[:a] + s[a + rnd.randint(1, 12):]
        else:
            b = rnd.randrange(len(s)); s = s[:a] + s[b:b + rnd.randint(1, 60)] + s[a:]
    open(p, 'w', errors='replace').write(s)
    r = subprocess.run([run, p], capture_output=True, text=True, errors='replace', env=dict(os.environ, MAXSEC='2'))
    if r.returncode not in (0, 99) or 'ARMEMU' in r.stdout or 'runtime error' in r.stderr or 'internal error' in r.stdout:
        bad += 1; open(os.path.join(tmp, f'mut_bad{bad}.c'), 'w').write(s); print('CRASH', i, r.returncode, (r.stdout[-200:] + r.stderr[:600]))
        if bad > 3: break
    ran += r.returncode == 0
print(f'compiler mutation test: {n} programs, {ran} still ran, {bad} crashes')
sys.exit(bad != 0)
