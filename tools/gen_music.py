#!/usr/bin/env python3
"""Composes and renders the background music of Claude DS (original pieces, no samples).
Every loop is rendered circularly: notes and reverb that ring past the end are added to the
beginning, so there is no seam. Output: sdcard/_nds/claude/music/<name>.cda (IMA ADPCM,
see write_cda) and optional WAVs for listening on a PC: gen_music.py [wav_dir]"""
import os, struct, sys, wave
import numpy as np
SR = 22050
rnd = np.random.default_rng(7)
f = lambda m: 440.0 * 2 ** ((m - 69) / 12)
NAMES = {'C': 0, 'D': 2, 'E': 4, 'F': 5, 'G': 7, 'A': 9, 'B': 11}
def n(s):                       # 'F#4' -> MIDI number
    k = NAMES[s[0]]; r = s[1:]
    while r[0] in '#b': k += 1 if r[0] == '#' else -1; r = r[1:]
    return k + 12 * (int(r) + 1)

class Loop:
    def __init__(s, bpm, beats, swing=0.0):
        s.spb = 60 / bpm; s.beats = beats; s.swing = swing
        s.n = int(round(beats * s.spb * SR / 8)) * 8; s.dry = np.zeros(s.n); s.wet = np.zeros(s.n)
    def at(s, beat):            # swing delays the off-beat eighths
        whole, frac = divmod(beat, 1.0)
        return whole + (frac + s.swing * (frac / .5 if frac <= .5 else (1 - frac) / .5) * .5)
    def add(s, beat, sig, vol, send=.25):
        i = (int(round(s.at(beat) * s.spb * SR)) + np.arange(len(sig))) % s.n
        np.add.at(s.dry, i, sig * vol); np.add.at(s.wet, i, sig * vol * send)
    def finish(s, room=1.6, tone=6500):
        m = int(SR * room); t = np.arange(m) / SR
        ir = rnd.standard_normal(m) * np.exp(-t * 6.9 / room); ir[:int(.012 * SR)] = 0
        ir = np.convolve(ir, np.ones(5) / 5, 'same'); ir /= np.sqrt((ir ** 2).sum())
        k = np.zeros(s.n); np.add.at(k, np.arange(m) % s.n, ir)
        fr = np.fft.rfftfreq(s.n, 1 / SR)
        S = np.fft.rfft(s.dry) + np.fft.rfft(s.wet) * np.fft.rfft(k)
        S *= 1 / np.sqrt(1 + (fr / tone) ** 6) * (fr / 45) ** 2 / (1 + (fr / 45) ** 2)       # gentle top, no rumble
        x = np.fft.irfft(S, s.n); x /= np.percentile(np.abs(x), 99.7)
        x = np.tanh(x * .8) / np.tanh(1.1); return x * .82 / np.abs(x).max()

def env(m, a, d, rel, hold):    # attack, exponential decay, release after hold seconds
    t = np.arange(m) / SR; e = np.minimum(t / a, 1) * np.exp(-t / d)
    r = t > hold; e[r] *= np.exp(-(t[r] - hold) / rel); return e
def T(sec): return np.arange(int(sec * SR)) / SR
def epiano(m, dur, v=1.0):
    t = T(dur + .9); w = 2 * np.pi * f(m) * t
    mod = np.sin(w) * 1.1 * v * np.exp(-t / .9) + np.sin(14 * w) * .10 * v * np.exp(-t / .06) * (f(m) * 14 < 9000)
    return (np.sin(w + mod) + .25 * np.sin(w * 1.003)) * env(len(t), .004, 1.5, .16, dur) * (1 + .10 * np.sin(2 * np.pi * 4.6 * t))
def vibes(m, dur, v=1.0):
    t = T(dur + 2.2); w = 2 * np.pi * f(m) * t
    s = np.sin(w) + .22 * np.sin(4 * w) * np.exp(-t / .22) + .05 * np.sin(10 * w) * np.exp(-t / .04) * (f(m) * 10 < 9000)
    return s * env(len(t), .003, 1.5, .5, dur) * (1 + .16 * np.sin(2 * np.pi * 5.2 * t))
