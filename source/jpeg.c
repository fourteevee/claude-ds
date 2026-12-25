// See jpeg.h. The files come from the SD card and may be damaged: every read is checked.
#include <stdlib.h>
#include <string.h>

#include "jpeg.h"

#define MAX_PIXELS (6u * 1024 * 1024)       // bytes of decoded planes, and of RGB

typedef struct {
    uint16_t fast[256];         // code of up to 8 bits: length << 8 | value, or 0
    int32_t maxcode[18];        // largest code of each length, or -1
    int32_t delta[17];          // index into val minus the first code of that length
    uint8_t val[256];
    bool ok;
} huff;

typedef struct { int id, h, v, tq, td, ta, pred, stride, rows; uint8_t *px; } comp;

typedef struct {
    const uint8_t *d;
    size_t n, pos;
    uint32_t bits;              // bit buffer, newest bit lowest
    int nbits;
    bool ended;                 // a marker or the end of the file was reached
    int over;                   // zeros made up since then
    uint16_t q[4][64];
    huff dc[4], ac[4];
    comp c[3];
    int nc, w, h, hmax, vmax, restart;
    bool rgb;                   // Adobe marker: the components are R, G, B
    const char *err;
} jpg;

static const uint8_t zigzag[64] = {
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63
};

static unsigned be16(const uint8_t *p) { return (unsigned)p[0] << 8 | p[1]; }

// Moves to the next marker segment. Returns the marker, with its data at *seg and *len; 0 at the end.
static int next_segment(const uint8_t *d, size_t n, size_t *pos, size_t *seg, size_t *len)
{
    size_t p = *pos;
    while (p + 1 < n && !(d[p] == 0xFF && d[p + 1] != 0 && d[p + 1] != 0xFF)) p++;
    if (p + 1 >= n) return 0;
    int m = d[p + 1];
    p += 2;
    if (m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7)) { *seg = p; *len = 0; *pos = p; return m; }
    if (m == 0xD9 || p + 2 > n) return 0;
    size_t l = be16(d + p);
    if (l < 2 || l > n - p) return 0;
    *seg = p + 2;
    *len = l - 2;
    *pos = p + l;
    return m;
}

static bool read_dht(jpg *j, const uint8_t *s, size_t l)
{
    while (l >= 17) {
        int cls = s[0] >> 4, id = s[0] & 15, total = 0;
        if (cls > 1 || id > 3) return false;
        for (int i = 1; i <= 16; i++) total += s[i];
        if (total > 256 || l < 17 + (size_t)total) return false;
        huff *h = cls ? &j->ac[id] : &j->dc[id];
        memset(h, 0, sizeof(*h));
        memcpy(h->val, s + 17, (size_t)total);
        int32_t code = 0;
        int k = 0;
        for (int len = 1; len <= 16; len++) {
            int cnt = s[len];
            h->delta[len] = k - code;
            if (code + cnt > 1 << len) return false;
            if (len <= 8)
                for (int i = 0; i < cnt; i++)
                    for (int f = (code + i) << (8 - len), e = f + (1 << (8 - len)); f < e; f++)
                        h->fast[f] = (uint16_t)(len << 8 | h->val[k + i]);
            k += cnt;
            code += cnt;
            h->maxcode[len] = cnt ? code - 1 : -1;
            code <<= 1;
        }
        h->ok = true;
        s += 17 + total;
        l -= 17 + (size_t)total;
    }
    return l == 0;
}

static bool read_dqt(jpg *j, const uint8_t *s, size_t l)
{
    while (l > 0) {
        int wide = s[0] >> 4, id = s[0] & 15;
        size_t need = wide ? 129 : 65;
        if (wide > 1 || id > 3 || l < need) return false;
        for (int i = 0; i < 64; i++) j->q[id][zigzag[i]] = (uint16_t)(wide ? be16(s + 1 + i * 2) : s[1 + i]);
        s += need;
        l -= need;
    }
    return true;
}

