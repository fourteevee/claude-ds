// PMD Explorers friend rescues: see rescue.h.
//
// When a team faints, the game can quicksave the dungeon and leave an SOS mail in the
// save. An A-OK mail from a friend turns it into "Revive Team". The games were read and
// run in an emulator to see what they change when an A-OK password is typed in; solve()
// makes the same change:
//  - mail 0, the SOS (type 1), becomes an answered SOS (type 7),
//  - mail 1 becomes the received mail, kept as a Thank-You mail (type 5),
//  - the record of a helper Pokemon and a reward item is emptied, so that an old gift
//    is not handed out again,
//  - both copies of the save block get the new contents and checksum.
// The quicksave of the dungeon itself is not touched.
//
// The password code is our own implementation of the games' format; its tables are the
// games' own (Sky, US: 0x0209E0E8, 0x0209E12C, 0x0209E2A0). The "Pokemon Explorers AOK
// Mail Generator" on syphist.com showed that an A-OK is the SOS with another type.
#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>

#include "config.h"
#include "platform.h"
#include "rescue.h"
#include "textutil.h"

#define MAX_SAVES  40       // looked at in one go
#define MAX_SOLVE  8        // solved with one approval (they must fit in the question)
#define MAX_DEPTH  6
#define PATH_MAX_  300
#define RECYCLE    CLAUDE_DIR_REL "recycle"

#define MAILS      32
enum { MAIL_NONE = 0, MAIL_SOS = 1, MAIL_AOK = 4, MAIL_THANKS = 5, MAIL_ANSWERED = 7 };
enum { MODE_QUICKSAVE = 2, QUICKSAVE_READY = 0xF1207 };

typedef struct {
    const char *title, *name;
    uint32_t version, len;          // of the save block
    uint32_t copy, info;            // where its second copy and the quicksave's state are
    uint32_t mail;                  // the first mail: bits from the start of the block
    int item_bits, ver_bits;
    int gift_bits;                  // helper and reward item, right after the mails
} layout_t;

// Checked with Sky (US and Europe) and Time/Darkness (US).
static const layout_t LAYOUT[] = {
    { "POKE_DUN_SORA", "Explorers of Sky", 0x09011416, 0xB65C, 0xC800, 0x1EA00, 0x9C9E * 8 + 32, 11, 2, 387 },
    { "POKE_DUN_TOKI_YAMI", "Explorers of Time/Darkness", 0x07071712, 0xDC7C, 0x10000, 0x2E000, 0x9A47 * 8, 10, 1, 409 },
};
#define INFO_LEN 0x100u

typedef struct {
    int type, dungeon, floor, lang, tries, ver;
    int item, item_arg;
    uint32_t client;
    uint64_t id, from;
    uint8_t team[10];
} mail_t;

enum { S_NOT_PMD, S_DAMAGED, S_NO_RESCUE, S_WAITING, S_ANSWERED };

typedef struct {
    const layout_t *l;
    int state, active;              // active: the copy the game loads
    mail_t sos;
} save_t;

typedef struct { char *path; save_t s; bool backup; } found_t;

// ---------------------------------------------------------------- helpers

