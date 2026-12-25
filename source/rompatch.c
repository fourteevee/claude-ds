// Reading, searching and patching DS games: see rompatch.h.
//
// A game's code lives in "regions": the ARM9 and ARM7 programs and their overlays.
// Addresses are the ones the code has in memory while the game runs. The ARM9
// program and overlays are often compressed ("BLZ"); they are unpacked here, and a
// patch inside a compressed part makes the new file carry that part unpacked:
//  - ARM9: everything behind it moves up, and all offsets in the header and the
//    file table are adjusted.
//  - overlay: the unpacked copy goes to the end of the file.
#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

#include "armasm.h"
#include "config.h"
#include "homebrew.h"
#include "platform.h"
#include "textutil.h"
#include "rompatch.h"

#define MAX_REGION   (6u * 1024 * 1024)
#define MAX_PATCHES  32
#define MAX_REGIONS  6
#define CODE_MAX     4096
#define FOOTER_MAGIC 0xDEC00621u

enum { K_FILE, K_ARM9, K_ARM7, K_OV9, K_OV7 };

typedef struct {
    FILE *f;
    uint32_t size;
    uint8_t h[0x200];
} rom_t;

typedef struct {
    int kind, ov;
    char name[28];
    uint32_t ram, off, fsize;       // load address; position and size in the file
    uint8_t *data; uint32_t len;    // as the game sees it (unpacked)
    bool packed; uint32_t plain;    // packed: the first `plain` bytes are stored as they are
    uint32_t params;                // offset of the ARM9 module parameters, 0 = none
    int nseg; struct { uint32_t ram, size, off; } seg[6];       // parts copied elsewhere at startup (ITCM, DTCM...)
    uint32_t main_len;              // bytes that stay where the program is loaded
} region_t;

// ---------------------------------------------------------------- helpers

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

typedef struct { char *buf; size_t len, cap; } sbuf;
static void __attribute__((format(printf, 2, 3))) sb_printf(sbuf *s, const char *fmt, ...)
{
    va_list ap;
    for (;;) {
        size_t avail = s->cap - s->len;
        va_start(ap, fmt);
        int n = vsnprintf(s->buf ? s->buf + s->len : NULL, s->buf ? avail : 0, fmt, ap);
        va_end(ap);
        if (n < 0) return;
        if (s->buf && (size_t)n < avail) { s->len += (size_t)n; return; }
        size_t nc = s->cap ? s->cap * 2 : 1024;
        while (nc < s->len + (size_t)n + 1) nc *= 2;
        char *nb = realloc(s->buf, nc);
        if (!nb) return;
        s->buf = nb; s->cap = nc;
    }
}

static void fullp(const char *rel, char *out, size_t n) { snprintf(out, n, "%s%s", plat_sd_root(), rel); }
static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

static const char *jstr(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}
static int jint(const cJSON *o, const char *k, int def)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsNumber(v) ? v->valueint : def;
}
static bool jaddr(const cJSON *o, const char *k, uint32_t *out)     // "0x02001234", "2001234h" or a number
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    if (cJSON_IsNumber(v) && v->valuedouble >= 0 && v->valuedouble <= 4294967295.0) { *out = (uint32_t)v->valuedouble; return true; }
    if (!cJSON_IsString(v) || !isxdigit((unsigned char)v->valuestring[0])) return false;
    char *e;
    unsigned long long x = strtoull(v->valuestring, &e, 16);
    if (*e || x > 0xFFFFFFFFull) return false;
    *out = (uint32_t)x;
    return true;
}

static bool read_at(FILE *f, uint32_t off, void *buf, uint32_t n)
{
    return fseek(f, (long)off, SEEK_SET) == 0 && fread(buf, 1, n, f) == n;
}

// Parses "de ad ?? ef"; mask bytes are 0 for ??. Returns the length or -1.
static int parse_hex(const char *s, uint8_t *out, uint8_t *mask, int max)
{
    int n = 0;
    while (*s) {
        if (isspace((unsigned char)*s) || *s == ',') { s++; continue; }
        if (n >= max) return -1;
        if (mask && s[0] == '?' && s[1] == '?') { out[n] = 0; mask[n++] = 0; s += 2; continue; }
        if (!isxdigit((unsigned char)s[0]) || !isxdigit((unsigned char)s[1])) return -1;
        char t[3] = { s[0], s[1], 0 };
        if (mask) mask[n] = 0xFF;
        out[n++] = (uint8_t)strtoul(t, NULL, 16);
        s += 2;
    }
    return n;
}

static void hex_text(const uint8_t *d, uint32_t n, char *out, size_t cap)
{
    size_t o = 0;
    out[0] = '\0';
    for (uint32_t i = 0; i < n && o + 4 < cap; i++) o += (size_t)snprintf(out + o, cap - o, i ? " %02x" : "%02x", d[i]);
}

// ---------------------------------------------------------------- BLZ

// If the end of d looks like BLZ data, returns the unpacked size (and the number of
// leading bytes that are stored plainly), else 0.
static uint32_t blz_size(const uint8_t *d, uint32_t n, uint32_t *plain)
{
    if (n < 16) return 0;
    uint32_t a = rd32(d + n - 8), grow = rd32(d + n - 4), hdr = a >> 24, enc = a & 0xFFFFFF;
    if (!grow || hdr < 8 || hdr > 11 || enc <= hdr || enc > n || grow > MAX_REGION || n + grow > MAX_REGION) return 0;
    *plain = n - enc;
    return n + grow;
}

// d has room for the unpacked size; the first n bytes hold the packed data.
static bool blz_unpack(uint8_t *d, uint32_t n)
{
    uint32_t a = rd32(d + n - 8), stop = n - (a & 0xFFFFFF), src = n - (a >> 24), end = n + rd32(d + n - 4), dst = end;
    while (src > stop) {
        uint32_t flags = d[--src];
        for (int b = 0; b < 8 && src > stop; b++, flags <<= 1) {
            if (!(flags & 0x80)) { if (dst <= stop) return false; d[--dst] = d[--src]; continue; }
            if (src < stop + 2) return false;
            uint32_t hi = d[--src], lo = d[--src], cnt = (hi >> 4) + 3, dist = ((hi << 8 | lo) & 0xFFF) + 3;
            while (cnt--) {
                if (dst <= stop || dst - 1 + dist >= end) return false;
                dst--;
                d[dst] = d[dst + dist];
            }
        }
        // The packed data must never be overwritten before it is read.
        if (dst < src) return false;
    }
    return dst == stop;
}