static bool read_sof(jpg *j, const uint8_t *s, size_t l)
{
    if (l < 6 || s[0] != 8) return false;
    j->h = (int)be16(s + 1);
    j->w = (int)be16(s + 3);
    j->nc = s[5];
    if (j->nc != 1 && j->nc != 3) { j->err = "its colour format is not supported"; return false; }
    if (!j->w || !j->h || l < 6 + 3 * (size_t)j->nc) return false;
    j->hmax = j->vmax = 1;
    for (int i = 0; i < j->nc; i++) {
        comp *c = &j->c[i];
        c->id = s[6 + i * 3];
        c->h = s[7 + i * 3] >> 4;
        c->v = s[7 + i * 3] & 15;
        c->tq = s[8 + i * 3];
        if (c->h < 1 || c->h > 4 || c->v < 1 || c->v > 4 || c->tq > 3) return false;
        if (j->nc == 1) c->h = c->v = 1;        // a single component is not interleaved
        if (c->h > j->hmax) j->hmax = c->h;
        if (c->v > j->vmax) j->vmax = c->v;
    }
    return true;
}

// Reads everything up to the picture data. True when it can be decoded.
static bool read_head(jpg *j, const uint8_t *d, size_t n)
{
    j->d = d;
    j->n = n;
    j->err = "it is not a JPEG picture";
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8) return false;
    j->err = "the file is damaged";
    size_t pos = 2, seg, len;
    int m;
    while ((m = next_segment(d, n, &pos, &seg, &len)) != 0) {
        const uint8_t *s = d + seg;
        if (m == 0xC4) { if (!read_dht(j, s, len)) return false; }
        else if (m == 0xDB) { if (!read_dqt(j, s, len)) return false; }
        else if (m == 0xC0 || m == 0xC1) { if (j->w || !read_sof(j, s, len)) return false; }
        else if (m == 0xDD) { if (len < 2) return false; j->restart = (int)be16(s); }
        else if (m == 0xEE) { if (len >= 12 && !memcmp(s, "Adobe", 5)) j->rgb = s[11] == 0; }
        else if (m == 0xDA) {
            if (!j->w || len < 1 || s[0] != j->nc || len < 1 + 2 * (size_t)j->nc) return false;
            for (int i = 0; i < j->nc; i++) {
                comp *c = &j->c[i];
                if (s[1 + i * 2] != c->id) return false;
                c->td = s[2 + i * 2] >> 4;
                c->ta = s[2 + i * 2] & 15;
                if (c->td > 3 || c->ta > 3 || !j->dc[c->td].ok || !j->ac[c->ta].ok) return false;
            }
            j->pos = pos;
            j->err = NULL;
            return true;
        } else if (m >= 0xC2 && m <= 0xCF && m != 0xC8 && m != 0xCC) {
            j->err = "it is saved as a progressive JPEG, which this app cannot read";
            return false;
        }
    }
    return false;
}

// ---------------------------------------------------------------- picture data

static void fill(jpg *j)
{
    while (j->nbits <= 24) {
        uint32_t b = 0;                     // after the end: zeros
        if (j->ended) j->over++;
        if (!j->ended) {
            if (j->pos >= j->n) j->ended = true;
            else if (j->d[j->pos] != 0xFF) b = j->d[j->pos++];
            else if (j->pos + 1 < j->n && j->d[j->pos + 1] == 0) { b = 0xFF; j->pos += 2; }
            else j->ended = true;
        }
        j->bits = j->bits << 8 | b;
        j->nbits += 8;
    }
}

static int decode(jpg *j, const huff *h)
{
    if (j->nbits < 16) fill(j);
    unsigned top = j->bits >> (j->nbits - 16) & 0xFFFF;
    unsigned f = h->fast[top >> 8];
    if (f) { j->nbits -= (int)(f >> 8); return (int)(f & 255); }
    for (int len = 9; len <= 16; len++) {
        int32_t code = (int32_t)(top >> (16 - len));
        if (code <= h->maxcode[len]) { j->nbits -= len; return h->val[(code + h->delta[len]) & 255]; }
    }
    j->nbits -= 16;                         // no such code: damaged
    return 0;
}

static int receive(jpg *j, int s)           // s bits with JPEG's sign rule
{
    if (s == 0) return 0;
    if (j->nbits < s) fill(j);
    j->nbits -= s;
    int v = (int)(j->bits >> j->nbits & ((1u << s) - 1));
    return v < 1 << (s - 1) ? v - (1 << s) + 1 : v;
}

static inline int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

