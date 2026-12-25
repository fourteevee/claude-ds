// Minimal .zip reader: lists members and extracts one (stored or deflate),
// checking its CRC-32. Only the directory is held in RAM: members are read and
// written in pieces, so their size is limited by the SD card, not by memory.
// Also raw DEFLATE in memory, both ways, for the programs Claude writes.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "platform.h"
#include "unzip.h"

// ---------------------------------------------------------------- inflate (RFC 1951)

typedef struct {
    const uint8_t *in; size_t in_len, pos;
    uint32_t bitbuf; int bitcnt;
    uint8_t *out; size_t out_len, out_pos;
    int err;
    // Streaming (zip members): input is refilled from inf, and out is a buffer that
    // is written to outf whenever it is full, keeping the last 32 KB for matches.
    FILE *inf; uint8_t *in_buf; size_t in_left;
    FILE *outf; size_t flushed, total, limit;
    uint32_t crc;
    int io_err;
    void (*tick)(size_t); size_t ticked;    // in memory: called now and then, see unzip.h
} inf_state;

#define IN_BUF   (16u * 1024)
#define OUT_BUF  (96u * 1024)
#define WINDOW   (32u * 1024)

// Makes sure at least one more input byte is available.
static int refill(inf_state *s)
{
    if (s->pos < s->in_len) return 1;
    if (!s->inf || !s->in_left) return 0;
    size_t want = s->in_left < IN_BUF ? s->in_left : IN_BUF;
    size_t n = fread(s->in_buf, 1, want, s->inf);
    if (n != want) { s->io_err = 1; return 0; }
    s->in = s->in_buf;
    s->in_len = n;
    s->pos = 0;
    s->in_left -= n;
    return 1;
}

static int flush_out(inf_state *s)
{
    size_t n = s->out_pos - s->flushed;
    if (!n) return 0;
    s->crc = unzip_crc32_more(s->crc, s->out + s->flushed, n);
    if (fwrite(s->out + s->flushed, 1, n, s->outf) != n) { s->io_err = 1; return -1; }
    s->flushed = s->out_pos;
    plat_yield();
    return 0;
}

static void spent(inf_state *s, size_t n)
{
    if (s->tick && (s->ticked += n) >= 1024) { n = s->ticked; s->ticked = 0; s->tick(n); }
}

// Room for n (at most WINDOW) more output bytes. Returns 0 if there is.
static int room(inf_state *s, size_t n)
{
    if (s->outf) {
        if (n > s->limit - s->total) return -1;
        s->total += n;
    }
    spent(s, n);
    if (n <= s->out_len - s->out_pos) return 0;
    if (!s->outf || flush_out(s) != 0 || plat_cancelled()) return -1;
    size_t keep = s->out_pos < WINDOW ? s->out_pos : WINDOW;
    memmove(s->out, s->out + s->out_pos - keep, keep);
    s->out_pos = s->flushed = keep;
    return 0;
}

typedef struct { uint16_t count[16]; uint16_t symbol[320]; } huff;

static int getbit(inf_state *s, int need)
{
    while (s->bitcnt < need) {
        if (!refill(s)) { s->err = 1; return 0; }
        s->bitbuf |= (uint32_t)s->in[s->pos++] << s->bitcnt;
        s->bitcnt += 8;
    }
    int v = (int)(s->bitbuf & ((1u << need) - 1));
    s->bitbuf >>= need;
    s->bitcnt -= need;
    return v;
}

static int build(huff *h, const uint8_t *lengths, int n)
{
    uint16_t offs[16];
    memset(h->count, 0, sizeof(h->count));
    for (int i = 0; i < n; i++) h->count[lengths[i]]++;
    if (h->count[0] == n) return 0;
    int left = 1;
    for (int len = 1; len < 16; len++) {
        left <<= 1;
        left -= h->count[len];
        if (left < 0) return -1;            // over-subscribed
    }
    offs[1] = 0;
    for (int len = 1; len < 15; len++) offs[len + 1] = offs[len] + h->count[len];
    for (int i = 0; i < n; i++)
        if (lengths[i]) h->symbol[offs[lengths[i]]++] = (uint16_t)i;
    return left;                            // > 0 means incomplete (allowed for single-code trees)
}

static int decode(inf_state *s, const huff *h)
{
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16; len++) {
        code |= getbit(s, 1);
        if (s->err) return -1;
        int count = h->count[len];
        if (code - count < first) return h->symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    s->err = 1;
    return -1;
}