static char *errf(int *is_error, const char *fmt, ...)
{
    char tmp[600];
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
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

static uint64_t get_bits(const uint8_t *d, uint32_t at, int n)
{
    uint64_t v = 0;
    for (int i = 0; i < n; i++, at++) v |= (uint64_t)(d[at >> 3] >> (at & 7) & 1) << i;
    return v;
}
static void put_bits(uint8_t *d, uint32_t at, int n, uint64_t v)
{
    for (int i = 0; i < n; i++, at++)
        d[at >> 3] = (uint8_t)((d[at >> 3] & ~(1u << (at & 7))) | (unsigned)(v >> i & 1) << (at & 7));
}

// ---------------------------------------------------------------- mails in the save

// Bits from the start of a mail
enum { M_TYPE = 0, M_DUNGEON = 4, M_FLOOR = 12, M_CLIENT = 20, M_ID = 108, M_LANG = 172, M_TEAM = 176, M_ITEM = 1120 };
static int mail_bits(const layout_t *l) { return M_ITEM + 11 + l->item_bits + 64 + 8 + 1 + l->ver_bits; }

static mail_t mail_get(const layout_t *l, const uint8_t *block, int index)
{
    uint32_t p = l->mail + (uint32_t)(index * mail_bits(l)), q = p + M_ITEM;
    mail_t m = {
        .type = (int)get_bits(block, p + M_TYPE, 4), .dungeon = (int)get_bits(block, p + M_DUNGEON, 8),
        .floor = (int)get_bits(block, p + M_FLOOR, 8), .client = (uint32_t)get_bits(block, p + M_CLIENT, 24),
        .id = get_bits(block, p + M_ID, 64), .lang = (int)get_bits(block, p + M_LANG, 4),
    };
    for (int i = 0; i < 10; i++) m.team[i] = (uint8_t)get_bits(block, p + M_TEAM + 8 * (uint32_t)i, 8);
    m.item_arg = (int)get_bits(block, q, 11); q += 11;
    m.item = (int)get_bits(block, q, l->item_bits); q += (uint32_t)l->item_bits;
    m.from = get_bits(block, q, 64); q += 64;
    m.tries = (int)get_bits(block, q, 8); q += 8 + 1;
    m.ver = (int)get_bits(block, q, l->ver_bits);
    return m;
}

// Writes the mail the way the games store one that came in as a password.
static void mail_put(const layout_t *l, uint8_t *block, int index, const mail_t *m)
{
    uint32_t p = l->mail + (uint32_t)(index * mail_bits(l)), q = p + M_ITEM;
    for (int i = 0; i < mail_bits(l); i++) put_bits(block, p + (uint32_t)i, 1, 0);
    put_bits(block, p + M_TYPE, 4, (uint64_t)m->type);
    put_bits(block, p + M_DUNGEON, 8, (uint64_t)m->dungeon);
    put_bits(block, p + M_FLOOR, 8, (uint64_t)m->floor);
    put_bits(block, p + M_ID, 64, m->id);
    put_bits(block, p + M_LANG, 4, (uint64_t)m->lang);
    for (int i = 0; i < 10; i++) put_bits(block, p + M_TEAM + 8 * (uint32_t)i, 8, m->team[i]);
    put_bits(block, q, 11, (uint64_t)m->item_arg); q += 11;
    put_bits(block, q, l->item_bits, (uint64_t)m->item); q += (uint32_t)l->item_bits;
    put_bits(block, q, 64, m->from); q += 64;
    put_bits(block, q, 8, (uint64_t)m->tries); q += 8;
    put_bits(block, q, 1, 1); q += 1;           // "came as a password"
    put_bits(block, q, l->ver_bits, (uint64_t)m->ver);
}

static uint32_t checksum(const uint8_t *block, uint32_t len)
{
    uint32_t c = 0;
    for (uint32_t i = 4; i + 4 <= len; i += 4) c += rd32(block + i);
    return c;
}
static bool block_ok(const layout_t *l, const uint8_t *b, uint32_t len)
{
    return rd32(b) == checksum(b, len) && !strcmp((const char *)b + 4, l->title) && rd32(b + 0x24) == l->version;
}

// An SOS as the games write it. A version of the games with another layout, which has the
// same title and perhaps the same version number, must not pass as a waiting save.
static bool believable(const mail_t *m) { return m->id >= 2 && m->floor >= 1 && m->floor <= 99 && m->team[0]; }

// d: the file up to and including the quicksave's state (l->info + INFO_LEN bytes)
static void examine(const uint8_t *d, save_t *s)
{
    const layout_t *l = s->l;
    s->state = S_DAMAGED;
    s->active = block_ok(l, d, l->len) ? 0 : block_ok(l, d + l->copy, l->len) ? 1 : -1;
    if (s->active < 0) return;
    const uint8_t *b = d + (s->active ? l->copy : 0), *info = d + l->info;
    s->state = S_NO_RESCUE;
    // The same questions the games ask before they offer "Awaiting Rescue" or "Revive Team"
    if (rd32(b + 0x2C) != MODE_QUICKSAVE || !block_ok(l, info, INFO_LEN) || rd32(info + 0x28) != QUICKSAVE_READY) return;
    int sos = 0, answered = 0;
    for (int i = 0; i < MAILS; i++) {
        int t = (int)get_bits(b, l->mail + (uint32_t)(i * mail_bits(l)), 4);
        sos += t == MAIL_SOS;
        answered += t == MAIL_ANSWERED;
    }
    s->sos = mail_get(l, b, 0);                 // the games keep the own SOS first
    if (sos && !answered && s->sos.type == MAIL_SOS && believable(&s->sos)) s->state = S_WAITING;
    else if (!sos && answered) s->state = S_ANSWERED;
}

// Reads and examines a save. With `data`, also hands over the bytes (free them).
// Files that are not PMD Explorers saves are S_NOT_PMD; -1 = the card failed.
static int load(const char *rel, save_t *s, uint8_t **data)
{
    char fp[PATH_MAX_ + 40];
    uint8_t head[32];
    memset(s, 0, sizeof(*s));
    fullp(rel, fp, sizeof(fp));
    FILE *f = fopen(fp, "rb");
    if (!f) return -1;
    for (size_t i = 0; i < 2 * sizeof(LAYOUT) / sizeof(LAYOUT[0]) && !s->l; i++) {
        const layout_t *l = &LAYOUT[i / 2];
        if (fseek(f, i & 1 ? (long)l->copy : 0, SEEK_SET) == 0 && fread(head, 1, sizeof(head), f) == sizeof(head)
            && !memcmp(head + 4, l->title, strlen(l->title) + 1)) s->l = l;
    }
    int r = 0;
    if (s->l) {
        uint32_t n = s->l->info + INFO_LEN;
        uint8_t *d = malloc(n);
        s->state = S_DAMAGED;
        if (!d) r = -1;
        else if (fseek(f, 0, SEEK_SET) == 0 && fread(d, 1, n, f) == n) examine(d, s);
        if (data && d) *data = d; else free(d);
    }
    fclose(f);
    return r;
}

// ---------------------------------------------------------------- passwords

// 54 characters of 5 bits: a checksum byte and 32 bytes, encrypted with the checksum.
static const char CHARS[] = "&67NPR89F0+#STXY45MCHJ-K12=%3Q@W";
static const uint8_t PLACE[54] = {      // where each group of 5 bits goes in the password
    13, 7, 25, 15, 4, 29, 42, 49, 8, 19, 45, 24, 14, 26, 27, 41, 1, 32,
    33, 34, 17, 51, 38, 0, 53, 10, 43, 31, 18, 35, 44, 23, 39, 16, 28, 48,
    11, 2, 36, 9, 50, 5, 40, 52, 46, 3, 30, 12, 37, 20, 47, 22, 6, 21,
};
static const uint8_t KEY[256] = {
    0x2E, 0x75, 0x3F, 0x99, 0x09, 0x6C, 0xBC, 0x61, 0x7C, 0x2A, 0x96, 0x4A, 0xF4, 0x6D, 0x29, 0xFA,
    0x90, 0x14, 0x9D, 0x33, 0x6F, 0xCB, 0x49, 0x3C, 0x48, 0x80, 0x7B, 0x46, 0x67, 0x01, 0x17, 0x59,
    0xB8, 0xFA, 0x70, 0xC0, 0x44, 0x78, 0x48, 0xFB, 0x26, 0x80, 0x81, 0xFC, 0xFD, 0x61, 0x70, 0xC7,
    0xFE, 0xA8, 0x70, 0x28, 0x6C, 0x9C, 0x07, 0xA4, 0xCB, 0x3F, 0x70, 0xA3, 0x8C, 0xD6, 0xFF, 0xB0,
    0x7A, 0x3A, 0x35, 0x54, 0xE9, 0x9A, 0x3B, 0x61, 0x16, 0x41, 0xE9, 0xA3, 0x90, 0xA3, 0xE9, 0xEE,
    0x0E, 0xFA, 0xDC, 0x9B, 0xD6, 0xFB, 0x24, 0xB5, 0x41, 0x9A, 0x20, 0xBA, 0xB3, 0x51, 0x7A, 0x36,
    0x3E, 0x60, 0x0E, 0x3D, 0x02, 0xB0, 0x34, 0x57, 0x69, 0x81, 0xEB, 0x67, 0xF3, 0xEB, 0x8C, 0x47,
    0x93, 0xCE, 0x2A, 0xAF, 0x35, 0xF4, 0x74, 0x87, 0x50, 0x2C, 0x39, 0x68, 0xBB, 0x47, 0x1A, 0x02,
    0xA3, 0x93, 0x64, 0x2E, 0x8C, 0xAD, 0xB1, 0xC4, 0x61, 0x04, 0x5F, 0xBD, 0x59, 0x21, 0x1C, 0xE7,
    0x0E, 0x29, 0x26, 0x97, 0x70, 0xA9, 0xCD, 0x18, 0xA3, 0x7B, 0x74, 0x70, 0x96, 0xDE, 0xA6, 0x72,
    0xDD, 0x13, 0x93, 0xAA, 0x90, 0x6C, 0xA7, 0xB5, 0x76, 0x2F, 0xA8, 0x7A, 0xC8, 0x81, 0x06, 0xBB,
    0x85, 0x75, 0x11, 0x0C, 0xD2, 0xD1, 0xC9, 0xF8, 0x81, 0x70, 0xEE, 0xC8, 0x71, 0x53, 0x3D, 0xAF,
    0x76, 0xCB, 0x0D, 0xC1, 0x56, 0x28, 0xE8, 0x3C, 0x61, 0x64, 0x4B, 0xB8, 0xEF, 0x3B, 0x41, 0x09,
    0x72, 0x07, 0x50, 0xAD, 0xF3, 0x2E, 0x5C, 0x43, 0xFF, 0xC3, 0xB3, 0x32, 0x7A, 0x3E, 0x9C, 0xA3,
    0xC2, 0xAB, 0x10, 0x60, 0x99, 0xFB, 0x08, 0x8A, 0x90, 0x57, 0x8A, 0x7F, 0x61, 0x90, 0x21, 0x88,
    0x55, 0xE8, 0xFC, 0x4B, 0x0D, 0x4A, 0x7A, 0x48, 0xC9, 0xB0, 0xC7, 0xA6, 0xD0, 0x04, 0x7E, 0x05,
};
#define PASS_TEXT 72        // 54 characters in 9 groups, spaces and the terminating 0

static uint8_t pass_sum(const uint8_t *d)
{
    unsigned s = 0;
    for (unsigned i = 0; i < 32; i++) s += d[i] + i + 1;
    return (uint8_t)s;
}
static uint8_t pass_key(uint8_t sum, int i)
{
    int period = (sum & 15) + (sum >> 4) + 8, k = i % period;
    return KEY[(sum + (sum & 1 ? k : -k)) & 255];
}

static void pass_encode(const uint8_t *d, char *out)
{
    uint8_t b[34] = { pass_sum(d) };
    char p[54];
    for (int i = 0; i < 32; i++) b[1 + i] = (uint8_t)(d[i] + pass_key(b[0], i));
    for (int i = 0; i < 54; i++) p[PLACE[i]] = CHARS[get_bits(b, (uint32_t)i * 5, 5)];
    for (int i = 0; i < 54; i++) { if (i && i % 6 == 0) *out++ = ' '; *out++ = p[i]; }
    *out = '\0';
}

// NULL when the password is right, or what is wrong with it.
static const char *pass_decode(const char *text, uint8_t *d)
{
    uint8_t b[34] = { 0 };
    char p[54];
    int n = 0;
    for (; *text; text++) {
        char c = *text;
        if (c == ' ' || c == '\n' || c == '\r' || c == '\t') continue;
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        if (c == 'O') c = '0';                  // the games have no O and no I here
        if (c == 'I') c = '1';
        if (!strchr(CHARS, c)) return "it has a character that these passwords never use";
        if (n == 54) return "it is longer than 54 characters";
        p[n++] = c;
    }
    if (n != 54) return "it is shorter than 54 characters";
    for (int i = 0; i < 54; i++) put_bits(b, (uint32_t)i * 5, 5, (uint64_t)(strchr(CHARS, p[PLACE[i]]) - CHARS));
    for (int i = 0; i < 32; i++) d[i] = (uint8_t)(b[1 + i] - pass_key(b[0], i));
    return pass_sum(d) == b[0] ? NULL : "its checksum is wrong, so there is a typing mistake in it";
}

// The A-OK password for an SOS. sky: Sky adds a mark that the mail comes from Sky.
static void aok_password(const mail_t *m, bool sky, char *out)
{
    uint8_t d[33] = { 0 };
    uint32_t p = 0;
#define PUT(n, v) do { put_bits(d, p, (n), (uint64_t)(v)); p += (n); } while (0)
    PUT(4, MAIL_AOK); PUT(7, m->dungeon); PUT(7, m->floor); PUT(64, m->id); PUT(4, m->lang);
    for (int i = 0; i < 10; i++) PUT(8, m->team[i]);
    PUT(20, 0);                                 // no reward item
    PUT(64, m->from); PUT(1, m->ver & 1);
    if (sky) PUT(1, 1);
#undef PUT
    pass_encode(d, out);
}

// Reads an SOS password into m; NULL or what is wrong.
static const char *sos_password(const char *text, mail_t *m, bool *sky)
{
    uint8_t d[33] = { 0 };
    const char *bad = pass_decode(text, d);
    if (bad) return bad;
    if (get_bits(d, 0, 4) != MAIL_SOS) return "it is a valid mail password, but not an SOS";
    memset(m, 0, sizeof(*m));
    m->type = MAIL_SOS;
    m->dungeon = (int)get_bits(d, 4, 7); m->floor = (int)get_bits(d, 11, 7);
    m->client = (uint32_t)get_bits(d, 18, 24); m->id = get_bits(d, 42, 64); m->lang = (int)get_bits(d, 106, 4);
    for (int i = 0; i < 10; i++) m->team[i] = (uint8_t)get_bits(d, 110 + 8 * (uint32_t)i, 8);
    m->from = get_bits(d, 190, 64); m->ver = (int)get_bits(d, 254, 1);
    *sky = get_bits(d, 255, 1);
    return NULL;
}

static void team_name(const mail_t *m, char *out, size_t n)
{
    char t[11] = { 0 };
    for (int i = 0; i < 10 && m->team[i]; i++) t[i] = m->team[i] >= 32 && m->team[i] < 127 ? (char)m->team[i] : '?';
    text_one_line(t, out, n);
}

// ---------------------------------------------------------------- finding saves

static bool is_save_name(const char *name)
{
    const char *dot = strrchr(name, '.');       // .sav, and .sav1 to .sav9 (TWiLight's save slots)
    return name[0] != '.' && dot && !strncasecmp(dot, ".sav", 4) && (!dot[4] || (dot[4] >= '1' && dot[4] <= '9' && !dot[5]));
}

// path: the part below the folder that was searched, so a backup folder that the user named counts as any other.
static bool in_backup_folder(const char *path)
{
    const char *end = strrchr(path, '/');
    for (const char *p = path; end && p + 6 <= end; p++)
        if (!strncasecmp(p, "backup", 6) || !strncasecmp(p, "recycle/", 8)) return true;
    return false;
}

static bool skip_folder(const char *name, int depth)
{
    // On the top level: the console's own folders, which hold no DS saves
    static const char *const names[] = { "title", "ticket", "sys", "shared1", "shared2", "private", "import",
                                         "progress", "tmp", "photo", "hiya", "_nds", "DCIM", "System Volume Information" };
    if (name[0] == '.') return true;
    for (size_t i = 0; depth == 0 && i < sizeof(names) / sizeof(names[0]); i++)
        if (!strcasecmp(name, names[i])) return true;
    return false;
}

typedef struct {
    found_t *e;
    int n;
    size_t base;                    // length of the path that was asked for
    bool more, failed, skipped;     // not everything was looked at: too many, unreadable, folders left out
    char fp[PATH_MAX_ + 40];
} scan_t;

static void scan_add(scan_t *sc, const char *rel)
{
    save_t s;
    if (load(rel, &s, NULL) != 0) { sc->failed = true; return; }
    if (!s.l) return;
    if (sc->n == MAX_SAVES) { sc->more = true; return; }
    char *p = strdup(rel);
    if (!p) return;
    sc->e[sc->n++] = (found_t){ p, s, in_backup_folder(rel + sc->base) };
}

// sc->fp holds the full path of the folder; it is used for the entries, too.
static void scan(scan_t *sc, int depth)
{
    DIR *d = opendir(sc->fp);
    if (!d) { sc->skipped = true; return; }
    size_t l = strlen(sc->fp);
    const struct dirent *de;
    while (!sc->more && !plat_cancelled()) {
        errno = 0;
        if ((de = readdir(d)) == NULL) { if (errno) sc->skipped = true; break; }
        plat_yield();
        const char *slash = l && sc->fp[l - 1] == '/' ? "" : "/";
        if (l + 1 + strlen(de->d_name) >= sizeof(sc->fp)) { sc->skipped = true; continue; }
        bool dir = de->d_type == DT_DIR, save = is_save_name(de->d_name);
        snprintf(sc->fp + l, sizeof(sc->fp) - l, "%s%s", slash, de->d_name);
        if (de->d_type == DT_UNKNOWN) {
            struct stat st;
            dir = stat(sc->fp, &st) == 0 && S_ISDIR(st.st_mode);
        }
        if (dir) {
            if (skip_folder(de->d_name, depth)) { }
            else if (depth < MAX_DEPTH) scan(sc, depth + 1);
            else sc->skipped = true;
        }
        else if (save) scan_add(sc, sc->fp + strlen(plat_sd_root()));
        sc->fp[l] = '\0';
    }
    closedir(d);
}

static int by_path(const void *a, const void *b) { return strcasecmp(((const found_t *)a)->path, ((const found_t *)b)->path); }

static void scan_free(scan_t *sc)
{
    for (int i = 0; i < sc->n; i++) free(sc->e[i].path);
    free(sc->e);
    free(sc);
}

// rel: a save, a folder, or "" for the whole card. NULL (with *err) when that fails.
static scan_t *find_saves(const char *rel, char **err, int *is_error)
{
    scan_t *sc = calloc(1, sizeof(*sc));
    if (sc) sc->e = calloc(MAX_SAVES, sizeof(*sc->e));
    if (!sc || !sc->e) { free(sc); *err = errf(is_error, "Out of memory"); return NULL; }
    struct stat st;
    fullp(rel, sc->fp, sizeof(sc->fp));
    if (rel[0] && stat(sc->fp, &st) != 0) { scan_free(sc); *err = errf(is_error, "'/%s' does not exist", rel); return NULL; }
    sc->base = strlen(rel);
    if (rel[0] && !S_ISDIR(st.st_mode)) {
        scan_add(sc, rel);
        if (!sc->n) {
            bool f = sc->failed;
            scan_free(sc);
            *err = errf(is_error, f ? "Cannot read '/%s'." : "'/%s' is not a save of Explorers of Time, Darkness or Sky.", rel);
            return NULL;
        }
    } else {
        plat_status("Looking for PMD saves...");
        scan(sc, rel[0] ? 1 : 0);
        qsort(sc->e, (size_t)sc->n, sizeof(*sc->e), by_path);
    }
    if (plat_cancelled()) { scan_free(sc); *err = errf(is_error, "Stopped by the user."); return NULL; }
    return sc;
}

// ---------------------------------------------------------------- solving

static bool write_at(const char *fp, uint32_t at, const uint8_t *d, uint32_t n)
{
    FILE *f = fopen(fp, "r+b");
    if (!f) return false;
    bool ok = fseek(f, (long)at, SEEK_SET) == 0 && fwrite(d, 1, n, f) == n;
    if (fclose(f) != 0) ok = false;
    return ok;
}

static bool same_at(const char *fp, uint32_t at, const uint8_t *d, uint32_t n)
{
    uint8_t *b = malloc(4096);
    FILE *f = b ? fopen(fp, "rb") : NULL;
    bool ok = f && fseek(f, (long)at, SEEK_SET) == 0;
    for (uint32_t o = 0; ok && o < n; o += 4096) {
        uint32_t k = n - o < 4096 ? n - o : 4096;
        ok = fread(b, 1, k, f) == k && !memcmp(b, d + o, k);
    }
    if (f) fclose(f);
    free(b);
    return ok;
}

// Copies the whole save to the recycle folder and compares the copy.
static bool back_up(const char *rel, char *dest, size_t dn)
{
    char src[PATH_MAX_ + 40], dst[PATH_MAX_ + 40], stamp[24];
    const char *base = strrchr(rel, '/');
    base = base ? base + 1 : rel;
    fullp(RECYCLE, dst, sizeof(dst));
    mkdir(dst, 0777);
    time_t now = time(NULL);
    strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", localtime(&now));
    struct stat st;
    for (int i = 1; ; i++) {
        if (i == 1) snprintf(dest, dn, RECYCLE "/%s-%.200s", stamp, base);
        else snprintf(dest, dn, RECYCLE "/%s-%d-%.200s", stamp, i, base);
        fullp(dest, dst, sizeof(dst));
        if (stat(dst, &st) != 0) break;
        if (i == 50) return false;
    }
    fullp(rel, src, sizeof(src));
    uint8_t *b = malloc(32768);
    FILE *in = b ? fopen(src, "rb") : NULL, *out = in ? fopen(dst, "wb") : NULL;
    bool ok = out != NULL;
    uint32_t at = 0;
    size_t n;
    while (ok && (n = fread(b, 1, 32768, in)) > 0) { ok = fwrite(b, 1, n, out) == n; plat_yield(); }
    if (in && ferror(in)) ok = false;
    if (out && fclose(out) != 0) ok = false;
    if (ok) rewind(in);
    while (ok && (n = fread(b, 1, 32768, in)) > 0) { ok = same_at(dst, at, b, (uint32_t)n); at += (uint32_t)n; }
    if (in && (ferror(in) || !at)) ok = false;
    if (in) fclose(in);
    free(b);
    if (out && !ok) remove(dst);
    return ok;
}

// Answers the SOS in the save. Returns NULL, or what went wrong.
static const char *solve(const char *rel, char *backup, size_t bn, char *code)
{
    char fp[PATH_MAX_ + 40];
    save_t s;
    uint8_t *d = NULL, *block = NULL;
    const char *bad = NULL;
    backup[0] = '\0';
    if (load(rel, &s, &d) != 0 || !d || s.state != S_WAITING) { free(d); return "the save is no longer waiting for a rescue"; }
    const layout_t *l = s.l;
    uint32_t active = s.active ? l->copy : 0, other = s.active ? 0 : l->copy;
    if (!(block = malloc(l->len))) { free(d); return "out of memory"; }
    memcpy(block, d + active, l->len);
    put_bits(block, l->mail + M_TYPE, 4, MAIL_ANSWERED);
    mail_t thanks = s.sos;
    thanks.type = MAIL_THANKS;
    thanks.item = thanks.item_arg = 0;
    mail_put(l, block, 1, &thanks);
    for (int i = 0; i < l->gift_bits; i++) put_bits(block, l->mail + (uint32_t)(MAILS * mail_bits(l) + i), 1, 0);
    wr32(block, checksum(block, l->len));
    aok_password(&s.sos, l == &LAYOUT[0], code);

    fullp(rel, fp, sizeof(fp));
    if (!back_up(rel, backup, bn)) bad = "the backup could not be made, so the save was not changed";
    else {
        // The copy that the game does not load goes first: until it is complete, the old one counts.
        bool ok = write_at(fp, other, block, l->len) && same_at(fp, other, block, l->len)
               && write_at(fp, active, block, l->len) && same_at(fp, active, block, l->len);
        #define AS_BEFORE (same_at(fp, active, d + active, l->len) && same_at(fp, other, d + other, l->len))
        if (!ok) {
            bool back = AS_BEFORE || (write_at(fp, active, d + active, l->len) && write_at(fp, other, d + other, l->len) && AS_BEFORE);
            bad = back ? "writing failed; the save is as it was before"
                       : "writing failed and the save may be damaged: use the backup";
        }
        #undef AS_BEFORE
    }
    free(block);
    free(d);
    return bad;
}

// ---------------------------------------------------------------- the tool

// What the search left out, so that "nothing found" is not taken for more than it is.
static void add_notes(sbuf *out, const scan_t *sc)
{
    int damaged = 0;
    for (int i = 0; i < sc->n; i++) damaged += sc->e[i].s.state == S_DAMAGED;
    if (damaged) sb_printf(out, "(%d save%s damaged or from an unknown version: not checked, not touched)\n", damaged, damaged == 1 ? " is" : "s are");
    if (sc->more) sb_printf(out, "(stopped at %d saves; give a folder as path to see others)\n", MAX_SAVES);
    if (sc->failed) sb_printf(out, "(some .sav files could not be read)\n");
    if (sc->skipped) sb_printf(out, "(some folders were not searched: unreadable or too deep; give one as path)\n");
}

static char *do_list(const scan_t *sc)
{
    sbuf out = { 0 };
    int waiting = 0;
    for (int i = 0; i < sc->n; i++) waiting += sc->e[i].s.state == S_WAITING;
    sb_printf(&out, "%d PMD Explorers save%s, %d waiting for a rescue.\n", sc->n, sc->n == 1 ? "" : "s", waiting);
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < sc->n; i++) {
            const found_t *e = &sc->e[i];
            char team[24], code[PASS_TEXT];
            if ((e->s.state == S_WAITING) != (pass == 0)) continue;
            sb_printf(&out, "/%s (%s): ", e->path, e->s.l->name);
            if (e->s.state == S_WAITING) {
                team_name(&e->s.sos, team, sizeof(team));
                aok_password(&e->s.sos, e->s.l == &LAYOUT[0], code);
                sb_printf(&out, "WAITING FOR RESCUE, team %s, dungeon number %d, floor %d%s. A-OK password: %s\n", team,
                          e->s.sos.dungeon, e->s.sos.floor, e->backup ? " (in a backup folder: only solved when named)" : "", code);
            } else sb_printf(&out, "%s\n", e->s.state == S_ANSWERED ? "already rescued; pick Revive Team in the game"
                                         : e->s.state == S_DAMAGED ? "damaged or from an unknown version, not touched" : "no rescue in progress");
        }
    add_notes(&out, sc);
    return out.buf;
}

