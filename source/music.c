#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nds.h>

#include "config.h"
#include "music.h"
#include "platform.h"

#define MAX_TRACK (2 * 1024 * 1024)
#define FULL 256                    // fade position: 0 silent .. FULL

static uint8_t *s_data;
static uint32_t s_len, s_rate;
static int s_ch = -1, s_vol, s_fade, s_sent = -1;
static bool s_hold, s_paused;
static char s_name[32];

static const int VOLUME[4] = { 0, 14, 30, 60 };     // of 127: this is background music

static void unload(void)
{
    if (s_ch >= 0) soundKill(s_ch);
    s_ch = -1;
    s_paused = false;
    cothread_yield_irq(IRQ_VBLANK); // the ARM7 has stopped reading it by then
    free(s_data);
    s_data = NULL;
    s_name[0] = '\0';
}

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static bool load(const char *name)
{
    char path[128];
    snprintf(path, sizeof(path), "%s%smusic/%s.cda", plat_sd_root(), CLAUDE_DIR_REL, name);
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    uint8_t h[12];
    bool ok = fread(h, 1, 12, f) == 12 && !memcmp(h, "CDA1", 4);
    if (ok) {
        s_rate = le32(h + 4);
        s_len = le32(h + 8);
        ok = s_rate >= 4000 && s_rate <= 48000 && s_len >= 64 && s_len <= MAX_TRACK && s_len % 4 == 0;
    }
    if (ok) {
        s_data = memalign(32, (s_len + 31) & ~31u);     // whole cache lines
        ok = s_data && fread(s_data, 1, s_len, f) == s_len && s_data[2] <= 88 && s_data[3] == 0;
        if (ok) DC_FlushRange(s_data, s_len);
        else { free(s_data); s_data = NULL; }
    }
    fclose(f);
    return ok;
}

bool music_set(const char *name, int volume)
{
    s_vol = volume < 1 ? 1 : volume > 3 ? 3 : volume;
    if (!name[0] || !strcmp(name, "off")) { if (s_data) unload(); return true; }
    if (s_data && !strcmp(name, s_name)) return true;
    if (s_data) unload();
    if (!load(name)) return false;
    snprintf(s_name, sizeof(s_name), "%s", name);
    soundEnable();
    s_fade = 0;
    s_sent = 0;
    // The loop starts after the 4-byte ADPCM header; the length counts from there.
    s_ch = soundPlaySample(s_data, SoundFormat_ADPCM, s_len - 4, (u16)s_rate, 0, 64, true, 1);
    return s_ch >= 0;
}

void music_hold(bool quiet) { s_hold = quiet; }
bool music_silent(void) { return s_ch < 0 || s_paused; }

void music_tick(void)
{
    if (s_ch < 0) return;
    if (s_hold) {
        if (s_paused) return;
        if (s_fade == 0) { soundPause(s_ch); s_paused = true; return; }     // one frame after volume 0
        s_fade = s_fade > 11 ? s_fade - 11 : 0;                             // about 0.4 s
    } else {
        if (s_paused) { soundResume(s_ch); s_paused = false; }
        if (s_fade < FULL) s_fade = s_fade + 3 < FULL ? s_fade + 3 : FULL;  // about 1.4 s
    }
    int v = VOLUME[s_vol] * s_fade / FULL;
    if (v != s_sent) { soundSetVolume(s_ch, (u8)v); s_sent = v; }
}