static const uint16_t LBASE[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
static const uint8_t  LEXT[29]  = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
static const uint16_t DBASE[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,
                                    4097,6145,8193,12289,16385,24577 };
static const uint8_t  DEXT[30]  = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };

static int codes(inf_state *s, const huff *lit, const huff *dist)
{
    for (;;) {
        int sym = decode(s, lit);
        if (sym < 0) return -1;
        if (sym < 256) {
            if (room(s, 1) != 0) return -1;
            s->out[s->out_pos++] = (uint8_t)sym;
        } else if (sym == 256) {
            return 0;
        } else {
            sym -= 257;
            if (sym >= 29) return -1;
            size_t len = LBASE[sym] + (size_t)getbit(s, LEXT[sym]);
            int ds = decode(s, dist);
            if (ds < 0 || ds >= 30) return -1;
            size_t d = DBASE[ds] + (size_t)getbit(s, DEXT[ds]);
            if (s->err || d > s->out_pos || room(s, len) != 0) return -1;
            if (d > s->out_pos) return -1;
            uint8_t *o = s->out + s->out_pos;
            for (size_t i = 0; i < len; i++) o[i] = o[(ptrdiff_t)i - (ptrdiff_t)d];
            s->out_pos += len;
        }
    }
}

static int fixed_block(inf_state *s)
{
    static huff lit, dist;
    static int ready;
    if (!ready) {
        uint8_t l[288];
        int i = 0;
        for (; i < 144; i++) l[i] = 8;
        for (; i < 256; i++) l[i] = 9;
        for (; i < 280; i++) l[i] = 7;
        for (; i < 288; i++) l[i] = 8;
        build(&lit, l, 288);
        for (i = 0; i < 30; i++) l[i] = 5;
        build(&dist, l, 30);
        ready = 1;
    }
    return codes(s, &lit, &dist);
}

static int dynamic_block(inf_state *s)
{
    static const uint8_t order[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };
    uint8_t lengths[320];
    huff lencode, lit, dist;
    int nlen = getbit(s, 5) + 257, ndist = getbit(s, 5) + 1, ncode = getbit(s, 4) + 4;
    if (s->err || nlen > 286 || ndist > 30) return -1;
    memset(lengths, 0, sizeof(lengths));
    for (int i = 0; i < ncode; i++) lengths[order[i]] = (uint8_t)getbit(s, 3);
    if (s->err || build(&lencode, lengths, 19) != 0) return -1;
    int idx = 0;
    while (idx < nlen + ndist) {
        int sym = decode(s, &lencode);
        if (sym < 0) return -1;
        if (sym < 16) { lengths[idx++] = (uint8_t)sym; continue; }
        int len = 0, rep;
        if (sym == 16) { if (idx == 0) return -1; len = lengths[idx - 1]; rep = 3 + getbit(s, 2); }
        else if (sym == 17) rep = 3 + getbit(s, 3);
        else rep = 11 + getbit(s, 7);
        if (s->err || idx + rep > nlen + ndist) return -1;
        while (rep--) lengths[idx++] = (uint8_t)len;
    }
    if (lengths[256] == 0) return -1;
    int e = build(&lit, lengths, nlen);
    if (e < 0 || (e > 0 && nlen - lit.count[0] != 1)) return -1;
    e = build(&dist, lengths + nlen, ndist);
    if (e < 0 || (e > 0 && ndist - dist.count[0] != 1)) return -1;
    return codes(s, &lit, &dist);
}

static int stored_byte(inf_state *s)
{
    if (!refill(s)) { s->err = 1; return 0; }
    return s->in[s->pos++];
}

static int inflate_run(inf_state *s)
{
    int last;
    do {
        last = getbit(s, 1);
        int type = getbit(s, 2);
        if (s->err) return -1;
        spent(s, 256);                        // a block costs time even if it holds nothing
        int r = 0;
        if (type == 0) {
            s->bitbuf = 0; s->bitcnt = 0;     // stored: align to a byte
            unsigned len = (unsigned)stored_byte(s);
            len |= (unsigned)stored_byte(s) << 8;
            unsigned nlen = (unsigned)stored_byte(s);
            nlen |= (unsigned)stored_byte(s) << 8;
            if (s->err || (len ^ 0xFFFF) != nlen) return -1;
            while (len) {
                if (!refill(s)) return -1;
                size_t n = s->in_len - s->pos;
                if (n > len) n = len;
                if (n > WINDOW) n = WINDOW;
                if (room(s, n) != 0) return -1;
                memcpy(s->out + s->out_pos, s->in + s->pos, n);
                s->pos += n; s->out_pos += n; len -= (unsigned)n;
            }
        } else if (type == 1) r = fixed_block(s);
        else if (type == 2) r = dynamic_block(s);
        else return -1;
        if (r != 0 || s->err) return -1;
    } while (!last);
    return 0;
}