// ---------------------------------------------------------------- opening ROMs and regions

static int rom_open(const char *rel, rom_t *r, char *err, size_t errn)
{
    char fp[400];
    memset(r, 0, sizeof(*r));
    fullp(rel, fp, sizeof(fp));
    r->f = fopen(fp, "rb");
    if (!r->f) { snprintf(err, errn, "Cannot open '/%s': %s", rel, strerror(errno)); return -1; }
    fseek(r->f, 0, SEEK_END);
    r->size = (uint32_t)ftell(r->f);
    if (r->size < 0x200 || !read_at(r->f, 0, r->h, 0x200) || hb_crc16(r->h, 0x15E) != rd16(r->h + 0x15E)) {
        fclose(r->f);
        r->f = NULL;
        snprintf(err, errn, "'/%s' is not a valid DS ROM (header check failed).", rel);
        return -1;
    }
    return 0;
}

static int ov_count(const rom_t *r, bool arm7) { return (int)(rd32(r->h + (arm7 ? 0x5C : 0x54)) / 32 > 4096 ? 0 : rd32(r->h + (arm7 ? 0x5C : 0x54)) / 32); }

static bool ov_entry(const rom_t *r, bool arm7, int i, uint8_t e[32])
{
    return i >= 0 && i < ov_count(r, arm7) && read_at(r->f, rd32(r->h + (arm7 ? 0x58 : 0x50)) + 32 * (uint32_t)i, e, 32);
}

// The first 2 KB of the program are encrypted on cartridges (and in some dumps).
static bool secure_encrypted(const rom_t *r)
{
    uint8_t b[8];
    if (rd32(r->h + 0x20) != 0x4000 || !memcmp(r->h + 12, "####", 4) || r->size < 0x8000 || !read_at(r->f, 0x4000, b, 8)) return false;
    if ((rd32(b) == 0xE7FFDEFFu && rd32(b + 4) == 0xE7FFDEFFu) || (!rd32(b) && !rd32(b + 4))) return false;
    uint8_t *s = malloc(0x4000);
    bool enc = s && rd16(r->h + 0x6C) && read_at(r->f, 0x4000, s, 0x4000) && hb_crc16(s, 0x4000) == rd16(r->h + 0x6C);
    free(s);
    return enc;
}

static void arm9_layout(const rom_t *r, region_t *g)
{
    // Module parameters: the footer behind the program says where they are; else search.
    uint8_t ft[12];
    uint32_t at = 0;
    if (read_at(r->f, g->off + g->fsize, ft, 12) && rd32(ft) == FOOTER_MAGIC) at = rd32(ft + 4);
    if (!at || at > g->fsize || g->fsize - at < 0x24 || rd32(g->data + at + 0x1C) != FOOTER_MAGIC) {
        at = 0;
        for (uint32_t i = 0x1C; i + 8 <= g->fsize; i += 4)
            if (rd32(g->data + i) == FOOTER_MAGIC && rd32(g->data + i + 4) == 0x2106C0DEu) { at = i - 0x1C; break; }
    }
    g->params = at;
}

static void arm9_autoload(region_t *g)
{
    if (!g->params) return;
    const uint8_t *p = g->data + g->params;
    uint32_t list = rd32(p) - g->ram, list_end = rd32(p + 4) - g->ram, start = rd32(p + 8) - g->ram;
    if (list > g->len || list_end > g->len || list_end < list || start > list) return;
    for (uint32_t step = 12; step <= 16; step += 4) {      // later SDKs have a longer entry
        if ((list_end - list) % step) continue;
        uint32_t off = start;
        int n = 0;
        for (uint32_t e = list; e < list_end && n < 6; e += step, n++) {
            g->seg[n].ram = rd32(g->data + e);
            g->seg[n].size = rd32(g->data + e + 4);
            g->seg[n].off = off;
            if (g->seg[n].size > list - off) { n = -1; break; }
            off += g->seg[n].size;
        }
        if (n > 0 && off == list) { g->nseg = n; g->main_len = start; return; }
    }
}

static void region_free(region_t *g) { free(g->data); g->data = NULL; }

static int region_load(const rom_t *r, int kind, int ov, region_t *g, char *err, size_t errn)
{
    memset(g, 0, sizeof(*g));
    g->kind = kind; g->ov = ov;
    bool maybe_packed = false;
    uint8_t e[32], fe[8];
    if (kind == K_ARM9 || kind == K_ARM7) {
        const uint8_t *h = r->h + (kind == K_ARM9 ? 0x20 : 0x30);
        snprintf(g->name, sizeof(g->name), kind == K_ARM9 ? "arm9" : "arm7");
        g->off = rd32(h); g->ram = rd32(h + 8); g->fsize = rd32(h + 12);
    } else {
        bool a7 = kind == K_OV7;
        if (!ov_entry(r, a7, ov, e)) { snprintf(err, errn, "There is no %soverlay %d (the game has %d)", a7 ? "ARM7 " : "", ov, ov_count(r, a7)); return -1; }
        snprintf(g->name, sizeof(g->name), "%soverlay %d", a7 ? "arm7 " : "", ov);
        uint32_t id = rd32(e + 24);
        if (id >= rd32(r->h + 0x4C) / 8 || !read_at(r->f, rd32(r->h + 0x48) + 8 * id, fe, 8)) { snprintf(err, errn, "Bad file table entry for %s", g->name); return -1; }
        g->off = rd32(fe); g->fsize = rd32(fe + 4) - rd32(fe); g->ram = rd32(e + 4);
        maybe_packed = e[31] & 1;
    }
    if (!g->fsize || g->off > r->size || g->fsize > r->size - g->off) { snprintf(err, errn, "%s is empty or lies outside the file", g->name); return -1; }
    if (g->fsize > MAX_REGION) { snprintf(err, errn, "%s is too large for the DSi's memory", g->name); return -1; }
    g->data = malloc(g->fsize + 4);
    if (!g->data) { snprintf(err, errn, "Out of memory"); return -1; }
    if (!read_at(r->f, g->off, g->data, g->fsize)) { region_free(g); snprintf(err, errn, "Read error in %s", g->name); return -1; }
    plat_yield();
    g->len = g->fsize;
    uint32_t packed_len = g->fsize;
    if (kind == K_ARM9) {
        arm9_layout(r, g);
        uint32_t cend = g->params ? rd32(g->data + g->params + 0x14) : 0;
        if (cend) { packed_len = cend - g->ram; maybe_packed = packed_len <= g->fsize && packed_len > 16; }
    }
    if (maybe_packed) {
        uint32_t full = blz_size(g->data, packed_len, &g->plain);
        if (!full && kind != K_ARM9) maybe_packed = false;
        if (!full && kind == K_ARM9) { region_free(g); snprintf(err, errn, "The compressed ARM9 program could not be read"); return -1; }
        if (full) {
            uint8_t *n = realloc(g->data, full);
            if (!n) { region_free(g); snprintf(err, errn, "Out of memory"); return -1; }
            g->data = n;
            if (!blz_unpack(g->data, packed_len)) { region_free(g); snprintf(err, errn, "%s: damaged compressed data", g->name); return -1; }
            g->len = full;
            g->packed = true;
            plat_yield();
        }
    }
    g->main_len = g->len;
    if (kind == K_ARM9) arm9_autoload(g);
    return 0;
}

