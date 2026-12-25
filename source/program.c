// Runs programs compiled by cc.c: see program.h. Everything a program can do
// beyond computing goes through prog_helper(), which checks every pointer.
#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include <mbedtls/aes.h>
#include <mbedtls/md5.h>
#include <mbedtls/sha1.h>
#include <mbedtls/sha256.h>

#include "cc.h"
#include "config.h"
#include "net.h"
#include "platform.h"
#include "program.h"
#include "textutil.h"
#include "unzip.h"

#define TEXT_MAX    4000
#define SOURCE_MAX  (48 * 1024)
#define PROGRAMS_DIR CLAUDE_DIR_REL "programs"

static struct {
    uint8_t *base;
    uint32_t mem_size, heap, heap_end;
    const cc_prog *prog;
    prog_io *io;
    size_t text_len;
    bool text_cut;
    unsigned long t0, last_status;
    uint32_t work;              // spent in built-in functions since the last fuel()
    void *tmp;                  // scratch memory of a built-in function (freed at the end)
    char progress[40];
    jmp_buf jb;
    char *err; size_t errn;
} R;

enum { END_EXIT = 1, END_ERROR };

static void __attribute__((noreturn, format(printf, 1, 2))) stop(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(R.err, R.errn, fmt, ap);
    va_end(ap);
    longjmp(R.jb, END_ERROR);
}

// ---------------------------------------------------------------- time

static void fuel(void)
{
    if (plat_cancelled()) stop("stopped by the user");
    unsigned long now = plat_millis();
    unsigned limit = R.io->max_seconds ? R.io->max_seconds : 120;
    if (now - R.t0 > limit * 1000ul) stop("the program ran for more than %u seconds and was stopped", limit);
    if (now - R.last_status > 1000) {
        char st[80];
        snprintf(st, sizeof(st), "Running program %lu s %s", (now - R.t0) / 1000, R.progress);
        plat_status(st);
        R.last_status = now;
    }
    plat_yield();
}

// Loops spend fuel, but one call of a built-in function can take as long as millions
// of steps. So these pay too: about one unit for the time SHA-256 needs for a byte.
#define WORK_MAX 0x10000u           // some 20 ms on the DSi
static void spend(uint32_t units)
{
    if (units < WORK_MAX - R.work) { R.work += units; return; }
    R.work = 0;
    fuel();
}
static void spend8(size_t bytes) { spend((uint32_t)bytes * 8); }    // for tick callbacks (small counts)

// ---------------------------------------------------------------- checked access

static uint8_t *span(uint32_t off, uint32_t n, const char *what)
{
    if (off > R.mem_size || n > R.mem_size - off || (n && off < CC_DATA_START)) stop("%s: bad pointer or length (address %u, %u bytes)", what, (unsigned)off, (unsigned)n);
    return R.base + off;
}
static const char *str(uint32_t off, const char *what)
{
    span(off, 1, what);
    const char *s = (const char *)R.base + off, *end = memchr(s, 0, R.mem_size - off);
    if (!end) stop("%s: the string has no end", what);
    spend((uint32_t)(end - s) / 4);
    return s;
}

static void put_text(const char *s, size_t n)
{
    size_t room = TEXT_MAX - R.text_len;
    if (n > room) { n = room; R.text_cut = true; }
    memcpy(R.io->text + R.text_len, s, n);
    R.text_len += n;
    R.io->text[R.text_len] = '\0';
}

static uint32_t arg(uint32_t a, int i)
{
    uint32_t v;
    memcpy(&v, R.base + a - 4 * (uint32_t)(i + 1), 4);
    return v;
}

