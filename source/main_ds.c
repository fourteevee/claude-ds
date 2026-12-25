// Claude DS - DSi front end (BlocksDS / libnds / dswifi).
// Both screens are 8-bit bitmaps rendered by ui.c into RAM and copied to a
// hidden VRAM page, which is then shown at the next vblank (page flipping), so
// the display never shows a half-drawn frame. In camera mode the bottom screen
// becomes a 16-bit bitmap that the camera writes into directly.
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include <dswifi9.h>
#include <fat.h>
#include <nds.h>

#include "applog.h"
#include "claude.h"
#include "config.h"
#include "gallery.h"
#include "music.h"
#include "net.h"
#include "palette.h"
#include "photo.h"
#include "platform.h"
#include "png.h"
#include "ui.h"
#include "voice.h"
#include "wifi_fix.h"

_Static_assert(C_COUNT <= PHOTO_PAL_BASE, "UI colours overlap the photo palette");

#define CAM_NDMA 1
#define SEND_W 320        // sent to Claude (JPEG)
#define SEND_H 240

// ---------------------------------------------------------------- state
static comutex_t s_mutex;
static volatile bool s_cancel;
static volatile bool s_worker_running, s_worker_done, s_worker_ok;
static volatile unsigned long s_vblanks;

// What the worker sends (owned by the worker while it runs).
static char *s_send_text;
static uint8_t *s_send_png, *s_send_jpeg;
static size_t s_send_png_len, s_send_jpeg_len;
// A copy of the last message, for "Try again".
static char *s_last_text;
static uint8_t *s_last_png, *s_last_jpeg;
static size_t s_last_png_len, s_last_jpeg_len;
// Photo taken with the camera, attached to the next message.
static uint8_t *s_photo_jpeg;
static size_t s_photo_jpeg_len;

static uint8_t s_top_px[SCREEN_W * SCREEN_H] __attribute__((aligned(32)));
static uint8_t s_bot_px[SCREEN_W * SCREEN_H] __attribute__((aligned(32)));
static fb_t s_top = { s_top_px, 0, 0, SCREEN_W, SCREEN_H };
static fb_t s_bot = { s_bot_px, 0, 0, SCREEN_W, SCREEN_H };

typedef struct {
    int bg;
    uint8_t *vram;        // start of the 128 KB bank
    int shown;            // page currently displayed (0/1)
    bool flip_pending;
} screen_t;
static screen_t s_scr_top, s_scr_bot;

// ---------------------------------------------------------------- freeze watch
// A hang shows no crash screen by itself. So the vblank interrupt watches the main loop,
// and the main loop watches the worker: when one of them stands still for too long, a
// report says where each thread is (addresses for addr2line) and what it was doing.
#define MAIN_STALL (25 * 60)            // vblanks; the slowest thing the main loop does itself takes a few seconds
#define WORKER_STALL (150 * 60)         // longer than any network or program time limit
#define STEPS 3
static volatile unsigned long s_main_beat, s_worker_beat;
static const char *volatile s_steps[STEPS];     // newest first
static cothread_t s_main_thread = -1, s_worker_thread = -1;
static bool s_worker_reported;

static void step(const char *what)
{
    for (int i = STEPS - 1; i > 0; i--) s_steps[i] = s_steps[i - 1];
    s_steps[0] = what;
}
void plat_step(const char *what)
{
    step(what);
    s_worker_beat = s_vblanks;
    applog_line("step", what);
}

extern uint8_t __text_start[], __text_end[], __sp_usr[];       // linker script

// Is v an address that a call returns to? Reads the instruction before it.
static bool is_return(uint32_t v)
{
    uint32_t a = v & ~1u;
    if (a < (uint32_t)__text_start + 4 || a >= (uint32_t)__text_end) return false;
    if (v & 1) {
        uint16_t h1 = *(u16 *)(a - 4), h2 = *(u16 *)(a - 2);
        return ((h1 & 0xF800) == 0xF000 && (h2 & 0xE800) == 0xE800) || (h2 & 0xFF87) == 0x4780;
    }
    if (a & 3) return false;
    uint32_t w = *(u32 *)(a - 4);
    return (w & 0x0F000000) == 0x0B000000 || (w & 0xFE000000) == 0xFA000000 || (w & 0x0FFFFFF0) == 0x012FFF30;
}

static char *put_str(char *o, const char *s) { while (*s) *o++ = *s++; *o = '\0'; return o; }
static char *put_hex(char *o, uint32_t v)
{
    int sh = 28;
    while (sh > 0 && !(v >> sh)) sh -= 4;
    for (; sh >= 0; sh -= 4) *o++ = "0123456789abcdef"[v >> sh & 15];
    *o = '\0';
    return o;
}

// "M pc lr w<signal>: return addresses found on its stack". No printf: this also runs in an interrupt.
#define THREAD_REPORT 180
static uint32_t __attribute__((naked, noinline, target("arm"))) thread_sp(void)      // while in an interrupt
{
    asm volatile("mrs r1, cpsr\n msr cpsr_c, #0xDF\n mov r0, sp\n msr cpsr_c, r1\n bx lr\n");
}
static void thread_report(char *o, char name, cothread_t id, uint32_t lo, uint32_t hi)
{
    const cothread_info_t *t = (const cothread_info_t *)id;
    uint32_t sp = t->cpu.sp;
    *o++ = name;
    if (cothread_get_current() == id) {         // running right now: nothing of it was saved
        o = put_str(o, " running");
        sp = thread_sp();
    } else {
        o = put_str(o, " "); o = put_hex(o, t->cpu.pc);
        o = put_str(o, " "); o = put_hex(o, t->cpu.lr);
        o = put_str(o, " w"); o = put_hex(o, t->wait_signal_id);
    }
    o = put_str(o, ":");
    if (sp < lo || sp > hi || (sp & 3)) { o = put_str(o, " sp="); put_hex(o, sp); return; }
    int n = 0;
    for (uint32_t p = sp; p < hi && n < 12; p += 4) {
        uint32_t v = *(u32 *)p;
        if (is_return(v)) { o = put_str(o, " "); o = put_hex(o, v); n++; }
    }
}
static void worker_report(char *o)
{
    const cothread_info_t *t = (const cothread_info_t *)s_worker_thread;
    uint32_t a = (uint32_t)t->stack_base, b = (uint32_t)t->stack_top;
    thread_report(o, 'W', s_worker_thread, a < b ? a : b, a < b ? b : a);
}

