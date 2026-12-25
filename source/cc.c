// Small C compiler: see cc.h. One pass over the preprocessed tokens; each
// expression becomes a small tree, which is then turned into ARM code.
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cc.h"

const cc_builtin cc_builtins[] = {
    { "printf", 'i', -2 }, { "puts", 'i', 1 }, { "putchar", 'i', 1 }, { "malloc", 'p', 1 }, { "free", 'v', 1 },
    { "memcpy", 'p', 3 }, { "memmove", 'p', 3 }, { "memset", 'p', 3 }, { "memcmp", 'i', 3 },
    { "strlen", 'u', 1 }, { "strcmp", 'i', 2 }, { "strcpy", 'p', 2 }, { "umulh", 'u', 2 },
    { "in_size", 'i', 1 }, { "in_read", 'i', 4 }, { "out_write", 'i', 3 }, { "exit", 'v', 1 }, { "millis", 'u', 0 },
    { "random", 'u', 0 }, { "crc32", 'u', 3 }, { "sha256", 'v', 3 }, { "sha1", 'v', 3 }, { "md5", 'v', 3 },
    { "aes_cbc", 'i', 7 }, { "deflate", 'i', 4 }, { "inflate", 'i', 4 }, { "progress", 'v', 1 },
    { NULL, 0, 0 }
};

#define MAX_CODE   40000        // words
#define MAX_TOKENS 60000
#define MAX_ARGS   16
#define NREG_SLOTS 5
#define MAX_SLOTS  32
#define MAX_NEST   100
#define ARENA_MAX  (3u * 1024 * 1024)

enum { T_EOF, T_NUM, T_STR, T_ID, T_PUNCT, T_HASH };
typedef struct { uint8_t kind, uns, bol; uint16_t line; int len; uint32_t val; const char *s; } tok_t;

enum { TY_VOID, TY_INT, TY_PTR, TY_ARR, TY_STRUCT };
typedef struct type type_t;
typedef struct field { const char *name; type_t *ty; uint32_t off; struct field *next; } field_t;
struct type { int kind; uint32_t size, align; bool uns; type_t *base; uint32_t len; field_t *fields; bool complete; };

enum { N_NUM, N_LVAR, N_GVAR, N_LADDR, N_DEREF, N_ASSIGN, N_OPASSIGN, N_POSTINC, N_CAST, N_BIN, N_LAND, N_LOR, N_NOT, N_NEG,
       N_BNOT, N_COND, N_COMMA, N_CALL, N_COPY };
enum { O_ADD, O_SUB, O_MUL, O_DIV, O_MOD, O_AND, O_OR, O_XOR, O_SHL, O_SHR, O_LT, O_LE, O_GT, O_GE, O_EQ, O_NE };

typedef struct sym sym_t;
typedef struct node { int k, op; bool uns; type_t *ty; struct node *l, *r, *c; uint32_t val; sym_t *fn; struct node *args[MAX_ARGS]; int nargs; } node_t;

enum { S_LOCAL, S_GLOBAL, S_FUNC, S_BUILTIN, S_TYPEDEF, S_CONST, S_TAG };
struct sym { const char *name; int kind; type_t *ty; uint32_t val; int depth; int nparams; type_t *params[MAX_ARGS]; int label; bool defined; int line; sym_t *next; };

typedef struct macro { const char *name; int nparams; const char *params[MAX_ARGS]; tok_t *body; int nbody; bool busy; struct macro *next; } macro_t;
typedef struct arena { struct arena *next; size_t used, cap; } arena_t;
typedef struct { int at, label; } fix_t;

typedef struct {
    jmp_buf jb;
    char *err; size_t errn;
    arena_t *arena; size_t arena_total;
    tok_t *t; int nt, capt, p;
    macro_t *macros;
    sym_t *syms;
    int depth, nest, gdepth, line;
    // output
    uint32_t *code; uint16_t *lines; int nc, capc;
    uint8_t *data; uint32_t nd, capd;
    uint32_t mem_size;
    // labels
    int *labels; int nlab, caplab;
    fix_t *fix; int nfix, capfix;
    // current function
    type_t *ret; uint32_t locals; int max_slot, ret_label;
    int brk, cont;
    int *frame_fix; int nff, capff;
    struct { uint32_t v; int label; } *cases; int ncase, capcase; int def_label; bool in_switch;
    const char *names[600]; int nnames;
} cc_t;

static cc_t *C;     // the compiler is not re-entrant (only the worker thread uses it)

static type_t ty_void = { TY_VOID, 1, 1, 0, 0, 0, 0, 1 }, ty_int = { TY_INT, 4, 4, 0, 0, 0, 0, 1 }, ty_uint = { TY_INT, 4, 4, 1, 0, 0, 0, 1 },
              ty_char = { TY_INT, 1, 1, 0, 0, 0, 0, 1 }, ty_uchar = { TY_INT, 1, 1, 1, 0, 0, 0, 1 },
              ty_short = { TY_INT, 2, 2, 0, 0, 0, 0, 1 }, ty_ushort = { TY_INT, 2, 2, 1, 0, 0, 0, 1 },
              ty_bool = { TY_INT, 1, 1, 1, 0, 0, 0, 1 },        // told apart by its address: converts with "!= 0"
              ty_pvoid = { TY_PTR, 4, 4, 1, &ty_void, 0, 0, 1 };

// Trap / fuel stubs at the start of every program (word indexes)
enum { STUB_MEM = 0, STUB_STACK = 4, STUB_FUEL = 8 };

// ---------------------------------------------------------------- utilities

static void __attribute__((noreturn, format(printf, 1, 2))) fail(const char *fmt, ...)
{
    int n = snprintf(C->err, C->errn, "line %d: ", C->line);
    va_list ap;
    va_start(ap, fmt);
    if (n > 0 && (size_t)n < C->errn) vsnprintf(C->err + n, C->errn - (size_t)n, fmt, ap);
    va_end(ap);
    longjmp(C->jb, 1);
}

static void *anew(size_t n)
{
    n = (n + 7) & ~(size_t)7;
    if (!C->arena || C->arena->cap - C->arena->used < n) {
        size_t cap = n > 16384 ? n : 16384;
        if (C->arena_total + cap > ARENA_MAX) fail("program too large");
        arena_t *a = malloc(sizeof(arena_t) + 8 + cap);
        if (!a) fail("out of memory");
        a->next = C->arena; a->used = 0; a->cap = cap;
        C->arena = a;
        C->arena_total += cap;
    }
    uint8_t *base = (uint8_t *)(((uintptr_t)(C->arena + 1) + 7) & ~(uintptr_t)7);
    void *p = base + C->arena->used;
    C->arena->used += n;
    memset(p, 0, n);
    return p;
}

// Makes room for one more element (n = elements in use).
static void *grow(void *p, int *cap, int n, size_t elem, int max)
{
    if (n < *cap) return p;
    if (n >= max) fail("program too large");
    int nc = *cap ? *cap * 2 : 64;
    void *q = realloc(p, (size_t)nc * elem);
    if (!q) fail("out of memory");
    *cap = nc;
    return q;
}

static const char *intern(const char *s, int n)
{
    // Names are compared by content; interning only saves arena space for repeats.
    for (int i = 0; i < C->nnames; i++)
        if (!strncmp(C->names[i], s, (size_t)n) && C->names[i][n] == '\0') return C->names[i];
    char *d = anew((size_t)n + 1);
    memcpy(d, s, (size_t)n);
    if (C->nnames < (int)(sizeof(C->names) / sizeof(C->names[0]))) C->names[C->nnames++] = d;
    return d;
}

// ---------------------------------------------------------------- lexer and preprocessor

static void push_tok(tok_t **v, int *n, int *cap, tok_t t)
{
    *v = grow(*v, cap, *n, sizeof(tok_t), MAX_TOKENS);
    (*v)[(*n)++] = t;
}

static bool idch(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }
static bool isdig(char c) { return c >= '0' && c <= '9'; }

static int hexval(char c)
{
    if (isdig(c)) return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int escape(const char **pp)
{
    const char *p = *pp;
    int c = *p++;
    switch (c) {
        case 'n': c = '\n'; break;
        case 't': c = '\t'; break;
        case 'r': c = '\r'; break;
        case 'a': c = 7; break;
        case 'b': c = 8; break;
        case 'f': c = 12; break;
        case 'v': c = 11; break;
        case 'x': {
            int v = 0;
            while (hexval(*p) >= 0) v = v * 16 + hexval(*p++);
            c = v & 255;
            break;
        }
        case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7': {
            int v = c - '0';
            for (int i = 0; i < 2 && *p >= '0' && *p <= '7'; i++) v = v * 8 + (*p++ - '0');
            c = v & 255;
            break;
        }
        case '\0': fail("unfinished escape");
        default: break;         // \\ \' \" \?
    }
    *pp = p;
    return c;
}