def marimba(m, dur, v=1.0):
    t = T(1.1); w = 2 * np.pi * f(m) * t
    return (np.sin(w) * np.exp(-t / .30) + .28 * np.sin(4 * w) * np.exp(-t / .07) + .05 * np.sin(9.2 * w) * np.exp(-t / .02) * (f(m) * 9 < 9000)) * np.minimum(t / .002, 1)
def kalimba(m, dur, v=1.0):
    t = T(1.8); w = 2 * np.pi * f(m) * t
    return (np.sin(w) * np.exp(-t / .55) + .16 * np.sin(2.01 * w) * np.exp(-t / .3) + .12 * np.sin(5.4 * w) * np.exp(-t / .05) * (f(m) * 5.4 < 9000)) * np.minimum(t / .003, 1)
def bass(m, dur, v=1.0):
    t = T(dur + .25); w = 2 * np.pi * f(m) * t
    return (np.sin(w) + .35 * np.sin(2 * w) * np.exp(-t / .35) + .12 * np.sin(3 * w) * np.exp(-t / .15)) * env(len(t), .006, .9, .05, dur)
def chip(m, dur, v=1.0):        # soft pulse, band-limited: a little like the DS's own menus
    t = T(dur + .5); s = sum(np.sin(2 * np.pi * f(m) * k * t) * np.sin(np.pi * k * .25) / k * np.exp(-(k - 1) * .28) for k in range(1, 12) if f(m) * k < 8000)
    return s * env(len(t), .006, .45, .07, dur)
def pad(m, dur, v=1.0):
    t = T(dur + 1.2); s = sum(np.sin(2 * np.pi * f(m) * r * t + p) for r, p in ((1, 0), (1.004, 1), (.996, 2))) / 3 + .12 * np.sin(4 * np.pi * f(m) * t)
    return s * np.minimum(t / .5, 1) * np.where(t > dur, np.exp(-(t - dur) / .35), 1)
def shaker(m, dur, v=1.0):
    t = T(.09); x = rnd.standard_normal(len(t)); x = np.diff(x, prepend=0); return x * .5 * np.minimum(t / .012, 1) * np.exp(-t / .022)
def brush(m, dur, v=1.0):
    t = T(.22); x = rnd.standard_normal(len(t)); x = np.convolve(x, [.25, .5, .25], 'same'); return x * .5 * np.minimum(t / .02, 1) * np.exp(-t / .06)
def rim(m, dur, v=1.0):
    t = T(.06); return (np.sin(2 * np.pi * 1650 * t) + .5 * np.sin(2 * np.pi * 820 * t)) * np.exp(-t / .010)
def kick(m, dur, v=1.0):
    t = T(.2); return np.sin(2 * np.pi * (52 * t + 1.6 * (1 - np.exp(-t / .02)))) * np.exp(-t / .07) * np.minimum(t / .002, 1)

def play(L, inst, notes, vol, send=.25, start=0, hum=.012):
    """notes: 'pitch[+pitch...]:beats' separated by spaces; '-' is a rest."""
    b = start
    for tok in notes.split():
        if tok == '|': continue
        p, d = tok.split(':'); d = float(d)
        if p != '-':
            for q in p.split('+'):
                v = 1 + rnd.uniform(-.12, .12)
                L.add(b + rnd.uniform(0, hum) / L.spb, inst(n(q), d * L.spb * .92, v), vol * v, send)
        b += d
    return b - start
def hits(L, inst, pattern, vol, step=.5, send=.12, start=0, bars=1, barlen=4):
    for r in range(bars):
        for i, c in enumerate(pattern):
            if c in '123': L.add(start + r * barlen + i * step, inst(0, 0), vol * int(c) / 3 * rnd.uniform(.85, 1.1), send)

