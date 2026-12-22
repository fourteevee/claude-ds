#ifndef PNG_H
#define PNG_H

#include <stddef.h>
#include <stdint.h>

// Encodes an 8-bit palette image as PNG (fixed-Huffman deflate with run
// matching, which suits drawings well). Each source pixel becomes a
// scale x scale block. palette_rgb is 0xRRGGBB per index. Returns a malloc'd
// buffer (free it) and sets *out_len, or NULL on failure.
uint8_t *png_encode_indexed(const uint8_t *px, int w, int h, int scale,
                            const uint32_t *palette_rgb, int ncolors, size_t *out_len);

#endif