static tok_t *lex(const char *p, int *count)
{
    static const char *puncts[] = { "<<=", ">>=", "...", "->", "++", "--", "<<", ">>", "<=", ">=", "==", "!=", "&&", "||", "+=", "-=",
                                    "*=", "/=", "%=", "&=", "|=", "^=", "##" };
    int line = 1;
    bool bol = true;
    // The array is owned by C->t so that it is freed if lexing fails.
    C->nt = 0;
    for (;;) {
        C->line = line;
        if (line > 60000) fail("program too large");
        if (*p == '\n') { line++; p++; bol = true; continue; }
        if (*p == '\\' && (p[1] == '\n' || (p[1] == '\r' && p[2] == '\n'))) { line++; p += p[1] == '\r' ? 3 : 2; continue; }
        if (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\f') { p++; continue; }
        if (p[0] == '/' && p[1] == '/') { while (*p && *p != '\n') p++; continue; }
        if (p[0] == '/' && p[1] == '*') {
            p += 2;
            while (*p && !(p[0] == '*' && p[1] == '/')) { if (*p == '\n') line++; p++; }
            if (!*p) fail("comment is not closed");
            p += 2;
            continue;
        }
        tok_t t = { .kind = T_EOF, .line = (uint16_t)line, .bol = bol };
        bol = false;
        if (!*p) { t.bol = 1; push_tok(&C->t, &C->nt, &C->capt, t); break; }
        if (idch(*p) && !isdig(*p)) {
            const char *s = p;
            while (idch(*p)) p++;
            t.kind = T_ID; t.s = intern(s, (int)(p - s)); t.len = (int)(p - s);
        } else if (isdig(*p)) {
            t.kind = T_NUM;
            uint64_t v = 0;
            bool hex = p[0] == '0' && (p[1] == 'x' || p[1] == 'X');
            bool bin = p[0] == '0' && (p[1] == 'b' || p[1] == 'B');
            int base = hex ? 16 : bin ? 2 : p[0] == '0' ? 8 : 10;
            if (hex || bin) p += 2;
            for (; hexval(*p) >= 0 && hexval(*p) < base; p++) {
                v = v * (unsigned)base + (unsigned)hexval(*p);
                if (v > 0xFFFFFFFFu) fail("number does not fit in 32 bits");
            }
            bool u = false;
            while (*p == 'u' || *p == 'U' || *p == 'l' || *p == 'L') { if (*p == 'u' || *p == 'U') u = true; p++; }
            if (*p == '.' || idch(*p)) fail("bad number (floating point is not supported)");
            t.val = (uint32_t)v;
            t.uns = u || v > 0x7FFFFFFFu;
        } else if (*p == '\'') {
            p++;
            if (*p == '\\') { p++; t.val = (uint32_t)(int)(signed char)escape(&p); }
            else t.val = (uint32_t)(int)(signed char)*p++;
            if (*p != '\'') fail("bad character constant");
            p++;
            t.kind = T_NUM;
        } else if (*p == '"') {
            const char *s = ++p;
            size_t n = 0;
            while (*p != '"') {
                if (!*p || *p == '\n') fail("string is not closed");
                if (*p == '\\') { p++; escape(&p); } else p++;
                n++;
            }
            char *d = anew(n + 1);
            const char *q = s;
            for (size_t i = 0; i < n; i++) { if (*q == '\\') { q++; d[i] = (char)escape(&q); } else d[i] = *q++; }
            p++;
            t.kind = T_STR; t.s = d; t.len = (int)n;
        } else if (*p == '#' && t.bol) { t.kind = T_HASH; p++; }
        else {
            t.kind = T_PUNCT;
            size_t l = 0;
            for (size_t i = 0; i < sizeof(puncts) / sizeof(puncts[0]); i++)
                if (!strncmp(p, puncts[i], strlen(puncts[i]))) { t.s = puncts[i]; l = strlen(puncts[i]); break; }
            if (!l) {
                if (!strchr("+-*/%&|^~!<>=?:;,.(){}[]", *p)) fail("unexpected character '%c'", *p);
                t.s = intern(p, 1);
                l = 1;
            }
            t.len = (int)l;
            p += l;
        }
        push_tok(&C->t, &C->nt, &C->capt, t);
    }
    *count = C->nt;
    return C->t;
}

static bool tis(const tok_t *t, const char *s) { return (t->kind == T_PUNCT || t->kind == T_ID) && !strcmp(t->s, s); }

static macro_t *find_macro(const char *n)
{
    for (macro_t *m = C->macros; m; m = m->next) if (!strcmp(m->name, n)) return m;
    return NULL;
}

typedef struct { tok_t *v; int n, cap; } tvec;
static tvec s_out;       // expanded tokens (global so it can be freed after an error)

static void vpush(tvec *v, tok_t t) { push_tok(&v->v, &v->n, &v->cap, t); }

static void expand(const tok_t *in, int n, int depth);

// Collects the arguments of a macro call: in[i] is the "(". Returns the index after ")".
static int macro_args(const tok_t *in, int n, int i, macro_t *m, int start[MAX_ARGS], int len[MAX_ARGS])
{
    int depth = 0, a = 0;
    i++;
    start[0] = i;
    for (;; i++) {
        if (i >= n || in[i].kind == T_EOF) fail("macro %s: missing ')'", m->name);
        if (tis(&in[i], "(") || tis(&in[i], "[") || tis(&in[i], "{")) depth++;
        else if (depth && (tis(&in[i], ")") || tis(&in[i], "]") || tis(&in[i], "}"))) depth--;
        else if (!depth && (tis(&in[i], ",") || tis(&in[i], ")"))) {
            if (a >= MAX_ARGS) fail("macro %s: too many arguments", m->name);
            len[a] = i - start[a];
            a++;
            if (tis(&in[i], ")")) break;
            if (a < MAX_ARGS) start[a] = i + 1;
        }
    }
    if (m->nparams == 0 && a == 1 && len[0] == 0) a = 0;
    if (a != m->nparams) fail("macro %s needs %d argument(s)", m->name, m->nparams);
    return i + 1;
}

static void expand(const tok_t *in, int n, int depth)
{
    if (depth > 20) fail("macros nested too deeply");
    for (int i = 0; i < n; ) {
        const tok_t *t = &in[i];
        macro_t *m = t->kind == T_ID ? find_macro(t->s) : NULL;
        if (!m || m->busy || (m->nparams >= 0 && (i + 1 >= n || !tis(&in[i + 1], "(")))) { vpush(&s_out, *t); i++; continue; }
        C->line = t->line;
        int start[MAX_ARGS], len[MAX_ARGS];
        int next = i + 1;
        if (m->nparams >= 0) next = macro_args(in, n, i + 1, m, start, len);
        // Substitute the arguments (expanded first), then expand the result again.
        int cap = 64, cnt = 0;
        tok_t *tmp = anew((size_t)cap * sizeof(tok_t));
        for (int b = 0; b < m->nbody; b++) {
            int pi = -1;
            if (m->body[b].kind == T_ID) for (int k = 0; k < m->nparams; k++) if (!strcmp(m->params[k], m->body[b].s)) pi = k;
            const tok_t *src = &m->body[b];
            int sn = 1, mark = s_out.n;
            if (pi >= 0) { expand(in + start[pi], len[pi], depth + 1); sn = s_out.n - mark; }
            if (cnt + sn > cap) {
                while (cnt + sn > cap) cap *= 2;
                tok_t *nt = anew((size_t)cap * sizeof(tok_t));
                memcpy(nt, tmp, (size_t)cnt * sizeof(tok_t));
                tmp = nt;
            }
            if (pi >= 0 && sn) src = &s_out.v[mark];
            if (sn) memcpy(tmp + cnt, src, (size_t)sn * sizeof(tok_t));
            if (pi < 0) tmp[cnt].line = t->line;
            cnt += sn;
            s_out.n = mark;
        }
        m->busy = true;
        expand(tmp, cnt, depth + 1);
        m->busy = false;
        i = next;
    }
}

static void preprocess(void)
{
    int n = C->nt;
    tok_t *in = C->t;
    s_out.n = 0;
    for (int i = 0; i < n; ) {
        C->line = in[i].line;
        if (in[i].kind == T_HASH) {
            int e = i + 1;
            while (e < n && !in[e].bol) e++;
            const tok_t *d = &in[i + 1];
            if (e == i + 1) { i = e; continue; }
            if (tis(d, "include") || tis(d, "pragma")) { i = e; continue; }
            if (tis(d, "undef") && e > i + 2) {
                for (macro_t **m = &C->macros; *m; m = &(*m)->next) if (in[i + 2].kind == T_ID && !strcmp((*m)->name, in[i + 2].s)) { *m = (*m)->next; break; }
                i = e;
                continue;
            }
            if (!tis(d, "define")) fail("only #include, #define, #undef and #pragma are supported");
            if (e < i + 3 || in[i + 2].kind != T_ID) fail("bad #define");
            macro_t *m = anew(sizeof(*m));
            m->name = in[i + 2].s;
            m->nparams = -1;
            int b = i + 3;
            // "#define F(x)" and "#define F (x)" differ only in the space, which the
            // lexer drops: it is a function macro if a plain parameter list follows.
            if (b < e && tis(&in[b], "(")) {
                int k = b + 1, np = 0;
                bool ok = true;
                if (k < e && tis(&in[k], ")")) k++;
                else for (;;) {
                    if (k + 1 >= e || in[k].kind != T_ID || np >= MAX_ARGS) { ok = false; break; }
                    m->params[np++] = in[k++].s;
                    if (tis(&in[k], ")")) { k++; break; }
                    if (!tis(&in[k], ",")) { ok = false; break; }
                    k++;
                }
                if (ok && k < e) { m->nparams = np; b = k; }
            }
            m->nbody = e - b;
            m->body = anew((size_t)(m->nbody + 1) * sizeof(tok_t));
            memcpy(m->body, &in[b], (size_t)m->nbody * sizeof(tok_t));
            for (int k = 0; k < m->nbody; k++) if (tis(&m->body[k], "##") || m->body[k].kind == T_HASH) fail("# and ## in macros are not supported");
            m->next = C->macros;
            C->macros = m;
            i = e;
            continue;
        }
        // Expand everything up to the next directive in one go, so calls may span lines.
        int e = i;
        while (e < n && in[e].kind != T_HASH) e++;
        expand(in + i, e - i, 0);
        i = e;
    }
    free(C->t);
    C->t = s_out.v; C->nt = s_out.n; C->capt = s_out.cap;
    memset(&s_out, 0, sizeof(s_out));
    C->p = 0;
}

// ---------------------------------------------------------------- token stream

static tok_t *cur(void) { C->line = C->t[C->p].line; return &C->t[C->p]; }
static bool peek(const char *s) { return tis(cur(), s); }
static bool accept(const char *s) { if (!peek(s)) return false; C->p++; return true; }
static const char *tokname(const tok_t *t) { return t->kind == T_EOF ? "end of file" : t->kind == T_NUM ? "number" : t->kind == T_STR ? "string" : t->s ? t->s : "#"; }
static void need(const char *s) { if (!accept(s)) fail("expected '%s' before '%s'", s, tokname(cur())); }
static const char *need_id(void)
{
    tok_t *t = cur();
    if (t->kind != T_ID) fail("expected a name before '%s'", tokname(t));
    C->p++;
    return t->s;
}
static void enter(void) { if (++C->nest > MAX_NEST) fail("nested too deeply"); }
static void leave(void) { C->nest--; }

// ---------------------------------------------------------------- code output

static void emit(uint32_t w)
{
    if (C->nc >= C->capc) {
        if (C->nc >= MAX_CODE) fail("program too large");
        int nc = C->capc ? C->capc * 2 : 1024;
        uint32_t *c = realloc(C->code, (size_t)nc * 4);
        if (c) C->code = c;
        uint16_t *l = realloc(C->lines, (size_t)nc * 2);
        if (l) C->lines = l;
        if (!c || !l) fail("out of memory");
        C->capc = nc;
    }
    C->lines[C->nc] = (uint16_t)C->line;
    C->code[C->nc++] = w;
}

enum { EQ, NE, HS, LO, MI, PL, VS, VC, HI, LS, GE, LT, GT, LE, AL };
enum { A_AND, A_EOR, A_SUB, A_RSB, A_ADD, A_ADC, A_SBC, A_RSC, A_TST, A_TEQ, A_CMP, A_CMN, A_ORR, A_MOV, A_BIC, A_MVN };

static int imm12(uint32_t v)        // ARM rotated immediate, or -1
{
    for (int r = 0; r < 16; r++) {
        uint32_t x = r ? (v << (2 * r)) | (v >> (32 - 2 * r)) : v;
        if (x < 256) return r << 8 | (int)x;
    }
    return -1;
}

static void op_imm(int cc, int op, int s, int rd, int rn, int im) { emit((uint32_t)cc << 28 | 1u << 25 | (uint32_t)op << 21 | (uint32_t)s << 20 | (uint32_t)rn << 16 | (uint32_t)rd << 12 | (uint32_t)im); }
static void op_reg(int cc, int op, int s, int rd, int rn, int rm, int shtype, int shamt) { emit((uint32_t)cc << 28 | (uint32_t)op << 21 | (uint32_t)s << 20 | (uint32_t)rn << 16 | (uint32_t)rd << 12 | (uint32_t)shamt << 7 | (uint32_t)shtype << 5 | (uint32_t)rm); }
static void op_rsh(int op, int rd, int rm, int shtype, int rs) { emit(0xE0000000u | (uint32_t)op << 21 | (uint32_t)rd << 12 | (uint32_t)rs << 8 | (uint32_t)shtype << 5 | 1u << 4 | (uint32_t)rm); }
static void mov(int rd, int rm) { if (rd != rm) op_reg(AL, A_MOV, 0, rd, 0, rm, 0, 0); }

static void load_const(int rd, uint32_t v)
{
    int im = imm12(v);
    if (im >= 0) { op_imm(AL, A_MOV, 0, rd, 0, im); return; }
    if ((im = imm12(~v)) >= 0) { op_imm(AL, A_MVN, 0, rd, 0, im); return; }
    bool first = true;
    for (int sh = 0; sh < 32; ) {
        if (!(v >> sh & 3)) { sh += 2; continue; }
        uint32_t part = v & (0xFFu << sh);
        op_imm(AL, first ? A_MOV : A_ORR, 0, rd, first ? 0 : rd, imm12(part));
        first = false;
        sh += 8;
    }
}

static int new_label(void)
{
    C->labels = grow(C->labels, &C->caplab, C->nlab, sizeof(int), 100000);
    C->labels[C->nlab] = -1;
    return C->nlab++;
}
static void put_label(int l) { C->labels[l] = C->nc; }
static void branch(int cc, int link, int label)
{
    C->fix = grow(C->fix, &C->capfix, C->nfix, sizeof(fix_t), 100000);
    C->fix[C->nfix++] = (fix_t){ C->nc, label };
    emit((uint32_t)cc << 28 | 0x0A000000u | (uint32_t)link << 24);
}
static void branch_stub(int cc, int stub) { emit((uint32_t)cc << 28 | 0x0B000000u | ((uint32_t)(stub - C->nc - 2) & 0xFFFFFF)); }

static void call_helper(uint32_t id)
{
    load_const(0, id);
    emit(0xE51AC004);       // ldr r12, [r10, #-4]
    emit(0xE12FFF3C);       // blx r12
}

// "add/sub r11, r11, #frame" in two instructions, filled in at the end of the function.
static void frame_adjust(int op, int rd)
{
    C->frame_fix = grow(C->frame_fix, &C->capff, C->nff, sizeof(int), 100000);
    C->frame_fix[C->nff++] = C->nc;
    op_imm(AL, op, 0, rd, 11, 0xF00);               // bits 2-9 (imm8 << 2)
    op_imm(AL, op, 0, rd, rd, 0xB00);               // bits 10-17 (imm8 << 10)
}

static void spend_fuel(void)
{
    op_imm(AL, A_SUB, 1, 9, 9, 1);
    branch_stub(MI, STUB_FUEL);
}

// ---- expression slots
static void slot_use(int d)
{
    if (d >= MAX_SLOTS) fail("expression too complicated: split it up");
    if (d > C->max_slot) C->max_slot = d;
}
static int slot_in(int d, int scratch)      // register that holds slot d
{
    if (d < NREG_SLOTS) return 4 + d;
    emit(0xE59D0000u | (uint32_t)scratch << 12 | (uint32_t)((d - NREG_SLOTS) * 4));      // ldr scratch, [sp, #n]
    return scratch;
}
static int slot_reg(int d) { slot_use(d); return d < NREG_SLOTS ? 4 + d : 0; }           // register to compute slot d in
static void slot_out(int d, int r)
{
    slot_use(d);
    if (d < NREG_SLOTS) mov(4 + d, r);
    else emit(0xE58D0000u | (uint32_t)r << 12 | (uint32_t)((d - NREG_SLOTS) * 4));       // str r, [sp, #n]
}

// Load/store r with base register rb and offset (immediate, or register r12 when large).
static void mem_imm(bool load, const type_t *ty, int r, int rb, int32_t off)
{
    uint32_t up = off >= 0, a = (uint32_t)(off < 0 ? -off : off);
    uint32_t base = 0xE0000000u | (load ? 1u << 20 : 0) | (uint32_t)rb << 16 | (uint32_t)r << 12 | up << 23 | 1u << 24;
    bool half = ty->kind == TY_INT && (ty->size == 2 || (ty->size == 1 && !ty->uns && load));
    if (half) {
        uint32_t sh = ty->size == 1 ? 2 : (load && !ty->uns) ? 3 : 1;
        if (a < 256) emit(base | 1u << 22 | (a >> 4) << 8 | 1u << 7 | sh << 5 | 1u << 4 | (a & 15));
        else { load_const(12, a); emit(base | 1u << 7 | sh << 5 | 1u << 4 | 12); }
        return;
    }
    if (ty->kind == TY_INT && ty->size == 1) base |= 1u << 22;
    if (a < 4096) emit(base | 1u << 26 | a);
    else { load_const(12, a); emit(base | 1u << 26 | 1u << 25 | 12); }
}

// Load/store at a computed sandbox address (in register ra), with the bounds check.
static void mem_checked(bool load, const type_t *ty, int r, int ra)
{
    uint32_t sz = ty->kind == TY_INT ? ty->size : 4;
    if (sz == 1) op_imm(AL, A_CMP, 1, 0, ra, imm12(C->mem_size));
    else {              // a misaligned address gets high bits set by the rotation and fails too
        int k = sz == 4 ? 2 : 1;
        op_reg(AL, A_MOV, 0, 12, 0, ra, 3, k);
        op_imm(AL, A_CMP, 1, 0, 12, imm12(C->mem_size >> k));
    }
    branch_stub(HS, STUB_MEM);
    uint32_t base = 0xE0000000u | (load ? 1u << 20 : 0) | 10u << 16 | (uint32_t)r << 12 | 1u << 23 | 1u << 24 | (uint32_t)ra;
    if (sz == 2 || (sz == 1 && !ty->uns && load)) {
        uint32_t sh = sz == 1 ? 2 : (load && !ty->uns) ? 3 : 1;
        emit(base | 1u << 7 | sh << 5 | 1u << 4);
    } else emit(base | 1u << 26 | 1u << 25 | (sz == 1 ? 1u << 22 : 0));
}

// ---------------------------------------------------------------- types and nodes

static bool is_int(const type_t *t) { return t->kind == TY_INT; }
static bool is_ptr(const type_t *t) { return t->kind == TY_PTR; }
static bool is_scalar(const type_t *t) { return is_int(t) || is_ptr(t); }

static type_t *ptr_to(type_t *b)
{
    type_t *t = anew(sizeof(*t));
    *t = (type_t){ TY_PTR, 4, 4, true, b, 0, NULL, true };
    return t;
}
static type_t *array_of(type_t *b, uint32_t n)
{
    if (!b->complete || b->kind == TY_VOID) fail("array of an incomplete type");
    if (b->size && n > C->mem_size / b->size) fail("array too large");
    type_t *t = anew(sizeof(*t));
    *t = (type_t){ TY_ARR, b->size * n, b->align, false, b, n, NULL, true };
    return t;
}

static node_t *mk(int k, type_t *ty) { node_t *n = anew(sizeof(*n)); n->k = k; n->ty = ty; return n; }
static node_t *num(uint32_t v, type_t *ty) { node_t *n = mk(N_NUM, ty); n->val = v; return n; }

static bool is_lval(const node_t *n) { return n->k == N_LVAR || n->k == N_GVAR || n->k == N_DEREF; }

static node_t *addr_of(node_t *n, type_t *ty)
{
    if (n->k == N_DEREF) { node_t *a = mk(N_COMMA, ty); *a = *n->l; a->ty = ty; return a; }
    if (n->k == N_GVAR) return num(n->val, ty);
    if (n->k == N_LVAR) { node_t *a = mk(N_LADDR, ty); a->val = n->val; return a; }
    fail("cannot take the address of this");
}

static node_t *rval(node_t *n)          // arrays become pointers to their first element
{
    if (n->ty->kind == TY_ARR) return addr_of(n, ptr_to(n->ty->base));
    return n;
}
static node_t *scalar(node_t *n)
{
    n = rval(n);
    if (!is_scalar(n->ty)) fail("a number or pointer is needed here");
    return n;
}

static uint32_t narrow(uint32_t v, const type_t *t)
{
    if (t->kind != TY_INT) return v;
    if (t == &ty_bool) return v != 0;
    if (t->size == 1) return t->uns ? (uint8_t)v : (uint32_t)(int32_t)(int8_t)v;
    if (t->size == 2) return t->uns ? (uint16_t)v : (uint32_t)(int32_t)(int16_t)v;
    return v;
}
static node_t *raw_bin(int op, bool uns, type_t *ty, node_t *l, node_t *r);
static node_t *cast(node_t *n, type_t *ty)
{
    n = rval(n);
    if (ty->kind == TY_VOID) { node_t *c = mk(N_CAST, ty); c->l = n; return c; }
    if (!is_scalar(ty) || !is_scalar(n->ty)) fail("cannot convert between these types");
    if (n->k == N_NUM) return num(narrow(n->val, ty), ty);
    if (ty == &ty_bool && n->ty != &ty_bool) return raw_bin(O_NE, true, ty, n, num(0, &ty_int));
    if (ty->size == 4 || (is_int(n->ty) && n->ty->size == ty->size && n->ty->uns == ty->uns)) {
        if (n->ty == ty) return n;
        node_t *c = mk(n->k, ty);       // same bits, other type
        if (is_lval(n) || n->k == N_CAST) { c->k = N_CAST; c->l = n; c->op = 1; return c; }
        *c = *n;
        c->ty = ty;
        return c;
    }
    node_t *c = mk(N_CAST, ty);
    c->l = n;
    return c;
}

static type_t *promote(type_t *t) { return t->size < 4 ? &ty_int : t; }
static type_t *arith(type_t *a, type_t *b) { a = promote(a); b = promote(b); return a->uns || b->uns ? &ty_uint : &ty_int; }

static bool fold(int op, bool uns, uint32_t a, uint32_t b, uint32_t *r)
{
    int32_t sa = (int32_t)a, sb = (int32_t)b;
    switch (op) {
        case O_ADD: *r = a + b; break;
        case O_SUB: *r = a - b; break;
        case O_MUL: *r = a * b; break;
        case O_DIV: if (!b || (!uns && b == 0xFFFFFFFFu)) return false; *r = uns ? a / b : (uint32_t)(sa / sb); break;
        case O_MOD: if (!b || (!uns && b == 0xFFFFFFFFu)) return false; *r = uns ? a % b : (uint32_t)(sa % sb); break;
        case O_AND: *r = a & b; break;
        case O_OR:  *r = a | b; break;
        case O_XOR: *r = a ^ b; break;
        case O_SHL: if (b > 31) return false; *r = a << b; break;
        case O_SHR: if (b > 31) return false; *r = uns ? a >> b : (uint32_t)(sa >> b); break;
        case O_LT: *r = uns ? a < b : sa < sb; break;
        case O_LE: *r = uns ? a <= b : sa <= sb; break;
        case O_GT: *r = uns ? a > b : sa > sb; break;
        case O_GE: *r = uns ? a >= b : sa >= sb; break;
        case O_EQ: *r = a == b; break;
        case O_NE: *r = a != b; break;
        default: return false;
    }
    return true;
}

static node_t *raw_bin(int op, bool uns, type_t *ty, node_t *l, node_t *r)
{
    uint32_t v;
    if (l->k == N_NUM && r->k == N_NUM && fold(op, uns, l->val, r->val, &v)) return num(v, ty);
    if (r->k == N_NUM) {
        if (r->val == 0 && (op == O_ADD || op == O_SUB || op == O_OR || op == O_XOR || op == O_SHL || op == O_SHR)) return cast(l, ty);
        if (r->val == 1 && (op == O_MUL || op == O_DIV)) return cast(l, ty);
        if (r->val && !(r->val & (r->val - 1))) {
            uint32_t sh = 0;
            while (!(r->val >> sh & 1)) sh++;
            if (op == O_MUL) { op = O_SHL; r = num(sh, &ty_int); }
            else if (op == O_DIV && uns) { op = O_SHR; r = num(sh, &ty_int); }
            else if (op == O_MOD && uns) { op = O_AND; r = num(r->val - 1, &ty_uint); }
        }
        // (x + c1) + c2  ->  x + (c1 + c2)
        if (op == O_ADD && l->k == N_BIN && l->op == O_ADD && l->r->k == N_NUM) { r = num(l->r->val + r->val, &ty_uint); l = l->l; }
    }
    node_t *n = mk(N_BIN, ty);
    n->op = op; n->uns = uns; n->l = l; n->r = r;
    return n;
}

static uint32_t elem_size(const type_t *p)
{
    if (p->base->kind == TY_VOID) return 1;
    if (!p->base->complete) fail("pointer to an incomplete type");
    return p->base->size;
}

static node_t *bin(int op, node_t *l, node_t *r)
{
    l = scalar(l); r = scalar(r);
    if (op == O_ADD && is_ptr(r->ty) && !is_ptr(l->ty)) { node_t *t = l; l = r; r = t; }
    if (is_ptr(l->ty) || is_ptr(r->ty)) {
        if ((op == O_ADD || op == O_SUB) && is_ptr(l->ty) && is_int(r->ty)) {
            uint32_t sz = elem_size(l->ty);
            return raw_bin(op, true, l->ty, l, raw_bin(O_MUL, false, &ty_int, r, num(sz, &ty_int)));
        }
        if (op == O_SUB && is_ptr(l->ty) && is_ptr(r->ty)) {
            uint32_t sz = elem_size(l->ty);
            node_t *d = raw_bin(O_SUB, false, &ty_int, l, r);
            uint32_t sh = 0;
            if (sz && !(sz & (sz - 1))) { while (!(sz >> sh & 1)) sh++; return raw_bin(O_SHR, false, &ty_int, d, num(sh, &ty_int)); }
            return raw_bin(O_DIV, false, &ty_int, d, num(sz, &ty_int));
        }
        if (op >= O_LT) return raw_bin(op, true, &ty_int, l, r);
        fail("this operation does not work on pointers");
    }
    if (op == O_SHL || op == O_SHR) { type_t *t = promote(l->ty); return raw_bin(op, t->uns, t, l, r); }
    type_t *t = arith(l->ty, r->ty);
    return raw_bin(op, t->uns, op >= O_LT ? &ty_int : t, l, r);
}

static node_t *assign(node_t *l, node_t *r)
{
    if (!is_lval(l)) fail("cannot assign to this");
    if (l->ty->kind == TY_STRUCT) {
        if (r->ty != l->ty || !is_lval(r)) fail("cannot assign a different type to a struct");
        node_t *n = mk(N_COPY, &ty_void);
        n->l = addr_of(l, &ty_pvoid); n->r = addr_of(r, &ty_pvoid); n->val = l->ty->size;
        return n;
    }
    if (l->ty->kind == TY_ARR) fail("cannot assign to an array");
    node_t *n = mk(N_ASSIGN, l->ty);
    n->l = l; n->r = cast(r, l->ty);
    return n;
}

// ---------------------------------------------------------------- code generation

static void gen(node_t *n, int d);
static void gen_cond(node_t *n, bool jump_if, int label, int d);

static void gen_binop(int op, bool uns, int d, node_t *rn)      // slot d = slot d <op> rn
{
    if (op == O_DIV || op == O_MOD) {
        gen(rn, d + 1);
        int b = slot_in(d + 1, 1), a = slot_in(d, 0);
        mov(2, b);
        mov(1, a);
        call_helper(op == O_DIV ? (uns ? CC_H_UDIV : CC_H_SDIV) : (uns ? CC_H_UMOD : CC_H_SMOD));
        slot_out(d, 0);
        return;
    }
    static const int alu[] = { [O_ADD] = A_ADD, [O_SUB] = A_SUB, [O_AND] = A_AND, [O_OR] = A_ORR, [O_XOR] = A_EOR };
    if (rn->k == N_NUM) {
        uint32_t v = rn->val;
        int im, a;
        if ((op == O_SHL || op == O_SHR) && v < 32) {
            a = slot_in(d, 0);
            int r = slot_reg(d);
            op_reg(AL, A_MOV, 0, r, 0, a, op == O_SHL ? 0 : uns ? 1 : 2, (int)v);     // v != 0 (folded away)
            if (d >= NREG_SLOTS) slot_out(d, r);
            return;
        }
        if (op <= O_XOR && op != O_MUL) {
            int o = alu[op];
            im = imm12(v);
            if (im < 0 && op == O_AND && (im = imm12(~v)) >= 0) o = A_BIC;
            else if (im < 0 && op == O_ADD && (im = imm12(0u - v)) >= 0) o = A_SUB;
            else if (im < 0 && op == O_SUB && (im = imm12(0u - v)) >= 0) o = A_ADD;
            if (im >= 0) {
                a = slot_in(d, 0);
                int r = slot_reg(d);
                op_imm(AL, o, 0, r, a, im);
                if (d >= NREG_SLOTS) slot_out(d, r);
                return;
            }
        }
    }
    gen(rn, d + 1);
    int a = slot_in(d, 0), b = slot_in(d + 1, 1), r = slot_reg(d);
    if (op == O_SHL || op == O_SHR) op_rsh(A_MOV, r, a, op == O_SHL ? 0 : uns ? 1 : 2, b);
    else if (op == O_MUL) emit(0xE0000090u | (uint32_t)r << 16 | (uint32_t)a << 8 | (uint32_t)b);     // mul r, b, a (r != b)
    else op_reg(AL, alu[op], 0, r, a, b, 0, 0);
    if (d >= NREG_SLOTS) slot_out(d, r);
}

// Emits the comparison and returns the condition under which it is true.
static int gen_cmp(node_t *n, int d)
{
    static const int scc[] = { LT, LE, GT, GE, EQ, NE }, ucc[] = { LO, LS, HI, HS, EQ, NE };
    gen(n->l, d);
    int im;
    if (n->r->k == N_NUM && (im = imm12(n->r->val)) >= 0) op_imm(AL, A_CMP, 1, 0, slot_in(d, 0), im);
    else if (n->r->k == N_NUM && (im = imm12(0u - n->r->val)) >= 0 && n->r->val != 0x80000000u) op_imm(AL, A_CMN, 1, 0, slot_in(d, 0), im);
    else {
        gen(n->r, d + 1);
        int a = slot_in(d, 0), b = slot_in(d + 1, 1);
        op_reg(AL, A_CMP, 1, 0, a, b, 0, 0);
    }
    return (n->uns ? ucc : scc)[n->op - O_LT];
}

static void set_bool(int d, int cc)
{
    int r = slot_reg(d);
    op_imm(AL, A_MOV, 0, r, 0, 0);
    op_imm(cc, A_MOV, 0, r, 0, 1);
    if (d >= NREG_SLOTS) slot_out(d, r);
}

static void gen_cond2(node_t *n, bool jump_if, int label, int d)
{
    if (n->k == N_NUM) { if ((n->val != 0) == jump_if) branch(AL, 0, label); return; }
    if (n->k == N_NOT) { gen_cond(n->l, !jump_if, label, d); return; }
    if (n->k == N_BIN && n->op >= O_LT) { int cc = gen_cmp(n, d); branch(jump_if ? cc : cc ^ 1, 0, label); return; }
    if (n->k == N_LAND || n->k == N_LOR) {
        bool is_and = n->k == N_LAND;
        if (is_and == jump_if) {        // both sides are needed to decide to jump
            int skip = new_label();
            gen_cond(n->l, !is_and, skip, d);
            gen_cond(n->r, jump_if, label, d);
            put_label(skip);
        } else {
            gen_cond(n->l, jump_if, label, d);
            gen_cond(n->r, jump_if, label, d);
        }
        return;
    }
    gen(n, d);
    op_imm(AL, A_CMP, 1, 0, slot_in(d, 0), 0);
    branch(jump_if ? NE : EQ, 0, label);
}

// Loads from / stores to an lvalue. For a DEREF the address is in slot da.
static void lval_mem(bool load, node_t *l, int r, int da)
{
    if (l->k == N_LVAR) mem_imm(load, l->ty, r, 11, -(int32_t)l->val);
    else if (l->k == N_GVAR) mem_imm(load, l->ty, r, 10, (int32_t)l->val);
    else mem_checked(load, l->ty, r, slot_in(da, 2));
}

static void gen_cast(const type_t *ty, int d)
{
    if (ty->kind != TY_INT || ty->size == 4) return;
    if (ty == &ty_bool) { op_imm(AL, A_CMP, 1, 0, slot_in(d, 0), 0); set_bool(d, NE); return; }
    int a = slot_in(d, 0), r = slot_reg(d);
    if (ty->uns && ty->size == 1) op_imm(AL, A_AND, 0, r, a, 255);
    else {
        int sh = ty->size == 1 ? 24 : 16;
        op_reg(AL, A_MOV, 0, r, 0, a, 0, sh);
        op_reg(AL, A_MOV, 0, r, 0, r, ty->uns ? 1 : 2, sh);
    }
    if (d >= NREG_SLOTS) slot_out(d, r);
}

static void gen2(node_t *n, int d)
{
    slot_use(d);
    switch (n->k) {
        case N_NUM: { int r = slot_reg(d); load_const(r, n->val); if (d >= NREG_SLOTS) slot_out(d, r); return; }
        case N_LVAR: case N_GVAR: {
            if (!is_scalar(n->ty)) fail("a number or pointer is needed here");
            int r = slot_reg(d);
            lval_mem(true, n, r, d);
            if (d >= NREG_SLOTS) slot_out(d, r);
            return;
        }
        case N_DEREF: {
            if (!is_scalar(n->ty)) fail("a number or pointer is needed here");
            gen(n->l, d);
            int r = slot_reg(d);
            lval_mem(true, n, r, d);
            if (d >= NREG_SLOTS) slot_out(d, r);
            return;
        }
        case N_LADDR: {
            int r = slot_reg(d);
            op_reg(AL, A_SUB, 0, r, 11, 10, 0, 0);
            int im = imm12(n->val);
            if (im >= 0) op_imm(AL, A_SUB, 0, r, r, im);
            else { load_const(12, n->val); op_reg(AL, A_SUB, 0, r, r, 12, 0, 0); }
            if (d >= NREG_SLOTS) slot_out(d, r);
            return;
        }
        case N_ASSIGN: {
            bool de = n->l->k == N_DEREF;
            if (de) gen(n->l->l, d);
            int v = de ? d + 1 : d;
            gen(n->r, v);
            int r = slot_in(v, 0);
            lval_mem(false, n->l, r, d);
            if (de) slot_out(d, r);         // the value of the expression
            return;
        }
        case N_OPASSIGN: {                  // l = l op r, with the address computed once
            gen(n->l->l, d);
            slot_use(d + 1);
            int r = slot_reg(d + 1);
            lval_mem(true, n->l, r, d);
            if (d + 1 >= NREG_SLOTS) slot_out(d + 1, r);
            gen_binop(n->op, n->uns, d + 1, n->r);
            gen_cast(n->l->ty, d + 1);
            r = slot_in(d + 1, 0);
            lval_mem(false, n->l, r, d);
            slot_out(d, r);
            return;
        }
        case N_POSTINC: {                   // value before the change; val = what is added
            bool de = n->l->k == N_DEREF;
            if (de) gen(n->l->l, d);
            int v = de ? d + 1 : d;
            slot_use(v);
            int r = slot_reg(v);
            lval_mem(true, n->l, r, d);
            int im = imm12(n->val), o = A_ADD;
            if (im < 0) { im = imm12(0u - n->val); o = A_SUB; }
            if (im >= 0) op_imm(AL, o, 0, 3, r, im);
            else { load_const(12, n->val); op_reg(AL, A_ADD, 0, 3, r, 12, 0, 0); }
            if (n->l->ty == &ty_bool) { op_imm(AL, A_CMP, 1, 0, 3, 0); op_imm(NE, A_MOV, 0, 3, 0, 1); }
            if (v >= NREG_SLOTS) slot_out(v, r);
            lval_mem(false, n->l, 3, d);
            if (de) slot_out(d, slot_in(v, 0));
            return;
        }
        case N_CAST:
            if (n->ty->kind == TY_VOID && n->l->ty->kind == TY_STRUCT) return;
            gen(n->l, d);
            if (!n->op) gen_cast(n->ty, d);
            return;
        case N_BIN:
            if (n->op >= O_LT) { int cc = gen_cmp(n, d); set_bool(d, cc); return; }
            gen(n->l, d);
            gen_binop(n->op, n->uns, d, n->r);
            return;
        case N_NOT:
            gen(n->l, d);
            op_imm(AL, A_CMP, 1, 0, slot_in(d, 0), 0);
            set_bool(d, EQ);
            return;
        case N_LAND: case N_LOR: {
            int no = new_label(), end = new_label();
            gen_cond(n, false, no, d);
            gen(num(1, &ty_int), d);
            branch(AL, 0, end);
            put_label(no);
            gen(num(0, &ty_int), d);
            put_label(end);
            return;
        }
        case N_NEG: case N_BNOT: {
            gen(n->l, d);
            int a = slot_in(d, 0), r = slot_reg(d);
            if (n->k == N_NEG) op_imm(AL, A_RSB, 0, r, a, 0);
            else op_reg(AL, A_MVN, 0, r, 0, a, 0, 0);
            if (d >= NREG_SLOTS) slot_out(d, r);
            return;
        }
        case N_COND: {
            int no = new_label(), end = new_label();
            gen_cond(n->c, false, no, d);
            gen(n->l, d);
            branch(AL, 0, end);
            put_label(no);
            gen(n->r, d);
            put_label(end);
            return;
        }
        case N_COMMA: gen(n->l, d); gen(n->r, d); return;
        case N_COPY: {
            gen(n->l, d);
            gen(n->r, d + 1);
            int a = slot_in(d, 0), b = slot_in(d + 1, 1);
            frame_adjust(A_SUB, 11);
            mem_imm(false, &ty_int, a, 11, -4);
            mem_imm(false, &ty_int, b, 11, -8);
            load_const(2, n->val);
            mem_imm(false, &ty_int, 2, 11, -12);
            op_reg(AL, A_SUB, 0, 1, 11, 10, 0, 0);
            load_const(2, 3);
            call_helper(CC_H_BUILTIN + CC_B_MEMMOVE);
            frame_adjust(A_ADD, 11);
            return;
        }
        case N_CALL: {
            for (int i = 0; i < n->nargs; i++) gen(n->args[i], d + i);
            frame_adjust(A_SUB, 11);        // arguments go right below this frame
            for (int i = 0; i < n->nargs; i++) mem_imm(false, &ty_int, slot_in(d + i, 0), 11, -4 * (i + 1));
            if (n->fn->kind == S_BUILTIN) {
                op_reg(AL, A_SUB, 0, 1, 11, 10, 0, 0);          // r1 = sandbox address just above the arguments
                load_const(2, (uint32_t)n->nargs);
                call_helper(CC_H_BUILTIN + n->fn->val);
            } else branch(AL, 1, n->fn->label);
            frame_adjust(A_ADD, 11);
            slot_out(d, 0);
            return;
        }
        default: fail("internal error");
    }
}

// Long chains (a + b + c + ...) make deep trees: keep the recursion bounded.
static void gen_enter(void) { if (++C->gdepth > 160) fail("expression too complicated: split it up"); }
static void gen(node_t *n, int d) { gen_enter(); gen2(n, d); C->gdepth--; }
static void gen_cond(node_t *n, bool jump_if, int label, int d) { gen_enter(); gen_cond2(n, jump_if, label, d); C->gdepth--; }

// ---------------------------------------------------------------- symbols

static sym_t *find_sym(const char *name, bool tag)
{
    for (sym_t *s = C->syms; s; s = s->next) if ((s->kind == S_TAG) == tag && !strcmp(s->name, name)) return s;
    return NULL;
}
static sym_t *add_sym(const char *name, int kind, type_t *ty)
{
    sym_t *o = find_sym(name, kind == S_TAG);
    if (o && o->depth == C->depth && o->kind != S_BUILTIN) fail("'%s' is defined twice", name);
    sym_t *s = anew(sizeof(*s));
    s->name = name; s->kind = kind; s->ty = ty; s->depth = C->depth; s->line = C->line;
    s->next = C->syms;
    C->syms = s;
    return s;
}
static void scope_out(void) { while (C->syms && C->syms->depth == C->depth) C->syms = C->syms->next; C->depth--; }

static uint32_t data_alloc(uint32_t size, uint32_t align)
{
    uint32_t at = (C->nd + align - 1) & ~(align - 1);
    uint32_t end = at + size;
    if (end < at || CC_DATA_START + end > C->mem_size - CC_STACK_SIZE - CC_STACK_GUARD) fail("too much global data");
    if (end > C->capd) {
        uint32_t nc = C->capd ? C->capd : 4096;
        while (nc < end) nc *= 2;
        uint8_t *d = realloc(C->data, nc);
        if (!d) fail("out of memory");
        memset(d + C->capd, 0, nc - C->capd);
        C->data = d; C->capd = nc;
    }
    memset(C->data + at, 0, size);      // sizeof may have released a used area
    C->nd = end;
    return CC_DATA_START + at;
}
static uint32_t add_string(const char *s, uint32_t n)
{
    uint32_t a = data_alloc(n + 1, 1);
    memcpy(C->data + a - CC_DATA_START, s, n);
    return a;
}
static uint32_t local_alloc(const type_t *t)        // returns the distance below r11
{
    uint32_t a = t->align < 4 && t->size < 4 ? 4 : (t->align < 4 ? 4 : t->align);
    uint32_t size = (t->size + a - 1) & ~(a - 1);
    if (size > 32768 || C->locals + size > 32768) fail("too many local variables (use a global array or malloc)");
    C->locals += size;
    return C->locals;
}

// ---------------------------------------------------------------- declarations

static node_t *expr(void);
static node_t *assign_expr(void);
static type_t *type_spec(int *flags);
static type_t *declarator(type_t *base, const char **name, bool abstract_ok);

static uint32_t const_expr(void)
{
    node_t *n = rval(assign_expr());
    if (n->k != N_NUM) fail("a constant is needed here");
    return n->val;
}

static bool starts_type(void)
{
    static const char *kw[] = { "void", "char", "short", "int", "long", "unsigned", "signed", "struct", "enum", "const", "volatile",
                                "static", "register", "inline", "extern", "union", "float", "double" };
    tok_t *t = cur();
    if (t->kind != T_ID) return false;
    for (size_t i = 0; i < sizeof(kw) / sizeof(kw[0]); i++) if (!strcmp(t->s, kw[i])) return true;
    sym_t *s = find_sym(t->s, false);
    return s && s->kind == S_TYPEDEF;
}

static type_t *struct_spec(void)
{
    const char *tag = cur()->kind == T_ID ? need_id() : NULL;
    type_t *t = NULL;
    if (tag) { sym_t *s = find_sym(tag, true); if (s && (s->depth == C->depth || !peek("{"))) t = s->ty; }
    if (!t) {
        t = anew(sizeof(*t));
        t->kind = TY_STRUCT; t->align = 1;
        if (tag) add_sym(tag, S_TAG, t);
    }
    if (!accept("{")) return t;
    if (t->complete) fail("struct '%s' is defined twice", tag ? tag : "?");
    field_t **tail = &t->fields;
    uint32_t off = 0;
    while (!accept("}")) {
        type_t *base = type_spec(NULL);
        do {
            const char *name = NULL;
            type_t *ft = declarator(base, &name, false);
            if (!ft->complete || ft->kind == TY_VOID) fail("field '%s' has an incomplete type", name);
            if (peek(":")) fail("bit-fields are not supported");
            for (field_t *f = t->fields; f; f = f->next) if (!strcmp(f->name, name)) fail("field '%s' is defined twice", name);
            off = (off + ft->align - 1) & ~(ft->align - 1);
            field_t *f = anew(sizeof(*f));
            f->name = name; f->ty = ft; f->off = off;
            *tail = f;
            tail = &f->next;
            off += ft->size;
            if (off > C->mem_size) fail("struct too large");
            if (ft->align > t->align) t->align = ft->align;
        } while (accept(","));
        need(";");
    }
    t->size = (off + t->align - 1) & ~(t->align - 1);
    if (!t->size) fail("empty struct");
    t->complete = true;
    return t;
}

// Type specifiers. *flags: 1 = static.
static type_t *type_spec(int *flags)
{
    enter();
    type_t *t = NULL;
    int uns = -1, size = 0, longs = 0;
    bool any = false;
    for (;;) {
        tok_t *k = cur();
        if (k->kind != T_ID) break;
        if (accept("const") || accept("volatile") || accept("register") || accept("inline") || accept("extern")) continue;
        if (accept("static")) { if (flags) *flags |= 1; continue; }
        if (accept("unsigned")) { uns = 1; any = true; continue; }
        if (accept("signed")) { uns = 0; any = true; continue; }
        if (accept("char")) { size = 1; any = true; continue; }
        if (accept("short")) { size = 2; any = true; continue; }
        if (accept("int")) { any = true; continue; }
        if (accept("long")) { if (++longs > 1) fail("64-bit types are not supported (umulh() gives the high half of a product)"); any = true; continue; }
        if (peek("float") || peek("double")) fail("floating point is not supported");
        if (peek("union")) fail("unions are not supported");
        if (any || t) break;
        if (accept("void")) { t = &ty_void; continue; }
        if (accept("struct")) { t = struct_spec(); continue; }
        if (accept("enum")) {
            if (cur()->kind == T_ID) C->p++;
            if (accept("{")) {
                uint32_t v = 0;
                while (!accept("}")) {
                    const char *n = need_id();
                    if (accept("=")) v = const_expr();
                    add_sym(n, S_CONST, &ty_int)->val = v++;
                    if (!accept(",")) { need("}"); break; }
                }
            }
            t = &ty_int;
            continue;
        }
        sym_t *s = find_sym(k->s, false);
        if (s && s->kind == S_TYPEDEF) { t = s->ty; C->p++; continue; }
        break;
    }
    if (!t) {
        if (!any) fail("expected a type before '%s'", tokname(cur()));
        t = size == 1 ? (uns == 1 ? &ty_uchar : &ty_char) : size == 2 ? (uns == 1 ? &ty_ushort : &ty_short) : uns == 1 ? &ty_uint : &ty_int;
    }
    leave();
    return t;
}

static type_t *array_suffix(type_t *t, bool allow_empty)
{
    if (!accept("[")) return t;
    enter();
    uint32_t n = 0;
    bool empty = accept("]");
    if (!empty) {
        n = const_expr();
        need("]");
        if (!n || n > C->mem_size) fail("bad array size");
    } else if (!allow_empty) fail("array size is missing");
    t = array_suffix(t, false);
    leave();
    type_t *a = array_of(t, n);
    if (empty) a->complete = false;
    return a;
}

static type_t *declarator(type_t *base, const char **name, bool abstract_ok)
{
    type_t *t = base;
    while (accept("*")) { t = ptr_to(t); while (accept("const") || accept("volatile")) { } }
    if (peek("(")) fail("function pointers are not supported");
    if (cur()->kind == T_ID) *name = need_id();
    else if (!abstract_ok) fail("expected a name before '%s'", tokname(cur()));
    return array_suffix(t, true);
}

// ---------------------------------------------------------------- expressions

static node_t *unary(void);

static node_t *member(node_t *s, const char *name)
{
    if (s->ty->kind != TY_STRUCT || !s->ty->complete) fail("this is not a struct");
    for (field_t *f = s->ty->fields; f; f = f->next) {
        if (strcmp(f->name, name)) continue;
        node_t *n;
        if (s->k == N_LVAR) { n = mk(N_LVAR, f->ty); n->val = s->val - f->off; }
        else if (s->k == N_GVAR) { n = mk(N_GVAR, f->ty); n->val = s->val + f->off; }
        else if (s->k == N_DEREF) { n = mk(N_DEREF, f->ty); n->l = raw_bin(O_ADD, true, &ty_pvoid, s->l, num(f->off, &ty_uint)); }
        else fail("cannot use a field of this");
        return n;
    }
    fail("the struct has no field '%s'", name);
}

static node_t *deref(node_t *p)
{
    p = rval(p);
    if (!is_ptr(p->ty)) fail("this is not a pointer");
    if (p->ty->base->kind == TY_VOID) fail("cannot use what a void pointer points to (cast it first)");
    type_t *b = p->ty->base;
    // A constant address that is certainly valid needs no check at run time.
    if (p->k == N_NUM && is_scalar(b) && p->val >= CC_DATA_START && p->val < C->mem_size && p->val % b->size == 0) {
        node_t *g = mk(N_GVAR, b);
        g->val = p->val;
        return g;
    }
    node_t *n = mk(N_DEREF, b);
    n->l = p;
    return n;
}

static node_t *incdec(node_t *l, bool inc, bool post)
{
    if (!is_lval(l) || !is_scalar(l->ty)) fail("cannot change this with ++ or --");
    uint32_t step = is_ptr(l->ty) ? elem_size(l->ty) : 1;
    if (post) {
        node_t *n = mk(N_POSTINC, l->ty);
        n->l = l; n->val = inc ? step : 0u - step;
        return n;
    }
    if (l->k != N_DEREF) return assign(l, raw_bin(inc ? O_ADD : O_SUB, true, promote(l->ty), l, num(step, &ty_uint)));
    node_t *n = mk(N_OPASSIGN, l->ty);
    n->l = l; n->op = inc ? O_ADD : O_SUB; n->uns = true; n->r = num(step, &ty_uint);
    return n;
}

static node_t *call(const char *name)
{
    sym_t *f = find_sym(name, false);
    if (!f) fail("unknown function '%s'", name);
    if (f->kind != S_FUNC && f->kind != S_BUILTIN) fail("'%s' is not a function", name);
    node_t *n = mk(N_CALL, f->ty);
    n->fn = f;
    while (!accept(")")) {
        if (n->nargs) need(",");
        if (n->nargs >= MAX_ARGS) fail("too many arguments (at most %d)", MAX_ARGS);
        node_t *a = scalar(assign_expr());
        if (f->kind == S_FUNC && n->nargs < f->nparams) a = cast(a, f->params[n->nargs]);
        n->args[n->nargs++] = a;
    }
    if (f->nparams < 0 ? n->nargs < -f->nparams - 1 : n->nargs != f->nparams)
        fail("%s() takes %s%d argument(s)", name, f->nparams < 0 ? "at least " : "", f->nparams < 0 ? -f->nparams - 1 : f->nparams);
    return n;
}

static node_t *primary(void)
{
    tok_t *t = cur();
    if (accept("(")) { node_t *n = expr(); need(")"); return n; }
    if (t->kind == T_NUM) { C->p++; return num(t->val, t->uns ? &ty_uint : &ty_int); }
    if (t->kind == T_STR) {
        // adjacent strings are joined
        int e = C->p, total = 0;
        while (C->t[e].kind == T_STR) total += C->t[e++].len;
        char *s = anew((size_t)total + 1);
        int o = 0;
        while (C->p < e) { memcpy(s + o, C->t[C->p].s, (size_t)C->t[C->p].len); o += C->t[C->p].len; C->p++; }
        node_t *n = mk(N_GVAR, array_of(&ty_char, (uint32_t)total + 1));
        n->val = add_string(s, (uint32_t)total);
        return n;
    }
    if (t->kind != T_ID) fail("unexpected '%s'", tokname(t));
    const char *name = need_id();
    if (accept("(")) return call(name);
    sym_t *s = find_sym(name, false);
    if (!s) fail("'%s' is not defined", name);
    if (s->kind == S_CONST) return num(s->val, s->ty);
    if (s->kind != S_LOCAL && s->kind != S_GLOBAL) fail("'%s' cannot be used here", name);
    // An array without a size gets its place in memory only after its values: "int a[] = { a[0] };"
    if (!s->ty->complete) fail("'%s' is used before its size is known (write the size in [ ])", name);
    node_t *n = mk(s->kind == S_LOCAL ? N_LVAR : N_GVAR, s->ty);
    n->val = s->val;
    return n;
}

static node_t *postfix(void)
{
    node_t *n = primary();
    for (;;) {
        if (accept("[")) { node_t *i = expr(); need("]"); n = deref(bin(O_ADD, n, i)); }
        else if (accept(".")) n = member(n, need_id());
        else if (accept("->")) n = member(deref(n), need_id());
        else if (accept("++")) n = incdec(n, true, true);
        else if (accept("--")) n = incdec(n, false, true);
        else return n;
    }
}

static type_t *type_name(void)
{
    const char *nm = NULL;
    type_t *t = declarator(type_spec(NULL), &nm, true);
    if (nm) fail("unexpected '%s'", nm);
    return t;
}

static node_t *unary2(void)
{
    if (accept("+")) { node_t *n = scalar(unary()); return cast(n, promote(n->ty)); }
    if (accept("-")) {
        node_t *n = scalar(unary());
        type_t *t = promote(n->ty);
        if (n->k == N_NUM) return num(0u - n->val, t);
        node_t *r = mk(N_NEG, t); r->l = n;
        return r;
    }
    if (accept("~")) {
        node_t *n = scalar(unary());
        type_t *t = promote(n->ty);
        if (n->k == N_NUM) return num(~n->val, t);
        node_t *r = mk(N_BNOT, t); r->l = n;
        return r;
    }
    if (accept("!")) {
        node_t *n = scalar(unary());
        if (n->k == N_NUM) return num(!n->val, &ty_int);
        node_t *r = mk(N_NOT, &ty_int); r->l = n;
        return r;
    }
    if (accept("*")) return deref(unary());
    if (accept("&")) { node_t *n = unary(); if (!is_lval(n)) fail("cannot take the address of this"); return addr_of(n, ptr_to(n->ty)); }
    if (accept("++")) return incdec(unary(), true, false);
    if (accept("--")) return incdec(unary(), false, false);
    if (accept("sizeof")) {
        type_t *t;
        if (peek("(")) {
            int save = C->p++;
            if (starts_type()) { t = type_name(); need(")"); }
            else { C->p = save; uint32_t nd = C->nd; t = unary()->ty; C->nd = nd; }
        } else { uint32_t nd = C->nd; t = unary()->ty; C->nd = nd; }
        if (!t->complete) fail("sizeof an incomplete type");
        return num(t->size, &ty_uint);
    }
    if (peek("(")) {
        int save = C->p++;
        if (starts_type()) {
            type_t *t = type_name();
            need(")");
            return cast(unary(), t);
        }
        C->p = save;
    }
    return postfix();
}
static node_t *unary(void) { enter(); node_t *n = unary2(); leave(); return n; }

static int binop(const tok_t *t, int *op)       // returns the precedence, 0 if not a binary operator
{
    static const struct { const char *s; int8_t prec, op; } ops[] = {
        { "*", 10, O_MUL }, { "/", 10, O_DIV }, { "%", 10, O_MOD }, { "+", 9, O_ADD }, { "-", 9, O_SUB }, { "<<", 8, O_SHL }, { ">>", 8, O_SHR },
        { "<", 7, O_LT }, { "<=", 7, O_LE }, { ">", 7, O_GT }, { ">=", 7, O_GE }, { "==", 6, O_EQ }, { "!=", 6, O_NE },
        { "&", 5, O_AND }, { "^", 4, O_XOR }, { "|", 3, O_OR }, { "&&", 2, -1 }, { "||", 1, -2 } };
    if (t->kind != T_PUNCT) return 0;
    for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) if (!strcmp(t->s, ops[i].s)) { *op = ops[i].op; return ops[i].prec; }
    return 0;
}