def lobby():                    # light bossa nova in F
    L = Loop(104, 64)
    ch = [('F2', 'C3', 'A3+C4+E4+G4'), ('F2', 'C3', 'A3+C4+D4+G4'), ('G2', 'D3', 'Bb3+D4+F4+A4'), ('C3', 'G2', 'Bb3+D4+E4+A4'),
          ('A2', 'E3', 'G3+C4+E4+B4'), ('D3', 'A2', 'F#3+C4+E4+A4'), ('G2', 'D3', 'F3+Bb3+D4+A4'), ('C3', 'G2', 'E3+Bb3+D4+G4'),
          ('F2', 'C3', 'A3+C4+E4+G4'), ('Bb2', 'F3', 'A3+C4+D4+F4'), ('A2', 'E3', 'G3+C4+E4+G4'), ('D3', 'A2', 'F#3+C4+Eb4+A4'),
          ('G2', 'D3', 'F3+Bb3+D4+A4'), ('C3', 'G2', 'E3+A3+D4+G4'), ('F2', 'C3', 'A3+C4+E4+G4'), ('G2', 'C3', 'Bb3+D4+E4+A4')]
    for i, (r, five, v) in enumerate(ch):
        b = i * 4
        play(L, bass, f'{r}:1.5 {five}:.5 {five}:1.5 {r}:.5', .42, .05, b)
        play(L, epiano, (f'{v}:1 -:.5 {v}:.5 -:1 {v}:.5 -:.5' if i % 2 == 0 else f'-:.5 {v}:.5 -:1 {v}:.5 -:.5 {v}:1'), .085, .3, b)
    mel = ('-:1 C5:.5 E5:.5 G5:1.5 E5:.5 | D5:2 C5:1 A4:1 | -:.5 Bb4:.5 D5:.5 F5:.5 A5:1 G5:1 | E5:3 -:1 | -:1 E5:.5 G5:.5 B5:1.5 A5:.5 | F#5:2 E5:1 D5:1 |'
           ' -:.5 D5:.5 F5:.5 A5:.5 G5:1 F5:1 | E5:2.5 -:1.5 | -:1 C5:.5 E5:.5 G5:1.5 A5:.5 | F5:2 D5:1 C5:1 | E5:1.5 G5:.5 C5:2 | Eb5:1.5 D5:.5 C5:1 A4:1 |'
           ' Bb4:1.5 D5:.5 F5:1 A5:1 | G5:1.5 E5:.5 D5:2 | C5:3 -:1 | -:4')
    play(L, vibes, mel, .17, .45)
    hits(L, shaker, '1121112111211121', .10, .25, bars=16); hits(L, rim, '20020020', .05, .5, bars=16); hits(L, rim, '00200200', .0, .5)
    return L.finish(1.5)

def paper():                    # plinky and sparse, closest to the DS's own chat app
    L = Loop(88, 64)
    prog = [('C3', 'G3 E4 B4 E4 G4 E4 B3 E4'), ('A2', 'G3 C4 E4 C4 G4 E4 C4 E4'), ('F2', 'A3 C4 E4 C4 G4 E4 C4 E4'), ('G2', 'A3 C4 D4 C4 G4 D4 B3 D4')]
    alt = [('E3', 'G3 B3 D4 B3 G4 D4 B3 D4'), ('A2', 'G3 C4 E4 C4 B4 E4 C4 E4'), ('D3', 'A3 C4 F4 C4 E4 C4 A3 C4'), ('G2', 'F3 B3 D4 B3 E4 D4 B3 D4')]
    for i, (r, arp) in enumerate(prog + prog + alt + prog):
        play(L, bass, f'{r}:3 -:1', .30, .05, i * 4)
        play(L, kalimba, ' '.join(a + ':.5' for a in arp.split()), .10, .4, i * 4)
    mel = ('G5:1 E5:.5 D5:.5 E5:2 | -:1 C5:.5 D5:.5 E5:1 G5:1 | A5:1.5 G5:.5 E5:2 | D5:3 -:1 | -:4 | G5:.5 A5:.5 B5:1 G5:2 | A5:1 G5:1 E5:1 C5:1 | D5:2 -:2 |'
           ' B5:1.5 A5:.5 G5:2 | -:1 E5:.5 G5:.5 A5:2 | F5:1 E5:1 D5:1 C5:1 | B4:2 D5:2 | G5:1 E5:.5 D5:.5 E5:2 | -:2 C5:1 E5:1 | G5:1 E5:1 D5:2 | -:4')
    play(L, chip, mel, .17, .4)
    hits(L, shaker, '00200020', .05, .5, bars=16)
    return L.finish(1.8, 6000)

