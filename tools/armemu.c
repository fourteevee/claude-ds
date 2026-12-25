// ARMv5 emulator for the PC tests: just the instructions source/cc.c emits, and
// strict about everything else. Memory outside the sandbox and the native stack
// is an error, so a missing bounds check shows up as a test failure.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../source/program.h"

unsigned long long g_emu_steps;
unsigned g_emu_max_stack;           // deepest native stack use, in bytes
extern uint32_t g_emu_mem_size;

#define CODE_VA  0x02000000u
#define BASE_VA  0x08000000u
#define STACK_VA 0x0C000000u
#define STACK_SZ 0x20000u
#define HELPER   0xBEEF0000u
#define EXIT_VA  0xEEEE0000u

static const uint32_t *s_code;
static uint8_t *s_base, s_stack[STACK_SZ];
uint32_t g_emu_mem_size;

static void __attribute__((noreturn)) die(const char *m, uint32_t pc, uint32_t v) { printf("ARMEMU: %s at word %u (%08x)\n", m, (pc - CODE_VA) / 4, v); abort(); }

static uint8_t *mem(uint32_t va, uint32_t n, uint32_t pc, int write)
{
    if (va % n) die("unaligned access", pc, va);
    if (va >= STACK_VA && va + n <= STACK_VA + STACK_SZ) return s_stack + (va - STACK_VA);
    if (va == BASE_VA - 4 && !write) { static uint32_t h = HELPER; return (uint8_t *)&h; }
    if (va >= BASE_VA && va + n <= BASE_VA + g_emu_mem_size) return s_base + (va - BASE_VA);
    die("access outside the sandbox", pc, va);
}

static uint32_t ror(uint32_t v, unsigned s) { s &= 31; return s ? v >> s | v << (32 - s) : v; }