static node_t *binary(int min)
{
    enter();
    node_t *l = unary();
    int op, p;
    while ((p = binop(cur(), &op)) >= min && p) {
        C->p++;
        node_t *r = binary(p + 1);
        if (op >= 0) { l = bin(op, l, r); continue; }
        l = scalar(l); r = scalar(r);
        if (l->k == N_NUM && (op == -1) == (l->val == 0)) { l = num(op == -2, &ty_int); continue; }     // 0 && x, 1 || x
        if (l->k == N_NUM && r->k == N_NUM) { l = num(r->val != 0, &ty_int); continue; }
        node_t *n = mk(op == -1 ? N_LAND : N_LOR, &ty_int);
        n->l = l; n->r = r;
        l = n;
    }
    leave();
    return l;
}

static node_t *cond_expr(void)
{
    node_t *c = binary(1);
    if (!accept("?")) return c;
    enter();
    c = scalar(c);
    node_t *l = rval(expr());
    need(":");
    node_t *r = rval(cond_expr());
    leave();
    type_t *t;
    if (l->ty->kind == TY_VOID || r->ty->kind == TY_VOID) t = &ty_void;
    else if (is_ptr(l->ty)) t = l->ty;
    else if (is_ptr(r->ty)) t = r->ty;
    else { l = scalar(l); r = scalar(r); t = arith(l->ty, r->ty); }
    if (c->k == N_NUM) return cast(c->val ? l : r, t);
    node_t *n = mk(N_COND, t);
    n->c = c; n->l = l; n->r = r;
    return n;
}