// One block, dequantized. Returns the index of the last coefficient that is not zero (0: DC only).
static int read_block(jpg *j, comp *c, int32_t *b)
{
    const uint16_t *q = j->q[c->tq];
    memset(b, 0, 64 * sizeof(*b));
    int s = decode(j, &j->dc[c->td]);
    c->pred = clampi(c->pred + receive(j, s > 11 ? 11 : s), -4096, 4095);
    b[0] = clampi(c->pred * q[0], -2048, 2047);
    int last = 0;
    for (int k = 1; k < 64; k++) {
        int rs = decode(j, &j->ac[c->ta]), r = rs >> 4;
        s = rs & 15;
        if (!s) { if (r != 15) break; k += 15; continue; }
        k += r;
        if (k > 63) break;
        b[zigzag[k]] = clampi(receive(j, s) * q[zigzag[k]], -2048, 2047);
        last = k;
    }
    return last;
}

// Inverse DCT after Loeffler, Ligtenberg and Moschytz, constants times 4096.
#define F(x) ((int32_t)((x) * 4096 + ((x) < 0 ? -0.5 : 0.5)))
static inline void idct1(const int32_t *s, int st, int32_t *o, int32_t round)
{
    int32_t p1 = (s[2 * st] + s[6 * st]) * F(0.541196100);
    int32_t t2 = p1 + s[6 * st] * F(-1.847759065), t3 = p1 + s[2 * st] * F(0.765366865);
    int32_t t0 = (s[0] + s[4 * st]) * 4096 + round, t1 = (s[0] - s[4 * st]) * 4096 + round;
    int32_t x0 = t0 + t3, x3 = t0 - t3, x1 = t1 + t2, x2 = t1 - t2;
    t0 = s[7 * st]; t1 = s[5 * st]; t2 = s[3 * st]; t3 = s[st];
    int32_t p3 = t0 + t2, p4 = t1 + t3, p5 = (p3 + p4) * F(1.175875602);
    p1 = p5 + (t0 + t3) * F(-0.899976223);
    int32_t p2 = p5 + (t1 + t2) * F(-2.562915447);
    p3 *= F(-1.961570560);
    p4 *= F(-0.390180644);
    t3 = t3 * F(1.501321110) + p1 + p4;
    t2 = t2 * F(3.072711026) + p2 + p3;
    t1 = t1 * F(2.053119869) + p2 + p4;
    t0 = t0 * F(0.298631336) + p1 + p3;
    o[0] = x0 + t3; o[7] = x0 - t3; o[1] = x1 + t2; o[6] = x1 - t2;
    o[2] = x2 + t1; o[5] = x2 - t1; o[3] = x3 + t0; o[4] = x3 - t0;
}

static void put_block(const int32_t *b, int last, int shift, uint8_t *out, int stride)
{
    int size = 8 >> shift;
    if (last == 0 || shift == 3) {          // the average only
        uint8_t v = (uint8_t)clampi(((b[0] + 4) >> 3) + 128, 0, 255);
        for (int y = 0; y < size; y++) memset(out + y * stride, v, (size_t)size);
        return;
    }
    int32_t t[64], o[8];
    for (int x = 0; x < 8; x++) {
        idct1(b + x, 8, o, 512);
        for (int y = 0; y < 8; y++) t[y * 8 + x] = clampi(o[y] >> 10, -20000, 20000);      // times 4
    }
    uint8_t px[64];
    for (int y = 0; y < 8; y++) {
        idct1(t + y * 8, 1, o, 65536 + (128 << 17));
        for (int x = 0; x < 8; x++) px[y * 8 + x] = (uint8_t)clampi(o[x] >> 17, 0, 255);
    }
    if (shift == 0) { for (int y = 0; y < 8; y++) memcpy(out + y * stride, px + y * 8, 8); return; }
    int f = 1 << shift;
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            int sum = 0;
            for (int yy = 0; yy < f; yy++) for (int xx = 0; xx < f; xx++) sum += px[(y * f + yy) * 8 + x * f + xx];
            out[y * stride + x] = (uint8_t)((sum + f * f / 2) >> (2 * shift));
        }
}

static void next_restart(jpg *j)            // to the data after the next RSTn marker
{
    j->nbits = 0;
    j->bits = 0;
    for (int i = 0; i < j->nc; i++) j->c[i].pred = 0;
    size_t p = j->pos;
    while (p + 1 < j->n && !(j->d[p] == 0xFF && j->d[p + 1] != 0 && j->d[p + 1] != 0xFF)) p++;
    if (p + 1 < j->n && j->d[p + 1] >= 0xD0 && j->d[p + 1] <= 0xD7) { j->pos = p + 2; j->ended = false; }
    else { j->pos = p; j->ended = true; }
    j->over = 0;
}

