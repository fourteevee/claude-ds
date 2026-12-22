#include <stdlib.h>
#include <string.h>

#include "png.h"

// ---------------------------------------------------------------- bit writer
typedef struct { uint8_t *buf; size_t len, cap; uint32_t acc; int nbits; int oom; } bw_t;

static void bw_byte(bw_t *w, uint8_t b)
{
    if (w->len == w->cap) {
        size_t nc = w->cap ? w->cap * 2 : 4096;
        uint8_t *nb = realloc(w->buf, nc);
        if (!nb) { w->oom = 1; return; }
        w->buf = nb; w->cap = nc;
    }
    w->buf[w->len++] = b;
}

static void bw_bits(bw_t *w, uint32_t v, int n)    // LSB first
{
    w->acc |= v << w->nbits;
    w->nbits += n;
    while (w->nbits >= 8) { bw_byte(w, (uint8_t)w->acc); w->acc >>= 8; w->nbits -= 8; }
}

static void bw_huff(bw_t *w, uint32_t code, int n)  // Huffman codes go MSB first
{
    uint32_t r = 0;
    for (int i = 0; i < n; i++) r |= ((code >> i) & 1) << (n - 1 - i);
    bw_bits(w, r, n);
}

static void bw_flush(bw_t *w) { if (w->nbits) bw_bits(w, 0, 8 - w->nbits); }

// ---------------------------------------------------------------- deflate (fixed Huffman)
static const uint16_t len_base[29] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
static const uint8_t len_extra[29] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
static const uint16_t dist_base[30] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
static const uint8_t dist_extra[30] = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};

static void put_litlen(bw_t *w, int sym)
{
    if (sym < 144) bw_huff(w, 0x30 + sym, 8);
    else if (sym < 256) bw_huff(w, 0x190 + (sym - 144), 9);
    else if (sym < 280) bw_huff(w, sym - 256, 7);
    else bw_huff(w, 0xC0 + (sym - 280), 8);
}

static void put_match(bw_t *w, int len, int dist)
{
    int i = 28;
    while (len_base[i] > len) i--;
    put_litlen(w, 257 + i);
    if (len_extra[i]) bw_bits(w, (uint32_t)(len - len_base[i]), len_extra[i]);
    int d = 29;
    while (dist_base[d] > dist) d--;
    bw_huff(w, (uint32_t)d, 5);
    if (dist_extra[d]) bw_bits(w, (uint32_t)(dist - dist_base[d]), dist_extra[d]);
}

// Matches only at distance 1 (runs) and distance `row` (repeat of the row above).
static void deflate_fixed(bw_t *w, const uint8_t *d, size_t n, size_t row)
{
    bw_bits(w, 1, 1);   // BFINAL
    bw_bits(w, 1, 2);   // BTYPE = fixed Huffman
    size_t i = 0;
    while (i < n) {
        size_t best = 0, bdist = 0;
        size_t dists[2] = {1, row};
        for (int k = 0; k < 2; k++) {
            size_t dist = dists[k];
            if (dist == 0 || dist > i || dist > 32768) continue;
            size_t l = 0;
            while (l < 258 && i + l < n && d[i + l] == d[i + l - dist]) l++;
            if (l > best) { best = l; bdist = dist; }
        }
        if (best >= 3) { put_match(w, (int)best, (int)bdist); i += best; }
        else put_litlen(w, d[i++]);
    }
    put_litlen(w, 256);
    bw_flush(w);
}

// ---------------------------------------------------------------- checksums
static uint32_t crc_table[256];
static void crc_init(void)
{
    if (crc_table[1]) return;
    for (uint32_t n = 0; n < 256; n++) {
        uint32_t c = n;
        for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        crc_table[n] = c;
    }
}
static uint32_t crc32_buf(const uint8_t *b, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) c = crc_table[(c ^ b[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

static void put32(bw_t *w, uint32_t v)
{
    bw_byte(w, (uint8_t)(v >> 24)); bw_byte(w, (uint8_t)(v >> 16));
    bw_byte(w, (uint8_t)(v >> 8)); bw_byte(w, (uint8_t)v);
}

static void chunk(bw_t *out, const char *type, const uint8_t *data, size_t n)
{
    put32(out, (uint32_t)n);
    size_t start = out->len;
    for (int i = 0; i < 4; i++) bw_byte(out, (uint8_t)type[i]);
    for (size_t i = 0; i < n; i++) bw_byte(out, data[i]);
    if (!out->oom) put32(out, crc32_buf(out->buf + start, out->len - start));
}

uint8_t *png_encode_indexed(const uint8_t *px, int w, int h, int scale,
                            const uint32_t *palette_rgb, int ncolors, size_t *out_len)
{
    crc_init();
    if (scale < 1) scale = 1;
    int ow = w * scale, oh = h * scale;
    size_t row = (size_t)ow + 1, rawn = row * (size_t)oh;
    uint8_t *raw = malloc(rawn);
    if (!raw) return NULL;
    for (int y = 0; y < oh; y++) {
        uint8_t *r = raw + (size_t)y * row;
        r[0] = 0;   // filter: none
        const uint8_t *s = px + (y / scale) * w;
        for (int x = 0; x < ow; x++) r[1 + x] = s[x / scale];
    }

    // zlib stream
    bw_t z = {0};
    bw_byte(&z, 0x78); bw_byte(&z, 0x01);
    deflate_fixed(&z, raw, rawn, row);
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < rawn; i++) { a = (a + raw[i]) % 65521; b = (b + a) % 65521; }
    put32(&z, (b << 16) | a);
    free(raw);

    bw_t out = {0};
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    for (int i = 0; i < 8; i++) bw_byte(&out, sig[i]);
    uint8_t ihdr[13] = {
        (uint8_t)(ow >> 24), (uint8_t)(ow >> 16), (uint8_t)(ow >> 8), (uint8_t)ow,
        (uint8_t)(oh >> 24), (uint8_t)(oh >> 16), (uint8_t)(oh >> 8), (uint8_t)oh,
        8, 3, 0, 0, 0 };
    chunk(&out, "IHDR", ihdr, sizeof(ihdr));
    uint8_t plte[256 * 3];
    for (int i = 0; i < ncolors && i < 256; i++) {
        plte[i * 3] = (uint8_t)(palette_rgb[i] >> 16);
        plte[i * 3 + 1] = (uint8_t)(palette_rgb[i] >> 8);
        plte[i * 3 + 2] = (uint8_t)palette_rgb[i];
    }
    chunk(&out, "PLTE", plte, (size_t)ncolors * 3);
    chunk(&out, "IDAT", z.buf, z.len);
    chunk(&out, "IEND", NULL, 0);
    int oom = z.oom || out.oom;
    free(z.buf);
    if (oom) { free(out.buf); return NULL; }
    *out_len = out.len;
    return out.buf;
}