static node_t *assign_expr(void)
{
    enter();
    node_t *l = cond_expr();
    static const struct { const char *s; int op; } ops[] = { { "+=", O_ADD }, { "-=", O_SUB }, { "*=", O_MUL }, { "/=", O_DIV }, { "%=", O_MOD },
        { "&=", O_AND }, { "|=", O_OR }, { "^=", O_XOR }, { "<<=", O_SHL }, { ">>=", O_SHR } };
    if (accept("=")) l = assign(l, assign_expr());
    else for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
        if (!accept(ops[i].s)) continue;
        node_t *r = assign_expr();
        if (!is_lval(l) || !is_scalar(l->ty)) fail("cannot assign to this");
        node_t *b = bin(ops[i].op, l, r);       // checks the types and scales pointers
        if (l->k != N_DEREF) { l = assign(l, b); break; }
        node_t *n = mk(N_OPASSIGN, l->ty);
        n->l = l;
        if (b->k == N_BIN && b->l == l) { n->op = b->op; n->uns = b->uns; n->r = b->r; }
        else {      // the operation was simplified away (x += 0, x *= 1): keep the original form
            type_t *t = is_ptr(l->ty) ? &ty_uint : arith(l->ty, scalar(r)->ty);
            n->op = ops[i].op; n->uns = t->uns; n->r = scalar(r);
        }
        l = n;
        break;
    }
    leave();
    return l;
}