static int do_printf(uint32_t a, uint32_t n)
{
    const char *f = str(arg(a, 0), "printf");
    uint32_t next = 1;
    size_t before = R.text_len;
    while (*f) {
        if (*f != '%') { const char *e = f; while (*e && *e != '%') e++; put_text(f, (size_t)(e - f)); f = e; continue; }
        if (f[1] == '%') { put_text("%", 1); f += 2; continue; }
        // Rebuild the conversion from checked parts, so nothing unusual reaches snprintf.
        char spec[24] = "%", buf[80];
        size_t o = 1;
        f++;
        while (*f && strchr("-+ 0#", *f)) { if (o < 6) spec[o++] = *f; f++; }
        int w = 0, p = -1;
        while (*f >= '0' && *f <= '9') w = w < 1000 ? w * 10 + (*f++ - '0') : (f++, w);
        if (*f == '.') { f++; p = 0; while (*f >= '0' && *f <= '9') p = p < 1000 ? p * 10 + (*f++ - '0') : (f++, p); }
        while (*f == 'l' || *f == 'h' || *f == 'z') f++;
        char c = *f;
        if (!c || !strchr("diuxXocsp", c)) stop("printf: unsupported conversion '%%%c'", c ? c : '?');
        f++;
        if (next >= n) stop("printf: more conversions than arguments");
        spend(256);
        uint32_t v = arg(a, (int)next++);
        if (w > 60) w = 60;
        if (c == 's') {
            const char *s = str(v, "printf %s");
            size_t l = strlen(s);
            if (p >= 0 && l > (size_t)p) l = (size_t)p;
            bool left = memchr(spec, '-', o) != NULL;
            for (size_t i = l; !left && i < (size_t)w; i++) put_text(" ", 1);
            put_text(s, l);
            for (size_t i = l; left && i < (size_t)w; i++) put_text(" ", 1);
            continue;
        }
        if (c == 'p') { c = 'x'; }
        if (w) o += (size_t)snprintf(spec + o, sizeof(spec) - o, "%d", w);
        if (p >= 0 && c != 'c') o += (size_t)snprintf(spec + o, sizeof(spec) - o, ".%d", p > 60 ? 60 : p);
        spec[o++] = c;
        spec[o] = '\0';
        int l = snprintf(buf, sizeof(buf), spec, (unsigned)v);
        if (l > 0) put_text(buf, (size_t)l < sizeof(buf) ? (size_t)l : sizeof(buf) - 1);
    }
    return (int)(R.text_len - before);
}

static int code_line(uint32_t ret_addr)
{
    uint32_t w = (ret_addr - (uint32_t)(uintptr_t)R.prog->code) / 4;
    return w && w <= (uint32_t)R.prog->ncode ? R.prog->lines[w - 1] : 0;
}

// Runs the statement for each piece (p, len) of a range, so that Stop and the time limit work in between.
#define PIECES(ptr, n, stmt) do { const uint8_t *p = (ptr); \
    for (uint32_t left = (n), len; left; p += len, left -= len) { len = left < WORK_MAX ? left : WORK_MAX; stmt; spend(len); } } while (0)

