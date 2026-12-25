// Small baseline JPEG decoder for photos picked from the SD card (portable, tested on the PC).
// Integer only. Progressive, arithmetic-coded and CMYK files are refused.
#ifndef JPEG_H
#define JPEG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Size of the picture. False if this is not a JPEG that jpeg_decode() can read (err says why).
bool jpeg_size(const uint8_t *d, size_t n, int *w, int *h, const char **err);

// Decodes to RGB at 1 / (1 << shift) of the size (shift 0..3; 3 is much faster). Returns
// malloc'd pixels, or NULL and a reason. A damaged or cut-off file gives what could be read.
// tick (optional) is called now and then.
uint8_t *jpeg_decode(const uint8_t *d, size_t n, int shift, int *w, int *h, void (*tick)(void), const char **err);

// How the camera was held (EXIF): 1 = upright, up to 8, see photo_upright(). 1 if the file does not say.
int jpeg_orientation(const uint8_t *d, size_t n);

// The small preview that cameras put into the EXIF data: true and its place in d.
bool jpeg_exif_thumb(const uint8_t *d, size_t n, size_t *off, size_t *len);

// A copy without EXIF data (place, time, camera) and comments; the picture stays as it is.
uint8_t *jpeg_strip(const uint8_t *d, size_t n, size_t *out_n);

#endif