static node_t *expr(void)
{
    node_t *l = assign_expr();
    while (accept(",")) {
        node_t *r = assign_expr();
        node_t *n = mk(N_COMMA, rval(r)->ty);
        n->l = rval(l); n->r = rval(r);
        l = n;
    }
    return l;
}

// Evaluates an expression for its side effects.
static void gen_stmt(node_t *n)
{
    if (n->k == N_COMMA) { gen_enter(); gen_stmt(n->l); C->gdepth--; gen_stmt(n->r); return; }
    if (n->k == N_CAST) { gen_stmt(n->l); return; }
    if (n->k == N_NUM || n->k == N_LVAR || n->k == N_GVAR || n->k == N_LADDR) return;
    gen(n, 0);
}

// ---------------------------------------------------------------- initializers

typedef struct init { uint32_t off; type_t *ty; node_t *e; const char *str; uint32_t slen; struct init *next; } init_t;
typedef struct { init_t *head, **tail; uint32_t extent; } initlist;

static void add_init(initlist *il, uint32_t off, type_t *ty, node_t *e, const char *str, uint32_t slen)
{
    init_t *i = anew(sizeof(*i));
    i->off = off; i->ty = ty; i->e = e; i->str = str; i->slen = slen;
    *il->tail = i;
    il->tail = &i->next;
}

