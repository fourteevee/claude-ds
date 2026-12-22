#include <string.h>

#include "font.h"
#include "gfx.h"

void gfx_clip(fb_t *fb, int x0, int y0, int x1, int y1)
{
    fb->cx0 = x0 < 0 ? 0 : x0;
    fb->cy0 = y0 < 0 ? 0 : y0;
    fb->cx1 = x1 > SCREEN_W ? SCREEN_W : x1;
    fb->cy1 = y1 > SCREEN_H ? SCREEN_H : y1;
}

void gfx_noclip(fb_t *fb) { gfx_clip(fb, 0, 0, SCREEN_W, SCREEN_H); }

void gfx_fill(fb_t *fb, int x, int y, int w, int h, uint8_t c)
{
    int x0 = x < fb->cx0 ? fb->cx0 : x, y0 = y < fb->cy0 ? fb->cy0 : y;
    int x1 = x + w > fb->cx1 ? fb->cx1 : x + w, y1 = y + h > fb->cy1 ? fb->cy1 : y + h;
    if (x1 <= x0 || y1 <= y0) return;
    for (int yy = y0; yy < y1; yy++) memset(fb->px + yy * SCREEN_W + x0, c, (size_t)(x1 - x0));
}

static inline void pset(fb_t *fb, int x, int y, uint8_t c)
{
    if (x >= fb->cx0 && x < fb->cx1 && y >= fb->cy0 && y < fb->cy1) fb->px[y * SCREEN_W + x] = c;
}

void gfx_hline(fb_t *fb, int x, int y, int w, uint8_t c) { gfx_fill(fb, x, y, w, 1, c); }

void gfx_rect(fb_t *fb, int x, int y, int w, int h, uint8_t c)
{
    gfx_fill(fb, x, y, w, 1, c);
    gfx_fill(fb, x, y + h - 1, w, 1, c);
    gfx_fill(fb, x, y, 1, h, c);
    gfx_fill(fb, x + w - 1, y, 1, h, c);
}

void gfx_round(fb_t *fb, int x, int y, int w, int h, uint8_t fill, uint8_t border)
{
    // 2px corner radius
    gfx_fill(fb, x + 2, y, w - 4, h, fill);
    gfx_fill(fb, x + 1, y + 1, 1, h - 2, fill);
    gfx_fill(fb, x + w - 2, y + 1, 1, h - 2, fill);
    gfx_fill(fb, x, y + 2, 1, h - 4, fill);
    gfx_fill(fb, x + w - 1, y + 2, 1, h - 4, fill);
    if (border != fill) {
        gfx_fill(fb, x + 2, y, w - 4, 1, border);
        gfx_fill(fb, x + 2, y + h - 1, w - 4, 1, border);
        gfx_fill(fb, x, y + 2, 1, h - 4, border);
        gfx_fill(fb, x + w - 1, y + 2, 1, h - 4, border);
        pset(fb, x + 1, y + 1, border);
        pset(fb, x + w - 2, y + 1, border);
        pset(fb, x + 1, y + h - 2, border);
        pset(fb, x + w - 2, y + h - 2, border);
    }
}

void gfx_disc(fb_t *fb, int cx, int cy, int r, uint8_t c)
{
    for (int dy = -r; dy <= r; dy++)
        for (int dx = -r; dx <= r; dx++)
            if (dx * dx + dy * dy <= r * r + r) pset(fb, cx + dx, cy + dy, c);
}

int gfx_text(fb_t *fb, int x, int y, const char *s, int n, uint8_t c, bool bold)
{
    const uint8_t (*font)[FONT_HEIGHT] = bold ? font_bold : font_regular;
    for (int i = 0; s[i] && (n < 0 || i < n); i++) {
        unsigned ch = (unsigned char)s[i];
        if (ch < 32 || ch > 126) ch = '?';
        if (x >= fb->cx1) break;
        if (x + FONT_WIDTH > fb->cx0 && ch != ' ') {
            const uint8_t *g = font[ch - 32];
            for (int r = 0; r < FONT_HEIGHT; r++) {
                uint8_t bits = g[r];
                if (!bits) continue;
                for (int b = 0; b < FONT_WIDTH; b++)
                    if (bits & (0x80 >> b)) pset(fb, x + b, y + r, c);
            }
        }
        x += FONT_WIDTH;
    }
    return x;
}

int gfx_text_w(const char *s) { return (int)strlen(s) * FONT_WIDTH; }

void gfx_text_center(fb_t *fb, int x, int y, int w, const char *s, uint8_t c, bool bold)
{
    gfx_text(fb, x + (w - gfx_text_w(s)) / 2, y, s, -1, c, bold);
}

void gfx_blit_map(fb_t *fb, int x, int y, const uint8_t *img, int w, int h, const uint8_t *cmap)
{
    for (int yy = 0; yy < h; yy++)
        for (int xx = 0; xx < w; xx++) {
            uint8_t v = img[yy * w + xx];
            if (v) pset(fb, x + xx, y + yy, cmap[v]);
        }
}

void gfx_blit(fb_t *fb, int x, int y, const uint8_t *img, int w, int h)
{
    for (int yy = 0; yy < h; yy++)
        for (int xx = 0; xx < w; xx++) pset(fb, x + xx, y + yy, img[yy * w + xx]);
}
