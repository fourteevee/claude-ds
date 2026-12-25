// Photos on the SD card: finding them, previews for the picker, and getting one ready
// to send (portable, tested on the PC).
#ifndef GALLERY_H
#define GALLERY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define GALLERY_MAX 400

// Looks for JPEG files in the usual folders (DCIM, photo, ...), newest first. Returns their number.
// tick is called for each folder entry and picture row.
int gallery_scan(void (*tick)(void));
void gallery_free(void);
const char *gallery_path(int i);        // relative to the SD card root, or NULL
const char *gallery_name(int i);        // the file name

// Preview as palette indices (see palette.h), cut to the shape w x h. False if it cannot be read.
bool gallery_thumb(int i, uint8_t *out, int w, int h);

// Reads picture i and prepares it for Claude: *jpg is a malloc'd JPEG without EXIF data. Normal DSi
// photos stay as they are; large pictures are made smaller. thumb is as for gallery_thumb.
bool gallery_load(int i, uint8_t **jpg, size_t *len, uint8_t *thumb, int tw, int th, char *err, size_t errn);

#endif