static void parse_init(type_t *t, uint32_t off, initlist *il, uint32_t *arr_len)
{
    enter();
    if (t->kind == TY_ARR) {
        bool brace = peek("{") && C->t[C->p + 1].kind == T_STR && t->base->kind == TY_INT && t->base->size == 1;
        if (brace) C->p++;
        if (cur()->kind == T_STR && t->base->kind == TY_INT && t->base->size == 1) {
            uint32_t total = 0;
            int e = C->p;
            while (C->t[e].kind == T_STR) total += (uint32_t)C->t[e++].len;
            char *s = anew(total + 1);
            uint32_t o = 0;
            while (C->p < e) { memcpy(s + o, C->t[C->p].s, (size_t)C->t[C->p].len); o += (uint32_t)C->t[C->p].len; C->p++; }
            if (t->complete && total > t->len) fail("the string is longer than the array");
            add_init(il, off, t, NULL, s, total);
            if (arr_len) *arr_len = total + 1;
            if (brace) need("}");
            leave();
            return;
        }
        need("{");
        uint32_t i = 0, max = 0;
        while (!accept("}")) {
            if (accept("[")) { i = const_expr(); need("]"); need("="); }
            if (t->complete ? i >= t->len : i > C->mem_size / t->base->size) fail("too many values for the array");
            parse_init(t->base, off + i * t->base->size, il, NULL);
            if (++i > max) max = i;
            if (!accept(",")) { need("}"); break; }
        }
        if (arr_len) *arr_len = max;
        leave();
        return;
    }
    if (t->kind == TY_STRUCT) {
        if (!peek("{")) {
            node_t *e = assign_expr();
            if (e->ty != t) fail("struct values need { }");
            add_init(il, off, t, e, NULL, 0);
            leave();
            return;
        }
        need("{");
        field_t *f = t->fields;
        while (!accept("}")) {
            if (accept(".")) {
                const char *n = need_id();
                for (f = t->fields; f && strcmp(f->name, n); f = f->next) { }
                need("=");
            }
            if (!f) fail("too many values for the struct");
            parse_init(f->ty, off + f->off, il, NULL);
            f = f->next;
            if (!accept(",")) { need("}"); break; }
        }
        leave();
        return;
    }
    bool brace = accept("{");
    node_t *e = cast(assign_expr(), t);
    if (brace) { accept(","); need("}"); }
    add_init(il, off, t, e, NULL, 0);
    leave();
}