static void __attribute__((noreturn)) freeze_screen(void)
{
    static char m[THREAD_REPORT], w[THREAD_REPORT];
    REG_IME = 0;
    thread_report(m, 'M', s_main_thread, (uint32_t)__dtcm_start, (uint32_t)__sp_usr);
    if (s_worker_running && !s_worker_done && s_worker_thread != -1) worker_report(w);
    gfx_noclip(&s_top);
    gfx_fill(&s_top, 0, 0, SCREEN_W, SCREEN_H, C_HEADER);
    gfx_text(&s_top, 4, 4, APP_NAME " " APP_VERSION " stopped responding.", -1, C_HEADER_TXT, true);
    gfx_text(&s_top, 4, 18, "Please take a photo of this screen. Then", -1, C_HEADER_TXT, false);
    gfx_text(&s_top, 4, 29, "hold the power button to switch off.", -1, C_HEADER_TXT, false);
    int y = 46;
    for (int i = 0; i < STEPS; i++, y += 11) if (s_steps[i]) gfx_text(&s_top, 4, y, s_steps[i], -1, C_HEADER_DIM, false);
    const char *txt[2] = { m, w };
    for (int k = 0; k < 2; k++, y += 4)
        for (const char *p = txt[k]; *p; y += 11) {     // 41 characters per line, broken at spaces
            int n = (int)strlen(p);
            if (n > 41) for (n = 41; n > 1 && p[n] != ' '; n--) { }
            gfx_text(&s_top, 4, y, p, n, C_HEADER_TXT, false);
            p += n;
            while (*p == ' ') p++;
        }
    DC_FlushRange(s_top_px, sizeof(s_top_px));
    for (int p = 0; p < 2; p++) {
        const u16 *src = (const u16 *)s_top_px;
        u16 *dst = (u16 *)(s_scr_top.vram + p * 0x10000);
        for (size_t i = 0; i < sizeof(s_top_px) / 2; i++) dst[i] = src[i];
    }
    for (;;) { }
}

static void vblank_handler(void)       // an interrupt handler, on the small interrupt stack
{
    s_vblanks++;
    if (s_main_beat && s_vblanks - s_main_beat > MAIN_STALL) freeze_screen();
}

// Called by the main loop: the rest of the app still runs, so this one only goes into the chat.
static void watch_worker(void)
{
    if (!s_worker_running || s_worker_done || s_worker_reported || s_worker_thread == -1) return;
    if (s_vblanks - s_worker_beat < WORKER_STALL) return;
    static char m[THREAD_REPORT + 200], w[THREAD_REPORT];
    s_worker_reported = true;
    worker_report(w);
    snprintf(m, sizeof(m), "This task seems to be stuck. Please take a photo of this message, then restart.\n%s / %s\n%s",
             s_steps[0] ? s_steps[0] : "-", s_steps[1] ? s_steps[1] : "-", w);
    ui_add_message('e', m, NULL, 0, 0);
}

// ---------------------------------------------------------------- platform API
const char *plat_sd_root(void) { return "sd:/"; }
unsigned long plat_millis(void) { return (unsigned long)((unsigned long long)s_vblanks * 1000ULL / 60ULL); }
void plat_yield(void) { s_worker_beat = s_vblanks; cothread_yield(); }
bool plat_cancelled(void) { s_worker_beat = s_vblanks; return s_cancel; }
void plat_lock(void) { comutex_acquire(&s_mutex); }
void plat_unlock(void) { comutex_release(&s_mutex); }
// Kept up to date by the main loop, which also does the reconnecting.
static volatile bool s_online, s_wifi_restart;
bool plat_wait_online(unsigned long ms)
{
    unsigned long t0 = plat_millis();
    while (!s_online || s_wifi_restart) {
        if (plat_millis() - t0 >= ms || plat_cancelled()) return false;
        cothread_yield_irq(IRQ_VBLANK);
    }
    return true;
}
void plat_wifi_restart(void) { s_wifi_restart = true; }

void plat_status(const char *msg) { s_worker_beat = s_vblanks; ui_set_status(msg); }

int plat_battery_percent(bool *charging)
{
    u32 v = getBatteryLevel();
    *charging = (v & BATTERY_CHARGER_CONNECTED) != 0;
    unsigned lvl = v & BATTERY_LEVEL_MASK;   // DSi reports 0,1,3,7,11,15
    if (lvl >= 15) return 100;
    if (lvl >= 11) return 75;
    if (lvl >= 7) return 50;
    if (lvl >= 3) return 25;
    if (lvl >= 1) return 10;
    return 3;
}

void plat_wifi_info(char *buf, size_t n)
{
    if (!s_online) { snprintf(buf, n, "not connected"); return; }
    struct in_addr gw, sn, d1, d2;
    struct in_addr ip = Wifi_GetIPInfo(&gw, &sn, &d1, &d2);
    unsigned char rssi = 0;
    Wifi_GetData(WIFIGETDATA_RSSI, 1, &rssi);
    snprintf(buf, n, "connected, IP %s, signal %u, DSi mode (WPA2 capable)", inet_ntoa(ip), rssi);
}

void plat_transcript(char role, const char *text)
{
    const char *tag = role == 'u' ? "You" : role == 'c' ? "Claude" : role == 't' ? "tool"
                    : role == 'e' ? "error" : role == 'd' ? "debug" : "info";
    // The log must not quietly keep a copy of a session that the user did not save:
    // what was said and what the tools returned goes in only for saved ones.
    bool content = role == 'u' || role == 'c' || role == 't' || (role == 'd' && !strncmp(text, "tool result", 11));
    if (!content || claude_chat_saved()) applog_line(tag, text);
    if (role != 'd') ui_add_message(role, text, NULL, 0, 0);
}

void plat_show(char role, const char *text) { ui_add_message(role, text, NULL, 0, 0); }
void plat_stream_begin(void) { ui_stream_begin(); }
void plat_stream_text(const char *delta) { ui_stream_append(delta); }
void plat_stream_end(const char *full_text) { ui_stream_end(); if (claude_chat_saved()) applog_line("Claude", full_text); }
void plat_quick_replies(char opts[][24], int n) { ui_set_quick_replies(opts, n, false); }

static bool confirm(const char *question, bool risky)
{
    applog_line(risky ? "approval asked (unchecked source)" : "approval asked",
                claude_chat_saved() ? question : "(details left out: session not saved)");
    ui_set_status("Waiting for your approval");
    if (risky) ui_confirm_risky_begin(question);
    else ui_confirm_begin(question);
    while (ui_confirm_result() < 0) plat_yield();
    bool ok = ui_confirm_result() == 1;
    applog_line("approval", ok ? "allowed" : "denied");
    ui_set_status("Thinking");
    return ok;
}

bool plat_confirm(const char *question) { return confirm(question, false); }
bool plat_confirm_risky(const char *question) { return confirm(question, true); }

// ---------------------------------------------------------------- video
static void apply_palette(void)
{
    const uint32_t *pal = g_cfg.dark_theme ? palette_dark : palette_rgb;
    for (int i = 0; i < 256; i++) {
        uint32_t c = i < C_COUNT ? pal[i] : i >= PHOTO_PAL_BASE ? photo_pal_rgb(i - PHOTO_PAL_BASE) : 0;
        u16 v = RGB15((c >> 19) & 31, (c >> 11) & 31, (c >> 3) & 31);
        BG_PALETTE[i] = v;
        BG_PALETTE_SUB[i] = v;
    }
}

