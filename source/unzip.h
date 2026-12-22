#ifndef UNZIP_H
#define UNZIP_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    char name[256];
    uint16_t flags, method;
    uint32_t crc, comp_size, size, local_offset;
} unzip_entry;

typedef struct {
    uint8_t *data; size_t size;
    unzip_entry *entries; int count;
} unzip_archive;

// Loads the archive (at most max_size bytes) and reads its directory.
int unzip_open(const char *path, size_t max_size, unzip_archive *z, char *err, size_t errn);
// Writes one member to dest, verifying its CRC-32.
int unzip_extract(unzip_archive *z, const unzip_entry *e, const char *dest, size_t max_size, char *err, size_t errn);
void unzip_close(unzip_archive *z);

// Raw DEFLATE decoder (exposed for tests). Returns 0 on success.
int inflate_raw(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_len, size_t *produced);
uint32_t unzip_crc32(const uint8_t *b, size_t n);

#endif