static bool in_region(const region_t *g, uint32_t addr, uint32_t n, uint32_t *off)
{
    for (int i = 0; i < g->nseg; i++)
        if (addr >= g->seg[i].ram && addr - g->seg[i].ram < g->seg[i].size && n <= g->seg[i].size - (addr - g->seg[i].ram)) { *off = g->seg[i].off + (addr - g->seg[i].ram); return true; }
    if (addr < g->ram || addr - g->ram >= g->main_len || n > g->main_len - (addr - g->ram)) return false;
    *off = addr - g->ram;
    return true;
}
static uint32_t to_addr(const region_t *g, uint32_t off)
{
    for (int i = 0; i < g->nseg; i++) if (off >= g->seg[i].off && off - g->seg[i].off < g->seg[i].size) return g->seg[i].ram + (off - g->seg[i].off);
    return g->ram + off;
}

// "arm9", "arm7", "overlay 12", "ov12", "arm7 overlay 0", "file"
static bool parse_region(const char *s, int *kind, int *ov)
{
    while (*s == ' ') s++;
    *ov = 0;
    if (!strcasecmp(s, "file")) { *kind = K_FILE; return true; }
    if (!strcasecmp(s, "arm9")) { *kind = K_ARM9; return true; }
    if (!strcasecmp(s, "arm7")) { *kind = K_ARM7; return true; }
    *kind = K_OV9;
    if (!strncasecmp(s, "arm7", 4)) { *kind = K_OV7; s += 4; } else if (!strncasecmp(s, "arm9", 4)) s += 4;
    while (*s == ' ' || *s == '_') s++;
    if (!strncasecmp(s, "overlay", 7)) s += 7; else if (!strncasecmp(s, "ov", 2)) s += 2; else return false;
    while (*s == ' ' || *s == '_') s++;
    if (!isdigit((unsigned char)*s)) return false;
    *ov = atoi(s);
    return true;
}

// Finds the region for an address when the caller did not name one.
static int guess_region(const rom_t *r, uint32_t addr, int *kind, int *ov, char *err, size_t errn)
{
    region_t g;
    uint32_t off;
    if (region_load(r, K_ARM9, 0, &g, err, errn) != 0) return -1;
    bool hit = in_region(&g, addr, 1, &off);
    region_free(&g);
    if (hit) { *kind = K_ARM9; *ov = 0; return 0; }
    int n = 0, count = ov_count(r, false);
    char list[160] = "";
    for (int i = 0; i < count; i++) {
        uint8_t e[32];
        if (!ov_entry(r, false, i, e) || addr < rd32(e + 4) || addr - rd32(e + 4) >= rd32(e + 8)) continue;
        if (n++ < 20) { size_t l = strlen(list); snprintf(list + l, sizeof(list) - l, "%s%d", l ? ", " : "", i); }
        *kind = K_OV9; *ov = i;
    }
    if (n == 1) return 0;
    if (n > 1) { snprintf(err, errn, "0x%08x is inside several overlays (%s): say which with region, e.g. \"overlay %d\"", (unsigned)addr, list, *ov); return -1; }
    if (addr >= rd32(r->h + 0x38) && addr - rd32(r->h + 0x38) < rd32(r->h + 0x3C)) { *kind = K_ARM7; *ov = 0; return 0; }
    snprintf(err, errn, "0x%08x is not inside the ARM9 program, an overlay or the ARM7 program (it may be RAM filled while the game runs)", (unsigned)addr);
    return -1;
}

// ---------------------------------------------------------------- tools: info, read, search

static int open_arg(const cJSON *in, int (*normalize)(const char *, char *, size_t), char *rel, size_t reln, rom_t *r, char *err, size_t errn)
{
    if (normalize(jstr(in, "path"), rel, reln) || !rel[0]) { snprintf(err, errn, "Invalid path"); return -1; }
    if (config_is_secret_path(rel)) { snprintf(err, errn, "That file cannot be read."); return -1; }
    return rom_open(rel, r, err, errn);
}

