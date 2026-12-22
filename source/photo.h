// Camera photo processing (portable, tested on the PC): YUV422 -> RGB,
// downscaling, JPEG encoding and the palette thumbnail for the transcript.
#ifndef PHOTO_PROC_H
#define PHOTO_PROC_H

#include <stddef.h>
#include <stdint.h>

void photo_yuv422_to_rgb(const uint16_t *yuv, uint8_t *rgb, int w, int h);
// Halves an RGB image (box filter): w x h -> w/2 x h/2.
void photo_half(const uint8_t *src, int w, int h, uint8_t *dst);
// JPEG-encodes RGB pixels (quality 1-100). Returns a malloc'd buffer or NULL.
uint8_t *photo_jpeg(const uint8_t *rgb, int w, int h, int quality, size_t *len);
// Ordered-dithered thumbnail (out_w x out_h palette indices, see palette.h).
void photo_thumb(const uint8_t *rgb, int w, int h, uint8_t *out, int out_w, int out_h);

#endif