def waltz():                    # slow jazz waltz in Bb
    L = Loop(108, 72, swing=.28)
    ch = [('Bb2', 'A3+D4+F4'), ('G2', 'Bb3+D4+F4'), ('C3', 'Bb3+Eb4+G4'), ('F2', 'A3+Eb4+G4'), ('D3', 'A3+C4+F4'), ('G2', 'B3+F4+A4'), ('C3', 'Bb3+D4+G4'), ('F2', 'A3+Eb4+D4'),
          ('Bb2', 'Ab3+D4+G4'), ('Eb3', 'G3+D4+F4'), ('Eb3', 'Gb3+C4+F4'), ('D3', 'F3+C4+E4'), ('G2', 'F3+B3+E4'), ('C3', 'Eb3+Bb3+D4'), ('F2', 'Eb3+A3+D4'), ('Bb2', 'D3+A3+C4'),
          ('Eb3', 'G3+D4+F4'), ('D3', 'F3+C4+E4'), ('C3', 'Eb3+Bb3+D4'), ('Bb2', 'D3+A3+C4'), ('A2', 'Eb3+G3+C4'), ('Ab2', 'C4+Eb4+G4'), ('G2', 'B3+F4+A4'), ('F2', 'A3+Eb4+G4')]
    for i, (r, v) in enumerate(ch):
        play(L, bass, f'{r}:2.5 -:.5', .42, .05, i * 3)
        play(L, epiano, (f'-:1 {v}:.8 -:.2 {v}:.8 -:.2' if i % 2 == 0 else f'-:1.5 {v}:1.3 -:.2'), .095, .3, i * 3)
    mel = ('F5:2 D5:1 | -:1 F5:.5 G5:.5 A5:1 | G5:2 Eb5:1 | C5:3 | -:1 A4:.5 C5:.5 F5:1 | A5:1.5 G5:.5 F5:1 | G5:1 F5:1 D5:1 | C5:2 -:1 |'
           ' D5:1 F5:1 G5:1 | F5:2 D5:1 | Eb5:1 F5:1 Ab5:1 | G5:1 E5:1 C5:1 | B4:1 D5:1 E5:1 | D5:2 Bb4:1 | C5:1 D5:1 F5:1 | D5:2 -:1 |'
           ' G5:2 F5:1 | E5:1 F5:1 A5:1 | G5:1 F5:1 Eb5:1 | D5:2 -:1 | C5:1 Eb5:1 G5:1 | Bb5:2 G5:1 | A5:1 F5:1 D5:1 | C5:2 -:1')
    play(L, vibes, mel, .16, .5)
    hits(L, brush, '203020', .08, .5, bars=24, barlen=3); hits(L, brush, '010001', .05, .5, bars=24, barlen=3)
    return L.finish(1.7, 6000)

def night():                    # slow and warm, almost no melody
    L = Loop(72, 48, swing=.22)
    ch = [('D3', 'F3+A3+C4+E4', 'A4 E5 C5'), ('G2', 'F3+B3+D4+E4', 'B4 D5 E5'), ('C3', 'E3+G3+B3+D4', 'G4 B4 D5'), ('A2', 'E3+G3+C4+E4', 'E5 C5 G4'), ('F2', 'E3+A3+C4+E4', 'A4 C5 G5'), ('E2', 'D3+G3+B3+D4', 'B4 D5 G4')]
    for i, (r, v, m) in enumerate(ch + ch):
        a, b2, c = m.split(); b = i * 4
        play(L, bass, f'{r}:2.5 -:.5 {r}:.5 -:.5', .46, .05, b)
        play(L, epiano, f'{v}:1.8 -:.7 {v}:1.2 -:.3', .11, .35, b)
        play(L, pad, f'{v}:4', .045, .3, b)
        play(L, vibes, (f'-:2 {a}:.5 {b2}:.5 {c}:1' if i < 6 else f'-:.5 {c}:1 {b2}:.5 -:1 {a}:1'), .085, .6, b)
    hits(L, kick, '20000100', .28, .5, bars=12); hits(L, brush, '00200020', .13, .5, bars=12); hits(L, shaker, '11111111', .045, .5, bars=12)
    return L.finish(2.0, 4800)