static uint32_t builtin(uint32_t f, uint32_t a, uint32_t n)
{
    spend(8);
#define A(i) arg(a, i)
    switch (f) {
        case CC_B_PRINTF: return (uint32_t)do_printf(a, n);
        case CC_B_PUTS: { const char *s = str(A(0), "puts"); put_text(s, strlen(s)); put_text("\n", 1); return 0; }
        case CC_B_PUTCHAR: { char c = (char)A(0); put_text(&c, 1); return A(0); }
        case CC_B_MALLOC: {
            uint32_t sz = A(0), at = (R.heap + 7) & ~7u;
            if (at > R.heap_end || sz > R.heap_end - at) return 0;
            R.heap = at + sz;
            return at;
        }
        case CC_B_FREE: return 0;       // memory is given back when the program ends
        case CC_B_MEMCPY: case CC_B_MEMMOVE: { uint8_t *d = span(A(0), A(2), "memcpy"); spend(A(2) / 8); memmove(d, span(A(1), A(2), "memcpy"), A(2)); return A(0); }
        case CC_B_MEMSET: spend(A(2) / 8); memset(span(A(0), A(2), "memset"), (int)A(1), A(2)); return A(0);
        case CC_B_MEMCMP: { const uint8_t *x = span(A(0), A(2), "memcmp"); spend(A(2) / 4); int r = memcmp(x, span(A(1), A(2), "memcmp"), A(2)); return (uint32_t)(r < 0 ? -1 : r > 0); }
        case CC_B_STRLEN: return (uint32_t)strlen(str(A(0), "strlen"));
        case CC_B_STRCMP: { const char *x = str(A(0), "strcmp"); int r = strcmp(x, str(A(1), "strcmp")); return (uint32_t)(r < 0 ? -1 : r > 0); }
        case CC_B_STRCPY: { const char *s = str(A(1), "strcpy"); uint32_t l = (uint32_t)strlen(s) + 1; memmove(span(A(0), l, "strcpy"), s, l); return A(0); }
        case CC_B_UMULH: return (uint32_t)((uint64_t)A(0) * A(1) >> 32);
        case CC_B_IN_SIZE: if (A(0) >= (uint32_t)R.io->nin) stop("in_size: there is no input file %u", (unsigned)A(0)); return R.io->in_size[A(0)];
        case CC_B_IN_READ: {        // in_read(file, position, buffer, count)
            uint32_t i = A(0), pos = A(1), cnt = A(3);
            if (i >= (uint32_t)R.io->nin) stop("in_read: there is no input file %u", (unsigned)i);
            uint8_t *d = span(A(2), cnt, "in_read");
            if (pos >= R.io->in_size[i] || !cnt) return 0;
            if (cnt > R.io->in_size[i] - pos) cnt = R.io->in_size[i] - pos;
            if (ftell(R.io->in[i]) != (long)pos && fseek(R.io->in[i], (long)pos, SEEK_SET) != 0) return (uint32_t)-1;
            uint32_t got = 0;
            while (got < cnt) {
                size_t want = cnt - got < WORK_MAX ? cnt - got : WORK_MAX, g = fread(d + got, 1, want, R.io->in[i]);
                got += (uint32_t)g;
                fuel();
                if (g != want) break;
            }
            return got;
        }
        case CC_B_OUT_WRITE: {      // out_write(file, buffer, count): appends
            uint32_t i = A(0), cnt = A(2);
            if (i >= (uint32_t)R.io->nout) stop("out_write: there is no output file %u", (unsigned)i);
            const uint8_t *s = span(A(1), cnt, "out_write");
            if (cnt > 64u * 1024 * 1024 - R.io->out_len[i]) stop("out_write: output file %u is getting too large", (unsigned)i);
            for (uint32_t at = 0; at < cnt; ) {
                size_t w = cnt - at < WORK_MAX ? cnt - at : WORK_MAX;
                if (fwrite(s + at, 1, w, R.io->out[i]) != w) stop("out_write: write error on the SD card (full?)");
                at += (uint32_t)w;
                fuel();
            }
            R.io->out_len[i] += cnt;
            return cnt;
        }
        case CC_B_EXIT: R.io->exit_code = (int32_t)A(0); longjmp(R.jb, END_EXIT);
        case CC_B_MILLIS: return (uint32_t)(plat_millis() - R.t0);
        case CC_B_RANDOM: { uint32_t v = 0; spend(256); if (net_random(&v, sizeof(v)) != 0) stop("random: no random numbers available"); return v; }
        case CC_B_CRC32: { uint32_t c = A(0); PIECES(span(A(1), A(2), "crc32"), A(2), c = unzip_crc32_more(c, p, len)); return c; }
        case CC_B_SHA256: {
            uint8_t h[32];
            mbedtls_sha256_context c;           // no memory of its own: leaving through stop() is fine
            spend(128);
            mbedtls_sha256_init(&c);
            mbedtls_sha256_starts(&c, 0);
            PIECES(span(A(0), A(1), "sha256"), A(1), mbedtls_sha256_update(&c, p, len));
            mbedtls_sha256_finish(&c, h);
            memcpy(span(A(2), 32, "sha256"), h, 32);
            return 0;
        }
        case CC_B_SHA1: {
            uint8_t h[20];
            mbedtls_sha1_context c;
            spend(128);
            mbedtls_sha1_init(&c);
            mbedtls_sha1_starts(&c);
            PIECES(span(A(0), A(1), "sha1"), A(1), mbedtls_sha1_update(&c, p, len));
            mbedtls_sha1_finish(&c, h);
            memcpy(span(A(2), 20, "sha1"), h, 20);
            return 0;
        }
        case CC_B_MD5: {
            uint8_t h[16];
            mbedtls_md5_context c;
            spend(128);
            mbedtls_md5_init(&c);
            mbedtls_md5_starts(&c);
            PIECES(span(A(0), A(1), "md5"), A(1), mbedtls_md5_update(&c, p, len));
            mbedtls_md5_finish(&c, h);
            memcpy(span(A(2), 16, "md5"), h, 16);
            return 0;
        }
        case CC_B_AES_CBC: {        // aes_cbc(encrypt, key, key_bits, iv, in, out, n)
            uint32_t bits = A(2), len = A(6);
            if ((bits != 128 && bits != 192 && bits != 256) || (len & 15)) stop("aes_cbc: key_bits must be 128, 192 or 256 and n a multiple of 16");
            const uint8_t *key = span(A(1), bits / 8, "aes_cbc"), *src = span(A(4), len, "aes_cbc");
            uint8_t *iv = span(A(3), 16, "aes_cbc"), *dst = span(A(5), len, "aes_cbc");
            mbedtls_aes_context c;
            spend(1024);                        // the key setup
            mbedtls_aes_init(&c);
            int r = A(0) ? mbedtls_aes_setkey_enc(&c, key, bits) : mbedtls_aes_setkey_dec(&c, key, bits);
            const int mode = A(0) ? MBEDTLS_AES_ENCRYPT : MBEDTLS_AES_DECRYPT;
            for (uint32_t at = 0; !r && at < len; ) {       // the IV is carried from piece to piece
                uint32_t k = len - at < WORK_MAX / 2 ? len - at : WORK_MAX / 2;
                r = mbedtls_aes_crypt_cbc(&c, mode, k, iv, src + at, dst + at);
                at += k;
                spend(k * 2);
            }
            mbedtls_aes_free(&c);
            return (uint32_t)r;
        }
        case CC_B_DEFLATE: {        // deflate(src, n, dst, capacity) -> size of the raw DEFLATE data, or -1
            const uint8_t *src = span(A(0), A(1), "deflate");
            uint8_t *dst = span(A(2), A(3), "deflate");
            size_t got = 0;
            if (A(1) && src < dst + A(3) && dst < src + A(1)) stop("deflate: src and dst overlap");
            R.tmp = malloc(DEFLATE_WORK);
            if (!R.tmp) stop("deflate: out of memory");
            int r = deflate_raw(src, A(1), dst, A(3), &got, R.tmp, spend8);
            free(R.tmp);
            R.tmp = NULL;
            return r ? (uint32_t)-1 : (uint32_t)got;
        }
        case CC_B_INFLATE: {        // inflate(src, n, dst, capacity) -> size, or -1
            size_t got = 0;
            const uint8_t *src = span(A(0), A(1), "inflate");
            if (inflate_raw(src, A(1), span(A(2), A(3), "inflate"), A(3), &got, spend8) != 0) return (uint32_t)-1;
            return (uint32_t)got;
        }
        case CC_B_PROGRESS: snprintf(R.progress, sizeof(R.progress), "%.38s", str(A(0), "progress")); return 0;
        default: stop("internal error (function %u)", (unsigned)f);
    }
#undef A
}