static void video_init(void)
{
    videoSetMode(MODE_5_2D);
    videoSetModeSub(MODE_5_2D);
    vramSetBankA(VRAM_A_MAIN_BG);
    vramSetBankC(VRAM_C_SUB_BG);
    s_scr_top.bg = bgInit(3, BgType_Bmp8, BgSize_B8_256x256, 0, 0);
    s_scr_bot.bg = bgInitSub(3, BgType_Bmp8, BgSize_B8_256x256, 0, 0);
    s_scr_top.vram = (uint8_t *)BG_GFX;
    s_scr_bot.vram = (uint8_t *)BG_GFX_SUB;
    apply_palette();
    // start with both pages cleared to the background colour
    memset(s_top_px, C_BG, sizeof(s_top_px));
    memset(s_bot_px, C_KB_BG, sizeof(s_bot_px));
    DC_FlushRange(s_top_px, sizeof(s_top_px));
    DC_FlushRange(s_bot_px, sizeof(s_bot_px));
    for (int p = 0; p < 2; p++) {
        dmaCopy(s_top_px, s_scr_top.vram + p * 0x10000, sizeof(s_top_px));
        dmaCopy(s_bot_px, s_scr_bot.vram + p * 0x10000, sizeof(s_bot_px));
    }
}

// Copy a freshly rendered frame into the hidden page; it is shown at the next vblank.
static void present(screen_t *s, const uint8_t *px)
{
    if (s->flip_pending) return;   // previous frame not shown yet (shouldn't happen)
    int back = s->shown ^ 1;
    DC_FlushRange(px, SCREEN_W * SCREEN_H);
    dmaCopy(px, s->vram + back * 0x10000, SCREEN_W * SCREEN_H);
    s->flip_pending = true;
}

static void flip_if_pending(screen_t *s)
{
    if (!s->flip_pending) return;
    s->shown ^= 1;
    bgSetMapBase(s->bg, s->shown ? 4 : 0);   // 16 KB units: page 1 starts at 64 KB
    s->flip_pending = false;
}

// ---------------------------------------------------------------- worker
static int worker(void *arg)
{
    (void)arg;
    claude_image imgs[2];
    int n = 0;
    if (s_send_jpeg) imgs[n++] = (claude_image){ s_send_jpeg, s_send_jpeg_len, "image/jpeg" };
    if (s_send_png) imgs[n++] = (claude_image){ s_send_png, s_send_png_len, "image/png" };
    s_worker_ok = claude_send(s_send_text, imgs, n);
    step("reply finished");
    free(s_send_text);
    free(s_send_png);
    free(s_send_jpeg);
    s_send_text = NULL;
    s_send_png = s_send_jpeg = NULL;
    s_worker_done = true;
    return 0;
}

static uint8_t *dup_bytes(const uint8_t *p, size_t n)
{
    if (!p) return NULL;
    uint8_t *d = malloc(n);
    if (d) memcpy(d, p, n);
    return d;
}

static void start_worker(void)
{
    s_cancel = false;
    s_worker_done = false;
    s_worker_running = true;
    s_worker_reported = false;
    s_worker_beat = s_vblanks;
    disableSleep();              // closing the lid must not cut a reply off; we sleep afterwards
    ui_set_busy(true);
    s_worker_thread = cothread_create(worker, NULL, 64 * 1024, COTHREAD_DETACHED);
    if (s_worker_thread == -1) {
        // Out of memory for the thread: undo the busy state instead of hanging.
        free(s_send_text); free(s_send_png); free(s_send_jpeg);
        s_send_text = NULL;
        s_send_png = s_send_jpeg = NULL;
        s_worker_ok = false;
        s_worker_done = true;      // the main loop cleans up as after a normal run
        g_claude_net_failure = false;
        ui_add_message('e', "Not enough memory to start the request. Try a new chat.", NULL, 0, 0);
    }
}

// ---------------------------------------------------------------- voice input
// The music fades out first, then the microphone records into s_rec, then the
// worker thread sends it and the text goes to the cursor.
#define MIC_HALF 2048           // bytes per half of the double buffer: 64 ms
enum { V_OFF, V_FADE, V_RECORD, V_SEND };
static volatile int s_voice = V_OFF;
static uint8_t s_mic_buf[MIC_HALF * 2] __attribute__((aligned(32)));
static int16_t *s_rec;
static volatile size_t s_rec_n;                  // samples so far
static int s_mic_lvl;
static unsigned long s_voice_t0;
static int s_rec_rate;
static char *s_voice_text;
static char s_voice_err[240];
#define REC_MAX ((size_t)VOICE_RATE * VOICE_MAX_SECS)

// Runs in an interrupt each time half of the double buffer is full.
static void mic_block(void *done, int len)
{
    size_t n = (size_t)len / 2, at = s_rec_n;
    DC_InvalidateRange(done, (u32)len);
    if (s_voice != V_RECORD || !s_rec || at + n > REC_MAX) return;   // a late block after stopping
    memcpy(s_rec + at, done, n * 2);
    s_rec_n = at + n;
}

static int voice_worker(void *arg)
{
    (void)arg;
    s_voice_err[0] = '\0';
    int loud = voice_clean(s_rec, s_rec_n);
    if (loud < VOICE_SILENCE) snprintf(s_voice_err, sizeof(s_voice_err), "I didn't hear anything (level %d). Speak close to the microphone.", loud);
    else voice_transcribe(s_rec, s_rec_n, s_rec_rate, &s_voice_text, s_voice_err, sizeof(s_voice_err));
    s_worker_done = true;
    return 0;
}

static void voice_end(void)
{
    s_voice = V_OFF;                // first: mic_block() may still be called once
    free(s_rec);
    s_rec = NULL;
    free(s_voice_text);
    s_voice_text = NULL;
    ui_mic_show(UI_MIC_OFF, 0, 0, 0);
    music_hold(false);
}

static void voice_start(void)
{
    const char *why;
    if (!voice_configured(&why)) {
        char t[700];
        snprintf(t, sizeof(t), "%s\n\nClaude's API takes no audio, so a speech service turns it into text first. "
                 "On a PC, add its address and your key for it to config.ini (stt_url, stt_key); config.ini.example shows how. "
                 "Your recordings are sent to that service.", why);
        ui_show_info("Voice input", t);
        return;
    }
    s_rec = malloc(REC_MAX * 2);
    if (!s_rec) { ui_add_message('e', "Not enough memory to record.", NULL, 0, 0); return; }
    s_rec_n = 0;
    s_voice = V_FADE;
    s_voice_t0 = plat_millis();
    music_hold(true);
    ui_mic_show(UI_MIC_WAIT, 0, 0, VOICE_MAX_SECS);
}

static void voice_stop_recording(void)
{
    soundMicOff();
    unsigned long ms = plat_millis() - s_voice_t0;
    // Should the console not keep up with 16 kHz, use the speed it really had.
    s_rec_rate = VOICE_RATE;
    if (ms > 1500) {
        int real = (int)((unsigned long long)s_rec_n * 1000 / ms);
        if (real > 6000 && real < VOICE_RATE * 92 / 100) s_rec_rate = real;
    }
}

static void voice_cancel(void)
{
    if (s_voice == V_SEND) { s_cancel = true; return; }      // the worker notices and ends
    if (s_voice == V_RECORD) voice_stop_recording();
    if (s_voice != V_OFF) voice_end();
}

