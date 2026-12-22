// Shared 8-bit palette for both screens (and the PNG export of drawings).
#ifndef PALETTE_H
#define PALETTE_H

#include <stdint.h>

enum {
    C_BG = 0,        // transcript background
    C_HEADER,        // dark bars
    C_HEADER_TXT,
    C_HEADER_DIM,
    C_TEXT,
    C_DIM,
    C_BORDER,
    C_USER_BUB,
    C_USER_TAG,
    C_CLAUDE_BUB,
    C_CLAUDE_TAG,
    C_TOOL,
    C_ERR,
    C_ERR_BUB,
    C_INFO,
    C_WHITE,
    C_KB_BG,
    C_KEY,
    C_KEY_SPECIAL,
    C_KEY_DOWN,
    C_KEY_TXT,
    C_ACCENT,        // send button / active tab
    C_ACCENT_TXT,
    C_GUIDE,         // canvas guide lines (display only)
    C_DIALOG_SHADE,
    C_OK,
    C_DANGER,
    C_SCROLL,
    C_DOT_DIM,
    C_CARD,          // dialog cards and the text box (white in light, dark grey in dark)
    // Pen colours: canvas pixel value N (1..4) is shown with palette C_PEN0+N-1
    C_PEN0,
    C_PEN1,
    C_PEN2,
    C_PEN3,
    C_COUNT
};

// 0xRRGGBB
static const uint32_t palette_rgb[C_COUNT] = {
    [C_BG] = 0xEEF0F3,
    [C_HEADER] = 0x2B2D36,
    [C_HEADER_TXT] = 0xFFFFFF,
    [C_HEADER_DIM] = 0xA9ACB8,
    [C_TEXT] = 0x1E1F24,
    [C_DIM] = 0x7C7F8A,
    [C_BORDER] = 0xC9CCD4,
    [C_USER_BUB] = 0xD7E7FF,
    [C_USER_TAG] = 0x2C64C6,
    [C_CLAUDE_BUB] = 0xFFFFFF,
    [C_CLAUDE_TAG] = 0xC8613A,
    [C_TOOL] = 0x8A6A12,
    [C_ERR] = 0xB3261E,
    [C_ERR_BUB] = 0xFBE1DF,
    [C_INFO] = 0x5D6170,
    [C_WHITE] = 0xFFFFFF,
    [C_KB_BG] = 0xC3C7D1,
    [C_KEY] = 0xFDFDFE,
    [C_KEY_SPECIAL] = 0xE1E4EA,
    [C_KEY_DOWN] = 0xF6C9B3,
    [C_KEY_TXT] = 0x22232A,
    [C_ACCENT] = 0xD0693F,
    [C_ACCENT_TXT] = 0xFFFFFF,
    [C_GUIDE] = 0xDCE8F5,
    [C_DIALOG_SHADE] = 0x7A7D88,
    [C_OK] = 0x2E7D4F,
    [C_DANGER] = 0xB3261E,
    [C_SCROLL] = 0xA3A7B3,
    [C_DOT_DIM] = 0xE5C2B2,
    [C_CARD] = 0xFFFFFF,
    [C_PEN0] = 0x1E1F24,
    [C_PEN1] = 0xD0352B,
    [C_PEN2] = 0x2C64C6,
    [C_PEN3] = 0x2E8B4F,
};

// Dark theme. C_WHITE, C_GUIDE and the pens stay light: the drawing canvas and
// thumbnails are always white paper.
static const uint32_t palette_dark[C_COUNT] = {
    [C_BG] = 0x17181C,
    [C_HEADER] = 0x0D0E11,
    [C_HEADER_TXT] = 0xFFFFFF,
    [C_HEADER_DIM] = 0x9A9DA8,
    [C_TEXT] = 0xE7E8EC,
    [C_DIM] = 0x8C8F9A,
    [C_BORDER] = 0x3B3D46,
    [C_USER_BUB] = 0x223C66,
    [C_USER_TAG] = 0x93B8FF,
    [C_CLAUDE_BUB] = 0x26282F,
    [C_CLAUDE_TAG] = 0xE58E66,
    [C_TOOL] = 0xD4B04F,
    [C_ERR] = 0xFF8C82,
    [C_ERR_BUB] = 0x4A2326,
    [C_INFO] = 0xA0A3AE,
    [C_WHITE] = 0xFFFFFF,
    [C_KB_BG] = 0x1C1D22,
    [C_KEY] = 0x2E3038,
    [C_KEY_SPECIAL] = 0x24262D,
    [C_KEY_DOWN] = 0x6A4636,
    [C_KEY_TXT] = 0xE7E8EC,
    [C_ACCENT] = 0xD9774F,
    [C_ACCENT_TXT] = 0xFFFFFF,
    [C_GUIDE] = 0xDCE8F5,
    [C_DIALOG_SHADE] = 0x0D0E11,
    [C_OK] = 0x2E8656,
    [C_DANGER] = 0xC0392B,
    [C_SCROLL] = 0x5B5E69,
    [C_DOT_DIM] = 0x5A4038,
    [C_CARD] = 0x26282F,
    [C_PEN0] = 0x1E1F24,
    [C_PEN1] = 0xD0352B,
    [C_PEN2] = 0x2C64C6,
    [C_PEN3] = 0x2E8B4F,
};

// Photo thumbnails use a 6x6x6 colour cube in palette entries 40..255.
#define PHOTO_PAL_BASE 40
static inline uint8_t photo_pal_index(int r, int g, int b)   // 0..255 each, already dithered
{
    int ri = (r * 5 + 127) / 255, gi = (g * 5 + 127) / 255, bi = (b * 5 + 127) / 255;
    return (uint8_t)(PHOTO_PAL_BASE + ri * 36 + gi * 6 + bi);
}
static inline uint32_t photo_pal_rgb(int i)   // i = 0..215
{
    int r = i / 36, g = (i / 6) % 6, b = i % 6;
    return (uint32_t)(r * 51) << 16 | (uint32_t)(g * 51) << 8 | (uint32_t)(b * 51);
}

#endif