uint32_t prog_helper(uint32_t id, uint32_t a, uint32_t b)
{
    switch (id) {
        case CC_H_FUEL: fuel(); return 0;
        case CC_H_TRAP_MEM: stop("line %d: bad memory access (outside the program's memory, or not aligned)", code_line(a));
        case CC_H_TRAP_STACK: stop("line %d: stack overflow (too much recursion or too many local variables)", code_line(a));
        case CC_H_UDIV: case CC_H_UMOD: case CC_H_SDIV: case CC_H_SMOD:
            if (!b) stop("division by zero");
            if (id == CC_H_UDIV) return a / b;
            if (id == CC_H_UMOD) return a % b;
            if (b == 0xFFFFFFFFu) return id == CC_H_SDIV ? 0u - a : 0;      // avoids INT_MIN / -1
            return (uint32_t)(id == CC_H_SDIV ? (int32_t)a / (int32_t)b : (int32_t)a % (int32_t)b);
        case CC_H_FILL: spend(b / 8); memset(span(a, b, "local array"), 0, b); return 0;
        default: return builtin(id - CC_H_BUILTIN, a, b);
    }
}

// ---------------------------------------------------------------- entering the generated code

#ifdef __arm__
#include <nds.h>
static uint32_t __attribute__((naked, noinline, target("arm"))) enter_code(const uint32_t *entry, uint8_t *base, uint8_t *frame, uint32_t fuel_)
{
    (void)entry; (void)base; (void)frame; (void)fuel_;
    asm volatile("push {r3-r11, lr}\n mov r10, r1\n mov r11, r2\n mov r9, r3\n blx r0\n pop {r3-r11, pc}\n");
}
static void sync_code(uint32_t *code, size_t bytes)
{
    DC_FlushRange(code, bytes);
    IC_InvalidateAll();
}
#else
extern uint32_t armemu_run(const uint32_t *entry, uint8_t *base, uint8_t *frame, uint32_t fuel_);
#define enter_code armemu_run
const uint32_t *g_emu_code;
extern uint32_t g_emu_mem_size;
static void sync_code(uint32_t *code, size_t bytes) { (void)bytes; g_emu_code = code; g_emu_mem_size = R.mem_size; }
#endif

