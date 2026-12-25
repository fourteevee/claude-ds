// Background music: one looping ADPCM track played by the sound hardware (DSi only).
#ifndef MUSIC_H
#define MUSIC_H

#include <stdbool.h>

// Loads and starts a track (sd:/_nds/claude/music/<name>.cda), "off" or "" for none.
// volume: 1 low, 2 medium, 3 high. Uses the SD card: not while the worker runs.
// Returns false if the file is missing or damaged (the music is off then).
bool music_set(const char *name, int volume);
// Fades out (and pauses) or back in. music_silent(): the fade out has finished.
void music_hold(bool quiet);
bool music_silent(void);
// Call once per frame.
void music_tick(void);

#endif
