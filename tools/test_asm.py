#!/usr/bin/env python3
"""Checks source/armasm.c against GNU as: random and hand-written instructions."""
import random, subprocess, sys, os, struct
tool, tmp, seed = sys.argv[1], sys.argv[2], int(sys.argv[3]) if len(sys.argv) > 3 else 1
AS = os.environ.get('ARM_PREFIX', 'arm-none-eabi-')
rnd = random.Random(seed); ADDR = 0x02000000; bad = 0
P = lambda n: os.path.join(tmp, n)
def gnu(text, mode):
    open(P('g.s'), 'w').write(f'.syntax unified\n.arch armv5te\n.{mode}\n.text\n' + text)
    r = subprocess.run([AS + 'as', '-o', P('g.o'), P('g.s')], capture_output=True, text=True)
    if r.returncode: return None, r.stderr
    subprocess.run([AS + 'ld', '-Ttext', hex(ADDR), '-e', '0', '-o', P('g.elf'), P('g.o')], check=True, capture_output=True)
    subprocess.run([AS + 'objcopy', '-O', 'binary', P('g.elf'), P('g.bin')], check=True)
    return open(P('g.bin'), 'rb').read(), ''
def mine(text, mode):
    open(P('m.s'), 'w').write(text)
    r = subprocess.run([tool, 'as', P('m.s'), hex(ADDR), mode, P('m.bin')], capture_output=True, text=True)
    return (open(P('m.bin'), 'rb').read(), '') if r.returncode == 0 else (None, r.stdout)
def dis(data, mode):
    open(P('d.bin'), 'wb').write(data)
    return subprocess.run([tool, 'dis', P('d.bin'), hex(ADDR), mode], capture_output=True, text=True, check=True).stdout.splitlines()
def report(*a):
    global bad
    bad += 1
    if bad < 25: print('DIFF', *a)
for mode, sz in (('arm', 4), ('thumb', 2)):
    N = 60000 if sz == 4 else 65536
    vals = [rnd.getrandbits(32) if rnd.random() < .5 else (0xE0000000 | rnd.getrandbits(28)) for _ in range(N)] if sz == 4 else [h for h in range(65536) if h >> 11 not in (0x1D, 0x1E, 0x1F)]
    data = b''.join(struct.pack('<I' if sz == 4 else '<H', v) for v in vals)
    lines = dis(data, mode); assert len(lines) == len(vals)
    known = [(i, l) for i, l in enumerate(lines) if not l.startswith('.')]
    text = '\n'.join(lines) + '\n'
    m, err = mine(text, mode)
    if m is None: report(mode, 'own assembler refused own text:', err); continue
    for i, l in known:
        if m[i * sz:i * sz + sz] != data[i * sz:i * sz + sz]: report(mode, 'round trip', data[i*sz:i*sz+sz][::-1].hex(), l, m[i*sz:i*sz+sz][::-1].hex())
    # GNU as: drop what it refuses (unpredictable register use), keep addresses with fillers
    glines = list(lines)
    for _ in range(12):
        fixed = '\n'.join('b . + (%s - .)' % l.split()[1] if False else l for l in glines)
        g, err = gnu(fixed + '\n', mode)
        if g is not None: break
        for e in err.splitlines():
            p = e.split(':')
            if len(p) > 3 and 'Error' in e: glines[int(p[1]) - 5] = '.word 0' if sz == 4 else '.hword 0'
    if g is None: report(mode, 'gnu as failed', err[:300]); continue
    dropped = sum(a != b for a, b in zip(glines, lines))
    for i, l in known:
        # GNU as drops the halfword bit of blx to a plain number: compare without it
        if sz == 4 and vals[i] >> 24 == 0xFB: continue
        # adds/subs rX, rX, #0-7 has two encodings that do the same
        if sz == 2 and vals[i] >> 10 == 7 and vals[i] & 7 == vals[i] >> 3 & 7: continue
        if sz == 2 and l.startswith('ldmia') and ',' not in l.split('{')[1]: continue       # GNU uses ldr for one register
        if sz == 4 and ', pc, #' in l and l[:3] in ('add', 'sub'): continue                 # GNU may turn these into adr
        if glines[i] == l and g[i * sz:i * sz + sz] != data[i * sz:i * sz + sz]: report(mode, 'GNU differs', data[i*sz:i*sz+sz][::-1].hex(), l, 'gnu', g[i*sz:i*sz+sz][::-1].hex())
    od = subprocess.run([AS + 'objdump', '-D', '-b', 'binary', '-marmv5te'] + (['-Mforce-thumb'] if sz == 2 else []) + [f'--adjust-vma={ADDR:#x}', P('d.bin')], capture_output=True, text=True).stdout.splitlines()
    unknown = []
    for l in od:
        p = l.split('\t')
        if len(p) > 2 and ':' in p[0]:
            i = (int(p[0].strip()[:-1], 16) - ADDR) // sz
            if lines[i].startswith('.') and not any(x in l for x in ('undefined', 'UNPREDICTABLE', '.word', '.short', 'udf')): unknown.append(p[2])
    skip = ('ldc', 'stc', 'cdp', 'mrc2', 'mcr2', 'mrrc', 'mcrr', 'v', 'f', 'cb', 'it', 'cps', 'hlt', 'bkpt', 'setend', 'rev', 'sxt', 'uxt', 'bxns', 'blxns', 'yield', 'wfe', 'wfi', 'sev')
    unknown = [u for u in unknown if u and not u.startswith(skip)]
    print(f'{mode}: {len(known)} of {len(vals)} random words decoded, {dropped} refused by GNU as, {len(unknown)} known only to objdump:', sorted(set(unknown))[:14])