static char *t_info(const cJSON *in, int *is_error, int (*normalize)(const char *, char *, size_t))
{
    char rel[256], err[300] = "";
    rom_t r;
    if (open_arg(in, normalize, rel, sizeof(rel), &r, err, sizeof(err)) != 0) return errf(is_error, "%s", err);
    sbuf s = {0};
    char title[13], code[5];
    for (int i = 0; i < 12; i++) title[i] = r.h[i] >= 32 && r.h[i] < 127 ? (char)r.h[i] : r.h[i] ? '?' : '\0';
    title[12] = '\0';
    for (int i = 0; i < 4; i++) code[i] = r.h[12 + i] >= 32 && r.h[12 + i] < 127 ? (char)r.h[12 + i] : '?';
    code[4] = '\0';
    sb_printf(&s, "/%s: '%s' [%s] rev %u, %s, %u bytes\n", rel, title, code, r.h[0x1E],
              r.h[0x12] == 0 ? "DS" : r.h[0x12] == 2 ? "DSi-enhanced" : r.h[0x12] == 3 ? "DSi only" : "?", (unsigned)r.size);
    region_t g;
    if (region_load(&r, K_ARM9, 0, &g, err, sizeof(err)) == 0) {
        sb_printf(&s, "arm9: 0x%08x-0x%08x, entry 0x%08x, file offset 0x%x, %u bytes%s", (unsigned)g.ram, (unsigned)(g.ram + g.main_len),
                  (unsigned)rd32(r.h + 0x24), (unsigned)g.off, (unsigned)g.fsize, g.packed ? "" : " (not compressed)\n");
        if (g.packed) sb_printf(&s, " (compressed after the first 0x%x bytes; %u unpacked)\n", (unsigned)g.plain, (unsigned)g.len);
        for (int i = 0; i < g.nseg; i++)
            sb_printf(&s, "  part of arm9 copied at startup to 0x%08x-0x%08x (%s)\n", (unsigned)g.seg[i].ram, (unsigned)(g.seg[i].ram + g.seg[i].size),
                      g.seg[i].ram < 0x02000000 ? "ITCM" : g.seg[i].ram >= 0x02000000 && g.seg[i].size && (g.seg[i].ram & 0x3FFF) == 0 ? "DTCM or RAM" : "RAM");
        region_free(&g);
    } else sb_printf(&s, "arm9: %s\n", err);
    if (secure_encrypted(&r)) sb_printf(&s, "  file offsets 0x4000-0x47ff are encrypted in this dump and cannot be read or patched\n");
    sb_printf(&s, "arm7: 0x%08x-0x%08x, entry 0x%08x, file offset 0x%x\n", (unsigned)rd32(r.h + 0x38), (unsigned)(rd32(r.h + 0x38) + rd32(r.h + 0x3C)),
              (unsigned)rd32(r.h + 0x34), (unsigned)rd32(r.h + 0x30));
    int n = ov_count(&r, false), from = jint(in, "overlay_offset", 0), shown = 0;
    if (from < 0) from = 0;
    sb_printf(&s, "%d ARM9 overlays, %d ARM7 overlays\n", n, ov_count(&r, true));
    for (int i = from; i < n && shown < 60; i++, shown++) {
        uint8_t e[32];
        if (!ov_entry(&r, false, i, e)) break;
        sb_printf(&s, "overlay %d: 0x%08x-0x%08x%s\n", i, (unsigned)rd32(e + 4), (unsigned)(rd32(e + 4) + rd32(e + 8)), e[31] & 1 ? " (compressed)" : "");
    }
    if (from + shown < n) sb_printf(&s, "... %d more (overlay_offset=%d)\n", n - from - shown, from + shown);
    fclose(r.f);
    return s.buf ? s.buf : strdup("");
}

static char *t_read(const cJSON *in, int *is_error, int (*normalize)(const char *, char *, size_t))
{
    char rel[256], err[300] = "";
    rom_t r;
    uint32_t addr, off = 0;
    const char *as = jstr(in, "as"), *rg = jstr(in, "region");
    if (!as) as = "arm";
    bool thumb = !strcasecmp(as, "thumb"), arm = !strcasecmp(as, "arm");
    if (!arm && !thumb && strcasecmp(as, "hex")) return errf(is_error, "as must be arm, thumb or hex");
    if (!jaddr(in, "address", &addr)) return errf(is_error, "address must be hexadecimal, e.g. 0x02000800");
    int count = jint(in, "count", arm || thumb ? 40 : 128), max = arm || thumb ? 150 : 1024;
    if (count < 1) count = 1;
    if (count > max) count = max;
    if (open_arg(in, normalize, rel, sizeof(rel), &r, err, sizeof(err)) != 0) return errf(is_error, "%s", err);
    int kind, ov;
    region_t g = {0};
    if (rg ? !parse_region(rg, &kind, &ov) : guess_region(&r, addr, &kind, &ov, err, sizeof(err)) != 0) {
        fclose(r.f);
        return errf(is_error, "%s", err[0] ? err : "region must be arm9, arm7, overlay N, arm7 overlay N or file");
    }
    if (arm) addr &= ~3u;
    if (thumb) addr &= ~1u;
    if (kind == K_FILE) {
        uint32_t n = 4096;
        snprintf(g.name, sizeof(g.name), "file");
        if (addr >= r.size) { fclose(r.f); return errf(is_error, "The file is only 0x%x bytes long", (unsigned)r.size); }
        if (n > r.size - addr) n = r.size - addr;
        g.data = malloc(n);
        g.ram = addr; g.len = g.main_len = n;
        if (!g.data || !read_at(r.f, addr, g.data, n)) { region_free(&g); fclose(r.f); return errf(is_error, "Read error"); }
    } else if (region_load(&r, kind, ov, &g, err, sizeof(err)) != 0) { fclose(r.f); return errf(is_error, "%s", err); }
    fclose(r.f);
    if (!in_region(&g, addr, 1, &off)) { char *e = errf(is_error, "0x%08x is not inside %s (0x%08x-0x%08x)", (unsigned)addr, g.name, (unsigned)g.ram, (unsigned)(g.ram + g.main_len)); region_free(&g); return e; }
    // Stop at the end of the part that holds this address.
    uint32_t end = g.main_len;
    for (int i = 0; i < g.nseg; i++) if (off >= g.seg[i].off && off < g.seg[i].off + g.seg[i].size) end = g.seg[i].off + g.seg[i].size;
    sbuf s = {0};
    sb_printf(&s, "%s, %s:\n", g.name, as);
    if (!arm && !thumb) {
        for (int i = 0; i < count && off < end; i += 16, off += 16, addr += 16) {
            uint32_t n = end - off < 16 ? end - off : 16;
            if ((int)n > count - i) n = (uint32_t)(count - i);
            char hx[60], tx[17];
            hex_text(g.data + off, n, hx, sizeof(hx));
            for (uint32_t k = 0; k < n; k++) tx[k] = g.data[off + k] >= 32 && g.data[off + k] < 127 ? (char)g.data[off + k] : '.';
            tx[n] = '\0';
            sb_printf(&s, "%08x: %-47s %s\n", (unsigned)addr, hx, tx);
        }
    } else for (int i = 0; i < count && off < end; i++) {
        char t[128], hx[16];
        int n = asm_disasm(g.data + off, end - off, addr, thumb, t, sizeof(t));
        if (!n) break;
        hex_text(g.data + off, (uint32_t)n, hx, sizeof(hx));
        sb_printf(&s, "%08x: %-11s  %s", (unsigned)addr, hx, t);
        const char *pc = strstr(t, "[pc, #");           // show the constant that is loaded
        if (pc && !strncmp(t, "ldr", 3) && !strchr(pc, '!')) {
            uint32_t la = (thumb ? (addr + 4) & ~3u : addr + 8) + (uint32_t)atoi(pc + 6), lo;
            if (in_region(&g, la, 4, &lo)) sb_printf(&s, "   @ [0x%08x] = 0x%08x", (unsigned)la, (unsigned)rd32(g.data + lo));
        }
        sb_printf(&s, "\n");
        off += (uint32_t)n;
        addr += (uint32_t)n;
    }
    region_free(&g);
    return s.buf ? s.buf : strdup("");
}