static char *do_solve(const scan_t *sc, int *is_error, int (*writable)(const char *))
{
    if (!g_cfg.allow_file_changes)
        return errf(is_error, "File changes are disabled in the app config (allow_file_changes=0).");
    const found_t *todo[MAX_SOLVE];
    int n = 0, left = 0, refused = 0, backups = 0;
    for (int i = 0; i < sc->n; i++) {
        const found_t *e = &sc->e[i];
        if (e->s.state != S_WAITING) continue;
        if (e->backup) backups++;
        else if (!writable(e->path)) refused++;
        else if (n == MAX_SOLVE) left++;
        else todo[n++] = e;
    }
    if (!n) {
        if (refused) return errf(is_error, "Refused: that location is part of the console's system / CFW setup.");
        if (sc->n == 1 && sc->e[0].s.state == S_ANSWERED)
            return errf(is_error, "'/%s' is already rescued: the user picks Revive Team in the game's main menu.", sc->e[0].path);
        sbuf none = { 0 };
        sb_printf(&none, "No rescue in progress in %d PMD Explorers save%s%s.\n", sc->n, sc->n == 1 ? "" : "s",
                  backups ? " (only in copies in backup folders, which are solved only when named)" : "");
        add_notes(&none, sc);
        *is_error = 1;
        return none.buf;
    }

    char q[PLAT_CONFIRM_MAX], line[200], team[24];
    size_t o = (size_t)snprintf(q, sizeof(q), "SOLVE PMD RESCUE\n%d save%s will be changed\n(copies go to /" RECYCLE "):\n", n, n == 1 ? "" : "s");
    for (int i = 0; i < n; i++) {
        text_one_line(todo[i]->path, line, sizeof(line));
        team_name(&todo[i]->s.sos, team, sizeof(team));
        o += (size_t)snprintf(q + o, sizeof(q) - o, "/%s\n  team %s, dungeon %d, floor %d\n", line, team,
                              todo[i]->s.sos.dungeon, todo[i]->s.sos.floor);
        if (o >= sizeof(q)) o = sizeof(q) - 1;
    }
    if (!plat_confirm(q)) return errf(is_error, "The user declined on the DSi; no save was changed.");

    plat_step("rescue: change saves");
    sbuf out = { 0 };
    int good = 0;
    for (int i = 0; i < n; i++) {
        char backup[PATH_MAX_], code[PASS_TEXT], log[PATH_MAX_ + 40];
        plat_status("Solving the rescue...");
        const char *bad = solve(todo[i]->path, backup, sizeof(backup), code);
        if (bad) {
            sb_printf(&out, "FAILED /%s: %s.%s%s\n", todo[i]->path, bad, backup[0] ? " Backup: /" : "", backup);
            continue;
        }
        good++;
        sb_printf(&out, "Solved /%s. Backup: /%s. A-OK password (already applied): %s\n", todo[i]->path, backup, code);
        snprintf(log, sizeof(log), "Rescued: /%s", todo[i]->path);
        plat_transcript('t', log);
    }
    if (good) sb_printf(&out, "The user starts the game and picks Revive Team in the main menu to go on where the team fainted.\n");
    if (left) sb_printf(&out, "%d more waiting: call again to solve them.\n", left);
    add_notes(&out, sc);
    if (!good) *is_error = 1;
    return out.buf;
}