int inflate_raw(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_len, size_t *produced, void (*tick)(size_t))
{
    inf_state s = { .in = in, .in_len = in_len, .out = out, .out_len = out_len, .tick = tick };
    if (inflate_run(&s) != 0) return -1;
    if (produced) *produced = s.out_pos;
    return 0;
}

// ---------------------------------------------------------------- deflate

#define DEF_HASH   8192u
#define DEF_BLOCK  16384u           // input bytes per block
#define DEF_CHAIN  24               // earlier places that are tried for a match

typedef struct { uint32_t head[DEF_HASH]; uint16_t prev[WINDOW]; } def_work;
_Static_assert(sizeof(def_work) == DEFLATE_WORK, "DEFLATE_WORK is wrong");
typedef struct { uint8_t *out; size_t cap, pos; uint32_t bits; int nbits; int full; } def_out;

static void put_bits(def_out *o, uint32_t v, int n)         // at most 16 bits, lowest first
{
    o->bits |= v << o->nbits;
    for (o->nbits += n; o->nbits >= 8; o->nbits -= 8, o->bits >>= 8) {
        if (o->pos < o->cap) o->out[o->pos++] = (uint8_t)o->bits;
        else o->full = 1;
    }
}

static void put_code(def_out *o, unsigned code, int n)      // Huffman codes go highest bit first
{
    unsigned r = 0;
    for (int i = 0; i < n; i++) r |= (code >> i & 1) << (n - 1 - i);
    put_bits(o, r, n);
}

static void put_sym(def_out *o, unsigned s)                 // the fixed literal/length code
{
    if (s < 144) put_code(o, 0x30 + s, 8);
    else if (s < 256) put_code(o, 0x190 + s - 144, 9);
    else if (s < 280) put_code(o, s - 256, 7);
    else put_code(o, 0xC0 + s - 280, 8);
}

static unsigned def_hash(const uint8_t *p) { return ((p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16) * 2654435761u) >> 19; }

static void def_insert(def_work *w, const uint8_t *in, size_t n, size_t i)
{
    if (n - i < 3) return;
    uint32_t *h = &w->head[def_hash(in + i)];               // position + 1, 0 = none
    size_t back = *h ? i + 1 - *h : 0;
    w->prev[i & (WINDOW - 1)] = back < WINDOW ? (uint16_t)back : 0;
    *h = (uint32_t)i + 1;
}

// Longest earlier copy of in[i..end). Returns its length (0 if under 3) and the distance.
static size_t def_match(const def_work *w, const uint8_t *in, size_t n, size_t i, size_t end, size_t *dist)
{
    size_t best = 2, max = end - i < 258 ? end - i : 258;
    if (max < 3 || n - i < 3 || !w->head[def_hash(in + i)]) return 0;
    size_t c = w->head[def_hash(in + i)] - 1;
    for (int k = 0; k < DEF_CHAIN && i - c < WINDOW; k++) {
        if (in[c + best] == in[i + best]) {
            size_t l = 0;
            while (l < max && in[c + l] == in[i + l]) l++;
            if (l > best) { best = l; *dist = i - c; if (l == max) break; }
        }
        unsigned back = w->prev[c & (WINDOW - 1)];
        if (!back) break;
        c -= back;
    }
    return best > 2 ? best : 0;
}