static void voice_send(void)
{
    if (s_voice != V_RECORD) return;
    s_voice = V_SEND;               // first: no more samples are added from here on
    voice_stop_recording();
    s_cancel = false;
    s_worker_done = false;
    s_worker_running = true;
    s_worker_ok = true;
    disableSleep();
    ui_mic_show(UI_MIC_BUSY, 0, 0, VOICE_MAX_SECS);
    s_worker_reported = false;
    s_worker_beat = s_vblanks;
    s_worker_thread = cothread_create(voice_worker, NULL, 64 * 1024, COTHREAD_DETACHED);
    if (s_worker_thread == -1) {
        snprintf(s_voice_err, sizeof(s_voice_err), "Not enough memory.");
        s_worker_done = true;
    }
}

// The worker has finished (called by the main loop, SD card free again).
static void voice_finish(void)
{
    char m[320];
    if (s_cancel) { }               // cancelled: not even a text that still arrived
    else if (s_voice_text && s_voice_text[0]) ui_insert_text(s_voice_text);
    else {
        snprintf(m, sizeof(m), "Voice input: %s", s_voice_err[0] ? s_voice_err : "no words were recognized.");
        ui_add_message('e', m, NULL, 0, 0);
    }
    snprintf(m, sizeof(m), "voice input: %u samples at %d Hz, %s", (unsigned)s_rec_n, s_rec_rate,
             s_cancel ? "cancelled" : s_voice_text ? "ok" : s_voice_err);
    applog_line("info", m);
    voice_end();
}

static void voice_tick(void)
{
    if (s_voice == V_FADE && music_silent() && plat_millis() - s_voice_t0 > 100) {
        DC_FlushRange(s_mic_buf, sizeof(s_mic_buf));
        s_voice_t0 = plat_millis();
        s_voice = V_RECORD;
        if (!soundMicRecord(s_mic_buf, sizeof(s_mic_buf), MicFormat_12Bit, VOICE_RATE, mic_block)) {
            voice_end();
            ui_add_message('e', "The microphone could not start.", NULL, 0, 0);
            return;
        }
    }
    if (s_voice != V_RECORD) return;
    size_t n = s_rec_n;
    int lvl = n >= 1024 ? voice_level(s_rec + n - 1024, 1024) : 0;
    // Falls slowly, so that the meter can be read.
    s_mic_lvl = lvl > s_mic_lvl ? lvl : s_mic_lvl > 0 && (s_vblanks & 3) == 0 ? s_mic_lvl - 1 : s_mic_lvl;
    unsigned long secs = (plat_millis() - s_voice_t0) / 1000;
    ui_mic_show(UI_MIC_LISTEN, s_mic_lvl, (int)secs, VOICE_MAX_SECS);
    if (n + MIC_HALF / 2 > REC_MAX || secs > VOICE_MAX_SECS) voice_send();
    else if (n == 0 && secs >= 3) {
        voice_cancel();
        ui_add_message('e', "The microphone sent no sound.", NULL, 0, 0);
    }
}

static unsigned long s_last_battery_warn;

static void battery_check(void)
{
    bool chg = false;
    int bat = plat_battery_percent(&chg);
    unsigned long now = plat_millis();
    if (bat >= 0 && bat <= 10 && !chg && (s_last_battery_warn == 0 || now - s_last_battery_warn > 10 * 60 * 1000UL)) {
        s_last_battery_warn = now ? now : 1;
        ui_add_message('i', "Battery is low. Plug in the charger so a long reply isn't cut off.", NULL, 0, 0);
    }
}

static void attach_photo(uint8_t *jpg, size_t len, const uint8_t *thumb)     // takes over jpg
{
    free(s_photo_jpeg);
    s_photo_jpeg = jpg;
    s_photo_jpeg_len = len;
    ui_set_photo(thumb);
    char m[80];
    snprintf(m, sizeof(m), "photo attached (%u bytes JPEG)", (unsigned)len);
    applog_line("info", m);
}

static void keep_for_retry(void)
{
    free(s_last_text); free(s_last_png); free(s_last_jpeg);
    s_last_text = s_send_text ? strdup(s_send_text) : NULL;
    s_last_png = dup_bytes(s_send_png, s_send_png_len);
    s_last_png_len = s_send_png_len;
    s_last_jpeg = dup_bytes(s_send_jpeg, s_send_jpeg_len);
    s_last_jpeg_len = s_send_jpeg_len;
}

static void send_message(void)
{
    char text[UI_INPUT_MAX + 1];
    snprintf(text, sizeof(text), "%s", ui_get_text());
    size_t tl = strlen(text);
    while (tl && text[tl - 1] == ' ') text[--tl] = '\0';       // the space after a swiped word
    s_send_text = strdup(text);
    s_send_png = s_send_jpeg = NULL;
    s_send_png_len = s_send_jpeg_len = 0;
    static uint8_t thumb[THUMB_W * THUMB_H];
    bool drawing = ui_has_drawing();
    bool photo = ui_has_photo() && s_photo_jpeg;
    char logline[UI_INPUT_MAX + 160];
    char name[64] = "not saved";
    if (drawing) {
        uint32_t pal[5] = { 0xFFFFFF, 0, 0, 0, 0 };
        for (int i = 0; i < 4; i++) pal[i + 1] = palette_rgb[C_PEN0 + i];
        s_send_png = png_encode_indexed(ui_get_canvas(), CANVAS_W, CANVAS_H, 2, pal, 5, &s_send_png_len);
        ui_make_thumb(thumb);
        if (s_send_png && claude_chat_saved()) applog_save_png(s_send_png, s_send_png_len, name, sizeof(name));
    }
    if (photo) {
        s_send_jpeg = s_photo_jpeg;            // ownership moves to the worker
        s_send_jpeg_len = s_photo_jpeg_len;
        s_photo_jpeg = NULL;
    }
    snprintf(logline, sizeof(logline), "%s%s%s%s", drawing ? "[drawing " : "", drawing ? name : "", drawing ? "] " : "",
             photo ? "[photo] " : "");
    strncat(logline, text, sizeof(logline) - strlen(logline) - 1);
    applog_line("You", claude_chat_saved() ? logline : "(message in a session that is not saved)");
    if (photo) ui_add_message('u', text, ui_photo_thumb(), PHOTO_TW, PHOTO_TH);
    else ui_add_message('u', text, drawing ? thumb : NULL, THUMB_W, THUMB_H);
    ui_clear_input();
    keep_for_retry();
    battery_check();
    start_worker();
}

static void resend_last(void)
{
    if (!s_last_text && !s_last_png && !s_last_jpeg) return;
    s_send_text = s_last_text ? strdup(s_last_text) : strdup("");
    s_send_png = dup_bytes(s_last_png, s_last_png_len);
    s_send_png_len = s_last_png_len;
    s_send_jpeg = dup_bytes(s_last_jpeg, s_last_jpeg_len);
    s_send_jpeg_len = s_last_jpeg_len;
    applog_line("info", "trying again");
    ui_add_message('i', "Trying again...", NULL, 0, 0);
    start_worker();
}

// ---------------------------------------------------------------- main-thread logging
// FatFs is not reentrant and the worker thread can be pre-empted in the middle
// of a file operation, so while it runs the main thread queues its log lines
// and writes them when the worker has finished.
#define LOGQ_MAX 16
static char *s_logq_tag[LOGQ_MAX], *s_logq_text[LOGQ_MAX];
static int s_logq_n;