static int search_buf(const uint8_t *d, uint32_t n, const uint8_t *pat, const uint8_t *mask, int pl, const region_t *g, uint32_t base, sbuf *s, int found, int max)
{
    for (uint32_t i = 0; n >= (uint32_t)pl && i <= n - (uint32_t)pl; i++) {
        if (!(i & 0xFFFF)) plat_yield();
        if (mask[0] && d[i] != pat[0]) continue;
        int k = 0;
        while (k < pl && !((d[i + (uint32_t)k] ^ pat[k]) & mask[k])) k++;
        if (k < pl) continue;
        if (++found > max) return found;
        char hx[60];
        uint32_t show = n - i < 16 ? n - i : 16;
        hex_text(d + i, show, hx, sizeof(hx));
        sb_printf(s, "%s 0x%08x: %s\n", g ? g->name : "file", (unsigned)(g ? to_addr(g, i) : base + i), hx);
    }
    return found;
}

static char *t_search(const cJSON *in, int *is_error, int (*normalize)(const char *, char *, size_t))
{
    char rel[256], err[300] = "";
    uint8_t pat[64], mask[64];
    const char *hx = jstr(in, "hex"), *tx = jstr(in, "text"), *rg = jstr(in, "region");
    uint32_t v;
    int pl = -1, kind = -1, ov = 0, found = 0;
    const int max = 40;
    memset(mask, 0xFF, sizeof(mask));
    if (hx) pl = parse_hex(hx, pat, mask, sizeof(pat));
    else if (tx) { pl = (int)strlen(tx); if (pl <= (int)sizeof(pat)) memcpy(pat, tx, (size_t)pl); else pl = -1; }
    else if (jaddr(in, "word", &v)) { wr32(pat, v); pl = 4; }
    if (pl < 2) return errf(is_error, "Give hex (2-64 bytes, ?? = any byte), text, or word (a 32-bit value such as an address).");
    if (rg && strcasecmp(rg, "all") && !parse_region(rg, &kind, &ov)) return errf(is_error, "region must be all, arm9, arm7, overlay N, arm7 overlay N or file");
    rom_t r;
    if (open_arg(in, normalize, rel, sizeof(rel), &r, err, sizeof(err)) != 0) return errf(is_error, "%s", err);
    sbuf s = {0};
    region_t g;
    if (kind == K_FILE) {
        uint8_t *b = malloc(0x10000 + sizeof(pat));
        uint32_t keep = (uint32_t)pl - 1;
        for (uint32_t at = 0; b && at < r.size && found <= max && !plat_cancelled(); at += 0x10000) {
            uint32_t n = r.size - at < 0x10000 + keep ? r.size - at : 0x10000 + keep;
            if (!read_at(r.f, at, b, n)) break;
            found = search_buf(b, n, pat, mask, pl, NULL, at, &s, found, max);
            if (!(at & 0xFFFFF)) { char st[40]; snprintf(st, sizeof(st), "Searching %u%%", (unsigned)((uint64_t)at * 100 / r.size)); plat_status(st); }
        }
        free(b);
    } else if (kind > 0) {
        if (region_load(&r, kind, ov, &g, err, sizeof(err)) != 0) { fclose(r.f); return errf(is_error, "%s", err); }
        found = search_buf(g.data, g.len, pat, mask, pl, &g, 0, &s, 0, max);
        region_free(&g);
    } else {
        int n = ov_count(&r, false);
        for (int i = -2; i < n && found <= max && !plat_cancelled(); i++) {
            char st[40];
            snprintf(st, sizeof(st), i < 0 ? "Searching..." : "Searching overlay %d/%d", i, n);
            plat_status(st);
            if (region_load(&r, i == -2 ? K_ARM9 : i == -1 ? K_ARM7 : K_OV9, i < 0 ? 0 : i, &g, err, sizeof(err)) != 0) continue;
            found = search_buf(g.data, g.len, pat, mask, pl, &g, 0, &s, found, max);
            region_free(&g);
        }
    }
    fclose(r.f);
    if (!found) sb_printf(&s, "Not found.%s", kind < 0 ? " (searched arm9, arm7 and all overlays; use region=file for the raw file with graphics, text and sound)" : "");
    else if (found > max) sb_printf(&s, "(stopped after %d matches)", max);
    return s.buf ? s.buf : strdup("");
}

// ---------------------------------------------------------------- patching

typedef struct { uint32_t off, len; uint8_t *d; } edit_t;       // replacement bytes at an offset of the original file
typedef struct { edit_t e[MAX_PATCHES + 2 * MAX_REGIONS + 4]; int n; } edits_t;

static bool add_edit(edits_t *x, uint32_t off, const uint8_t *d, uint32_t n)
{
    if (x->n >= (int)(sizeof(x->e) / sizeof(x->e[0]))) return false;
    uint8_t *c = malloc(n);
    if (!c) return false;
    memcpy(c, d, n);
    x->e[x->n++] = (edit_t){ off, n, c };
    return true;
}

// Copies [from, to) of the original, with the edits applied.
static bool copy_range(const rom_t *r, FILE *o, uint32_t from, uint32_t to, const edits_t *x, uint8_t *buf, uint32_t bufn)
{
    if (fseek(r->f, (long)from, SEEK_SET) != 0) return false;
    while (from < to) {
        uint32_t n = to - from < bufn ? to - from : bufn;
        if (fread(buf, 1, n, r->f) != n) return false;
        for (int i = 0; i < x->n; i++) {
            const edit_t *e = &x->e[i];
            if (e->off >= from + n || e->off + e->len <= from) continue;
            uint32_t a = e->off > from ? e->off : from, b = e->off + e->len < from + n ? e->off + e->len : from + n;
            memcpy(buf + (a - from), e->d + (a - e->off), b - a);
        }
        if (fwrite(buf, 1, n, o) != n || plat_cancelled()) return false;
        from += n;
        if (!(from & 0xFFFFF) || n < bufn) { char st[40]; snprintf(st, sizeof(st), "Writing game %u%%", (unsigned)((uint64_t)from * 100 / r->size)); plat_status(st); }
        plat_yield();
    }
    return true;
}