int prog_exec(const char *src, prog_io *io, char *err, size_t errn)
{
    static cc_prog prog;            // static: still valid after longjmp
    static uint8_t *block;
    const uint32_t mem = io->mem_size ? io->mem_size : 0x100000;
    if (err && errn) err[0] = '\0';
    io->exit_code = 0;
    io->text = calloc(1, TEXT_MAX + 64);
    if (!io->text) { snprintf(err, errn, "Out of memory"); return -1; }
    char cerr[200] = "";
    if (cc_compile(src, mem, &prog, cerr, sizeof(cerr)) != 0) { snprintf(err, errn, "Compile error, %s", cerr); return -1; }
    io->code_words = prog.ncode;
    memset(&R, 0, sizeof(R));
    R.err = err; R.errn = errn; R.io = io; R.prog = &prog; R.mem_size = mem;
    block = calloc(1, (size_t)mem + 40);
    if (!block) { cc_free(&prog); snprintf(err, errn, "Out of memory (the program asked for %u KB)", (unsigned)(mem / 1024)); return -1; }
    R.base = (uint8_t *)(((uintptr_t)block + 8 + 31) & ~(uintptr_t)31);
    uint32_t helper = (uint32_t)(uintptr_t)prog_helper;
    memcpy(R.base - 4, &helper, 4);
    if (prog.data_len) memcpy(R.base + CC_DATA_START, prog.data, prog.data_len);
    R.heap = CC_DATA_START + prog.data_len;
    R.heap_end = mem - CC_STACK_SIZE - CC_STACK_GUARD;
    R.t0 = R.last_status = plat_millis();

    // argc / argv, stored where the caller of a function puts its arguments
    uint32_t top = mem;
    io->argv[0] = "program";
    if (io->argc < 1) io->argc = 1;
    uint32_t vec = (R.heap + 7) & ~7u, at = vec + 4 * (uint32_t)(io->argc + 1);
    for (int i = 0; i < io->argc; i++) {
        uint32_t l = (uint32_t)strlen(io->argv[i]) + 1;
        if (at + l > R.heap_end) break;
        memcpy(R.base + vec + 4 * i, &at, 4);
        memcpy(R.base + at, io->argv[i], l);
        at += l;
    }
    R.heap = at;
    uint32_t argc = (uint32_t)io->argc;
    memcpy(R.base + top - 4, &argc, 4);
    memcpy(R.base + top - 8, &vec, 4);

    int how = setjmp(R.jb);
    if (how == 0) {
        sync_code(prog.code, (size_t)prog.ncode * 4);
        plat_status("Running program");
        io->exit_code = (int32_t)enter_code(prog.code + prog.main_at, R.base, R.base + top, CC_FUEL);
        how = END_EXIT;
    }
    io->ms = (unsigned)(plat_millis() - R.t0);
    if (R.text_cut) strcat(io->text, "\n[output cut]");
    free(R.tmp);
    R.tmp = NULL;
    free(block);
    block = NULL;
    cc_free(&prog);
    R.base = NULL;
    return how == END_EXIT ? 0 : -1;
}

// ---------------------------------------------------------------- the tool

static char *errf(int *is_error, const char *fmt, ...)
{
    char tmp[700];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    *is_error = 1;
    return strdup(tmp);
}

static void fullp(const char *rel, char *out, size_t n) { snprintf(out, n, "%s%s", plat_sd_root(), rel); }

