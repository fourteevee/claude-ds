// Tiny 8-bit software renderer used for both screens (portable: also runs on
// the PC for the UI preview tool).
#ifndef GFX_H
#define GFX_H

#include <stdbool.h>
#include <stdint.h>

#define SCREEN_W 256
#define SCREEN_H 192

typedef struct {
    uint8_t *px;     // SCREEN_W * SCREEN_H palette indices
    int cx0, cy0, cx1, cy1;   // clip rectangle (x1/y1 exclusive)
} fb_t;

void gfx_clip(fb_t *fb, int x0, int y0, int x1, int y1);
void gfx_noclip(fb_t *fb);
void gfx_fill(fb_t *fb, int x, int y, int w, int h, uint8_t c);
void gfx_rect(fb_t *fb, int x, int y, int w, int h, uint8_t c);        // 1px outline
void gfx_round(fb_t *fb, int x, int y, int w, int h, uint8_t fill, uint8_t border);  // rounded box
void gfx_hline(fb_t *fb, int x, int y, int w, uint8_t c);
void gfx_disc(fb_t *fb, int cx, int cy, int r, uint8_t c);
// Draws ASCII text; returns the x after the last char. n < 0 = whole string.
int  gfx_text(fb_t *fb, int x, int y, const char *s, int n, uint8_t c, bool bold);
int  gfx_text_w(const char *s);   // pixel width (monospace)
void gfx_text_center(fb_t *fb, int x, int y, int w, const char *s, uint8_t c, bool bold);
// Blit an 8-bit image with a colour map: value 0 is skipped, v -> cmap[v].
void gfx_blit_map(fb_t *fb, int x, int y, const uint8_t *img, int w, int h, const uint8_t *cmap);
// Blit palette indices as they are (no transparency).
void gfx_blit(fb_t *fb, int x, int y, const uint8_t *img, int w, int h);

#endif
