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

void photo_thumb(const uint8_t *rgb, int w, int h, uint8_t *out, int out_w, int out_h)
{
    static const int bayer[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };
    for (int y = 0; y < out_h; y++)
        for (int x = 0; x < out_w; x++) {
            // average the source block
            int x0 = x * w / out_w, x1 = (x + 1) * w / out_w, y0 = y * h / out_h, y1 = (y + 1) * h / out_h;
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