for elf in sys.argv[4:]:      # real programs: every ARM word that decodes must come back unchanged
    for mode, sz in (('arm', 4), ('thumb', 2)):
        code = open(elf, 'rb').read(); code = code[0x200:0x200 + 400000 // 4 * 4]
        L = dis(code, mode); m, err = mine('\n'.join(L) + '\n', mode)
        if m is None: report('real', mode, err); continue
        n = sum(1 for l in L if l.startswith('.'))
        if m != code[:len(m)] or abs(len(m) - len(code)) > 3:
            i = next((i for i in range(len(m)) if m[i] != code[i]), len(m)); report('real', mode, os.path.basename(elf), hex(i), code[i & ~3:(i & ~3) + 4].hex(), m[i & ~3:(i & ~3) + 4].hex())
        print(f'{os.path.basename(elf)} as {mode}: {len(L)} instructions, {n} shown as data')
hand = {'arm': '''start: mov r0, #0x12000000
mov r1, #-1
mvneq r2, r3, lsl #3
add r0, r0, #4
add r0, #4
sub sp, sp, #0x20
cmp r0, #-5
and r1, r1, #0xffffff00
addeqs r1, r2, r3
ldreqb r1, [r2], #1
ldrbeq r1, [r2, #1]!
ldr r3, data
ldr r3, [r4, -r5, lsl #2]
strd r4, r5, [sp, #8]
stmfd sp!, {r4-r7, lr}
ldmfd sp!, {r4-r7, pc}
push {r4}
pop {r4, pc}
adr r0, data
bl start
bne start
blx r3
blx start
bx lr
lsl r1, r2, #4
lsrs r1, r2, r3
mrc p15, 0, r0, c1, c0, 0
mcr p15, 0, r0, c7, c10, 4
swi 0x50000
neg r1, r2
msr cpsr_c, #0x1f
b .
data: .word 0x12345678, start, 'A'
.hword 7
.byte 1, 2
.asciz "hey"
.align 2
''', 'thumb': '''start: movs r0, #1
mov r0, r8
adds r1, r2, #0
adds r0, r3, #1
adds r0, #200
adds r0, r1, r2
add sp, #8
sub sp, sp, #16
add r1, sp, #12
ldr r1, data
ldr r1, [sp, #4]
ldrb r1, [r2, #3]
ldrsh r1, [r2, r3]
lsls r1, r2, #3
lsrs r1, r2
muls r1, r2, r1
cmp r1, r9
cmp r1, #9
negs r1, r2
push {r4-r6, lr}
pop {r4-r6, pc}
stmia r1!, {r2, r3}
bl start
blx astart
beq start
b start
bx lr
swi 5
adr r0, data
nop
.align 2
data: .word 5
astart: .word 6
'''}
for mode, t in hand.items():
    m, e = mine(t, mode); g, e2 = gnu(t.replace('addeqs', 'addseq').replace('ldreqb', 'ldrbeq').replace('negs', 'rsbs').replace('rsbs r1, r2', 'rsbs r1, r2, #0').replace('nop', 'mov r8, r8') if mode == 'thumb' else t.replace('addeqs', 'addseq').replace('ldreqb', 'ldrbeq'), mode)
    if m is None or g is None: report(mode, 'hand-written:', e, e2)
    elif m != g[:len(m)]:
        for i in range(0, len(m), 2):
            if m[i:i+2] != g[i:i+2]: report(mode, 'hand-written at', i, m[i:i+4].hex(), g[i:i+4].hex()); break
print(f'assembler check: {bad} differences'); sys.exit(bad != 0)
