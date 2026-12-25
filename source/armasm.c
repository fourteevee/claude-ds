// ARM / Thumb assembler and disassembler: see armasm.h.
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "armasm.h"

static const char *const CC[] = { "eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "" };
static const char *const RN[] = { "r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7", "r8", "r9", "r10", "r11", "r12", "sp", "lr", "pc" };
static const char *const DP[] = { "and", "eor", "sub", "rsb", "add", "adc", "sbc", "rsc", "tst", "teq", "cmp", "cmn", "orr", "mov", "bic", "mvn" };
static const char *const SH[] = { "lsl", "lsr", "asr", "ror" };
static const char *const TALU[] = { "and", "eor", "lsl", "lsr", "asr", "adc", "sbc", "ror", "tst", "neg", "cmp", "cmn", "orr", "mul", "bic", "mvn" };

// ================================================================ assembler

#define MAX_LABELS 64
#define MAX_POOL   64

typedef struct {
    jmp_buf jb;
    char *err; size_t errn;
    char line[200]; const char *p;
    int lineno, pass;
    bool thumb;
    uint32_t base;
    uint8_t *out; size_t len, cap;
    struct { char name[32]; uint32_t v; } lab[MAX_LABELS]; int nlab;
    uint32_t pool[MAX_POOL]; int npool; uint32_t pool_at;
} as_t;
static as_t A;

static void __attribute__((noreturn, format(printf, 1, 2))) fail(const char *fmt, ...)
{
    int n = snprintf(A.err, A.errn, "assembly line %d: ", A.lineno);
    va_list ap;
    va_start(ap, fmt);
    if (n > 0 && (size_t)n < A.errn) vsnprintf(A.err + n, A.errn - (size_t)n, fmt, ap);
    va_end(ap);
    longjmp(A.jb, 1);
}

static uint32_t here(void) { return A.base + (uint32_t)A.len; }
static void out8(uint32_t v) { if (A.len >= A.cap) fail("too much code"); A.out[A.len++] = (uint8_t)v; }
static void out16(uint32_t v) { out8(v); out8(v >> 8); }
static void out32(uint32_t v) { out16(v); out16(v >> 16); }
static void check(bool ok, const char *what) { if (!ok && A.pass == 2) fail("%s", what); }

static bool idch(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '$'; }
static void ws(void) { while (*A.p == ' ' || *A.p == '\t') A.p++; }
static bool acc(char c) { ws(); if (*A.p != c) return false; A.p++; return true; }
static void need(char c) { if (!acc(c)) fail("expected '%c' at '%.20s'", c, A.p); }

static int try_reg(void)
{
    ws();
    const char *s = A.p, *e = s;
    while (idch(*e)) e++;
    size_t l = (size_t)(e - s);
    int r = -1;
    if (l == 2 || l == 3) {
        if ((s[0] | 32) == 'r' && s[1] >= '0' && s[1] <= '9' && (l == 2 || (s[1] == '1' && s[2] >= '0' && s[2] <= '5'))) r = l == 2 ? s[1] - '0' : 10 + s[2] - '0';
        static const struct { const char *n; int r; } alias[] = { { "sp", 13 }, { "lr", 14 }, { "pc", 15 }, { "ip", 12 }, { "fp", 11 }, { "sl", 10 }, { "sb", 9 } };
        for (size_t i = 0; r < 0 && l == 2 && i < sizeof(alias) / sizeof(alias[0]); i++) if (!strncasecmp(s, alias[i].n, 2)) r = alias[i].r;
    }
    if (r >= 0) A.p = e;
    return r;
}
static uint32_t reg(void) { int r = try_reg(); if (r < 0) fail("expected a register at '%.20s'", A.p); return (uint32_t)r; }
static uint32_t lowreg(void) { uint32_t r = reg(); if (r > 7) fail("only r0-r7 can be used here in Thumb code"); return r; }
static bool is_reg(void) { const char *s = A.p; bool r = try_reg() >= 0; A.p = s; return r; }

static uint32_t expr(void);
static uint32_t term(void)
{
    ws();
    if (acc('-')) return 0u - term();
    if (acc('~')) return ~term();
    if (acc('+')) return term();
    if (acc('(')) { uint32_t v = expr(); need(')'); return v; }
    if (*A.p == '\'' && A.p[1] && A.p[2] == '\'') { uint32_t v = (uint8_t)A.p[1]; A.p += 3; return v; }
    if (*A.p >= '0' && *A.p <= '9') {
        char *e;
        unsigned long long v = strtoull(A.p, &e, A.p[0] == '0' && (A.p[1] | 32) == 'x' ? 16 : 10);
        if (v > 0xFFFFFFFFull || idch(*e)) fail("bad number at '%.20s'", A.p);
        A.p = e;
        return (uint32_t)v;
    }
    const char *s = A.p;
    while (idch(*A.p)) A.p++;
    size_t l = (size_t)(A.p - s);
    if (!l) fail("expected a value at '%.20s'", A.p);
    if (l == 1 && *s == '.') return here();
    for (int i = 0; i < A.nlab; i++) if (strlen(A.lab[i].name) == l && !strncmp(A.lab[i].name, s, l)) return A.lab[i].v;
    if (A.pass == 1) return here();
    fail("unknown label '%.*s'", (int)l, s);
}
static uint32_t expr(void)
{
    uint32_t v = term();
    for (;;) { if (acc('+')) v += term(); else if (acc('-')) v -= term(); else return v; }
}
static uint32_t imm(void) { acc('#'); return expr(); }

static uint32_t pool_addr(uint32_t v)
{
    int i = 0;
    while (i < A.npool && A.pool[i] != v) i++;
    if (i == A.npool || A.pass == 1) { if (A.npool >= MAX_POOL) fail("too many constants"); i = A.npool; A.pool[A.npool++] = v; }
    return A.pool_at + 4 * (uint32_t)i;
}

static int rot_imm(uint32_t v)
{
    for (int r = 0; r < 16; r++) {
        uint32_t x = r ? (v << (2 * r)) | (v >> (32 - 2 * r)) : v;
        if (x < 256) return r << 8 | (int)x;
    }
    return -1;
}

static int shift_name(void)
{
    ws();
    for (int i = 0; i < 4; i++) if (!strncasecmp(A.p, SH[i], 3) && !idch(A.p[3])) { A.p += 3; return i; }
    if (!strncasecmp(A.p, "asl", 3) && !idch(A.p[3])) { A.p += 3; return 0; }
    if (!strncasecmp(A.p, "rrx", 3) && !idch(A.p[3])) { A.p += 3; return 4; }
    return -1;
}

static uint32_t shift_amount(int s, uint32_t n)
{
    if (s == 0 ? n > 31 : (n < 1 || n > 32) || (s == 3 && n > 31)) { if (n) fail("shift amount out of range"); return 0; }
    return (n & 31) << 7 | (uint32_t)s << 5;
}

// ", shift" after a register; by_reg: a register amount is allowed too.
static uint32_t opt_shift(bool by_reg)
{
    if (!acc(',')) return 0;
    int s = shift_name();
    if (s < 0) fail("expected a shift at '%.20s'", A.p);
    if (s == 4) return 3u << 5;
    if (by_reg && is_reg()) return reg() << 8 | (uint32_t)s << 5 | 1u << 4;
    return shift_amount(s, imm());
}

static uint32_t reglist(void)
{
    uint32_t m = 0;
    need('{');
    if (acc('}')) fail("empty register list");
    do {
        uint32_t a = reg(), b = a;
        if (acc('-')) b = reg();
        if (b < a) fail("bad register range");
        for (; a <= b; a++) m |= 1u << a;
    } while (acc(','));
    need('}');
    return m;
}

static int cond_at(const char *s)       // two letters, or -1
{
    for (int i = 0; i < 14; i++) if (!strncasecmp(s, CC[i], 2)) return i;
    if (!strncasecmp(s, "hs", 2)) return 2;
    if (!strncasecmp(s, "lo", 2)) return 3;
    if (!strncasecmp(s, "al", 2)) return 14;
    return -1;
}

// Does mnemonic m consist of base + optional condition + one of the suffixes (in
// either order)? Suffixes are separated by '|'. Returns the suffix index or -1.
static int match(const char *m, const char *base, const char *sufs, uint32_t *cc)
{
    size_t bl = strlen(base);
    if (strncasecmp(m, base, bl)) return -1;
    const char *r = m + bl;
    size_t rl = strlen(r);
    int idx = 0;
    for (const char *s = sufs; ; idx++) {
        size_t sl = strcspn(s, "|");
        if (rl == sl && !strncasecmp(r, s, sl)) { *cc = 14; return idx; }
        if (rl == sl + 2) {
            int c;
            if (!strncasecmp(r, s, sl) && (c = cond_at(r + sl)) >= 0) { *cc = (uint32_t)c; return idx; }
            if ((c = cond_at(r)) >= 0 && !strncasecmp(r + 2, s, sl)) { *cc = (uint32_t)c; return idx; }
        }
        if (!s[sl]) return -1;
        s += sl + 1;
    }
}

static uint32_t branch_off(uint32_t to, int size)
{
    int32_t d = (int32_t)(to - (here() + 8));
    check(!(d & (size - 1)), "the branch target is not aligned");
    check(d >= -0x2000000 && d < 0x2000000, "the branch target is too far away");
    return (uint32_t)(d >> 2) & 0xFFFFFF;
}

// [rn, ...] for ldr/str (mode 2) and ldrh & co (mode 3); returns P/U/W/Rn/offset bits.
static uint32_t address(bool mode3)
{
    uint32_t w = 1u << 24 | 1u << 23, rn;
    ws();
    if (*A.p != '[') {                      // label: pc-relative
        uint32_t to = expr();
        int32_t d = (int32_t)(to - (here() + 8));
        uint32_t a = (uint32_t)(d < 0 ? -d : d);
        check(a < (mode3 ? 256u : 4096u), "the label is too far away");
        if (d < 0) w &= ~(1u << 23);
        return w | 15u << 16 | (mode3 ? 1u << 22 | (a >> 4 & 15) << 8 | (a & 15) : (a & 4095));
    }
    need('[');
    rn = reg();
    bool post = acc(']');
    if (post) {
        if (!acc(',')) return w | (acc('!') ? 1u << 21 : 0) | rn << 16 | (mode3 ? 1u << 22 : 0);
        w &= ~(1u << 24);
    } else if (acc(']')) { }
    else need(',');
    acc('#');
    ws();
    bool neg = false;
    const char *save = A.p;
    if (acc('-')) neg = true; else acc('+');
    uint32_t off;
    if (is_reg()) {
        off = reg();
        if (neg) w &= ~(1u << 23);
        if (!mode3) { off |= opt_shift(false) | 1u << 25; }
    } else {
        A.p = save;
        int32_t v = (int32_t)expr();
        uint32_t a = (uint32_t)(v < 0 ? -v : v);
        if (v < 0 || (neg && v == 0)) w &= ~(1u << 23);
        if (a >= (mode3 ? 256u : 4096u)) fail("offset out of range (at most %d)", mode3 ? 255 : 4095);
        off = mode3 ? 1u << 22 | (a >> 4) << 8 | (a & 15) : a;
    }
    if (!post) { need(']'); if (acc('!')) w |= 1u << 21; }
    return w | rn << 16 | off;
}

static void arm_dp(int op, bool s, uint32_t cc)
{
    uint32_t rd = 0, rn = 0;
    bool cmp = op >= 8 && op <= 11, mov = op == 13 || op == 15;
    if (cmp) { rn = reg(); s = true; }
    else {
        rd = reg();
        if (!mov) {
            need(',');
            const char *save = A.p;             // "add r0, r1" means add r0, r0, r1
            if (!is_reg()) rn = rd;
            else { rn = reg(); if (!acc(',')) { rn = rd; A.p = save; } else { int sh = shift_name(); if (sh >= 0) { rn = rd; A.p = save; } } }
        }
    }
    if (mov || cmp) need(',');
    uint32_t o;
    if (is_reg()) { o = reg(); o |= opt_shift(true); }
    else {
        uint32_t v = imm();
        int e = rot_imm(v), alt = -1;
        uint32_t nv = ~v;
        if (e < 0) {
            switch (op) {
                case 0: alt = 14; break; case 14: alt = 0; break; case 13: alt = 15; break; case 15: alt = 13; break;
                case 5: alt = 6; break; case 6: alt = 5; break;
                case 2: alt = 4; nv = 0u - v; break; case 4: alt = 2; nv = 0u - v; break;
                case 10: alt = 11; nv = 0u - v; break; case 11: alt = 10; nv = 0u - v; break;
                default: break;
            }
            if (alt >= 0 && (e = rot_imm(nv)) >= 0) op = alt;
            else { check(false, "this constant does not fit in the instruction (use ldr rX, =value)"); e = 0; }
        }
        o = (uint32_t)e | 1u << 25;
    }
    out32(cc << 28 | (uint32_t)op << 21 | (uint32_t)s << 20 | rn << 16 | rd << 12 | o);
}

static bool arm_ins(const char *m)
{
    uint32_t cc, a, b, c, d;
    int k;
    if ((k = match(m, "b", "|l|x|lx|xj", &cc)) >= 0) {
        if (k == 2 || (k == 3 && is_reg())) { out32(cc << 28 | (k == 2 ? 0x012FFF10u : 0x012FFF30u) | reg()); return true; }
        uint32_t to = imm();
        if (k == 3) {
            if (cc != 14) fail("blx to an address cannot be conditional");
            int32_t off = (int32_t)(to - (here() + 8));
            check(!(off & 1), "the branch target is not aligned");
            out32(0xFA000000u | (uint32_t)(off >> 1 & 1) << 24 | branch_off(to & ~3u, 4) | 0);
        } else if (k > 3) return false;
        else out32(cc << 28 | 0x0A000000u | (uint32_t)k << 24 | branch_off(to, 4));
        return true;
    }
    for (int op = 0; op < 16; op++) if ((k = match(m, DP[op], "|s", &cc)) >= 0) { arm_dp(op, k == 1, cc); return true; }
    if ((k = match(m, "neg", "|s", &cc)) >= 0) { a = reg(); need(','); b = reg(); out32(cc << 28 | 0x02600000u | (uint32_t)k << 20 | b << 16 | a << 12); return true; }
    for (int s = 0; s < 4; s++) if ((k = match(m, SH[s], "|s", &cc)) >= 0) {
        a = reg(); need(',');
        const char *save = A.p;
        if (is_reg()) { b = reg(); if (!acc(',')) { b = a; A.p = save; } } else b = a;
        c = is_reg() ? reg() << 8 | (uint32_t)s << 5 | 1u << 4 : shift_amount(s, imm());
        out32(cc << 28 | 0x01A00000u | (uint32_t)k << 20 | a << 12 | c | b);
        return true;
    }
    if ((k = match(m, "rrx", "|s", &cc)) >= 0) { a = reg(); need(','); b = reg(); out32(cc << 28 | 0x01A00060u | (uint32_t)k << 20 | a << 12 | b); return true; }
    if ((k = match(m, "mul", "|s", &cc)) >= 0) {
        a = reg(); need(','); b = reg();
        c = acc(',') ? reg() : a;
        out32(cc << 28 | 0x90u | (uint32_t)k << 20 | a << 16 | c << 8 | b);
        return true;
    }
    if ((k = match(m, "mla", "|s", &cc)) >= 0) {
        a = reg(); need(','); b = reg(); need(','); c = reg(); need(','); d = reg();
        out32(cc << 28 | 0x00200090u | (uint32_t)k << 20 | a << 16 | d << 12 | c << 8 | b);
        return true;
    }
    static const char *const lm[] = { "umull", "umlal", "smull", "smlal" };
    for (uint32_t i = 0; i < 4; i++) if ((k = match(m, lm[i], "|s", &cc)) >= 0) {
        a = reg(); need(','); b = reg(); need(','); c = reg(); need(','); d = reg();
        out32(cc << 28 | 0x00800090u | i << 21 | (uint32_t)k << 20 | b << 16 | a << 12 | d << 8 | c);
        return true;
    }
    if ((k = match(m, "smul", "bb|tb|bt|tt|wb|wt", &cc)) >= 0) {
        a = reg(); need(','); b = reg(); need(','); c = reg();
        out32(cc << 28 | (k < 4 ? 0x01600080u | (uint32_t)k << 5 : 0x012000A0u | (uint32_t)(k - 4) << 6) | a << 16 | c << 8 | b);
        return true;
    }
    if ((k = match(m, "smla", "bb|tb|bt|tt|wb|wt", &cc)) >= 0) {
        a = reg(); need(','); b = reg(); need(','); c = reg(); need(','); d = reg();
        out32(cc << 28 | (k < 4 ? 0x01000080u | (uint32_t)k << 5 : 0x01200080u | (uint32_t)(k - 4) << 6) | a << 16 | d << 12 | c << 8 | b);
        return true;
    }
    static const char *const qa[] = { "qadd", "qsub", "qdadd", "qdsub" };
    for (uint32_t i = 0; i < 4; i++) if (match(m, qa[i], "", &cc) >= 0) {
        a = reg(); need(','); b = reg(); need(','); c = reg();
        out32(cc << 28 | 0x01000050u | i << 21 | c << 16 | a << 12 | b);
        return true;
    }
    if (match(m, "clz", "", &cc) >= 0) { a = reg(); need(','); b = reg(); out32(cc << 28 | 0x016F0F10u | a << 12 | b); return true; }
    if (match(m, "swp", "|b", &cc) >= 0) {
        k = match(m, "swp", "|b", &cc);
        a = reg(); need(','); b = reg(); need(','); need('['); c = reg(); need(']');
        out32(cc << 28 | 0x01000090u | (uint32_t)k << 22 | c << 16 | a << 12 | b);
        return true;
    }
    for (uint32_t l = 0; l < 2; l++) {
        const char *base = l ? "ldr" : "str";
        if ((k = match(m, base, "|b|h|sb|sh|d", &cc)) >= 0) {
            if (!l && (k == 3 || k == 4)) return false;
            a = reg(); need(',');
            if (k == 5) {
                if (a & 1) fail("ldrd/strd need an even register");
                const char *save = A.p;
                if (is_reg()) { if (reg() != a + 1) fail("the second register must be r%u", (unsigned)a + 1); need(','); } else A.p = save;
            }
            ws();
            if (l && k == 0 && *A.p == '=') {
                A.p++;
                uint32_t v = expr();
                int e = rot_imm(v), e2 = rot_imm(~v);
                if (e >= 0) out32(cc << 28 | 0x03A00000u | a << 12 | (uint32_t)e);
                else if (e2 >= 0) out32(cc << 28 | 0x03E00000u | a << 12 | (uint32_t)e2);
                else {
                    uint32_t off = pool_addr(v) - (here() + 8);
                    check(off < 4096, "too far from the constant");
                    out32(cc << 28 | 0x059F0000u | a << 12 | (off & 4095));
                }
                return true;
            }
            uint32_t ad = address(k >= 2);
            if (k < 2) out32(cc << 28 | 0x04000000u | l << 20 | (uint32_t)k << 22 | a << 12 | ad);
            else {
                static const uint8_t sh[] = { 0, 0, 1, 2, 3 };
                uint32_t s = k == 5 ? (l ? 2 : 3) : sh[k], lb = k == 5 ? 0 : l;
                out32(cc << 28 | 0x90u | lb << 20 | s << 5 | a << 12 | ad);
            }
            return true;
        }
        if ((k = match(m, l ? "ldm" : "stm", "|ia|ib|da|db|fd|ed|fa|ea", &cc)) >= 0) {
            // P U for each suffix
            static const uint8_t pu_l[] = { 1, 1, 3, 0, 2, 1, 3, 0, 2 }, pu_s[] = { 1, 1, 3, 0, 2, 2, 0, 3, 1 };
            a = reg();
            uint32_t w = acc('!') ? 1u << 21 : 0;
            need(',');
            b = reglist();
            if (acc('^')) w |= 1u << 22;
            out32(cc << 28 | 0x08000000u | l << 20 | (uint32_t)(l ? pu_l : pu_s)[k] << 23 | w | a << 16 | b);
            return true;
        }
    }
    if (match(m, "push", "", &cc) >= 0 || match(m, "pop", "", &cc) >= 0) {
        bool pop = (m[1] | 32) == 'o';
        b = reglist();
        if (!(b & (b - 1))) {                   // one register: str/ldr, like GNU as
            uint32_t r = 0;
            while (!(b >> r & 1)) r++;
            out32(cc << 28 | (pop ? 0x049D0004u : 0x052D0004u) | r << 12);
        } else out32(cc << 28 | (pop ? 0x08BD0000u : 0x092D0000u) | b);
        return true;
    }
    if (match(m, "swi", "", &cc) >= 0 || match(m, "svc", "", &cc) >= 0) { a = imm(); if (a > 0xFFFFFF) fail("number too large"); out32(cc << 28 | 0x0F000000u | a); return true; }
    if (match(m, "nop", "", &cc) >= 0) { out32(cc << 28 | 0x01A00000u); return true; }
    if (match(m, "adr", "", &cc) >= 0) {
        a = reg(); need(',');
        uint32_t off = expr() - (here() + 8);
        int e = rot_imm(off);
        uint32_t op = 0x028F0000u;
        if (e < 0) { e = rot_imm(0u - off); op = 0x024F0000u; }
        check(e >= 0, "the label is too far away for adr");
        out32(cc << 28 | op | a << 12 | (uint32_t)(e < 0 ? 0 : e));
        return true;
    }
    if (match(m, "mrs", "", &cc) >= 0) {
        a = reg(); need(','); ws();
        bool sp = !strncasecmp(A.p, "spsr", 4);
        if (!sp && strncasecmp(A.p, "cpsr", 4)) fail("expected cpsr or spsr");
        A.p += 4;
        out32(cc << 28 | 0x010F0000u | (uint32_t)sp << 22 | a << 12);
        return true;
    }
    if (match(m, "msr", "", &cc) >= 0) {
        ws();
        bool sp = !strncasecmp(A.p, "spsr", 4);
        if (!sp && strncasecmp(A.p, "cpsr", 4)) fail("expected cpsr or spsr");
        A.p += 4;
        uint32_t f = 9;
        if (*A.p == '_') for (f = 0, A.p++; strchr("cxsf", *A.p | 32) && *A.p; A.p++) f |= (*A.p | 32) == 'c' ? 1 : (*A.p | 32) == 'x' ? 2 : (*A.p | 32) == 's' ? 4 : 8;
        need(',');
        if (is_reg()) b = reg();
        else { int e = rot_imm(imm()); check(e >= 0, "this constant does not fit"); b = 1u << 25 | (uint32_t)(e < 0 ? 0 : e); }
        out32(cc << 28 | 0x0120F000u | (uint32_t)sp << 22 | f << 16 | b);
        return true;
    }
    if (match(m, "mcr", "", &cc) >= 0 || match(m, "mrc", "", &cc) >= 0) {
        uint32_t l = (m[1] | 32) == 'r', cp, o1, n, mm, o2 = 0;
        ws(); if ((*A.p | 32) == 'p') A.p++;
        cp = expr(); need(','); o1 = imm(); need(','); a = reg(); need(',');
        ws(); if ((*A.p | 32) == 'c') A.p++;
        n = expr(); need(','); ws(); if ((*A.p | 32) == 'c') A.p++;
        mm = expr(); if (acc(',')) o2 = imm();
        if (cp > 15 || o1 > 7 || n > 15 || mm > 15 || o2 > 7) fail("bad coprocessor operand");
        out32(cc << 28 | 0x0E000010u | l << 20 | o1 << 21 | n << 16 | a << 12 | cp << 8 | o2 << 5 | mm);
        return true;
    }
    return false;
}

// ---- Thumb

static bool is(const char *m, const char *a) { return !strcasecmp(m, a); }
static bool iss(const char *m, const char *a) { size_t l = strlen(a); return !strncasecmp(m, a, l) && (!m[l] || ((m[l] | 32) == 's' && !m[l + 1])); }

static void thumb_mem(bool load, int k)     // k: 0 word, 1 byte, 2 half, 3 signed byte, 4 signed half
{
    uint32_t rd = lowreg();
    need(',');
    ws();
    if (load && k == 0 && *A.p == '=') {
        A.p++;
        uint32_t v = expr();
        if (v < 256 && A.pass) { out16(0x2000u | rd << 8 | v); return; }
        uint32_t off = pool_addr(v) - ((here() + 4) & ~3u);
        check(off < 1024 && !(off & 3), "too far from the constant");
        out16(0x4800u | rd << 8 | (off >> 2 & 255));
        return;
    }
    if (*A.p != '[') {
        if (!load || k) fail("expected [");
        uint32_t off = expr() - ((here() + 4) & ~3u);
        check(off < 1024 && !(off & 3), "the label is out of range (it must follow the code, within 1020 bytes, word aligned)");
        out16(0x4800u | rd << 8 | (off >> 2 & 255));
        return;
    }
    need('[');
    uint32_t rn = reg(), off = 0;
    if (acc(',')) {
        if (is_reg()) {
            uint32_t rm = lowreg();
            need(']');
            if (rn > 7) fail("only r0-r7 can be used here in Thumb code");
            static const uint16_t op[2][5] = { { 0x5000, 0x5400, 0x5200, 0, 0 }, { 0x5800, 0x5C00, 0x5A00, 0x5600, 0x5E00 } };
            if (!op[load][k]) fail("no such instruction");
            out16(op[load][k] | rm << 6 | rn << 3 | rd);
            return;
        }
        off = imm();
    }
    need(']');
    if (rn == 13 || rn == 15) {
        if (k || (rn == 15 && !load) || off > 1020 || (off & 3)) fail("bad sp/pc relative access");
        out16((rn == 15 ? 0x4800u : load ? 0x9800u : 0x9000u) | rd << 8 | off >> 2);
        return;
    }
    if (rn > 7) fail("only r0-r7 can be used here in Thumb code");
    if (k > 2) fail("ldrsb/ldrsh need a register offset in Thumb code");
    uint32_t sh = k == 0 ? 2 : k == 1 ? 0 : 1;
    if (off >> sh > 31 || (off & ((1u << sh) - 1))) fail("offset out of range or not aligned");
    out16((k == 0 ? 0x6000u : k == 1 ? 0x7000u : 0x8000u) | (uint32_t)load << 11 | (off >> sh) << 6 | rn << 3 | rd);
}

static void thumb_addsub(bool sub)
{
    uint32_t rd = reg();
    need(',');
    uint32_t rn = rd;
    bool three = false;
    const char *save = A.p;
    if (is_reg()) { rn = reg(); if (acc(',')) three = true; else { rn = rd; A.p = save; } }
    if (is_reg()) {
        uint32_t rm = reg();
        if (rd < 8 && rn < 8 && rm < 8) { out16(0x1800u | (uint32_t)sub << 9 | rm << 6 | rn << 3 | rd); return; }
        if (sub) fail("only r0-r7 can be used here in Thumb code");
        if (three && rm == rd) { rm = rn; rn = rd; }
        if (rn != rd) fail("with r8-r15 the first two registers must be the same");
        out16(0x4400u | (rd & 8) << 4 | rm << 3 | (rd & 7));
        return;
    }
    int32_t v = (int32_t)imm();
    if (rd == 13 && rn == 13) {
        if (v < 0) { v = -v; sub = !sub; }
        if (v > 508 || (v & 3)) fail("sp can be changed by at most 508, in steps of 4");
        out16(0xB000u | (uint32_t)sub << 7 | (uint32_t)v >> 2);
        return;
    }
    if (rd > 7) fail("only r0-r7 can be used here in Thumb code");
    if (rn == 13 || rn == 15) {
        if (sub || v < 0 || v > 1020 || (v & 3)) fail("the offset must be 0-1020, in steps of 4");
        out16((rn == 13 ? 0xA800u : 0xA000u) | rd << 8 | (uint32_t)v >> 2);
        return;
    }
    if (rn > 7) fail("only r0-r7 can be used here in Thumb code");
    if (v < 0) { v = -v; sub = !sub; }
    if (v < 8 && (three || rn != rd)) out16(0x1C00u | (uint32_t)sub << 9 | (uint32_t)v << 6 | rn << 3 | rd);
    else if (rn == rd && v < 256) out16(0x3000u | (uint32_t)sub << 11 | rd << 8 | (uint32_t)v);
    else fail("the constant is too large");
}

static bool thumb_ins(const char *m)
{
    static const struct { const char *n; bool load; int k; } mem[] = { { "ldr", 1, 0 }, { "ldrb", 1, 1 }, { "ldrh", 1, 2 }, { "ldrsb", 1, 3 },
        { "ldrsh", 1, 4 }, { "ldsb", 1, 3 }, { "ldsh", 1, 4 }, { "str", 0, 0 }, { "strb", 0, 1 }, { "strh", 0, 2 } };
    for (size_t i = 0; i < sizeof(mem) / sizeof(mem[0]); i++) if (is(m, mem[i].n)) { thumb_mem(mem[i].load, mem[i].k); return true; }
    if (iss(m, "add") || iss(m, "sub")) { thumb_addsub((m[0] | 32) == 's'); return true; }
    if (is(m, "nop")) { out16(0x46C0); return true; }
    if (iss(m, "mov")) {
        uint32_t d = reg(); need(',');
        if (is_reg()) {
            uint32_t s = reg();
            if ((m[3] | 32) == 's') { if (d > 7 || s > 7) fail("only r0-r7 can be used here in Thumb code"); out16(s << 3 | d); }
            else if (d < 8 && s < 8) out16(0x1C00u | s << 3 | d);     // adds rd, rs, #0: the hi-register form needs r8-r15 before ARMv6
            else out16(0x4600u | (d & 8) << 4 | s << 3 | (d & 7));
            return true;
        }
        uint32_t v = imm();
        if (d > 7 || v > 255) fail("mov takes r0-r7 and a constant of 0-255 (use ldr rX, =value)");
        out16(0x2000u | d << 8 | v);
        return true;
    }
    if (is(m, "cmp")) {
        uint32_t d = reg(); need(',');
        if (is_reg()) { uint32_t s = reg(); out16(d < 8 && s < 8 ? 0x4280u | s << 3 | d : 0x4500u | (d & 8) << 4 | s << 3 | (d & 7)); return true; }
        uint32_t v = imm();
        if (d > 7 || v > 255) fail("cmp takes r0-r7 and a constant of 0-255");
        out16(0x2800u | d << 8 | v);
        return true;
    }
    if (iss(m, "rsb")) { uint32_t d = lowreg(); need(','); uint32_t s = lowreg(); need(','); if (imm()) fail("only rsbs rd, rn, #0"); out16(0x4240u | s << 3 | d); return true; }
    for (uint32_t i = 0; i < 16; i++) if (iss(m, TALU[i]) && i != 10) {
        uint32_t d = lowreg(); need(',');
        uint32_t s = d;
        const char *save = A.p;
        bool sh = i == 2 || i == 3 || i == 4;
        if (is_reg()) { s = lowreg(); if (!acc(',')) { A.p = save; s = d; } }
        if (is_reg()) {                         // op rd, rm   or   op rd, rn, rm
            uint32_t rm = lowreg();
            if (s != d) { if (rm == d && (i == 0 || i == 1 || i == 5 || i == 12 || i == 13)) rm = s; else fail("the first two registers must be the same in Thumb code"); }
            out16(0x4000u | i << 6 | rm << 3 | d);
            return true;
        }
        if (!sh) fail("this Thumb instruction takes registers only");
        uint32_t v = imm();
        if (i == 2 ? v > 31 : v < 1 || v > 32) fail("shift amount out of range");
        out16((i - 2) << 11 | (v & 31) << 6 | s << 3 | d);
        return true;
    }
    if (is(m, "bx") || (is(m, "blx") && is_reg())) { out16(0x4700u | ((m[1] | 32) == 'l' ? 0x80u : 0) | reg() << 3); return true; }
    if (is(m, "bl") || is(m, "blx")) {
        bool x = m[2] != '\0';
        uint32_t to = imm();
        int32_t d = (int32_t)(to - ((here() + 4) & (x ? ~3u : ~0u)));
        check(!(to & (x ? 3 : 1)), "the branch target is not aligned");
        check(d >= -0x400000 && d < 0x400000, "the branch target is too far away");
        out16(0xF000u | ((uint32_t)d >> 12 & 0x7FF));
        out16((x ? 0xE800u : 0xF800u) | ((uint32_t)d >> 1 & 0x7FF));
        return true;
    }
    if ((m[0] | 32) == 'b' && (!m[1] || (strlen(m) == 3 && cond_at(m + 1) >= 0))) {
        int c = m[1] ? cond_at(m + 1) : 14;
        int32_t d = (int32_t)(imm() - (here() + 4));
        check(!(d & 1), "the branch target is not aligned");
        check(c < 14 ? d >= -256 && d < 256 : d >= -2048 && d < 2048, "the branch target is too far away for Thumb");
        out16(c < 14 ? 0xD000u | (uint32_t)c << 8 | ((uint32_t)d >> 1 & 0xFF) : 0xE000u | ((uint32_t)d >> 1 & 0x7FF));
        return true;
    }
    if (is(m, "push") || is(m, "pop")) {
        bool pop = (m[1] | 32) == 'o';
        uint32_t l = reglist(), x = pop ? 1u << 15 : 1u << 14;
        if (l & ~(0xFFu | x)) fail("only r0-r7 and %s can be used here", pop ? "pc" : "lr");
        out16((pop ? 0xBC00u : 0xB400u) | (l & x ? 0x100u : 0) | (l & 0xFF));
        return true;
    }
    bool ld = is(m, "ldm") || is(m, "ldmia");
    if (ld || is(m, "stm") || is(m, "stmia")) {
        uint32_t n = lowreg(); acc('!'); need(',');
        uint32_t l = reglist();
        if (l > 255) fail("only r0-r7 can be used here in Thumb code");
        out16((ld ? 0xC800u : 0xC000u) | n << 8 | l);
        return true;
    }
    if (is(m, "swi") || is(m, "svc")) { uint32_t v = imm(); if (v > 255) fail("number too large"); out16(0xDF00u | v); return true; }
    if (is(m, "adr")) {
        uint32_t d = lowreg(); need(',');
        uint32_t off = expr() - ((here() + 4) & ~3u);
        check(off < 1024 && !(off & 3), "the label is out of range for adr");
        out16(0xA000u | d << 8 | (off >> 2 & 255));
        return true;
    }
    return false;
}

static void directive(const char *m)
{
    int size = is(m, ".word") || is(m, ".long") || is(m, ".int") ? 4 : is(m, ".hword") || is(m, ".short") || is(m, ".2byte") ? 2 : is(m, ".byte") ? 1 : 0;
    if (size) {
        do { uint32_t v = expr(); for (int i = 0; i < size; i++) out8(v >> (8 * i)); } while (acc(','));
        return;
    }
    if (is(m, ".align") || is(m, ".balign") || is(m, ".p2align")) {
        ws();
        uint32_t n = *A.p ? expr() : 4;
        if (!is(m, ".balign") && n < 5) n = 1u << n;            // .align counts in powers of two on ARM
        if (n < 1 || n > 32 || (n & (n - 1))) fail("bad alignment");
        while (here() & (n - 1)) out8(0);
        return;
    }
    if (is(m, ".space") || is(m, ".skip")) { uint32_t n = expr(); if (n > A.cap) fail("too much space"); while (n--) out8(0); return; }
    if (is(m, ".arm")) { A.thumb = false; return; }
    if (is(m, ".thumb")) { A.thumb = true; return; }
    if (is(m, ".ascii") || is(m, ".asciz")) {
        need('"');
        while (*A.p && *A.p != '"') {
            char c = *A.p++;
            if (c == '\\' && *A.p) { c = *A.p++; c = c == 'n' ? '\n' : c == '0' ? '\0' : c == 't' ? '\t' : c; }
            out8((uint8_t)c);
        }
        need('"');
        if ((m[5] | 32) == 'z') out8(0);
        return;
    }
    if (is(m, ".syntax") || is(m, ".text") || is(m, ".code") || is(m, ".global") || is(m, ".globl") || is(m, ".pool") || is(m, ".ltorg")) {
        if (is(m, ".code")) A.thumb = expr() == 16;
        else while (*A.p) A.p++;
        return;
    }
    fail("unknown directive '%s'", m);
}

static void one_line(void)
{
    for (;;) {                                  // labels
        ws();
        const char *s = A.p, *e = s;
        while (idch(*e)) e++;
        const char *c = e;
        while (*c == ' ' || *c == '\t') c++;
        if (e == s || *c != ':') break;
        size_t l = (size_t)(e - s);
        if (l >= sizeof(A.lab[0].name)) fail("label name too long");
        if (A.pass == 1) {
            for (int i = 0; i < A.nlab; i++) if (strlen(A.lab[i].name) == l && !strncmp(A.lab[i].name, s, l)) fail("label '%.*s' is defined twice", (int)l, s);
            if (A.nlab >= MAX_LABELS) fail("too many labels");
            memcpy(A.lab[A.nlab].name, s, l);
            A.lab[A.nlab].name[l] = '\0';
            A.lab[A.nlab++].v = here();
        }
        A.p = c + 1;
    }
    ws();
    if (!*A.p) return;
    char m[16];
    size_t n = 0;
    while (idch(*A.p)) { if (n + 1 >= sizeof(m)) fail("unknown instruction"); m[n++] = *A.p++; }
    m[n] = '\0';
    if (!n) fail("unexpected '%.20s'", A.p);
    if (m[0] == '.') directive(m);
    else {
        if (here() & (A.thumb ? 1 : 3)) fail("the instruction is not aligned (use .align)");
        // ".n" and ".w" width suffixes mean nothing here
        if (n > 2 && m[n - 2] == '.' && (m[n - 1] | 32) == 'n') m[n - 2] = '\0';
        if (!(A.thumb ? thumb_ins(m) : arm_ins(m))) fail("unknown %s instruction '%s'", A.thumb ? "Thumb" : "ARM", m);
    }
    ws();
    if (*A.p) fail("unexpected '%.20s'", A.p);
}

static void run_pass(const char *src, int thumb)
{
    A.len = 0; A.lineno = 0; A.npool = 0; A.thumb = thumb;
    while (*src) {
        size_t l = strcspn(src, "\n");
        A.lineno++;
        if (l >= sizeof(A.line)) fail("line too long");
        memcpy(A.line, src, l);
        A.line[l] = '\0';
        bool str = false;
        for (char *c = A.line; *c; c++) {
            if (*c == '"') str = !str;
            if (*c == '\r') *c = ' ';
            if (!str && (*c == '@' || *c == ';' || (c[0] == '/' && c[1] == '/')) && !(c > A.line && c[-1] == '\'')) { *c = '\0'; break; }
        }
        A.p = A.line;
        one_line();
        src += l;
        if (*src) src++;
    }
    if (A.npool) {                              // constants for "ldr rX, =value" follow the code
        while (here() & 3) out8(0);
        A.pool_at = here();
        int n = A.npool;
        for (int i = 0; i < n; i++) out32(A.pool[i]);
    }
}

int asm_assemble(const char *src, uint32_t addr, int thumb, uint8_t *out, size_t cap, size_t *len, char *err, size_t errn)
{
    memset(&A, 0, sizeof(A));
    A.err = err; A.errn = errn; A.base = addr; A.out = out; A.cap = cap;
    if (addr & (thumb ? 1 : 3)) { snprintf(err, errn, "the address is not aligned for %s code", thumb ? "Thumb" : "ARM"); return -1; }
    if (setjmp(A.jb)) return -1;
    A.pass = 1;
    run_pass(src, thumb);
    // Pass 1 keeps every constant, pass 2 merges equal ones: the pool may only shrink,
    // and it sits after all code, so its start stays valid.
    A.pass = 2;
    run_pass(src, thumb);
    if (!A.len) { A.lineno = 1; snprintf(err, errn, "no instructions given"); return -1; }
    *len = A.len;
    return 0;
}

// ================================================================ disassembler

static void list_text(uint32_t m, char *o, size_t n)
{
    size_t k = (size_t)snprintf(o, n, "{");
    for (int i = 0; i < 16; i++) {
        if (!(m >> i & 1)) continue;
        int j = i;
        while (j + 1 < 13 && i < 12 && (m >> (j + 1) & 1)) j++;
        k += (size_t)snprintf(o + k, n - k, j > i + 1 ? "%s%s-%s" : "%s%s", k > 1 ? ", " : "", RN[i], RN[j]);
        if (j > i + 1) i = j;
    }
    snprintf(o + k, n - k, "}");
}

static void sh_text(uint32_t w, char *o, size_t n)       // register operand with shift
{
    uint32_t t = w >> 5 & 3, a = w >> 7 & 31;
    if (w >> 4 & 1) snprintf(o, n, "%s, %s %s", RN[w & 15], SH[t], RN[w >> 8 & 15]);
    else if (!a && !t) snprintf(o, n, "%s", RN[w & 15]);
    else if (!a && t == 3) snprintf(o, n, "%s, rrx", RN[w & 15]);
    else snprintf(o, n, "%s, %s #%u", RN[w & 15], SH[t], (unsigned)(a ? a : 32));
}

static bool dis_arm(uint32_t w, uint32_t addr, char *o, size_t n)
{
    uint32_t cc = w >> 28, rn = w >> 16 & 15, rd = w >> 12 & 15, rs = w >> 8 & 15, rm = w & 15;
    char t[100];
    int32_t boff = (int32_t)(w << 8) >> 6;
    if (cc == 15) {
        if ((w & 0x0E000000) == 0x0A000000) { snprintf(o, n, "blx 0x%08x", (unsigned)(addr + 8 + (uint32_t)boff + (w >> 23 & 2))); return true; }
        return false;
    }
    const char *c = CC[cc];
    if ((w & 0x0FFFFFD0) == 0x012FFF10) { snprintf(o, n, "b%sx%s %s", w & 0x20 ? "l" : "", c, RN[rm]); return true; }
    if ((w & 0x0FFF0FF0) == 0x016F0F10) { snprintf(o, n, "clz%s %s, %s", c, RN[rd], RN[rm]); return true; }
    if ((w & 0x0FE0F0F0) == 0x00000090) { snprintf(o, n, "mul%s%s %s, %s, %s", w >> 20 & 1 ? "s" : "", c, RN[rn], RN[rm], RN[rs]); return true; }
    if ((w & 0x0FE000F0) == 0x00200090) { snprintf(o, n, "mla%s%s %s, %s, %s, %s", w >> 20 & 1 ? "s" : "", c, RN[rn], RN[rm], RN[rs], RN[rd]); return true; }
    if ((w & 0x0F8000F0) == 0x00800090) {
        static const char *const lm[] = { "umull", "umlal", "smull", "smlal" };
        snprintf(o, n, "%s%s%s %s, %s, %s, %s", lm[w >> 21 & 3], w >> 20 & 1 ? "s" : "", c, RN[rd], RN[rn], RN[rm], RN[rs]);
        return true;
    }
    if ((w & 0x0FB00FF0) == 0x01000090) { snprintf(o, n, "swp%s%s %s, %s, [%s]", w >> 22 & 1 ? "b" : "", c, RN[rd], RN[rm], RN[rn]); return true; }
    if ((w & 0x0F900090) == 0x01000080) {           // signed 16-bit multiplies
        uint32_t op = w >> 21 & 3;
        const char x = w >> 5 & 1 ? 't' : 'b', y = w >> 6 & 1 ? 't' : 'b';
        if (op == 0) { snprintf(o, n, "smla%c%c%s %s, %s, %s, %s", x, y, c, RN[rn], RN[rm], RN[rs], RN[rd]); return true; }
        if (op == 3 && !rd) { snprintf(o, n, "smul%c%c%s %s, %s, %s", x, y, c, RN[rn], RN[rm], RN[rs]); return true; }
        if (op == 1 && x == 'b') { snprintf(o, n, "smlaw%c%s %s, %s, %s, %s", y, c, RN[rn], RN[rm], RN[rs], RN[rd]); return true; }
        if (op == 1 && !rd) { snprintf(o, n, "smulw%c%s %s, %s, %s", y, c, RN[rn], RN[rm], RN[rs]); return true; }
        return false;
    }
    if ((w & 0x0F900FF0) == 0x01000050) {
        static const char *const qa[] = { "qadd", "qsub", "qdadd", "qdsub" };
        snprintf(o, n, "%s%s %s, %s, %s", qa[w >> 21 & 3], c, RN[rd], RN[rm], RN[rn]);
        return true;
    }
    if ((w & 0x0FBF0FFF) == 0x010F0000) { snprintf(o, n, "mrs%s %s, %s", c, RN[rd], w >> 22 & 1 ? "spsr" : "cpsr"); return true; }
    if ((w & 0x0FB0FFF0) == 0x0120F000 || (w & 0x0FB0F000) == 0x0320F000) {
        char f[8] = "_";
        size_t k = 1;
        if (!rn) return false;
        for (int i = 3; i >= 0; i--) if (rn >> i & 1) f[k++] = "cxsf"[i];
        f[k] = '\0';
        if (w >> 25 & 1) {
            uint32_t r = rs * 2, v = r ? (w & 255) >> r | (w & 255) << (32 - r) : w & 255;
            if (rot_imm(v) != (int)(w & 0xFFF)) return false;
            snprintf(t, sizeof(t), "#0x%x", (unsigned)v);
        } else snprintf(t, sizeof(t), "%s", RN[rm]);
        snprintf(o, n, "msr%s %s%s, %s", c, w >> 22 & 1 ? "spsr" : "cpsr", f, t);
        return true;
    }
    if ((w & 0x0E000090) == 0x00000090) {           // halfword, signed and double transfers
        uint32_t s = w >> 5 & 3, l = w >> 20 & 1, p = w >> 24 & 1, u = w >> 23 & 1, wb = w >> 21 & 1;
        if (!s || (!p && wb)) return false;
        const char *nm = l ? (s == 1 ? "ldrh" : s == 2 ? "ldrsb" : "ldrsh") : s == 1 ? "strh" : s == 2 ? "ldrd" : "strd";
        if (!l && s > 1 && (rd & 1 || rd == 14)) return false;
        if (w >> 22 & 1) {
            uint32_t off = rs << 4 | rm;
            if (!off && u && p && !wb) t[0] = '\0'; else snprintf(t, sizeof(t), ", #%s%u", u ? "" : "-", (unsigned)off);
        } else { if (rs) return false; snprintf(t, sizeof(t), ", %s%s", u ? "" : "-", RN[rm]); }
        snprintf(o, n, p ? "%s%s %s, [%s%s]%s" : "%s%s %s, [%s]%s%s", nm, c, RN[rd], RN[rn], t, wb ? "!" : "");
        return true;
    }
    switch (w >> 25 & 7) {
        case 0: case 1: {
            uint32_t op = w >> 21 & 15, s = w >> 20 & 1;
            if (op >= 8 && op <= 11 && (!s || rd)) return false;
            if ((op == 13 || op == 15) && rn) return false;
            if (w >> 25 & 1) {
                uint32_t r = rs * 2, v = r ? (w & 255) >> r | (w & 255) << (32 - r) : w & 255;
                if (rot_imm(v) != (int)(w & 0xFFF)) return false;       // unusual encoding of the constant
                snprintf(t, sizeof(t), v < 10 ? "#%u" : "#0x%x", (unsigned)v);
            } else {
                if (op == 13 && (w & 0xFF0)) {      // mov with a shift has its own names
                    uint32_t ty = w >> 5 & 3, a = w >> 7 & 31;
                    if (w >> 4 & 1) snprintf(o, n, "%s%s%s %s, %s, %s", SH[ty], s ? "s" : "", c, RN[rd], RN[rm], RN[rs]);
                    else if (!a && ty == 3) snprintf(o, n, "rrx%s%s %s, %s", s ? "s" : "", c, RN[rd], RN[rm]);
                    else snprintf(o, n, "%s%s%s %s, %s, #%u", SH[ty], s ? "s" : "", c, RN[rd], RN[rm], (unsigned)(a ? a : 32));
                    return true;
                }
                sh_text(w, t, sizeof(t));
            }
            if (op >= 8 && op <= 11) snprintf(o, n, "%s%s %s, %s", DP[op], c, RN[rn], t);
            else if (op == 13 || op == 15) snprintf(o, n, "%s%s%s %s, %s", DP[op], s ? "s" : "", c, RN[rd], t);
            else snprintf(o, n, "%s%s%s %s, %s, %s", DP[op], s ? "s" : "", c, RN[rd], RN[rn], t);
            return true;
        }
        case 2: case 3: {
            uint32_t l = w >> 20 & 1, p = w >> 24 & 1, u = w >> 23 & 1, wb = w >> 21 & 1;
            if (!p && wb) return false;             // user-mode access
            if (w >> 25 & 1) {
                if (w >> 4 & 1) return false;
                char r[40];
                sh_text(w, r, sizeof(r));
                snprintf(t, sizeof(t), ", %s%s", u ? "" : "-", r);
            } else if (!(w & 0xFFF) && u && p && !wb) t[0] = '\0';
            else snprintf(t, sizeof(t), ", #%s%u", u ? "" : "-", (unsigned)(w & 0xFFF));
            snprintf(o, n, p ? "%s%s%s %s, [%s%s]%s" : "%s%s%s %s, [%s]%s%s", l ? "ldr" : "str", w >> 22 & 1 ? "b" : "", c, RN[rd], RN[rn], t, wb ? "!" : "");
            return true;
        }
        case 4: {
            static const char *const am[] = { "da", "ia", "db", "ib" };
            if (!(w & 0xFFFF)) return false;
            list_text(w & 0xFFFF, t, sizeof(t));
            bool many = (w & 0xFFFF) & ((w & 0xFFFF) - 1);
            if (many && (w & 0x0FFF0000) == 0x08BD0000) snprintf(o, n, "pop%s %s", c, t);
            else if (many && (w & 0x0FFF0000) == 0x092D0000) snprintf(o, n, "push%s %s", c, t);
            else snprintf(o, n, "%s%s%s %s%s, %s%s", w >> 20 & 1 ? "ldm" : "stm", am[w >> 23 & 3], c, RN[rn], w >> 21 & 1 ? "!" : "", t, w >> 22 & 1 ? "^" : "");
            return true;
        }
        case 5: snprintf(o, n, "b%s%s 0x%08x", w >> 24 & 1 ? "l" : "", c, (unsigned)(addr + 8 + (uint32_t)boff)); return true;
        case 7:
            if (w >> 24 & 1) { snprintf(o, n, "svc%s 0x%x", c, (unsigned)(w & 0xFFFFFF)); return true; }
            if (w >> 4 & 1) {
                snprintf(o, n, "%s%s p%u, %u, %s, c%u, c%u, %u", w >> 20 & 1 ? "mrc" : "mcr", c, (unsigned)rs, (unsigned)(w >> 21 & 7), RN[rd], (unsigned)rn, (unsigned)rm, (unsigned)(w >> 5 & 7));
                return true;
            }
            return false;
        default: return false;
    }
}

static bool dis_thumb(uint32_t h, uint32_t addr, char *o, size_t n)
{
    uint32_t d = h & 7, s = h >> 3 & 7, i5 = h >> 6 & 31, r8 = h >> 8 & 7, i8 = h & 255;
    char t[64];
    switch (h >> 12) {
        case 0: case 1:
            if ((h >> 11) == 3) {
                const char *nm = h >> 9 & 1 ? "subs" : "adds";
                if (h >> 10 & 1) snprintf(o, n, "%s %s, %s, #%u", nm, RN[d], RN[s], (unsigned)(h >> 6 & 7));
                else snprintf(o, n, "%s %s, %s, %s", nm, RN[d], RN[s], RN[h >> 6 & 7]);
            } else if (!(h >> 6)) snprintf(o, n, "movs %s, %s", RN[d], RN[s]);
            else snprintf(o, n, "%ss %s, %s, #%u", SH[h >> 11], RN[d], RN[s], (unsigned)(i5 ? i5 : 32));
            return true;
        case 2: snprintf(o, n, h >> 11 & 1 ? "cmp %s, #%u" : "movs %s, #%u", RN[r8], (unsigned)i8); return true;
        case 3: snprintf(o, n, h >> 11 & 1 ? "subs %s, #%u" : "adds %s, #%u", RN[r8], (unsigned)i8); return true;
        case 4:
            if (h >> 11 & 1) { snprintf(o, n, "ldr %s, [pc, #%u]", RN[r8], (unsigned)i8 * 4); return true; }
            if (!(h >> 10 & 1)) {
                uint32_t op = h >> 6 & 15;
                if (op == 9) snprintf(o, n, "rsbs %s, %s, #0", RN[d], RN[s]);
                else if (op == 13) snprintf(o, n, "muls %s, %s, %s", RN[d], RN[s], RN[d]);
                else snprintf(o, n, "%s%s %s, %s", TALU[op], op == 8 || op == 10 || op == 11 ? "" : "s", RN[d], RN[s]);
                return true;
            } else {
                uint32_t op = h >> 8 & 3, hd = (h >> 4 & 8) | d, hs = h >> 3 & 15;
                if (op == 3) { if (d) return false; snprintf(o, n, "b%sx %s", h & 0x80 ? "l" : "", RN[hs]); return true; }
                if (hd < 8 && hs < 8) return false;
                snprintf(o, n, "%s %s, %s", op == 0 ? "add" : op == 1 ? "cmp" : "mov", RN[hd], RN[hs]);
                return true;
            }
        case 5: {
            static const char *const nm[] = { "str", "strh", "strb", "ldrsb", "ldr", "ldrh", "ldrb", "ldrsh" };
            snprintf(o, n, "%s %s, [%s, %s]", nm[h >> 9 & 7], RN[d], RN[s], RN[h >> 6 & 7]);
            return true;
        }
        case 6: case 7: case 8: {
            uint32_t k = h >> 12, off = i5 << (k == 6 ? 2 : k == 7 ? 0 : 1);
            if (off) snprintf(t, sizeof(t), ", #%u", (unsigned)off); else t[0] = '\0';
            snprintf(o, n, "%s%s %s, [%s%s]", h >> 11 & 1 ? "ldr" : "str", k == 6 ? "" : k == 7 ? "b" : "h", RN[d], RN[s], t);
            return true;
        }
        case 9: snprintf(o, n, "%s %s, [sp, #%u]", h >> 11 & 1 ? "ldr" : "str", RN[r8], (unsigned)i8 * 4); return true;
        case 10: snprintf(o, n, "add %s, %s, #%u", RN[r8], h >> 11 & 1 ? "sp" : "pc", (unsigned)i8 * 4); return true;
        case 11:
            if ((h & 0x0F00) == 0) { snprintf(o, n, "%s sp, #%u", h & 0x80 ? "sub" : "add", (unsigned)(h & 127) * 4); return true; }
            if ((h & 0x0600) == 0x0400 && (h & 0x1FF)) {
                bool pop = h >> 11 & 1;
                list_text(i8 | (h & 0x100 ? (pop ? 1u << 15 : 1u << 14) : 0), t, sizeof(t));
                snprintf(o, n, "%s %s", pop ? "pop" : "push", t);
                return true;
            }
            return false;
        case 12:
            if (!i8) return false;
            list_text(i8, t, sizeof(t));
            snprintf(o, n, "%s %s%s, %s", h >> 11 & 1 ? "ldmia" : "stmia", RN[r8], (h >> 11 & 1) && (i8 >> r8 & 1) ? "" : "!", t);
            return true;
        case 13:
            if ((h >> 8 & 15) == 15) { snprintf(o, n, "svc %u", (unsigned)i8); return true; }
            if ((h >> 8 & 15) == 14) return false;
            snprintf(o, n, "b%s 0x%08x", CC[h >> 8 & 15], (unsigned)(addr + 4 + (uint32_t)((int32_t)(int8_t)i8 * 2)));
            return true;
        case 14:
            if (h >> 11 & 1) return false;
            snprintf(o, n, "b 0x%08x", (unsigned)(addr + 4 + (uint32_t)((int32_t)(h << 21) >> 20)));
            return true;
        default: return false;
    }
}

int asm_disasm(const uint8_t *p, size_t avail, uint32_t addr, int thumb, char *out, size_t n)
{
    if (!thumb) {
        if (avail < 4) return 0;
        uint32_t w = p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
        if (!dis_arm(w, addr, out, n)) snprintf(out, n, ".word 0x%08x", (unsigned)w);
        return 4;
    }
    if (avail < 2) return 0;
    uint32_t h = p[0] | (uint32_t)p[1] << 8;
    if ((h & 0xF800) == 0xF000 && avail >= 4) {
        uint32_t l = p[2] | (uint32_t)p[3] << 8;
        bool x = (l & 0xF801) == 0xE800;
        if ((l & 0xF800) == 0xF800 || x) {
            uint32_t to = addr + 4 + (uint32_t)((int32_t)(h << 21) >> 9) + (l & 0x7FF) * 2;
            snprintf(out, n, "bl%s 0x%08x", x ? "x" : "", (unsigned)(x ? to & ~3u : to));
            return 4;
        }
    }
    if (!dis_thumb(h, addr, out, n)) snprintf(out, n, ".hword 0x%04x", (unsigned)h);
    return 2;
}