static void main_log(const char *tag, const char *text)
{
    if (!s_worker_running) { applog_line(tag, text); return; }
    if (s_logq_n >= LOGQ_MAX) return;
    s_logq_tag[s_logq_n] = strdup(tag);
    s_logq_text[s_logq_n] = strdup(text);
    s_logq_n++;
}

static void main_log_flush(void)
{
    for (int i = 0; i < s_logq_n; i++) {
        if (s_logq_tag[i] && s_logq_text[i]) applog_line(s_logq_tag[i], s_logq_text[i]);
        free(s_logq_tag[i]);
        free(s_logq_text[i]);
    }
    s_logq_n = 0;
}

// ---------------------------------------------------------------- wifi
static char s_wifi_text[200];

static void wifi_text(int assoc)
{
    snprintf(s_wifi_text, sizeof(s_wifi_text), "%s...\n\nUses the networks saved in System Settings > Internet.",
             ASSOCSTATUS_STRINGS[assoc]);
}

static void start_wifi(void)
{
    wifi_text(Wifi_AssocStatus());
    ui_set_mode(UIM_CONNECTING, s_wifi_text);
    main_log("info", "connecting to Wi-Fi");
    Wifi_AutoConnect();
}

static uint32_t map_keys(uint32_t k)
{
    uint32_t r = 0;
    if (k & KEY_A) r |= UIK_A;
    if (k & KEY_B) r |= UIK_B;
    if (k & KEY_X) r |= UIK_X;
    if (k & KEY_Y) r |= UIK_Y;
    if (k & KEY_L) r |= UIK_L;
    if (k & KEY_R) r |= UIK_R;
    if (k & KEY_START) r |= UIK_START;
    if (k & KEY_SELECT) r |= UIK_SELECT;
    if (k & KEY_UP) r |= UIK_UP;
    if (k & KEY_DOWN) r |= UIK_DOWN;
    if (k & KEY_LEFT) r |= UIK_LEFT;
    if (k & KEY_RIGHT) r |= UIK_RIGHT;
    return r;
}

// ---------------------------------------------------------------- camera
// The camera delivers its pictures into a small FIFO that NDMA empties. When something else
// holds the memory bus for too long (copying a whole screen does), the FIFO overflows: the
// camera stops with an error and the NDMA waits for the rest forever. So the top screen is
// only copied between two pictures, and every wait looks for the error and has a time limit.
#define CAM_TIMEOUT 90              // vblanks; in the dark one picture can take a quarter of a second
static unsigned long s_cam_t0;
static unsigned s_cam_errors;

static bool camera_start(u16 *buf, u8 mode)
{
    s_cam_t0 = s_vblanks;
    return cameraStartTransfer(buf, mode, CAM_NDMA);
}

// 1: the picture is still coming in, 0: it is complete, -1: it failed. After 0 and -1 the camera is stopped.
static int camera_poll(void)
{
    if (!ndmaBusy(CAM_NDMA)) { cameraStopTransfer(); return 0; }
    if (!(REG_CAM_CNT & CAM_CNT_TRANSFER_ERROR) && s_vblanks - s_cam_t0 < CAM_TIMEOUT) return 1;
    REG_NDMA_CR(CAM_NDMA) = 0;
    cameraStopTransfer();
    REG_CAM_CNT |= CAM_CNT_TRANSFER_FLUSH;
    s_cam_errors++;
    return -1;
}

static bool camera_wait(void)
{
    int p;
    while ((p = camera_poll()) > 0) { cothread_yield_irq(IRQ_VBLANK); s_main_beat = s_vblanks; music_tick(); }
    return p == 0;
}

// Draws and shows the top screen if it changed. Only while the camera is stopped.
static void camera_top(void)
{
    if (ui_render_top(&s_top, plat_millis())) present(&s_scr_top, s_top_px);
}

// Takes a 640x480 picture and attaches a 320x240 JPEG of it to the next message. NULL or why it failed.
static const char *camera_capture(void)
{
    // The capture buffer is filled by NDMA behind the data cache, so it must own
    // whole cache lines (32 bytes): invalidating a line shared with another
    // allocation would throw that allocation's unwritten data away. 640*480*2 is
    // a multiple of 32.
    uint16_t *yuv = memalign(32, 640 * 480 * 2);
    uint8_t *rgb = malloc(640 * 480 * 3);
    uint8_t *small = malloc(SEND_W * SEND_H * 3);
    const char *why = "there is not enough memory";
    if (yuv && rgb && small) {
        bool got = false;
        for (int i = 0; i < 5 && !got; i++) {
            DC_FlushRange(yuv, 640 * 480 * 2);
            got = camera_start(yuv, MCUREG_APT_SEQ_CMD_CAPTURE) && camera_wait();
        }
        why = "the camera did not deliver a picture";
        if (got) {
            DC_InvalidateRange(yuv, 640 * 480 * 2);
            photo_yuv422_to_rgb(yuv, rgb, 640, 480);
            photo_half(rgb, 640, 480, small);
            size_t len = 0;
            uint8_t *jpg = photo_jpeg(small, SEND_W, SEND_H, 80, &len);
            why = "there is not enough memory";
            if (jpg) {
                static uint8_t thumb[PHOTO_TW * PHOTO_TH];
                photo_thumb(small, SEND_W, SEND_H, thumb, PHOTO_TW, PHOTO_TH);
                attach_photo(jpg, len, thumb);
                why = NULL;
            }
        }
    }
    free(yuv); free(rgb); free(small);
    return why;
}

// Camera mode: live preview on the bottom screen, A takes the photo.
static void camera_run(void)
{
    step("camera: start");
    if (!cameraInit()) { ui_add_message('e', "The camera could not start.", NULL, 0, 0); return; }
    CameraDevice dev = CAMERA_OUTER;
    if (!cameraSelect(dev)) { cameraDeinit(); ui_add_message('e', "The camera could not start.", NULL, 0, 0); return; }
    int bg = bgInitSub(3, BgType_Bmp16, BgSize_B16_256x256, 0, 0);
    u16 *view = bgGetGfxPtr(bg);
    memset(view, 0, 256 * 192 * 2);
    ui_set_banner("A: take photo   X: flip camera   B: back");
    step("camera: preview");
    bool taken = false, running = false;
    int failed = 0;                 // pictures in a row
    const char *why = NULL;
    s_cam_errors = 0;
    while (1) {
        cothread_yield_irq(IRQ_VBLANK);
        s_main_beat = s_vblanks;
        flip_if_pending(&s_scr_top);
        bgUpdate();
        music_tick();
        int p = running ? camera_poll() : 0;
        if (p <= 0) {
            failed = p < 0 ? failed + 1 : 0;
            if (failed >= 10) { why = "the camera stopped sending pictures"; break; }
            camera_top();
            running = camera_start(view, MCUREG_APT_SEQ_CMD_PREVIEW);
        }
        scanKeys();
        u32 d = keysDown();
        if (d & KEY_X) {
            if (running) camera_wait();
            running = false;
            dev = dev == CAMERA_OUTER ? CAMERA_INNER : CAMERA_OUTER;
            cameraSelect(dev);
        } else if (d & (KEY_B | KEY_Y | KEY_SELECT)) {
            break;
        } else if (d & (KEY_A | KEY_L | KEY_R)) {
            if (running) camera_wait();
            running = false;
            step("camera: photo");
            ui_set_banner("Taking photo...");
            cothread_yield_irq(IRQ_VBLANK);     // a frame drawn before may still wait to be shown
            flip_if_pending(&s_scr_top);
            camera_top();
            cothread_yield_irq(IRQ_VBLANK);
            flip_if_pending(&s_scr_top);
            bgUpdate();
            why = camera_capture();
            taken = !why;
            break;
        }
    }
    step("camera: stop");
    char m[120];
    snprintf(m, sizeof(m), "camera: %s, %u pictures lost", why ? why : taken ? "photo taken" : "closed", s_cam_errors);
    main_log("info", m);
    if (why) {
        snprintf(m, sizeof(m), "No photo: %s. Please try again.", why);
        ui_add_message('e', m, NULL, 0, 0);
    }
    if (running) camera_wait();
    cameraDeinit();
    // Back to the 8-bit double-buffered bottom screen: draw page 0 before showing it.
    s_scr_bot.bg = bgInitSub(3, BgType_Bmp8, BgSize_B8_256x256, 0, 0);
    s_scr_bot.shown = 0;
    s_scr_bot.flip_pending = false;
    ui_set_banner(NULL);
    ui_force_redraw();
    ui_render_bottom(&s_bot, plat_millis());
    DC_FlushRange(s_bot_px, sizeof(s_bot_px));
    dmaCopy(s_bot_px, s_scr_bot.vram, sizeof(s_bot_px));
    bgSetMapBase(s_scr_bot.bg, 0);
    if (taken) ui_add_message('i', "Photo attached. Add a question, then press Send.", NULL, 0, 0);
}