static uint8_t *to_rgb(jpg *j, int shift, int *ow, int *oh)
{
    int w = (j->w + (1 << shift) - 1) >> shift, h = (j->h + (1 << shift) - 1) >> shift;
    uint8_t *rgb = malloc((size_t)w * (size_t)h * 3);
    if (!rgb) { j->err = "there is not enough memory"; return NULL; }
    for (int y = 0; y < h; y++) {
        const uint8_t *r[3];
        for (int i = 0; i < j->nc; i++) r[i] = j->c[i].px + (y * j->c[i].v / j->vmax) * j->c[i].stride;
        uint8_t *o = rgb + (size_t)y * (size_t)w * 3;
        for (int x = 0; x < w; x++, o += 3) {
            int v[3];
            for (int i = 0; i < j->nc; i++) v[i] = r[i][x * j->c[i].h / j->hmax];
            if (j->nc == 1) { o[0] = o[1] = o[2] = (uint8_t)v[0]; continue; }
            if (j->rgb) { o[0] = (uint8_t)v[0]; o[1] = (uint8_t)v[1]; o[2] = (uint8_t)v[2]; continue; }
            int Y = v[0] * 65536 + 32768, cb = v[1] - 128, cr = v[2] - 128;
            o[0] = (uint8_t)clampi((Y + 91881 * cr) >> 16, 0, 255);
            o[1] = (uint8_t)clampi((Y - 22554 * cb - 46802 * cr) >> 16, 0, 255);
            o[2] = (uint8_t)clampi((Y + 116130 * cb) >> 16, 0, 255);
        }
    }
    *ow = w;
    *oh = h;
    return rgb;
}

bool jpeg_size(const uint8_t *d, size_t n, int *w, int *h, const char **err)
{
    jpg *j = calloc(1, sizeof(*j));         // too large for a stack here
    if (!j) { *err = "there is not enough memory"; return false; }
    bool ok = read_head(j, d, n);
    *w = j->w;
    *h = j->h;
    *err = j->err;
    free(j);
    return ok;
}

uint8_t *jpeg_decode(const uint8_t *d, size_t n, int shift, int *w, int *h, void (*tick)(void), const char **err)
{
    jpg *j = calloc(1, sizeof(*j));
    uint8_t *rgb = NULL;
    if (!j) { *err = "there is not enough memory"; return NULL; }
    if (!read_head(j, d, n)) goto done;
    int mx = (j->w + 8 * j->hmax - 1) / (8 * j->hmax), my = (j->h + 8 * j->vmax - 1) / (8 * j->vmax), size = 8 >> shift;
    uint64_t need = 0;
    for (int i = 0; i < j->nc; i++) need += (uint64_t)mx * (uint64_t)my * (uint64_t)(j->c[i].h * j->c[i].v * size * size);
    if (need > MAX_PIXELS || (uint64_t)j->w * (uint64_t)j->h * 3 >> (2 * shift) > MAX_PIXELS) { j->err = "the picture is too large"; goto done; }
    for (int i = 0; i < j->nc; i++) {
        comp *c = &j->c[i];
        c->stride = mx * c->h * size;
        c->rows = my * c->v * size;
        c->px = malloc((size_t)c->stride * (size_t)c->rows);
        if (!c->px) { j->err = "there is not enough memory"; goto done; }
        memset(c->px, 128, (size_t)c->stride * (size_t)c->rows);
    }
    int left = j->restart;
    int32_t b[64];
    for (int y = 0; y < my; y++) {
        for (int x = 0; x < mx; x++) {
            if (j->restart && left-- == 0) { next_restart(j); left = j->restart - 1; }
            if (j->over > 64 && !j->restart) { y = my; break; }     // cut off: the rest stays grey
            for (int i = 0; i < j->nc; i++) {
                comp *c = &j->c[i];
                for (int v = 0; v < c->v; v++) for (int u = 0; u < c->h; u++) {
                    int last = read_block(j, c, b);
                    put_block(b, last, shift, c->px + (y * c->v + v) * size * c->stride + (x * c->h + u) * size, c->stride);
                }
            }
        }
        if (tick) tick();
    }
    rgb = to_rgb(j, shift, w, h);
done:
    *err = rgb ? NULL : j->err;
    for (int i = 0; i < 3; i++) free(j->c[i].px);
    free(j);
    return rgb;
}

