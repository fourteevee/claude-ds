// Voice to text: cleans up a microphone recording and sends it to a speech service
// that speaks the OpenAI transcription format (Groq, OpenAI, a whisper.cpp server at home).
// The Claude API itself takes no audio. Portable, tested on a PC.
#ifndef VOICE_H
#define VOICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VOICE_RATE     16000
#define VOICE_MAX_SECS 30

// True if a speech service is set up in config.ini; otherwise why (may be NULL) says what is missing.
bool voice_configured(const char **why);

// Meter reading 0..20 for a block of samples (logarithmic, the DC offset removed).
int voice_level(const int16_t *pcm, size_t n);

// Removes the offset and rumble and raises the volume, in place. Returns the loudest
// 64 ms before the gain (RMS, 0..32767), to tell speech from silence.
int voice_clean(int16_t *pcm, size_t n);
#define VOICE_SILENCE 24

// Sends the recording. Returns true with *text malloc'd ("" = nothing understood).
bool voice_transcribe(const int16_t *pcm, size_t n, int rate, char **text, char *err, size_t errn);

#endif