// ---------------------------------------------------------------- photos from the SD card
static void still_alive(void) { s_main_beat = s_vblanks; }

// Shows a line on the top screen before something that takes a moment.
static void banner_now(const char *text)
{
    ui_set_banner(text);
    cothread_yield_irq(IRQ_VBLANK);
    flip_if_pending(&s_scr_top);
    camera_top();
    cothread_yield_irq(IRQ_VBLANK);
    flip_if_pending(&s_scr_top);
    bgUpdate();
}

static void open_photos(void)
{
    step("photos: search");
    banner_now("Looking for photos...");
    int n = gallery_scan(still_alive);
    ui_set_banner(NULL);
    if (n) ui_show_photos(n);
    else ui_show_info("Photos", "There are no JPEG photos in /DCIM, /photo, /pictures, /images or /downloads on the SD card.\n\n"
                                "In the DSi Camera, photos can be copied to the SD card.");
}

// One preview per frame, so that the picker can be used while they appear.
static void photos_tick(void)
{
    static uint8_t px[GRID_TW * GRID_TH];
    int i = ui_photo_wanted();
    if (i < 0) return;
    step("photos: preview");
    bool ok = gallery_thumb(i, px, GRID_TW, GRID_TH);
    ui_photo_cell(i, gallery_name(i), ok ? px : NULL);
}

static void pick_photo(int i)
{
    static uint8_t thumb[PHOTO_TW * PHOTO_TH];
    uint8_t *jpg;
    size_t len;
    char err[100] = "", m[200];
    step("photos: load");
    banner_now("Loading the photo...");
    if (gallery_load(i, &jpg, &len, thumb, PHOTO_TW, PHOTO_TH, err, sizeof(err))) {
        attach_photo(jpg, len, thumb);
        ui_add_message('i', "Photo attached. Add a question, then press Send.", NULL, 0, 0);
    } else {
        snprintf(m, sizeof(m), "%s cannot be used: %s.", gallery_name(i), err);
        ui_add_message('e', m, NULL, 0, 0);
    }
    ui_set_banner(NULL);
}

// ---------------------------------------------------------------- menus
static claude_chat_info s_chats[30];
static int s_nchats;

static void open_chats(void)
{
    s_nchats = claude_list_chats(s_chats, 30);
    static char labels[30][48];
    const char *ptrs[30];
    for (int i = 0; i < s_nchats; i++) {
        snprintf(labels[i], sizeof(labels[i]), "%s %s", s_chats[i].when, s_chats[i].title);
        ptrs[i] = labels[i];
    }
    ui_show_chats(ptrs, s_nchats);
}

// A new, empty conversation and an empty screen.
static void clear_session(void)
{
    claude_reset();
    ui_clear_transcript();
    ui_clear_input();
    ui_set_quick_replies(NULL, 0, false);
    free(s_photo_jpeg);
    s_photo_jpeg = NULL;
    free(s_last_text); free(s_last_png); free(s_last_jpeg);
    s_last_text = NULL;
    s_last_png = s_last_jpeg = NULL;
}

static void load_chat(int idx)
{
    if (idx < 0 || idx >= s_nchats) return;
    clear_session();
    if (claude_load_chat(s_chats[idx].file)) {
        char m[96];
        ui_leave_title();
        snprintf(m, sizeof(m), "Loaded the session from %s. It keeps saving as you go on.", s_chats[idx].when);
        ui_add_message('i', m, NULL, 0, 0);
        main_log("info", "saved session loaded");
    } else {
        claude_reset();
        ui_show_info("Load session", "That session could not be opened. The file may be damaged.");
    }
}

static void delete_chat(int idx)
{
    if (idx < 0 || idx >= s_nchats) return;
    bool ok = claude_delete_chat(s_chats[idx].file);
    main_log("info", ok ? "saved session deleted" : "a saved session could not be deleted");
    open_chats();
    if (!ok) ui_show_info("Delete session", "The file could not be deleted.");
}

static bool save_session(void)
{
    bool ok = claude_save_chat();           // shows a message itself when it fails
    if (ok) ui_add_message('i', claude_has_messages() ? "Session saved. It keeps saving after every reply."
                                                      : "This session will be saved from the first message on.", NULL, 0, 0);
    main_log("info", ok ? "session saved by the user" : "saving the session failed");
    return ok;
}

static const char *MODELS[] = { "claude-opus-5-5", "claude-sonnet-5-5", "claude-haiku-5-5", "claude-fable-5-2", NULL };
static const char *MODEL_LABELS[5] = { "Opus 5.5", "Sonnet 5.5", "Haiku 5.5", "Fable 5.2", NULL };
// Thinking counts toward max_tokens, so the choices start well above a chat reply.
static const char *TOKENS[6] = { "2048", "4096", "8192", "16384", NULL, NULL };
static char s_custom_tokens[12];
static int s_n_tokens;
static const char *EFFORTS[] = { "Default", "Low", "Medium", "High" };
static const char *ONOFF[] = { "On", "Off" };
static const char *THEMES[] = { "Light", "Dark" };
static int s_n_models;
// Tracks on the card (tools/gen_music.py); a name from config.ini can be a sixth one.
static const char *TRACKS[7] = { "Off", "Lobby", "Paper", "Waltz", "Night", "Marble", NULL };
static char s_custom_track[32];
static int s_n_tracks;
static const char *VOLUMES[] = { "Low", "Medium", "High" };