static type_t *fix_len(type_t *t, bool has_init, uint32_t n)
{
    if (t->kind == TY_ARR && !t->complete) {
        if (!has_init || !n) fail("array size is missing");
        t->len = n; t->size = t->base->size * n; t->complete = true;
    }
    if (!t->complete || t->kind == TY_VOID) fail("variable has an incomplete type");
    return t;
}

static void global_var(const char *name, type_t *t)
{
    initlist il = { 0 };
    il.tail = &il.head;
    uint32_t n = 0;
    bool has = accept("=");
    sym_t *s = add_sym(name, S_GLOBAL, t);
    // The values may use the variable itself (struct N g = { &g };), so it needs its address first.
    bool open = t->kind == TY_ARR && !t->complete;
    if (!open) s->val = data_alloc(fix_len(t, has, n)->size, t->align < 4 ? 4 : t->align);
    if (has) parse_init(t, 0, &il, &n);
    if (open) s->val = data_alloc(fix_len(t, has, n)->size, t->align < 4 ? 4 : t->align);
    uint8_t *d = C->data + s->val - CC_DATA_START;
    for (init_t *i = il.head; i; i = i->next) {
        if (i->str) { memcpy(d + i->off, i->str, i->slen); continue; }
        if (i->e->k != N_NUM) fail("a global can only start with a constant value");
        for (uint32_t b = 0; b < i->ty->size; b++) d[i->off + b] = (uint8_t)(i->e->val >> (8 * b));
    }
}

static void local_var(const char *name, type_t *t)
{
    initlist il = { 0 };
    il.tail = &il.head;
    uint32_t n = 0;
    bool has = accept("=");
    sym_t *s = add_sym(name, S_LOCAL, t);
    if (is_scalar(t)) {
        s->val = local_alloc(t);
        if (!has) return;
        node_t *v = mk(N_LVAR, t);
        v->val = s->val;
        bool brace = accept("{");
        gen_stmt(assign(v, assign_expr()));
        if (brace) need("}");
        return;
    }
    // As for globals. Here a wrong place would even be dangerous: locals are used without a check at run time.
    bool open = t->kind == TY_ARR && !t->complete;
    if (!open) s->val = local_alloc(fix_len(t, has, n));
    if (has) parse_init(t, 0, &il, &n);
    if (open) s->val = local_alloc(fix_len(t, has, n));
    if (!has) return;
    if (!(il.head && !il.head->next && il.head->ty == t && il.head->e)) {       // clear it first, unless it is a plain struct copy
        node_t *a = mk(N_LADDR, &ty_pvoid);
        a->val = s->val;
        gen(a, 0);
        mov(1, 4);
        load_const(2, t->size);
        call_helper(CC_H_FILL);
    }
    for (init_t *i = il.head; i; i = i->next) {
        if (i->str) {
            for (uint32_t b = 0; b < i->slen; b++) {
                node_t *v = mk(N_LVAR, &ty_char);
                v->val = s->val - i->off - b;
                gen_stmt(assign(v, num((uint32_t)(int)(signed char)i->str[b], &ty_char)));
            }
            continue;
        }
        node_t *v = mk(N_LVAR, i->ty);
        v->val = s->val - i->off;
        gen_stmt(assign(v, i->e));
    }
}

// ---------------------------------------------------------------- statements

static void statement(void);

static void declaration(void)
{
    int flags = 0;
    bool td = accept("typedef");
    type_t *base = type_spec(&flags);
    if (accept(";")) return;
    do {
        const char *name = NULL;
        type_t *t = declarator(base, &name, false);
        if (td) add_sym(name, S_TYPEDEF, t);
        else if (flags & 1) global_var(name, t);
        else local_var(name, t);
    } while (accept(","));
    need(";");
}

static void block(void)
{
    C->depth++;
    while (!accept("}")) {
        if (cur()->kind == T_EOF) fail("missing '}'");
        statement();
    }
    scope_out();
}

static void loop_body(int brk, int cont)
{
    int sb = C->brk, sc = C->cont;
    C->brk = brk; C->cont = cont;
    statement();
    C->brk = sb; C->cont = sc;
}