int deflate_raw(const uint8_t *in, size_t n, uint8_t *out, size_t cap, size_t *produced, void *work, void (*tick)(size_t))
{
    def_work *w = work;
    memset(w, 0, sizeof(*w));
    def_out o = { .out = out, .cap = cap };
    size_t at = 0;
    do {
        size_t end = n - at > DEF_BLOCK ? at + DEF_BLOCK : n, len = end - at;
        unsigned last = end == n;
        def_out start = o;
        put_bits(&o, last | 1u << 1, 3);                    // fixed Huffman codes
        size_t i = at, ticked = at;
        while (i < end && !o.full && o.pos - start.pos <= len + 4) {
            size_t d = 0, l = def_match(w, in, n, i, end, &d);
            def_insert(w, in, n, i);
            if (l && l < 32 && i + 1 < end) {               // is there a longer one right behind it?
                size_t d2 = 0;
                if (def_match(w, in, n, i + 1, end, &d2) > l) l = 0;
            }
            if (!l) put_sym(&o, in[i++]);
            else {
                int a = 28, b = 29;
                while (LBASE[a] > l) a--;
                while (DBASE[b] > d) b--;
                put_sym(&o, 257 + (unsigned)a);
                put_bits(&o, (uint32_t)(l - LBASE[a]), LEXT[a]);
                put_code(&o, (unsigned)b, 5);
                put_bits(&o, (uint32_t)(d - DBASE[b]), DEXT[b]);
                for (size_t e = i++ + l; i < e; i++) def_insert(w, in, n, i);
            }
            if (tick && i - ticked >= 256) { tick(i - ticked); ticked = i; }
        }
        put_sym(&o, 256);
        if (last && o.nbits) put_bits(&o, 0, 8 - o.nbits);
        if (i < end || o.full || o.pos - start.pos > len + 4) {     // no gain: store the block as it is
            o = start;
            put_bits(&o, last, 3);
            if (o.nbits) put_bits(&o, 0, 8 - o.nbits);
            put_bits(&o, (uint32_t)len, 16);
            put_bits(&o, (uint32_t)len ^ 0xFFFF, 16);
            if (o.full || len > o.cap - o.pos) return -1;
            memcpy(o.out + o.pos, in + at, len);
            o.pos += len;
            if (tick) tick(256);
        }
        at = end;
    } while (at < n);
    *produced = o.pos;
    return 0;
}

// ---------------------------------------------------------------- zip

uint32_t unzip_crc32(const uint8_t *b, size_t n) { return unzip_crc32_more(0, b, n); }