static char *do_code(const char *text, int *is_error)
{
    mail_t m;
    bool sky = false;
    char code[PASS_TEXT], team[24];
    if (!text || !*text) return errf(is_error, "sos_password is required for action code");
    const char *bad = sos_password(text, &m, &sky);
    if (bad) return errf(is_error, "That SOS password does not work: %s.", bad);
    team_name(&m, team, sizeof(team));
    aok_password(&m, sky, code);
    char tmp[400];
    snprintf(tmp, sizeof(tmp), "SOS from team %s, dungeon number %d, floor %d (%s).\nA-OK password: %s\n"
             "Typed in under Friend Rescue > Get Help > Receive A-OK Mail > Password.",
             team, m.dungeon, m.floor, sky ? "Sky" : "Time/Darkness", code);
    return strdup(tmp);
}

int rescue_handles(const char *name) { return !strcmp(name, "pmd_rescue"); }

char *rescue_run_tool(const char *name, const cJSON *in, int *is_error,
                      int (*normalize)(const char *, char *, size_t), int (*writable)(const char *))
{
    (void)name;
    const cJSON *a = cJSON_GetObjectItemCaseSensitive(in, "action"), *p = cJSON_GetObjectItemCaseSensitive(in, "path"),
                *w = cJSON_GetObjectItemCaseSensitive(in, "sos_password");
    const char *action = cJSON_IsString(a) ? a->valuestring : "";
    if (!strcmp(action, "code")) return do_code(cJSON_IsString(w) ? w->valuestring : NULL, is_error);
    bool go = !strcmp(action, "solve");
    if (!go && strcmp(action, "list")) return errf(is_error, "action must be list, solve or code");
    char rel[256], *err = NULL;
    if (normalize(cJSON_IsString(p) ? p->valuestring : "", rel, sizeof(rel))) return errf(is_error, "Invalid path");
    scan_t *sc = find_saves(rel, &err, is_error);
    if (!sc) return err;
    char *r = go ? do_solve(sc, is_error, writable) : do_list(sc);
    scan_free(sc);
    return r;
}