uint32_t armemu_run(const uint32_t *entry, uint8_t *base, uint8_t *frame, uint32_t fuel)
{
    extern const uint32_t *g_emu_code;
    uint32_t r[16] = {0};
    int N = 0, Z = 0, Cf = 0, V = 0;
    s_code = g_emu_code ? g_emu_code : entry;
    s_base = base;
    for (int i = 4; i < 9; i++) r[i] = 0x11110000u + (uint32_t)i;
    r[9] = fuel; r[10] = BASE_VA; r[11] = BASE_VA + (uint32_t)(frame - base);
    r[13] = STACK_VA + STACK_SZ; r[14] = EXIT_VA;
    uint32_t pc = CODE_VA + (uint32_t)(entry - s_code) * 4;
    for (;;) {
        if (pc == EXIT_VA) {
            for (int i = 4; i < 9; i++) if (r[i] != 0x11110000u + (uint32_t)i) die("callee-saved register changed", CODE_VA, r[i]);
            if (r[13] != STACK_VA + STACK_SZ || r[11] != BASE_VA + (uint32_t)(frame - base)) die("stack not restored", CODE_VA, r[13]);
            return r[0];
        }
        uint32_t w = s_code[(pc - CODE_VA) / 4], next = pc + 4;
        g_emu_steps++;
        r[15] = pc + 8;
        int cc = (int)(w >> 28), ok;
        switch (cc >> 1) {
            case 0: ok = Z; break; case 1: ok = Cf; break; case 2: ok = N; break; case 3: ok = V; break;
            case 4: ok = Cf && !Z; break; case 5: ok = N == V; break; case 6: ok = !Z && N == V; break; default: ok = 1;
        }
        if (cc < 14 && (cc & 1)) ok = !ok;
        if (cc == 15) die("bad condition", pc, w);
        if (!ok) { pc = next; continue; }
        unsigned rn = w >> 16 & 15, rd = w >> 12 & 15;
        if ((w & 0x0FFFFFD0) == 0x012FFF10) {       // bx / blx
            uint32_t t = r[w & 15];
            if (w & 0x20) r[14] = next;
            if (t == HELPER) {
                if (r[13] & 7) die("stack not 8-byte aligned at a call", pc, r[13]);
                if (STACK_VA + STACK_SZ - r[13] > g_emu_max_stack) g_emu_max_stack = STACK_VA + STACK_SZ - r[13];
                uint32_t a = r[1];
                if (r[0] == 1 || r[0] == 2) a = a - CODE_VA + (uint32_t)(uintptr_t)s_code;   // trap: a code address
                r[0] = prog_helper(r[0], a, r[2]);
                r[1] = 0xDEAD0001; r[2] = 0xDEAD0002; r[3] = 0xDEAD0003; r[12] = 0xDEAD000C;
                if (!(w & 0x20)) die("trap returned", pc, w);
                pc = next;
                continue;
            }
            die("branch to a strange address", pc, t);
        }
        switch (w >> 25 & 7) {
            case 5: if (w >> 24 & 1) r[14] = next; next = pc + 8 + (uint32_t)((int32_t)(w << 8) >> 6); break;
            case 4: {
                uint32_t list = w & 0xFFFF, cnt = (uint32_t)__builtin_popcount(list);
                if (rn != 13 || !(w >> 21 & 1)) die("odd block transfer", pc, w);
                if (w >> 20 & 1) {      // pop
                    if ((w >> 23 & 3) != 1) die("pop mode", pc, w);
                    for (int i = 0; i < 16; i++) if (list >> i & 1) { uint32_t v; memcpy(&v, mem(r[13], 4, pc, 0), 4); r[13] += 4; if (i == 15) next = v; else r[i] = v; }
                } else {
                    if ((w >> 23 & 3) != 2) die("push mode", pc, w);
                    uint32_t a = r[13] -= cnt * 4;
                    if (a < STACK_VA) die("native stack overflow", pc, a);
                    for (int i = 0; i < 16; i++) if (list >> i & 1) { memcpy(mem(a, 4, pc, 1), &r[i], 4); a += 4; }
                }
                break;
            }
            case 2: case 3: {
                uint32_t off = w >> 25 & 1 ? r[w & 15] : w & 0xFFF;
                if ((w >> 25 & 1) && (w & 0xFF0)) die("shifted offset", pc, w);
                if (!(w >> 24 & 1) || (w >> 21 & 1)) die("index mode", pc, w);
                uint32_t a = w >> 23 & 1 ? r[rn] + off : r[rn] - off;
                unsigned sz = w >> 22 & 1 ? 1 : 4;
                if (w >> 20 & 1) { uint32_t v = 0; memcpy(&v, mem(a, sz, pc, 0), sz); r[rd] = v; }
                else memcpy(mem(a, sz, pc, 1), &r[rd], sz);
                break;
            }
            case 0:
                if ((w & 0x0FC000F0) == 0x00000090) {
                    if (rn == (w & 15)) die("mul with Rd == Rm", pc, w);
                    r[rn] = r[w & 15] * r[w >> 8 & 15];
                    break;
                }
                if ((w & 0x90) == 0x90) {
                    uint32_t off = w >> 22 & 1 ? (w >> 4 & 0xF0) | (w & 15) : r[w & 15];
                    if (!(w >> 24 & 1) || (w >> 21 & 1)) die("index mode", pc, w);
                    uint32_t a = w >> 23 & 1 ? r[rn] + off : r[rn] - off;
                    unsigned k = w >> 5 & 3;
                    if (w >> 20 & 1) {
                        if (k == 1) { uint16_t v; memcpy(&v, mem(a, 2, pc, 0), 2); r[rd] = v; }
                        else if (k == 2) r[rd] = (uint32_t)(int32_t)(int8_t)*mem(a, 1, pc, 0);
                        else { int16_t v; memcpy(&v, mem(a, 2, pc, 0), 2); r[rd] = (uint32_t)(int32_t)v; }
                    } else { if (k != 1) die("bad store", pc, w); memcpy(mem(a, 2, pc, 1), &r[rd], 2); }
                    break;
                }
                // fall through
            case 1: {
                uint32_t b, a = r[rn];
                if (w >> 25 & 1) b = ror(w & 255, (w >> 8 & 15) * 2);
                else {
                    uint32_t v = r[w & 15];
                    unsigned ty = w >> 5 & 3, s = w >> 4 & 1 ? r[w >> 8 & 15] & 255 : w >> 7 & 31;
                    int by_reg = w >> 4 & 1;
                    if (!by_reg && !s && ty) die("shift by 0/32", pc, w);
                    if (ty == 0) b = s < 32 ? v << s : 0;
                    else if (ty == 1) b = s < 32 ? v >> s : 0;
                    else if (ty == 2) b = (uint32_t)((int32_t)v >> (s < 32 ? s : 31));
                    else b = ror(v, s);
                }
                unsigned op = w >> 21 & 15;
                uint32_t res; int c = Cf, v = V, wr = 1;
                switch (op) {
                    case 0: res = a & b; break; case 1: res = a ^ b; break;
                    case 2: case 10: res = a - b; c = a >= b; v = (int)(((a ^ b) & (a ^ res)) >> 31); wr = op == 2; break;
                    case 3: res = b - a; break;
                    case 4: case 11: res = a + b; c = res < a; v = (int)((~(a ^ b) & (a ^ res)) >> 31); wr = op == 4; break;
                    case 12: res = a | b; break; case 13: res = b; break; case 14: res = a & ~b; break; case 15: res = ~b; break;
                    default: die("unexpected operation", pc, w);
                }
                if (w >> 20 & 1) { N = (int)(res >> 31); Z = res == 0; Cf = c; V = v; } else if (!wr) die("compare without S", pc, w);
                if (wr) { if (rd == 15) die("write to pc", pc, w); r[rd] = res; }
                break;
            }
            default: die("unexpected instruction", pc, w);
        }
        pc = next;
    }
}