uint32_t unzip_crc32_more(uint32_t crc, const uint8_t *b, size_t n)
{
    static uint32_t tab[256];
    if (!tab[1]) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            tab[i] = c;
        }
    }
    uint32_t c = crc ^ 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) c = tab[(c ^ b[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

int unzip_open(const char *path, size_t max_size, unzip_archive *z, char *err, size_t errn)
{
    memset(z, 0, sizeof(*z));
    uint8_t *tail = NULL, *dir = NULL;
    z->f = fopen(path, "rb");
    if (!z->f) { snprintf(err, errn, "Cannot open the archive"); return -1; }
    fseek(z->f, 0, SEEK_END);
    long sz = ftell(z->f);
    if (sz < 22 || (size_t)sz > max_size) { snprintf(err, errn, "Archive too large or too small"); goto fail; }
    z->size = (size_t)sz;

    // End of central directory record (in the last 64 KB + 22 bytes).
    size_t tl = z->size > 65557 ? 65557 : z->size;
    tail = malloc(tl);
    if (!tail) { snprintf(err, errn, "Out of memory reading the archive"); goto fail; }
    if (fseek(z->f, (long)(z->size - tl), SEEK_SET) != 0 || fread(tail, 1, tl, z->f) != tl) { snprintf(err, errn, "Read error"); goto fail; }
    long eocd = -1;
    for (size_t i = tl - 22 + 1; i-- > 0;)
        if (rd32(tail + i) == 0x06054b50) { eocd = (long)i; break; }
    if (eocd < 0) { snprintf(err, errn, "Not a zip file"); goto fail; }
    unsigned n = rd16(tail + eocd + 10);
    uint32_t cd = rd32(tail + eocd + 16), cd_size = rd32(tail + eocd + 12);
    free(tail);
    tail = NULL;
    // The bounds checks avoid additions: size_t is 32 bits on the DSi and would wrap.
    if (cd > z->size || cd_size > z->size - cd) { snprintf(err, errn, "Damaged zip directory"); goto fail; }
    if (n > UNZIP_MAX_ENTRIES || cd_size > 1024 * 1024) { snprintf(err, errn, "The zip has too many files (%u, limit %d)", n, UNZIP_MAX_ENTRIES); goto fail; }
    dir = malloc(cd_size ? cd_size : 1);
    z->entries = calloc(n ? n : 1, sizeof(unzip_entry));
    if (!dir || !z->entries) { snprintf(err, errn, "Out of memory"); goto fail; }
    if (fseek(z->f, (long)cd, SEEK_SET) != 0 || fread(dir, 1, cd_size, z->f) != cd_size) { snprintf(err, errn, "Read error"); goto fail; }
    size_t p = 0;
    for (unsigned i = 0; i < n; i++) {
        // A list that ends early must not look like a zip with fewer files.
        if (p > cd_size || cd_size - p < 46 || rd32(dir + p) != 0x02014b50) { snprintf(err, errn, "Damaged zip directory"); goto fail; }
        const uint8_t *c = dir + p;
        unzip_entry *en = &z->entries[z->count];
        unsigned nl = rd16(c + 28), xl = rd16(c + 30), cl = rd16(c + 32);
        if (cd_size - p - 46 < nl) { snprintf(err, errn, "Damaged zip directory"); goto fail; }
        size_t take = nl < sizeof(en->name) - 1 ? nl : sizeof(en->name) - 1;
        memcpy(en->name, c + 46, take);
        en->name[take] = '\0';
        en->flags = rd16(c + 8);
        en->method = rd16(c + 10);
        en->crc = rd32(c + 16);
        en->comp_size = rd32(c + 20);
        en->size = rd32(c + 24);
        en->local_offset = rd32(c + 42);
        if (nl < sizeof(en->name)) z->count++;  // skip names too long to keep
        else z->skipped++;
        p += 46 + (size_t)nl + xl + cl;      // at most 46 + 3 * 65535 past a checked offset
    }
    free(dir);
    return 0;
fail:
    free(tail);
    free(dir);
    unzip_close(z);
    return -1;
}

int unzip_extract(unzip_archive *z, const unzip_entry *e, const char *dest, size_t max_size, char *err, size_t errn)
{
    if (e->flags & 1) { snprintf(err, errn, "Encrypted zip entries are not supported"); return -1; }
    if (e->method != 0 && e->method != 8) { snprintf(err, errn, "Unsupported zip compression (method %u)", e->method); return -1; }
    if (e->size > max_size) { snprintf(err, errn, "File in the zip is too large"); return -1; }
    uint8_t lh[30];
    size_t lo = e->local_offset;
    if (lo > z->size || z->size - lo < 30 || fseek(z->f, (long)lo, SEEK_SET) != 0 || fread(lh, 1, 30, z->f) != 30 ||
        rd32(lh) != 0x04034b50) { snprintf(err, errn, "Damaged zip entry"); return -1; }
    size_t start = lo + 30 + rd16(lh + 26) + rd16(lh + 28);
    if (start > z->size || e->comp_size > z->size - start || fseek(z->f, (long)start, SEEK_SET) != 0 ||
        (e->method == 0 && e->comp_size != e->size)) { snprintf(err, errn, "Damaged zip entry"); return -1; }
    inf_state s = { .inf = z->f, .in_left = e->comp_size, .out_len = OUT_BUF, .limit = e->size };
    s.in_buf = malloc(IN_BUF);
    s.out = malloc(OUT_BUF);
    s.outf = s.in_buf && s.out ? fopen(dest, "wb") : NULL;
    if (!s.outf) {
        snprintf(err, errn, s.in_buf && s.out ? "Cannot create the extracted file" : "Out of memory extracting");
        free(s.in_buf); free(s.out);
        return -1;
    }
    int r = 0;
    if (e->method == 8) r = inflate_run(&s);
    else while (r == 0 && s.total < e->size) {
        if (!refill(&s)) { r = -1; break; }
        size_t n = s.in_len;                  // whole input buffer (smaller than WINDOW)
        if ((r = room(&s, n)) != 0) break;
        memcpy(s.out + s.out_pos, s.in, n);
        s.out_pos += n;
        s.pos = s.in_len;
    }
    if (r == 0) r = flush_out(&s);
    if (fclose(s.outf) != 0) s.io_err = 1;
    free(s.in_buf);
    free(s.out);
    if (r == 0 && !s.io_err && s.total == e->size && s.crc == e->crc) return 0;
    remove(dest);
    snprintf(err, errn, "%s", plat_cancelled() ? "Cancelled" : s.io_err ? "Read or write error on the SD card (full?)"
             : r != 0 ? "Could not decompress the zip entry" : "Zip entry failed its CRC check");
    return -1;
}

void unzip_close(unzip_archive *z)
{
    if (z->f) fclose(z->f);
    free(z->entries);
    memset(z, 0, sizeof(*z));
}