static bool program_path(const char *name, char *rel, size_t n)
{
    char clean[48];
    size_t o = 0, l = strlen(name);
    if (l > 2 && !strcmp(name + l - 2, ".c")) l -= 2;
    for (size_t i = 0; i < l && o < 40; i++) {
        char c = name[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_') clean[o++] = c;
    }
    clean[o] = '\0';
    snprintf(rel, n, PROGRAMS_DIR "/%s.c", clean);
    return o > 0;
}

static const char *jstr(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

typedef struct { char rel[PROG_MAX_FILES][256]; int n; } pathlist;

// Not inlined: the text must not stay on the stack while the program runs.
static bool __attribute__((noinline)) ask_user(const pathlist *out, const char *prel)
{
    // The files come first. The name is the one the source is saved under (letters, digits, - and _ only).
    char q[PLAT_CONFIRM_MAX];
    _Static_assert(PLAT_CONFIRM_MAX > PROG_MAX_FILES * (256 + 2) + 300, "every path must fit");
    int o = snprintf(q, sizeof(q), "RUN PROGRAM written by Claude\nIt creates:");
    for (int i = 0; i < out->n; i++) o += snprintf(q + o, sizeof(q) - (size_t)o, "\n/%s", out->rel[i]);
    o += snprintf(q + o, sizeof(q) - (size_t)o, "\n(only new files; it can touch nothing else)");
    if (prel[0]) snprintf(q + o, sizeof(q) - (size_t)o, "\nName: %s", strrchr(prel, '/') + 1);
    return plat_confirm(q);
}

static char *t_run(const cJSON *in, int *is_error, int (*normalize)(const char *, char *, size_t), int (*writable)(const char *))
{
    const char *src = jstr(in, "source"), *name = jstr(in, "name");
    char prel[128] = "", fp[400];
    char *loaded = NULL, *result = NULL;
    if (name && !program_path(name, prel, sizeof(prel))) return errf(is_error, "Invalid program name");
    if (!src && !name) return errf(is_error, "Give source (C code), or the name of a saved program.");
    if (src && strlen(src) > SOURCE_MAX) return errf(is_error, "The source is too long (at most %d KB).", SOURCE_MAX / 1024);
    if (!src) {
        fullp(prel, fp, sizeof(fp));
        FILE *f = fopen(fp, "rb");
        if (!f) return errf(is_error, "There is no saved program '%s' in /" PROGRAMS_DIR ".", name);
        loaded = malloc(SOURCE_MAX + 1);
        if (!loaded) { fclose(f); return errf(is_error, "Out of memory"); }
        loaded[fread(loaded, 1, SOURCE_MAX, f)] = '\0';
        fclose(f);
        src = loaded;
    }

    pathlist *pin = calloc(2, sizeof(pathlist)), *pout = pin ? pin + 1 : NULL;
    prog_io *io = calloc(1, sizeof(prog_io));
    if (!pin || !io) { result = errf(is_error, "Out of memory"); goto done; }
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(in, "input_files")) {
        char *r = pin->n < PROG_MAX_FILES ? pin->rel[pin->n] : NULL;
        if (!r) { result = errf(is_error, "At most %d input files", PROG_MAX_FILES); goto done; }
        if (!cJSON_IsString(it) || normalize(it->valuestring, r, 256) || !r[0]) { result = errf(is_error, "Invalid input path"); goto done; }
        if (config_is_secret_path(r)) { result = errf(is_error, "That file holds the API key and cannot be read."); goto done; }
        pin->n++;
    }
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(in, "output_files")) {
        char *r = pout->n < PROG_MAX_FILES ? pout->rel[pout->n] : NULL;
        if (!r) { result = errf(is_error, "At most %d output files", PROG_MAX_FILES); goto done; }
        if (!g_cfg.allow_file_changes) { result = errf(is_error, "File changes are disabled in the app config (allow_file_changes=0)."); goto done; }
        if (!cJSON_IsString(it) || normalize(it->valuestring, r, 256) || !r[0]) { result = errf(is_error, "Invalid output path"); goto done; }
        if (!writable(r)) { result = errf(is_error, "Refused: '/%s' is part of the console's system / CFW setup.", r); goto done; }
        struct stat st;
        fullp(r, fp, sizeof(fp));
        if (stat(fp, &st) == 0) { result = errf(is_error, "Refused: '/%s' already exists (no overwriting).", r); goto done; }
        for (int i = 0; i < pout->n; i++) if (!strcasecmp(pout->rel[i], r)) { result = errf(is_error, "Two output files have the same path."); goto done; }
        pout->n++;
    }
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(in, "args")) {
        if (cJSON_IsString(it) && io->argc < PROG_MAX_FILES) io->argv[++io->argc] = it->valuestring;
    }
    io->argc++;             // argv[0]
    const cJSON *mb = cJSON_GetObjectItemCaseSensitive(in, "memory_mb");
    int m = cJSON_IsNumber(mb) ? mb->valueint : 1;
    io->mem_size = m >= 4 ? 0x400000 : m >= 2 ? 0x200000 : 0x100000;

    // Check that it compiles before asking the user anything.
    char err[300] = "";
    cc_prog test;
    if (cc_compile(src, io->mem_size, &test, err, sizeof(err)) != 0) { result = errf(is_error, "Compile error, %s", err); goto done; }
    cc_free(&test);

    if (pout->n) {
        if (!ask_user(pout, prel)) { result = errf(is_error, "The user declined to run the program on the DSi."); goto done; }
    }
    if (jstr(in, "source") && name) {       // keep the source for next time
        plat_step("program: save the source");
        char dir[300];
        fullp(PROGRAMS_DIR, dir, sizeof(dir));
        mkdir(dir, 0777);
        fullp(prel, fp, sizeof(fp));
        FILE *f = fopen(fp, "wb");
        if (f) { fputs(src, f); fclose(f); }
    }
    if (pin->n || pout->n) plat_step("program: open files");
    for (int i = 0; i < pin->n; i++) {
        fullp(pin->rel[i], fp, sizeof(fp));
        io->in[i] = fopen(fp, "rb");
        if (!io->in[i]) { result = errf(is_error, "Cannot open '/%s': %s", pin->rel[i], strerror(errno)); goto done; }
        fseek(io->in[i], 0, SEEK_END);
        io->in_size[i] = (uint32_t)ftell(io->in[i]);
        fseek(io->in[i], 0, SEEK_SET);
        io->nin++;
    }
    for (int i = 0; i < pout->n; i++) {
        fullp(pout->rel[i], fp, sizeof(fp));
        io->out[i] = fopen(fp, "wb");
        if (!io->out[i]) { result = errf(is_error, "Cannot create '/%s' (does the folder exist?)", pout->rel[i]); goto done; }
        io->nout++;
    }

    plat_step("program: run");
    int r = prog_exec(src, io, err, sizeof(err));
    bool bad = r != 0;
    plat_step("program: close files");
    for (int i = 0; i < io->nout; i++) {
        if (fclose(io->out[i]) != 0 && !bad) { bad = true; snprintf(err, sizeof(err), "write error on the SD card (full?)"); }
        io->out[i] = NULL;
    }
    if (bad) for (int i = 0; i < io->nout; i++) { fullp(pout->rel[i], fp, sizeof(fp)); remove(fp); }     // no half-written files
    result = malloc(TEXT_MAX + 1200);
    if (!result) goto done;
    int o;
    if (bad) {
        *is_error = 1;
        o = snprintf(result, 600, "The program failed: %s%s", err, io->nout ? " (its output files were removed)" : "");
    } else {
        o = snprintf(result, 600, "Finished in %u ms, exit code %d.", io->ms, (int)io->exit_code);
        for (int i = 0; i < io->nout && o < 900; i++) o += snprintf(result + o, 290, "\nWrote /%.255s (%u bytes)", pout->rel[i], (unsigned)io->out_len[i]);
    }
    snprintf(result + o, TEXT_MAX + 1200 - (size_t)o, "%s%s", io->text && io->text[0] ? "\nOutput:\n" : "\n(no output)", io->text ? io->text : "");
    if (!bad && io->nout) {
        char log[320];
        snprintf(log, sizeof(log), "Program wrote /%.255s%s", pout->rel[0], io->nout > 1 ? " and more" : "");
        plat_transcript('t', log);
    }
done:
    if (io) {
        for (int i = 0; i < PROG_MAX_FILES; i++) {
            if (io->in[i]) fclose(io->in[i]);
            if (io->out[i]) { fclose(io->out[i]); fullp(pout->rel[i], fp, sizeof(fp)); remove(fp); }
        }
        free(io->text);
    }
    free(io);
    free(pin);
    free(loaded);
    return result;
}

int prog_handles(const char *name) { return !strcmp(name, "run_program"); }

char *prog_run_tool(const char *name, const cJSON *in, int *is_error,
                    int (*normalize)(const char *, char *, size_t), int (*writable)(const char *))
{
    (void)name;
    return t_run(in, is_error, normalize, writable);
}