static bool pad_to(FILE *o, uint32_t *at, uint32_t to)
{
    static const uint8_t ff[64] = { [0 ... 63] = 0xFF };
    while (*at < to) { uint32_t n = to - *at < 64 ? to - *at : 64; if (fwrite(ff, 1, n, o) != n) return false; *at += n; }
    return true;
}

// Where the real contents end, if everything behind is padding; else the file size.
static uint32_t used_end(const rom_t *r, uint8_t *buf, uint32_t bufn, const uint8_t *fat, uint32_t nfat)
{
    uint32_t end = rd32(r->h + 0x80);
    for (uint32_t i = 0; i < nfat; i++) if (rd32(fat + 8 * i + 4) > end && rd32(fat + 8 * i + 4) <= r->size) end = rd32(fat + 8 * i + 4);
    end = (end + 0x88 + 0x1FF) & ~0x1FFu;           // Download Play games have a signature behind the end
    if (end < 0x8000 || end >= r->size || fseek(r->f, (long)end, SEEK_SET) != 0) return r->size;
    int fill = -1;
    for (uint32_t at = end; at < r->size; ) {
        uint32_t n = r->size - at < bufn ? r->size - at : bufn;
        if (fread(buf, 1, n, r->f) != n) return r->size;
        if (fill < 0) fill = buf[0];
        if (fill != 0xFF && fill != 0) return r->size;
        for (uint32_t i = 0; i < n; i++) if (buf[i] != fill) return r->size;
        at += n;
        plat_yield();
    }
    return end;
}

typedef struct { int region; uint32_t off, len; const uint8_t *data; } spot_t;     // data: only for region -1 (raw file)

// Everything from *moved_from on is *moved_by bytes further back in the new file.
static int write_patched(const rom_t *r, const char *out_fp, region_t *g, int ng, const bool *touched_packed, edits_t *x,
                         uint32_t *moved_from, uint32_t *moved_by, char *err, size_t errn)
{
    const uint32_t bufn = 32768;
    uint8_t *buf = malloc(bufn), h[0x200];
    uint32_t nfat = rd32(r->h + 0x4C) / 8, fat_off = rd32(r->h + 0x48);
    uint8_t *fat = NULL;
    FILE *o = NULL;
    int rc = -1;
    memcpy(h, r->h, sizeof(h));
    region_t *a9 = NULL;
    int nov = 0;
    for (int i = 0; i < ng; i++) if (touched_packed[i]) { if (g[i].kind == K_ARM9) a9 = &g[i]; else nov++; }
    if (!buf) { snprintf(err, errn, "Out of memory"); goto done; }

    uint32_t end = r->size, a9_end = rd32(h + 0x20) + rd32(h + 0x2C), delta = 0;
    if (a9 || nov) {
        if (nfat > 65536 || fat_off > r->size || nfat * 8 > r->size - fat_off) { snprintf(err, errn, "Unusual file table; cannot rebuild this game"); goto done; }
        fat = malloc(nfat * 8 + 1);
        if (!fat || (nfat && !read_at(r->f, fat_off, fat, nfat * 8))) { snprintf(err, errn, fat ? "Read error" : "Out of memory"); goto done; }
        plat_status("Checking the game file");
        end = used_end(r, buf, bufn, fat, nfat);
        // A patch may sit in the padding: then the file must reach that far.
        for (int i = 0; i < x->n; i++) if (x->e[i].off + x->e[i].len > end) end = x->e[i].off + x->e[i].len;
        end = r->size - end < 0x200 ? r->size : (end + 0x1FF) & ~0x1FFu;
        if (a9) {
            // Move everything behind the ARM9 program up to make room.
            delta = (a9->len - a9->fsize + 0x1FF) & ~0x1FFu;
            static const uint8_t offs[] = { 0x30, 0x40, 0x48, 0x50, 0x58, 0x68, 0x80 };
            for (size_t i = 0; i < sizeof(offs); i++) if (rd32(h + offs[i]) >= a9_end) wr32(h + offs[i], rd32(h + offs[i]) + delta);
            if (rd32(h + 0x160) >= a9_end) wr32(h + 0x160, rd32(h + 0x160) + delta);     // debug ROM
            for (uint32_t i = 0; i < nfat; i++) {
                uint8_t *e = fat + 8 * i;
                if (rd32(e) >= a9_end) { wr32(e, rd32(e) + delta); wr32(e + 4, rd32(e + 4) + delta); }
                else if (rd32(e + 4) > a9_end) { snprintf(err, errn, "Unusual file layout; cannot rebuild this game"); goto done; }
            }
            wr32(h + 0x2C, a9->len);
            wr32(a9->data + a9->params + 0x14, 0);      // "not compressed"
        }
        uint32_t at = (end + delta + 0x1FF) & ~0x1FFu;
        for (int i = 0; i < ng; i++) {
            if (!touched_packed[i] || g[i].kind == K_ARM9) continue;
            bool a7 = g[i].kind == K_OV7;
            uint32_t eo = rd32(r->h + (a7 ? 0x58 : 0x50)) + 32 * (uint32_t)g[i].ov;
            uint8_t e[32];
            if (!ov_entry(r, a7, g[i].ov, e)) { snprintf(err, errn, "Read error"); goto done; }
            uint32_t id = rd32(e + 24);
            wr32(fat + 8 * id, at);
            wr32(fat + 8 * id + 4, at + g[i].len);
            e[31] &= (uint8_t)~1u;
            if (!add_edit(x, eo + 28, e + 28, 4)) { snprintf(err, errn, "Out of memory"); goto done; }
            at = (at + g[i].len + 0x1FF) & ~0x1FFu;
            wr32(h + 0x80, at);
        }
        *moved_from = a9_end;
        *moved_by = delta;
        if (nfat && !add_edit(x, fat_off, fat, nfat * 8)) { snprintf(err, errn, "Out of memory"); goto done; }
        while (h[0x14] < 12 && (0x20000u << h[0x14]) < at) h[0x14]++;
    }
    wr16(h + 0x15E, hb_crc16(h, 0x15E));

    snprintf(err, errn, "Write error (is the SD card full?)");
    o = fopen(out_fp, "wb");
    if (!o) goto done;
    uint32_t at = 0x200;
    if (fwrite(h, 1, 0x200, o) != 0x200) goto done;
    if (a9) {
        uint32_t skip = a9_end;
        uint8_t ft[12];
        if (!copy_range(r, o, 0x200, a9->off, x, buf, bufn)) goto done;
        for (uint32_t i = 0; i < a9->len; i += bufn) {
            uint32_t n = a9->len - i < bufn ? a9->len - i : bufn;
            if (fwrite(a9->data + i, 1, n, o) != n) goto done;
            plat_yield();
        }
        at = a9->off + a9->len;
        if (read_at(r->f, a9_end, ft, 12) && rd32(ft) == FOOTER_MAGIC) { if (fwrite(ft, 1, 12, o) != 12) goto done; at += 12; skip += 12; }
        if (!pad_to(o, &at, skip + delta) || !copy_range(r, o, skip, end, x, buf, bufn)) goto done;
    } else if (!copy_range(r, o, 0x200, end, x, buf, bufn)) goto done;
    at = end + delta;
    for (int i = 0; i < ng; i++) {
        if (!touched_packed[i] || g[i].kind == K_ARM9) continue;
        if (!pad_to(o, &at, (at + 0x1FF) & ~0x1FFu) || fwrite(g[i].data, 1, g[i].len, o) != g[i].len) goto done;
        at += g[i].len;
    }
    if (nov && !pad_to(o, &at, (at + 0x1FF) & ~0x1FFu)) goto done;
    rc = 0;
done:
    if (o && fclose(o) != 0) rc = -1;
    if (rc && plat_cancelled()) snprintf(err, errn, "Stopped by the user");
    free(buf);
    free(fat);
    return rc;
}