// ---------------------------------------------------------------- EXIF

static uint32_t rd(const uint8_t *p, int n, bool le)
{
    uint32_t v = 0;
    for (int i = 0; i < n; i++) v |= (uint32_t)p[i] << (le ? 8 * i : 8 * (n - 1 - i));
    return v;
}

// The EXIF data: returns its start (offsets in it count from there), or NULL.
static const uint8_t *exif_data(const uint8_t *d, size_t n, size_t *tn, bool *le)
{
    size_t pos = 2, seg, l;
    int m;
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8) return NULL;
    while ((m = next_segment(d, n, &pos, &seg, &l)) != 0 && m != 0xDA) {
        if (m != 0xE1 || l < 20 || memcmp(d + seg, "Exif\0\0", 6)) continue;
        *tn = l - 6;
        *le = d[seg + 6] == 'I';
        return d + seg + 6;
    }
    return NULL;
}

// Number of entries (12 bytes each, from ifd + 2) in the directory at ifd, or -1.
static int exif_dir(const uint8_t *t, size_t tn, bool le, uint32_t ifd)
{
    if (ifd < 8 || ifd > tn - 2) return -1;
    uint32_t e = rd(t + ifd, 2, le);
    return (uint64_t)ifd + 2 + (uint64_t)e * 12 + 4 > tn ? -1 : (int)e;
}

int jpeg_orientation(const uint8_t *d, size_t n)
{
    size_t tn;
    bool le;
    const uint8_t *t = exif_data(d, n, &tn, &le);
    if (!t) return 1;
    uint32_t ifd = rd(t + 4, 4, le);
    int e = exif_dir(t, tn, le, ifd);
    for (int i = 0; i < e; i++) {
        const uint8_t *x = t + ifd + 2 + i * 12;
        if (rd(x, 2, le) != 0x0112) continue;
        uint32_t v = rd(x + 8, 2, le);
        return v >= 1 && v <= 8 ? (int)v : 1;
    }
    return 1;
}

bool jpeg_exif_thumb(const uint8_t *d, size_t n, size_t *off, size_t *len)
{
    size_t tn;
    bool le;
    const uint8_t *t = exif_data(d, n, &tn, &le);
    if (!t) return false;
    uint32_t ifd = rd(t + 4, 4, le), at = 0, cnt = 0;
    int e = exif_dir(t, tn, le, ifd);
    if (e < 0) return false;
    ifd = rd(t + ifd + 2 + e * 12, 4, le);          // the second directory describes the preview
    e = exif_dir(t, tn, le, ifd);
    for (int i = 0; i < e; i++) {
        const uint8_t *x = t + ifd + 2 + i * 12;
        uint32_t tag = rd(x, 2, le);
        if (tag == 0x0201) at = rd(x + 8, 4, le);
        if (tag == 0x0202) cnt = rd(x + 8, 4, le);
    }
    if (!at || cnt < 100 || at > tn || cnt > tn - at) return false;
    *off = (size_t)(t - d) + at;
    *len = cnt;
    return true;
}

uint8_t *jpeg_strip(const uint8_t *d, size_t n, size_t *out_n)
{
    size_t pos = 2, seg, l, o = 2;
    int m;
    uint8_t *out = n >= 4 && d[0] == 0xFF && d[1] == 0xD8 ? malloc(n + 2) : NULL;
    if (!out) return NULL;
    out[0] = 0xFF; out[1] = 0xD8;
    while ((m = next_segment(d, n, &pos, &seg, &l)) != 0) {
        bool app = m >= 0xE1 && m <= 0xEF && m != 0xEE;     // APP0 (JFIF) and APP14 (colours) stay
        if (app || m == 0xFE || m < 0xC0 || (m >= 0xD0 && m <= 0xD8)) continue;
        out[o++] = 0xFF;
        out[o++] = (uint8_t)m;
        memcpy(out + o, d + seg - 2, l + 2);
        o += l + 2;
        if (m != 0xDA) continue;
        size_t e = pos;                                     // the picture data, up to the end marker
        while (e + 1 < n && !(d[e] == 0xFF && d[e + 1] == 0xD9)) e++;
        if (e + 1 >= n) e = n;
        memcpy(out + o, d + pos, e - pos);
        o += e - pos;
        out[o++] = 0xFF;
        out[o++] = 0xD9;
        *out_n = o;
        return out;
    }
    free(out);
    return NULL;
}