static void open_settings(void)
{
    s_n_models = 4;
    int mi = 0;
    for (int i = 0; i < 4; i++) if (!strcmp(g_cfg.model, MODELS[i])) mi = i;
    if (strcmp(g_cfg.model, MODELS[mi])) {           // a model from config.ini that is not in the list
        MODELS[4] = g_cfg.model;
        MODEL_LABELS[4] = g_cfg.model;
        mi = 4;
        s_n_models = 5;
    }
    int ti = -1;
    s_n_tokens = 4;
    for (int i = 0; i < 4; i++) if (atoi(TOKENS[i]) == g_cfg.max_tokens) ti = i;
    if (ti < 0) {                                    // a value from config.ini that is not in the list
        snprintf(s_custom_tokens, sizeof(s_custom_tokens), "%d", g_cfg.max_tokens);
        TOKENS[4] = s_custom_tokens;
        ti = 4;
        s_n_tokens = 5;
    }
    int ei = !strcmp(g_cfg.effort, "low") ? 1 : !strcmp(g_cfg.effort, "medium") ? 2 : !strcmp(g_cfg.effort, "high") ? 3 : 0;
    int mu = -1;
    s_n_tracks = 6;
    for (int i = 0; i < 6; i++) if (!strcasecmp(g_cfg.music, TRACKS[i])) mu = i;
    if (mu < 0) {
        snprintf(s_custom_track, sizeof(s_custom_track), "%s", g_cfg.music);
        TRACKS[6] = s_custom_track;
        mu = 6;
        s_n_tracks = 7;
    }
    ui_setting_row rows[8] = {
        { "Model", MODEL_LABELS, s_n_models, mi },
        { "Max tokens", TOKENS, s_n_tokens, ti },
        { "Effort", EFFORTS, 4, ei },
        { "Web search", ONOFF, 2, g_cfg.web_search ? 0 : 1 },
        { "Theme", THEMES, 2, g_cfg.dark_theme ? 1 : 0 },
        { "Save logs", ONOFF, 2, g_cfg.save_logs ? 0 : 1 },
        { "Music", TRACKS, s_n_tracks, mu },
        { "Music volume", VOLUMES, 3, g_cfg.music_volume - 1 },
    };
    ui_show_settings(rows, 8);
}

static const char HELP[];

static void start_session(void)
{
    static bool helped;
    clear_session();
    ui_leave_title();
    ui_add_message('i', "New session. It is only kept if you press Save.", NULL, 0, 0);
    if (!helped) ui_add_message('i', HELP, NULL, 0, 0);
    helped = true;
    main_log("info", "--- new session ---");
}

static void save_settings(void)
{
    int mi = ui_setting_value(0);
    if (mi >= 0 && mi < 4) snprintf(g_cfg.model, sizeof(g_cfg.model), "%s", MODELS[mi]);   // 4 = the custom model already in g_cfg
    int tk = ui_setting_value(1);
    if (tk >= 0 && tk < 4) g_cfg.max_tokens = atoi(TOKENS[tk]);   // 4 = the custom value already in g_cfg
    static const char *eff[] = { "", "low", "medium", "high" };
    snprintf(g_cfg.effort, sizeof(g_cfg.effort), "%s", eff[ui_setting_value(2) & 3]);
    g_cfg.web_search = ui_setting_value(3) == 0;
    g_cfg.dark_theme = ui_setting_value(4) == 1;
    g_cfg.save_logs = ui_setting_value(5) == 0;
    int mu = ui_setting_value(6);
    if (mu >= 0 && mu < s_n_tracks) snprintf(g_cfg.music, sizeof(g_cfg.music), "%s", mu == 0 ? "off" : TRACKS[mu]);
    g_cfg.music_volume = ui_setting_value(7) + 1;
    char err[120] = "";
    bool ok = config_save_settings(err, sizeof(err));
    claude_reconfigure();
    apply_palette();
    ui_init(g_cfg.model);
    ui_force_redraw();
    if (!music_set(g_cfg.music, g_cfg.music_volume))
        ui_show_info("Music", "That music file is not on the SD card (_nds/claude/music).");
    if (ok) ui_add_message('i', "Settings saved.", NULL, 0, 0);
    else if (ui_title_shown()) ui_show_info("Settings", "They apply now, but config.ini could not be changed.");
    else {
        char m[200];
        snprintf(m, sizeof(m), "Settings apply now, but could not be saved: %s", err);
        ui_add_message('e', m, NULL, 0, 0);
    }
    main_log("info", ok ? "settings saved" : "settings save failed");
}