static char *t_patch(const cJSON *in, int *is_error, int (*normalize)(const char *, char *, size_t), int (*writable)(const char *))
{
    if (!g_cfg.allow_file_changes) return errf(is_error, "File changes are disabled in the app config (allow_file_changes=0).");
    char rel[256], out[256], err[300] = "", fp[400], part[420];
    const char *desc = jstr(in, "description");
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(in, "patches"), *p;
    int np = cJSON_GetArraySize(list), ng = 0, ns = 0;
    if (np < 1 || np > MAX_PATCHES) return errf(is_error, "patches must list 1 to %d changes", MAX_PATCHES);
    if (!desc || !*desc) return errf(is_error, "description (what the patch does, shown to the user) is required");
    if (normalize(jstr(in, "output"), out, sizeof(out)) || !out[0]) return errf(is_error, "output (path of the patched copy) is required");
    size_t ol = strlen(out);
    if (ol < 5 || strcasecmp(out + ol - 4, ".nds")) return errf(is_error, "output must end in .nds");
    if (!writable(out)) return errf(is_error, "Refused: '/%s' is part of the console's system / CFW setup.", out);
    fullp(out, fp, sizeof(fp));
    struct stat st;
    if (stat(fp, &st) == 0) return errf(is_error, "Refused: '/%s' already exists (no overwriting).", out);

    rom_t r;
    if (open_arg(in, normalize, rel, sizeof(rel), &r, err, sizeof(err)) != 0) return errf(is_error, "%s", err);
    region_t *g = calloc(MAX_REGIONS, sizeof(region_t));
    edits_t *x = calloc(1, sizeof(edits_t));
    uint8_t *code = malloc(CODE_MAX), *old = malloc(CODE_MAX);
    spot_t spots[MAX_PATCHES];
    bool grown[MAX_REGIONS] = { false }, grow = false, enc = secure_encrypted(&r);
    char *res = NULL;
    sbuf log = {0};
    int idx = 0;
    if (!g || !x || !code || !old) { res = errf(is_error, "Out of memory"); goto done; }

    cJSON_ArrayForEach(p, list) {
        idx++;
        uint32_t addr, off = 0;
        int kind, ov;
        const char *as = jstr(p, "asm"), *hx = jstr(p, "hex"), *ex = jstr(p, "expect"), *rg = jstr(p, "region"), *mode = jstr(p, "mode");
        bool thumb = mode && !strcasecmp(mode, "thumb");
        if (!jaddr(p, "address", &addr)) { res = errf(is_error, "Patch %d: address must be hexadecimal, e.g. 0x02000800", idx); goto done; }
        if (!as == !hx) { res = errf(is_error, "Patch %d: give either asm or hex", idx); goto done; }
        if (as && !mode) { res = errf(is_error, "Patch %d: mode (arm or thumb) is required with asm", idx); goto done; }
        if (rg ? !parse_region(rg, &kind, &ov) : guess_region(&r, addr, &kind, &ov, err, sizeof(err)) != 0) { res = errf(is_error, "Patch %d: %s", idx, err[0] ? err : "unknown region"); goto done; }
        size_t n = 0;
        if (as) { if (asm_assemble(as, addr, thumb, code, CODE_MAX, &n, err, sizeof(err)) != 0) { res = errf(is_error, "Patch %d: %s", idx, err); goto done; } }
        else { int k = parse_hex(hx, code, NULL, CODE_MAX); if (k < 1) { res = errf(is_error, "Patch %d: bad hex data", idx); goto done; } n = (size_t)k; }
        int gi = -1;
        if (kind == K_FILE) {
            off = addr;
            if (off < 0x200 || off >= r.size || n > r.size - off) { res = errf(is_error, "Patch %d: outside the file (the first 0x200 bytes are the header and cannot be patched)", idx); goto done; }
            if (!read_at(r.f, off, old, (uint32_t)n)) { res = errf(is_error, "Read error"); goto done; }
        } else {
            for (int i = 0; i < ng; i++) if (g[i].kind == kind && g[i].ov == ov) gi = i;
            if (gi < 0) {
                if (ng >= MAX_REGIONS) { res = errf(is_error, "At most %d different regions per call", MAX_REGIONS); goto done; }
                if (region_load(&r, kind, ov, &g[ng], err, sizeof(err)) != 0) { res = errf(is_error, "Patch %d: %s", idx, err); goto done; }
                gi = ng++;
            }
            if (!in_region(&g[gi], addr, (uint32_t)n, &off)) { res = errf(is_error, "Patch %d: 0x%08x (+%u bytes) is not inside %s", idx, (unsigned)addr, (unsigned)n, g[gi].name); goto done; }
            memcpy(old, g[gi].data + off, n);
        }
        for (int i = 0; i < ns; i++) if (spots[i].region == gi && off < spots[i].off + spots[i].len && spots[i].off < off + n) { res = errf(is_error, "Patch %d overlaps patch %d", idx, i + 1); goto done; }
        // The caller must say what it expects to replace, so a wrong address or a
        // different version of the game is noticed here and not as a crash.
        uint8_t want[64];
        int wl = ex ? parse_hex(ex, want, NULL, sizeof(want)) : -1;
        char have[100];
        uint32_t first = n < 16 ? (uint32_t)n : 16;
        hex_text(old, first, have, sizeof(have));
        if (wl < 2 && !(wl == 1 && n == 1)) { res = errf(is_error, "Patch %d: expect (the original bytes at the address, at least the first 2) is required. Now there: %s", idx, have); goto done; }
        if ((size_t)wl > n) wl = (int)n;
        if (memcmp(old, want, (size_t)wl)) { res = errf(is_error, "Patch %d: the bytes at 0x%08x are not the expected ones; nothing was changed. Now there: %s", idx, (unsigned)addr, have); goto done; }
        uint32_t file_at = kind == K_FILE ? off : g[gi].off + off;
        bool packed_spot = gi >= 0 && g[gi].packed && off + n > g[gi].plain;
        if (packed_spot) grown[gi] = grow = true;
        else {
            if (enc && file_at < 0x4800 && file_at + n > 0x4000) { res = errf(is_error, "Patch %d: that part of the game is encrypted in this dump", idx); goto done; }
            if (!add_edit(x, file_at, code, (uint32_t)n)) { res = errf(is_error, "Out of memory"); goto done; }
        }
        if (gi >= 0) memcpy(g[gi].data + off, code, n);
        spots[ns++] = (spot_t){ gi, off, (uint32_t)n, gi < 0 ? x->e[x->n - 1].d : NULL };
        char nw[100];
        hex_text(code, first, nw, sizeof(nw));
        sb_printf(&log, "%s 0x%08x: %s%s -> %s%s\n", gi >= 0 ? g[gi].name : "file", (unsigned)addr, have, n > first ? "..." : "", nw, n > first ? "..." : "");
    }
    if (grow && (r.h[0x12] & 2)) { res = errf(is_error, "This is a DSi-enhanced game with a compressed program: a patch in the compressed part cannot be applied. Uncompressed parts can be patched."); goto done; }
    if (grow) for (int i = 0; i < ng; i++) for (int k = 0; k < x->n; k++) {
        // Raw file patches inside a program that gets replaced would be lost.
        if (!grown[i]) continue;
        for (int q = 0; q < ns; q++) if (spots[q].region < 0 && spots[q].off < g[i].off + g[i].fsize && spots[q].off + spots[q].len > g[i].off) {
            res = errf(is_error, "Patch %d changes the compressed data of %s directly; use its memory address instead", q + 1, g[i].name);
            goto done;
        }
    }
    struct statvfs v;
    if (statvfs(plat_sd_root(), &v) == 0 && (unsigned long long)v.f_bfree * v.f_frsize < r.size + 8ull * 1024 * 1024) { res = errf(is_error, "Not enough free space on the SD card for a copy of the game."); goto done; }

    char q[PLAT_CONFIRM_MAX], say[200];
    text_one_line(desc, say, sizeof(say));
    snprintf(q, sizeof(q), "PATCH GAME (makes a new copy)\n%d change%s, the original stays as it is\n/%s\n-> /%s\nClaude says: %s",
             ns, ns == 1 ? "" : "s", rel, out, say);
    if (!plat_confirm(q)) { res = errf(is_error, "The user declined the patch on the DSi."); goto done; }

    snprintf(part, sizeof(part), "%s.part", fp);
    uint32_t moved_from = 0, moved_by = 0;
    if (write_patched(&r, part, g, ng, grown, x, &moved_from, &moved_by, err, sizeof(err)) != 0) { remove(part); res = errf(is_error, "%s; nothing was kept.", err); goto done; }

    // Read the result back: every region and every raw patch must be exactly what was intended.
    plat_status("Checking the new file");
    char prel[270];
    rom_t nr;
    snprintf(prel, sizeof(prel), "%s.part", out);
    bool ok = rom_open(prel, &nr, err, sizeof(err)) == 0;
    for (int i = 0; ok && i < ng; i++) {
        region_t c;
        if (region_load(&nr, g[i].kind, g[i].ov, &c, err, sizeof(err)) != 0) { ok = false; break; }
        ok = c.len == g[i].len && c.ram == g[i].ram && !memcmp(c.data, g[i].data, c.len);
        region_free(&c);
        if (!ok) snprintf(err, sizeof(err), "%s differs", g[i].name);
    }
    for (int i = 0; ok && i < ns; i++) {
        if (spots[i].region >= 0) continue;
        uint32_t at = spots[i].off + (spots[i].off >= moved_from ? moved_by : 0);
        ok = read_at(nr.f, at, old, spots[i].len) && !memcmp(old, spots[i].data, spots[i].len);
        if (!ok) snprintf(err, sizeof(err), "the patch at file 0x%08x is missing", (unsigned)spots[i].off);
    }
    if (nr.f) fclose(nr.f);
    if (!ok || rename(part, fp) != 0) { remove(part); res = errf(is_error, "The new file did not pass its check (%s) and was deleted.", err[0] ? err : strerror(errno)); goto done; }
    sbuf s = {0};
    sb_printf(&s, "Created /%s (the original is unchanged).\n%s%sThe save file is separate, because it goes by the file name: to keep the progress, copy the game's .sav to the new name.",
              out, log.buf ? log.buf : "", grow ? "The patched part is now stored uncompressed (this is normal; empty padding at the end of the file may be gone).\n" : "");
    res = s.buf ? s.buf : strdup("Done");
    char t[330];
    snprintf(t, sizeof(t), "Patched game saved: /%s", out);
    plat_transcript('t', t);
done:
    fclose(r.f);
    for (int i = 0; g && i < ng; i++) region_free(&g[i]);
    for (int i = 0; x && i < x->n; i++) free(x->e[i].d);
    free(g); free(x); free(code); free(old); free(log.buf);
    return res;
}

int rom_handles(const char *name)
{
    return !strcmp(name, "rom_info") || !strcmp(name, "read_rom_code") || !strcmp(name, "search_rom") || !strcmp(name, "patch_rom");
}

char *rom_run_tool(const char *name, const cJSON *in, int *is_error,
                   int (*normalize)(const char *, char *, size_t), int (*writable)(const char *))
{
    if (!strcmp(name, "rom_info")) return t_info(in, is_error, normalize);
    if (!strcmp(name, "read_rom_code")) return t_read(in, is_error, normalize);
    if (!strcmp(name, "search_rom")) return t_search(in, is_error, normalize);
    return t_patch(in, is_error, normalize, writable);
}
