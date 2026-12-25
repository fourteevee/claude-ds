// Swipe typing: finds the words whose letters lie along a stylus stroke over the keyboard.
// Integer arithmetic only (the DSi has no FPU). Portable, tested on a PC.
#ifndef SWIPE_H
#define SWIPE_H

#include <stdint.h>

#define SWIPE_POINTS 256
#define SWIPE_BEST   4
#define SWIPE_WORD   20

typedef struct { int16_t x, y; } swipe_pt;

// Centre of each letter key a..z, in screen pixels. Call before swipe_match.
void swipe_keys(const swipe_pt centres[26]);

// Fills best[] with up to SWIPE_BEST words, most likely first; returns how many.
int swipe_match(const swipe_pt *stroke, int n, char best[SWIPE_BEST][SWIPE_WORD]);

#endif
