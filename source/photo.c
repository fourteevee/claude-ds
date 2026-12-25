#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "palette.h"
#include "photo.h"

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#define STBIW_ASSERT(x) ((void)0)
#include "stb_image_write.h"     // public domain / MIT (Sean Barrett); only the JPEG writer is used
#pragma GCC diagnostic pop

static inline int clamp8(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

// Same fixed-point conversion as the BlocksDS camera example (CC0).
void photo_yuv422_to_rgb(const uint16_t *yuv, uint8_t *rgb, int w, int h)
{
    for (int py = 0; py < h; py++)
        for (int px = 0; px < w; px += 2) {
            const uint8_t *v = (const uint8_t *)(yuv + py * w + px);
            int Y1 = v[0], Cb = v[1] - 0x80, Y2 = v[2], Cr = v[3] - 0x80;
            int dr = Cr + (Cr >> 2) + (Cr >> 3) + (Cr >> 5);
            int dg = -((Cb >> 2) + (Cb >> 4) + (Cb >> 5)) - ((Cr >> 1) + (Cr >> 3) + (Cr >> 4) + (Cr >> 5));
            int db = Cb + (Cb >> 1) + (Cb >> 2) + (Cb >> 6);
            uint8_t *d = rgb + (py * w + px) * 3;
            d[0] = (uint8_t)clamp8(Y1 + dr); d[1] = (uint8_t)clamp8(Y1 + dg); d[2] = (uint8_t)clamp8(Y1 + db);
            d[3] = (uint8_t)clamp8(Y2 + dr); d[4] = (uint8_t)clamp8(Y2 + dg); d[5] = (uint8_t)clamp8(Y2 + db);
        }
}

void photo_half(const uint8_t *src, int w, int h, uint8_t *dst)
{
    int ow = w / 2, oh = h / 2;
    for (int y = 0; y < oh; y++)
        for (int x = 0; x < ow; x++)
            for (int c = 0; c < 3; c++) {
                const uint8_t *p = src + ((y * 2) * w + x * 2) * 3 + c;
                dst[(y * ow + x) * 3 + c] = (uint8_t)((p[0] + p[3] + p[w * 3] + p[w * 3 + 3] + 2) / 4);
            }
}

uint8_t *photo_upright(uint8_t *rgb, int *w, int *h, int orientation)
{
    if (orientation < 2 || orientation > 8) return rgb;
    int sw = *w, sh = *h;
    bool turn = orientation >= 5;                                       // rows become columns
    bool mx = orientation == 2 || orientation == 3 || orientation >= 7; // from the right side of the source
    bool my = orientation == 3 || orientation == 4 || orientation == 6 || orientation == 7;    // from its lower side
    int ow = turn ? sh : sw, oh = turn ? sw : sh;
    uint8_t *out = malloc((size_t)ow * (size_t)oh * 3), *o = out;
    for (int y = 0; out && y < oh; y++)
        for (int x = 0; x < ow; x++, o += 3) {
            int sx = turn ? y : x, sy = turn ? x : y;
            const uint8_t *p = rgb + ((size_t)(my ? sh - 1 - sy : sy) * (size_t)sw + (size_t)(mx ? sw - 1 - sx : sx)) * 3;
            o[0] = p[0]; o[1] = p[1]; o[2] = p[2];
        }
    free(rgb);
    *w = ow;
    *h = oh;
    return out;
}

typedef struct { uint8_t *buf; size_t len, cap; int oom; } membuf;
static void mem_write(void *ctx, void *data, int size)
{
    membuf *m = ctx;
    if (m->oom || size <= 0) return;
    if (m->len + (size_t)size > m->cap) {
        size_t nc = m->cap ? m->cap * 2 : 16384;
        while (nc < m->len + (size_t)size) nc *= 2;
        uint8_t *nb = realloc(m->buf, nc);
        if (!nb) { m->oom = 1; return; }
        m->buf = nb; m->cap = nc;
    }
    memcpy(m->buf + m->len, data, (size_t)size);
    m->len += (size_t)size;
}

uint8_t *photo_jpeg(const uint8_t *rgb, int w, int h, int quality, size_t *len)
{
    membuf m = {0};
    if (!stbi_write_jpg_to_func(mem_write, &m, w, h, 3, rgb, quality) || m.oom) { free(m.buf); return NULL; }
    *len = m.len;
    return m.buf;
}

// Averages cw x ch pixels at rgb (rows of w pixels) down to the thumbnail.
static void thumb(const uint8_t *rgb, int w, int cw, int ch, uint8_t *out, int out_w, int out_h)
{
    static const int bayer[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };
    for (int y = 0; y < out_h; y++)
        for (int x = 0; x < out_w; x++) {
            // average the source block
            int x0 = x * cw / out_w, x1 = (x + 1) * cw / out_w, y0 = y * ch / out_h, y1 = (y + 1) * ch / out_h;
            if (x1 <= x0) x1 = x0 + 1;
            if (y1 <= y0) y1 = y0 + 1;
            int sum[3] = {0}, n = 0;
            for (int yy = y0; yy < y1; yy++)
                for (int xx = x0; xx < x1; xx++) {
                    const uint8_t *p = rgb + (yy * w + xx) * 3;
                    sum[0] += p[0]; sum[1] += p[1]; sum[2] += p[2]; n++;
                }
            int d = (bayer[y & 3][x & 3] - 8) * 51 / 16;   // +-1/2 step of the 6-level cube
            out[y * out_w + x] = photo_pal_index(clamp8(sum[0] / n + d), clamp8(sum[1] / n + d), clamp8(sum[2] / n + d));
        }
}

void photo_thumb(const uint8_t *rgb, int w, int h, uint8_t *out, int out_w, int out_h) { thumb(rgb, w, w, h, out, out_w, out_h); }

void photo_thumb_cut(const uint8_t *rgb, int w, int h, uint8_t *out, int out_w, int out_h)
{
    int cw = w, ch = h;
    if ((long)w * out_h > (long)h * out_w) cw = h * out_w / out_h;
    else ch = w * out_h / out_w;
    if (cw < 1) cw = 1;
    if (ch < 1) ch = 1;
    thumb(rgb + ((size_t)((h - ch) / 2) * (size_t)w + (size_t)((w - cw) / 2)) * 3, w, cw, ch, out, out_w, out_h);
}