static const char HELP[] =
    "Tap keys, swipe over a word, or use the D-pad and A (up from the top row: into the text). Tap the text to move the cursor. "
    "START sends, B deletes or stops Claude, L/R scroll, Y draws, X camera, Photo: camera or SD card, Mic: speak. SELECT: menu.";

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    defaultExceptionHandler();
    if (isDSiMode()) setCpuClock(true);
    comutex_init(&s_mutex);
    irqSet(IRQ_VBLANK, vblank_handler);
    irqEnable(IRQ_VBLANK);
    video_init();
    ui_init("");

    bool wifi_started = false;
    char err[300] = "";
    if (!isDSiMode()) {
        ui_set_mode(UIM_SETUP, "This app needs DSi mode (WPA2 Wi-Fi and 16 MB of RAM). Start it from the DSi Menu or TWiLight Menu++ on a DSi.");
    } else if (!fatInitDefault()) {
        ui_set_mode(UIM_SETUP, "Could not access the SD card.");
    } else if (!config_load(err, sizeof(err))) {
        ui_set_mode(UIM_SETUP, err);
        applog_line("error", err);
    } else {
        apply_palette();
        ui_init(g_cfg.model);
        applog_line("info", "--- " APP_NAME " " APP_VERSION " started ---");
        claude_init();
        if (!music_set(g_cfg.music, g_cfg.music_volume)) applog_line("info", "music file not found");
        // Wi-Fi must be running before TLS setup: mbedTLS gets its entropy
        // from Wifi_Random(), which reads DSWiFi's shared state.
        Wifi_InitDefault(INIT_ONLY | WIFI_ATTEMPT_DSI_MODE);
        start_wifi();
        wifi_started = true;
    }

    keysSetRepeat(20, 4);
    cothread_setup_time_slicing(1, 60 * 10);   // ARM9 timer 1 (2 = system counter, 3 = DSWiFi)

    bool tls_ready = false;
    int last_assoc = -1;
    bool was_online = false;
    unsigned long offline_since = 0, last_reconnect = 0;
    bool lid_dark = false;
    s_main_thread = cothread_get_current();
    while (1) {
        cothread_yield_irq(IRQ_VBLANK);
        s_main_beat = s_vblanks;
        // show frames rendered last time, right at the start of vblank
        flip_if_pending(&s_scr_top);
        flip_if_pending(&s_scr_bot);
        bgUpdate();

        scanKeys();
        // Lid closed while Claude is working: screens off, keep going, sleep afterwards.
        bool lid = (keysHeld() & KEY_LID) != 0;
        if (lid && s_worker_running && !lid_dark) { powerOff(PM_BACKLIGHT_TOP | PM_BACKLIGHT_BOTTOM); lid_dark = true; }
        if (!lid && lid_dark) { powerOn(PM_BACKLIGHT_TOP | PM_BACKLIGHT_BOTTOM); lid_dark = false; }

        ui_input_t in = {0};
        in.down = map_keys(keysDown());
        in.held = map_keys(keysHeld());
        in.repeat = map_keys(keysDownRepeat());
        in.now_ms = plat_millis();
        if (keysHeld() & KEY_TOUCH) {
            touchPosition tp;
            touchRead(&tp);
            in.touch = true;
            in.tx = tp.px;
            in.ty = tp.py;
        }
        if (!s_worker_running) ui_set_session(claude_has_messages(), claude_chat_saved());
        ui_action_t act = lid ? UI_ACT_NONE : ui_input(&in);
        if (lid && (s_voice == V_FADE || s_voice == V_RECORD)) voice_cancel();
        music_hold(lid || s_voice != V_OFF);
        music_tick();
        voice_tick();

        if (act == UI_ACT_SAVE_LEAVE) act = !s_worker_running && save_session() ? ui_leave_action() : UI_ACT_NONE;
        switch (act) {
            case UI_ACT_SAVE_CHAT:
                if (!s_worker_running) save_session();
                break;
            case UI_ACT_DELETE_CHAT:
                if (!s_worker_running) delete_chat(ui_selected_chat());
                break;
            case UI_ACT_TITLE:
                clear_session();
                ui_show_title();
                break;
            case UI_ACT_SAVE_LEAVE:
                break;
            case UI_ACT_SEND:
                if (!s_worker_running) send_message();
                break;
            case UI_ACT_RETRY_SEND:
                if (!s_worker_running) resend_last();
                break;
            case UI_ACT_CANCEL:
                if (s_worker_running) { s_cancel = true; ui_set_status("Stopping..."); main_log("info", "stop pressed"); }
                break;
            case UI_ACT_NEWCHAT:
                start_session();
                break;
            case UI_ACT_CAMERA:
                if (!s_worker_running) camera_run();
                break;
            case UI_ACT_OPEN_PHOTOS:
                if (!s_worker_running) open_photos();
                break;
            case UI_ACT_PICK_PHOTO:
                if (!s_worker_running) pick_photo(ui_selected_photo());
                break;
            case UI_ACT_MIC:
                if (!s_worker_running && s_voice == V_OFF) voice_start();
                break;
            case UI_ACT_MIC_DONE:
                voice_send();
                break;
            case UI_ACT_MIC_CANCEL:
                voice_cancel();
                break;
            case UI_ACT_OPEN_CHATS:
                if (!s_worker_running) open_chats();
                break;
            case UI_ACT_LOAD_CHAT:
                if (!s_worker_running) load_chat(ui_selected_chat());
                break;
            case UI_ACT_OPEN_SETTINGS:
                if (!s_worker_running) open_settings();
                break;
            case UI_ACT_SAVE_SETTINGS:
                if (!s_worker_running) save_settings();
                break;
            case UI_ACT_OPEN_USAGE: {
                char t[600];
                claude_usage_text(t, sizeof(t));
                ui_show_info("Usage and cost", t);
                break;
            }
            case UI_ACT_RETRY:
                if (wifi_started) start_wifi();
                break;
            case UI_ACT_EXIT:
                goto out;
            case UI_ACT_NONE:
                break;
        }

        if (wifi_started) {
            unsigned long now = plat_millis();
            if (s_wifi_restart) {
                // The worker waits until the flag is off and s_online is on, in this order here.
                bool now_on = was_online && last_assoc == ASSOCSTATUS_ASSOCIATED;
                if (now_on) s_online = false;
                s_wifi_restart = false;
                if (now_on) {       // otherwise it is reconnecting already
                    main_log("info", "no answer from the network, reconnecting");
                    // Only this: wifi_status() then says so, and the code for a lost connection
                    // below reconnects after 3 seconds. At once, DSWiFi would find the old
                    // connection still standing and take it for the new one.
                    Wifi_DisconnectAP();
                    last_reconnect = 0;
                }
            }
            int a = wifi_status();
            s_online = a == ASSOCSTATUS_ASSOCIATED;
            if (a != last_assoc) {
                last_assoc = a;
                if (a == ASSOCSTATUS_ASSOCIATED) {
                    if (!tls_ready) {
                        char e[200];
                        if (net_init(e, sizeof(e)) != 0) {
                            char msg[260];
                            snprintf(msg, sizeof(msg), "Secure connection setup failed: %s", e);
                            ui_set_mode(UIM_SETUP, msg);
                            main_log("error", msg);
                            wifi_started = false;
                        } else {
                            tls_ready = true;
                        }
                    }
                    if (tls_ready) {
                        char w[96];
                        plat_wifi_info(w, sizeof(w));
                        main_log("info", w);
                        if (!was_online) {
                            ui_set_mode(UIM_READY, NULL);
                            if (!ui_title_shown()) ui_add_message('i', "Connected. Say hi!", NULL, 0, 0);
                        } else if (offline_since && !s_worker_running) {
                            ui_add_message('i', "Wi-Fi is back.", NULL, 0, 0);
                        }
                        was_online = true;
                        offline_since = 0;
                        ui_set_online(true);
                    }
                } else if (a == ASSOCSTATUS_CANNOTCONNECT) {
                    if (!was_online) {
                        ui_set_mode(UIM_WIFI_FAIL, "Could not connect to any saved network. Check System Settings > Internet and that the router is in range.");
                        main_log("error", "Wi-Fi: cannot connect");
                    } else {
                        ui_set_online(false);
                        if (!offline_since) offline_since = now ? now : 1;
                    }
                } else if (!was_online) {
                    wifi_text(a);
                    ui_set_mode(UIM_CONNECTING, s_wifi_text);
                } else {
                    ui_set_online(false);
                    if (!offline_since) offline_since = now ? now : 1;
                }
            }
            // Wi-Fi dropped after we were online (router, sleep): reconnect by itself.
            // Also during a reply: a request may be waiting for exactly this.
            if (was_online && offline_since &&
                (a == ASSOCSTATUS_DISCONNECTED || a == ASSOCSTATUS_CANNOTCONNECT) &&
                now - offline_since > 3000 && (last_reconnect == 0 || now - last_reconnect > 15000)) {
                last_reconnect = now ? now : 1;
                main_log("info", "Wi-Fi lost, reconnecting");
                Wifi_AutoConnect();
                last_assoc = -1;
            }
        }

        if (s_worker_running && s_worker_done) {
            s_worker_running = false;
            main_log_flush();
            if (s_voice == V_SEND) voice_finish();
            ui_set_busy(false);
            if (!s_worker_ok && g_claude_net_failure) ui_set_quick_replies(NULL, 0, true);
            enableSleep();
            if (keysHeld() & KEY_LID) {          // the lid was closed during the reply
                if (lid_dark) { powerOn(PM_BACKLIGHT_TOP | PM_BACKLIGHT_BOTTOM); lid_dark = false; }
                systemSleep();
            }
        }

        watch_worker();
        if (!s_worker_running) photos_tick();
        unsigned long now = plat_millis();
        if (ui_render_top(&s_top, now)) present(&s_scr_top, s_top_px);
        if (ui_render_bottom(&s_bot, now)) present(&s_scr_bot, s_bot_px);
    }
out:
    applog_line("info", "exit");
    music_set("off", 1);
    Wifi_DisconnectAP();
    Wifi_DisableWifi();
    return 0;
}
