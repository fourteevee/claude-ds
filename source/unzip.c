// Minimal .zip reader: lists members and extracts one (stored or deflate),
// checking its CRC-32. The archive and the extracted member are held in RAM,
// so callers cap their sizes.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "unzip.h"

// ---------------------------------------------------------------- inflate (RFC 1951)

typedef struct {
    const uint8_t *in; size_t in_len, pos;
    uint32_t bitbuf; int bitcnt;
    uint8_t *out; size_t out_len, out_pos;
    int err;
} inf_state;

typedef struct { uint16_t count[16]; uint16_t symbol[320]; } huff;

static int getbit(inf_state *s, int need)
{
    while (s->bitcnt < need) {
        if (s->pos >= s->in_len) { s->err = 1; return 0; }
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
            if (s->out_pos >= s->out_len) return -1;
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
            if (s->err || d > s->out_pos || s->out_pos + len > s->out_len) return -1;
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

int inflate_raw(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_len, size_t *produced)
{
    inf_state s = { .in = in, .in_len = in_len, .out = out, .out_len = out_len };
    int last;
    do {
        last = getbit(&s, 1);
        int type = getbit(&s, 2);
        if (s.err) return -1;
        int r;
        if (type == 0) {
            s.bitbuf = 0; s.bitcnt = 0;     // stored: align to a byte
            if (s.pos + 4 > s.in_len) return -1;
            unsigned len = s.in[s.pos] | s.in[s.pos + 1] << 8;
            unsigned nlen = s.in[s.pos + 2] | s.in[s.pos + 3] << 8;
            s.pos += 4;
            if ((len ^ 0xFFFF) != nlen || s.pos + len > s.in_len || s.out_pos + len > s.out_len) return -1;
            memcpy(s.out + s.out_pos, s.in + s.pos, len);
            s.pos += len; s.out_pos += len;
            r = 0;
        } else if (type == 1) r = fixed_block(&s);
        else if (type == 2) r = dynamic_block(&s);
        else return -1;
        if (r != 0 || s.err) return -1;
    } while (!last);
    if (produced) *produced = s.out_pos;
    return 0;
}

// ---------------------------------------------------------------- zip

uint32_t unzip_crc32(const uint8_t *b, size_t n)
{
    static uint32_t tab[256];
    if (!tab[1]) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            tab[i] = c;
        }
    }
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) c = tab[(c ^ b[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

int unzip_open(const char *path, size_t max_size, unzip_archive *z, char *err, size_t errn)
{
    memset(z, 0, sizeof(*z));
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(err, errn, "Cannot open the archive"); return -1; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 22 || (size_t)sz > max_size) { fclose(f); snprintf(err, errn, "Archive too large or too small"); return -1; }
    z->data = malloc((size_t)sz);
    if (!z->data) { fclose(f); snprintf(err, errn, "Out of memory reading the archive"); return -1; }
    z->size = fread(z->data, 1, (size_t)sz, f);
    fclose(f);
    if (z->size != (size_t)sz) { unzip_close(z); snprintf(err, errn, "Read error"); return -1; }

    // End of central directory record (search the last 64 KB + 22 bytes).
    size_t lo = z->size > 65557 ? z->size - 65557 : 0;
    long eocd = -1;
    for (size_t i = z->size - 22 + 1; i-- > lo;)
        if (rd32(z->data + i) == 0x06054b50) { eocd = (long)i; break; }
    if (eocd < 0) { unzip_close(z); snprintf(err, errn, "Not a zip file"); return -1; }
    const uint8_t *e = z->data + eocd;
    unsigned n = rd16(e + 10);
    uint32_t cd = rd32(e + 16), cd_size = rd32(e + 12);
    // The bounds checks avoid additions: size_t is 32 bits on the DSi and would wrap.
    if (cd > z->size || cd_size > z->size - cd) { unzip_close(z); snprintf(err, errn, "Damaged zip directory"); return -1; }
    z->entries = calloc(n ? n : 1, sizeof(unzip_entry));
    if (!z->entries) { unzip_close(z); snprintf(err, errn, "Out of memory"); return -1; }
    size_t p = cd;
    for (unsigned i = 0; i < n; i++) {
        if (p > z->size || z->size - p < 46 || rd32(z->data + p) != 0x02014b50) break;
        const uint8_t *c = z->data + p;
        unzip_entry *en = &z->entries[z->count];
        unsigned nl = rd16(c + 28), xl = rd16(c + 30), cl = rd16(c + 32);
        if (z->size - p - 46 < nl) break;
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
        p += 46 + (size_t)nl + xl + cl;      // at most 46 + 3 * 65535 past a checked offset
    }
    return 0;
}

int unzip_extract(unzip_archive *z, const unzip_entry *e, const char *dest, size_t max_size, char *err, size_t errn)
{
    if (e->flags & 1) { snprintf(err, errn, "Encrypted zip entries are not supported"); return -1; }
    if (e->method != 0 && e->method != 8) { snprintf(err, errn, "Unsupported zip compression (method %u)", e->method); return -1; }
    if (e->size > max_size) { snprintf(err, errn, "File in the zip is too large"); return -1; }
    size_t lo = e->local_offset;
    if (lo > z->size || z->size - lo < 30 || rd32(z->data + lo) != 0x04034b50) { snprintf(err, errn, "Damaged zip entry"); return -1; }
    size_t start = lo + 30 + rd16(z->data + lo + 26) + rd16(z->data + lo + 28);
    if (start > z->size || e->comp_size > z->size - start) { snprintf(err, errn, "Damaged zip entry"); return -1; }
    uint8_t *out = malloc(e->size ? e->size : 1);
    if (!out) { snprintf(err, errn, "Out of memory extracting"); return -1; }
    size_t got = 0;
    if (e->method == 0) {
        if (e->comp_size != e->size) { free(out); snprintf(err, errn, "Damaged zip entry"); return -1; }
        memcpy(out, z->data + start, e->size);
        got = e->size;
    } else if (inflate_raw(z->data + start, e->comp_size, out, e->size, &got) != 0) {
        free(out); snprintf(err, errn, "Could not decompress the zip entry"); return -1;
    }
    if (got != e->size || unzip_crc32(out, got) != e->crc) { free(out); snprintf(err, errn, "Zip entry failed its CRC check"); return -1; }
    FILE *f = fopen(dest, "wb");
    if (!f) { free(out); snprintf(err, errn, "Cannot create the extracted file"); return -1; }
    int ok = fwrite(out, 1, got, f) == got;
    if (fclose(f) != 0) ok = 0;
    free(out);
    if (!ok) { remove(dest); snprintf(err, errn, "Write error on the SD card"); return -1; }
    return 0;
}

void unzip_close(unzip_archive *z)
{
    free(z->data);
    free(z->entries);
    memset(z, 0, sizeof(*z));
}