def marble():                   # interlocking marimba, calm and airy, in D
    L = Loop(96, 64)
    prog = ['D3 A3 D4 F#4 A4 E4', 'B2 A3 D4 F#4 B4 E4', 'G2 B3 D4 F#4 A4 D4', 'A2 A3 D4 E4 B4 E4', 'D3 A3 D4 F#4 A4 E4', 'F#2 A3 C#4 E4 A4 E4', 'G2 B3 D4 F#4 B4 D4', 'E3 B3 D4 G4 B4 F#4']
    for i, c in enumerate(prog + prog):
        r, *a = c.split(); b = i * 4
        play(L, bass, f'{r}:3.5 -:.5', .30, .08, b)
        for k, j in enumerate((0, 2, 1, 3, 4, 2, 0, 3, 1, 4, 2, 3, 0, 2, 4, 1) if i % 4 != 3 else (0, 2, 1, 3, 4, 2, 0, 3, 1, 4, 2, 4, 3, 2, 1, 0)):
            L.add(b + k * .25, marimba(n(a[j]), 0), (.17 if k % 6 == 0 else .10) * rnd.uniform(.85, 1.1), .3)
        play(L, pad, f'{a[0]}+{a[2]}:4', .05, .4, b)
    mel = ('-:4 | F#5:2 E5:2 | D5:3 -:1 | E5:4 | -:4 | A5:2 E5:2 | F#5:1 D5:3 | B4:4 | -:2 A5:2 | F#5:3 E5:1 | D5:2 B4:2 | E5:4 | -:2 F#5:1 A5:1 | C#6:2 A5:2 | B5:1 A5:1 F#5:2 | E5:3 -:1')
    play(L, kalimba, mel, .20, .6)
    return L.finish(2.2, 6200)

STEP = [7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371,
        408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132,
        7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767]
IDX = [-1, -1, -1, -1, 2, 4, 6, 8]
def step(code, p, i):
    s = STEP[i]; d = s >> 3
    if code & 1: d += s >> 2
    if code & 2: d += s >> 1
    if code & 4: d += s
    p = max(p - d, -32767) if code & 8 else min(p + d, 32767)       # like the DS hardware
    return p, max(0, min(88, i + IDX[code & 7]))
def encode(x, p, i):
    out = []
    for v in x:
        d = v - p; c = 8 if d < 0 else 0; d = abs(d); s = STEP[i]
        if d >= s: c |= 4; d -= s
        if d >= s >> 1: c |= 2; d -= s >> 1
        if d >= s >> 2: c |= 1
        p, i = step(c, p, i); out.append(c)
    return out, p, i
def decode(codes, p, i):
    o = []
    for c in codes: p, i = step(c, p, i); o.append(p)
    return o, p, i
def write_cda(path, x):
    """'CDA1', sample rate, data bytes (32-bit each), then the DS's ADPCM data: header
    (predictor, step index) and 4-bit samples. The header is the decoder's state at the end
    of the loop, so jumping back to the start continues as if nothing had happened."""
    v = [int(a) for a in np.round(x * 32767)]
    p, i = v[-1], 40
    for _ in range(3): codes, p2, i2 = encode(v, p, i); done = (p2, i2) == (p, i); p, i = (p, i) if done else (p2, i2)
    codes, pe, ie = encode(v, p, i)
    data = struct.pack('<hH', p, i) + bytes(codes[k] | codes[k + 1] << 4 for k in range(0, len(codes), 2))
    assert len(data) % 4 == 0
    open(path, 'wb').write(b'CDA1' + struct.pack('<II', SR, len(data)) + data)
    dec, _, _ = decode(codes, p, i); dec = np.array(dec)
    seam = abs(dec[0] - pe); err = 10 * np.log10((np.array(v, float) ** 2).mean() / ((dec - v) ** 2).mean())
    return dec, seam, np.abs(np.diff(dec)).max(), err

if __name__ == '__main__':
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    dst = os.path.join(root, 'sdcard/_nds/claude/music'); os.makedirs(dst, exist_ok=True)
    for name, fn in (('Lobby', lobby), ('Paper', paper), ('Waltz', waltz), ('Night', night), ('Marble', marble)):
        x = fn(); dec, seam, mx, err = write_cda(f'{dst}/{name}.cda', x)
        print(f'{name}: {len(x) / SR:.1f} s, {os.path.getsize(f"{dst}/{name}.cda") // 1024} KB, step at the seam {seam} (largest inside {mx}), ADPCM SNR {err:.0f} dB')
        if len(sys.argv) > 1:
            with wave.open(f'{sys.argv[1]}/{name}.wav', 'wb') as w:
                w.setnchannels(1); w.setsampwidth(2); w.setframerate(SR); w.writeframes(dec.astype('<i2').tobytes())