static void statement(void)
{
    enter();
    if (accept("{")) block();
    else if (accept(";")) { }
    else if (accept("if")) {
        int no = new_label();
        need("(");
        gen_cond(scalar(expr()), false, no, 0);
        need(")");
        statement();
        if (accept("else")) {
            int end = new_label();
            branch(AL, 0, end);
            put_label(no);
            statement();
            put_label(end);
        } else put_label(no);
    } else if (accept("while")) {
        int top = new_label(), end = new_label();
        put_label(top);
        spend_fuel();
        need("(");
        gen_cond(scalar(expr()), false, end, 0);
        need(")");
        loop_body(end, top);
        branch(AL, 0, top);
        put_label(end);
    } else if (accept("do")) {
        int top = new_label(), cont = new_label(), end = new_label();
        put_label(top);
        spend_fuel();
        loop_body(end, cont);
        need("while"); need("(");
        put_label(cont);
        gen_cond(scalar(expr()), true, top, 0);
        need(")"); need(";");
        put_label(end);
    } else if (accept("for")) {
        int top = new_label(), cont = new_label(), end = new_label();
        C->depth++;
        need("(");
        if (starts_type()) declaration();
        else if (!accept(";")) { gen_stmt(expr()); need(";"); }
        put_label(top);
        spend_fuel();
        if (!accept(";")) { gen_cond(scalar(expr()), false, end, 0); need(";"); }
        node_t *step = peek(")") ? NULL : expr();
        need(")");
        loop_body(end, cont);
        put_label(cont);
        if (step) gen_stmt(step);
        branch(AL, 0, top);
        put_label(end);
        scope_out();
    } else if (accept("switch")) {
        int disp = new_label(), end = new_label();
        need("(");
        gen(scalar(expr()), 0);
        need(")");
        branch(AL, 0, disp);
        int first = C->ncase, sdef = C->def_label;
        bool sw = C->in_switch;
        C->def_label = -1; C->in_switch = true;
        loop_body(end, C->cont);
        branch(AL, 0, end);
        put_label(disp);                        // the value is still in slot 0 here
        for (int i = first; i < C->ncase; i++) {
            int im = imm12(C->cases[i].v);
            if (im >= 0) op_imm(AL, A_CMP, 1, 0, 4, im);
            else { load_const(12, C->cases[i].v); op_reg(AL, A_CMP, 1, 0, 4, 12, 0, 0); }
            branch(EQ, 0, C->cases[i].label);
        }
        branch(AL, 0, C->def_label >= 0 ? C->def_label : end);
        put_label(end);
        C->ncase = first; C->def_label = sdef; C->in_switch = sw;
    } else if (accept("case")) {
        if (!C->in_switch) fail("case outside a switch");
        uint32_t v = const_expr();
        need(":");
        C->cases = grow(C->cases, &C->capcase, C->ncase, sizeof(*C->cases), 4096);
        C->cases[C->ncase].v = v;
        C->cases[C->ncase].label = new_label();
        put_label(C->cases[C->ncase++].label);
        if (!peek("}")) statement();
    } else if (accept("default")) {
        if (!C->in_switch) fail("default outside a switch");
        need(":");
        C->def_label = new_label();
        put_label(C->def_label);
        if (!peek("}")) statement();
    } else if (accept("break")) {
        if (C->brk < 0) fail("break outside a loop");
        branch(AL, 0, C->brk);
        need(";");
    } else if (accept("continue")) {
        if (C->cont < 0) fail("continue outside a loop");
        branch(AL, 0, C->cont);
        need(";");
    } else if (accept("return")) {
        if (!accept(";")) {
            node_t *n = expr();
            if (C->ret->kind == TY_VOID) fail("this function returns nothing");
            gen(cast(n, C->ret), 0);
            mov(0, 4);
            need(";");
        } else if (C->ret->kind != TY_VOID) fail("return needs a value");
        branch(AL, 0, C->ret_label);
    } else if (peek("goto") || peek("asm") || peek("__asm__")) fail("'%s' is not supported", cur()->s);
    else if (peek("typedef") || starts_type()) declaration();
    else { gen_stmt(rval(expr())); need(";"); }
    leave();
}

// ---------------------------------------------------------------- functions

static void function(sym_t *f, const char *const *names)
{
    f->defined = true;
    put_label(f->label);
    C->ret = f->ty;
    C->locals = 0; C->max_slot = 0; C->nff = 0;
    C->ret_label = new_label();
    C->brk = C->cont = -1;
    C->depth++;
    for (int i = 0; i < f->nparams; i++) {      // the caller stored the arguments right below r11
        if (!names[i]) fail("parameter %d needs a name", i + 1);
        add_sym(names[i], S_LOCAL, f->params[i])->val = local_alloc(&ty_int);
    }
    emit(0xE92D41F0);                           // push {r4-r8, lr}
    int sp_fix = C->nc;
    op_imm(AL, A_SUB, 0, 13, 13, 0);            // sub sp, sp, #spill
    // Stack check: the whole frame must lie above the limit.
    frame_adjust(A_SUB, 12);
    op_reg(AL, A_SUB, 0, 12, 12, 10, 0, 0);
    op_imm(AL, A_CMP, 1, 0, 12, imm12(C->mem_size - CC_STACK_SIZE));
    branch_stub(LT, STUB_STACK);                // signed: far below the base is negative
    spend_fuel();
    block();
    if (f->ty->kind != TY_VOID) op_imm(AL, A_MOV, 0, 0, 0, 0);      // falling off the end returns 0
    put_label(C->ret_label);
    int sp_fix2 = C->nc;
    op_imm(AL, A_ADD, 0, 13, 13, 0);
    emit(0xE8BD81F0);                           // pop {r4-r8, pc}
    scope_out();

    uint32_t spill = C->max_slot >= NREG_SLOTS ? (uint32_t)(C->max_slot - NREG_SLOTS + 1) * 4 : 0;
    spill = (spill + 7) & ~7u;
    C->code[sp_fix] |= spill;
    C->code[sp_fix2] |= spill;
    // The sandbox frame is at least twice the native one, so the sandbox stack
    // limit also bounds how much of the thread's own stack can be used.
    uint32_t fs = (C->locals + 7) & ~7u, min = 2 * (24 + spill);
    if (fs < min) fs = min;
    for (int i = 0; i < C->nff; i++) {
        C->code[C->frame_fix[i]] |= (fs >> 2) & 0xFF;
        C->code[C->frame_fix[i] + 1] |= (fs >> 10) & 0xFF;
    }
}

static void top_level(void)
{
    if (accept(";")) return;
    int flags = 0;
    bool td = accept("typedef");
    type_t *base = type_spec(&flags);
    if (accept(";")) return;
    for (;;) {
        const char *name = NULL;
        type_t *t = declarator(base, &name, false);
        if (td) add_sym(name, S_TYPEDEF, t);
        else if (accept("(")) {
            type_t *params[MAX_ARGS];
            const char *names[MAX_ARGS] = { 0 };
            int np = 0;
            if (t->kind == TY_STRUCT || t->kind == TY_ARR) fail("a function can only return a number or pointer");
            if (peek("void") && tis(&C->t[C->p + 1], ")")) C->p++;
            while (!accept(")")) {
                if (np) need(",");
                if (peek("...")) fail("functions with a variable number of arguments are not supported");
                if (np >= MAX_ARGS) fail("too many parameters (at most %d)", MAX_ARGS);
                type_t *pt = declarator(type_spec(NULL), &names[np], true);
                if (pt->kind == TY_ARR) pt = ptr_to(pt->base);
                if (!is_scalar(pt)) fail("pass a pointer instead of a struct");
                params[np++] = pt;
            }
            sym_t *f = find_sym(name, false);
            if (f && f->kind == S_FUNC) {
                if (f->nparams != np || f->ty != t) { if (f->nparams != np || f->ty->kind != t->kind) fail("%s() does not match its earlier declaration", name); }
            } else {
                f = add_sym(name, S_FUNC, t);
                f->label = new_label();
                f->nparams = np;
            }
            memcpy(f->params, params, sizeof(params[0]) * (size_t)np);
            if (accept("{")) {
                if (f->defined) fail("%s() is defined twice", name);
                function(f, names);
                return;
            }
        } else global_var(name, t);
        if (!accept(",")) break;
    }
    need(";");
}

static void add_typedefs(void)
{
    static const struct { const char *n; type_t *t; } td[] = {
        { "uint8_t", &ty_uchar }, { "int8_t", &ty_char }, { "uint16_t", &ty_ushort }, { "int16_t", &ty_short }, { "uint32_t", &ty_uint },
        { "int32_t", &ty_int }, { "size_t", &ty_uint }, { "uintptr_t", &ty_uint }, { "bool", &ty_bool }, { "_Bool", &ty_bool }, { "u8", &ty_uchar }, { "s8", &ty_char },
        { "u16", &ty_ushort }, { "s16", &ty_short }, { "u32", &ty_uint }, { "s32", &ty_int } };
    for (size_t i = 0; i < sizeof(td) / sizeof(td[0]); i++) add_sym(td[i].n, S_TYPEDEF, td[i].t);
    add_sym("NULL", S_CONST, &ty_pvoid);
    add_sym("true", S_CONST, &ty_int)->val = 1;
    add_sym("false", S_CONST, &ty_int);
    for (int i = 0; cc_builtins[i].name; i++) {
        const cc_builtin *b = &cc_builtins[i];
        sym_t *s = add_sym(b->name, S_BUILTIN, b->ret == 'v' ? &ty_void : b->ret == 'i' ? &ty_int : b->ret == 'u' ? &ty_uint : &ty_pvoid);
        s->val = (uint32_t)i;
        s->nparams = b->nargs;
    }
}

static void emit_stubs(void)
{
    // trap: helper(kind, return address). The helper does not come back.
    for (int k = 0; k < 2; k++) {
        op_imm(AL, A_MOV, 0, 0, 0, k ? CC_H_TRAP_STACK : CC_H_TRAP_MEM);
        mov(1, 14);
        emit(0xE51AC004);           // ldr r12, [r10, #-4]
        emit(0xE12FFF1C);           // bx r12
    }
    emit(0xE92D4010);               // fuel: push {r4, lr}
    call_helper(CC_H_FUEL);
    op_imm(AL, A_MOV, 0, 9, 0, imm12(CC_FUEL));
    emit(0xE8BD8010);               // pop {r4, pc}
}

static void compile_all(const char *src)
{
    int n;
    lex(src, &n);
    preprocess();
    add_typedefs();
    C->depth = 1;                   // user names may replace the built-in ones
    emit_stubs();
    while (cur()->kind != T_EOF) top_level();
    for (sym_t *s = C->syms; s; s = s->next)
        if (s->kind == S_FUNC && !s->defined) {
            for (int i = 0; i < C->nfix; i++) if (C->fix[i].label == s->label) { C->line = s->line; fail("%s() is declared but not defined", s->name); }
        }
    for (int i = 0; i < C->nfix; i++) {
        int to = C->labels[C->fix[i].label], at = C->fix[i].at;
        if (to < 0) fail("internal error (label)");
        C->code[at] |= (uint32_t)(to - at - 2) & 0xFFFFFF;
    }
}

int cc_compile(const char *src, uint32_t mem_size, cc_prog *out, char *err, size_t errn)
{
    memset(out, 0, sizeof(*out));
    if (mem_size < 0x40000 || mem_size > 0x800000 || (mem_size & (mem_size - 1))) { snprintf(err, errn, "bad memory size"); return -1; }
    C = calloc(1, sizeof(*C));
    if (!C) { snprintf(err, errn, "out of memory"); return -1; }
    C->err = err; C->errn = errn; C->mem_size = mem_size; C->def_label = -1;
    int r = setjmp(C->jb);
    if (r == 0) {
        compile_all(src);
        sym_t *m = find_sym("main", false);
        C->line = 1;
        if (!m || m->kind != S_FUNC || !m->defined) fail("there is no main() function");
        if (m->nparams != 0 && m->nparams != 2) fail("main() must be main(void) or main(int argc, char **argv)");
        out->main_at = C->labels[m->label];
        out->main_args = m->nparams;
        out->code = C->code; out->ncode = C->nc; out->lines = C->lines;
        out->data = C->data; out->data_len = C->nd;
        C->code = NULL; C->lines = NULL; C->data = NULL;
    }
    free(s_out.v);
    memset(&s_out, 0, sizeof(s_out));
    while (C->arena) { arena_t *a = C->arena->next; free(C->arena); C->arena = a; }
    free(C->t); free(C->code); free(C->lines); free(C->data); free(C->labels); free(C->fix); free(C->frame_fix); free(C->cases);
    free(C);
    C = NULL;
    return r ? -1 : 0;
}

void cc_free(cc_prog *p)
{
    free(p->code); free(p->lines); free(p->data);
    memset(p, 0, sizeof(*p));
}
