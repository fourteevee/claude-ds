#ifndef TEXTUTIL_H
#define TEXTUTIL_H

#include <stddef.h>

// Converts UTF-8 text to printable ASCII for the DS console font (smart quotes,
// dashes, accents, bullets...). Strips markdown bold/heading markers.
// Returns a malloc'd string.
char *text_to_ascii(const char *utf8);

// Copies s as one line of printable ASCII: line breaks and control characters become
// single spaces, other characters are converted as above. "..." at the end marks a cut.
void text_one_line(const char *s, char *out, size_t n);

// Word-wraps text into lines of at most `width` chars. Calls emit(line, ctx)
// for each line (line is NUL-terminated, without newline).
void text_wrap(const char *text, int width, void (*emit)(const char *line, void *ctx), void *ctx);

// Length of a valid UTF-8 sequence starting at p (1-4), or 0 if the bytes there
// are not valid UTF-8 (n = bytes available).
int text_utf8_seq(const unsigned char *p, size_t n);

// Makes s valid UTF-8 in place: every byte that is not part of a valid sequence
// becomes '?'. The Messages API rejects request bodies that are not valid UTF-8.
void text_utf8_clean(char *s);

// n minus an incomplete multi-byte sequence at the very end of s[0..n) (for
// text cut at a byte count).
size_t text_utf8_complete_len(const char *s, size_t n);

#endif
