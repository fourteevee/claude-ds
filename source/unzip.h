#ifndef UNZIP_H
#define UNZIP_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define UNZIP_MAX_ENTRIES 3000

typedef struct {
    char name[256];
    uint16_t flags, method;
    uint32_t crc, comp_size, size, local_offset;
} unzip_entry;

typedef struct {
    FILE *f; size_t size;
    unzip_entry *entries; int count;
    int skipped;                 // members whose name is too long to keep
} unzip_archive;

// Opens the archive (at most max_size bytes) and reads its directory. The file
// stays open until unzip_close().
int unzip_open(const char *path, size_t max_size, unzip_archive *z, char *err, size_t errn);
// Writes one member to dest, verifying its CRC-32 (dest is removed on failure).
int unzip_extract(unzip_archive *z, const unzip_entry *e, const char *dest, size_t max_size, char *err, size_t errn);
void unzip_close(unzip_archive *z);

// Raw DEFLATE in memory. Both return 0 on success, -1 if the data is damaged (inflate) or
// out_len is too small. in and out must not overlap. tick (may be NULL) is called about every
// 256 - 1024 bytes with the number of bytes handled since the last call; it may longjmp out.
int inflate_raw(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_len, size_t *produced, void (*tick)(size_t));
// work: DEFLATE_WORK bytes of scratch memory. The output is never larger than the input
// plus 5 bytes for each started 16 KB, and nothing else is allocated.
#define DEFLATE_WORK (96u * 1024)
int deflate_raw(const uint8_t *in, size_t n, uint8_t *out, size_t cap, size_t *produced, void *work, void (*tick)(size_t));
uint32_t unzip_crc32(const uint8_t *b, size_t n);
// Continues a CRC-32 (start with crc = 0), like zlib's crc32().
uint32_t unzip_crc32_more(uint32_t crc, const uint8_t *b, size_t n);

#endif
