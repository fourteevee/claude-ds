// Claude DS - DSi front end (BlocksDS / libnds / dswifi).
// Both screens are 8-bit bitmaps rendered by ui.c into RAM and copied to a
// hidden VRAM page, which is then shown at the next vblank (page flipping), so
// the display never shows a half-drawn frame. In camera mode the bottom screen
// becomes a 16-bit bitmap that the camera writes into directly.
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <dswifi9.h>
#include <fat.h>
#include <nds.h>

#include "applog.h"
#include "claude.h"
#include "config.h"
#include "net.h"
#include "palette.h"
#include "photo.h"
#include "platform.h"
#include "png.h"
#include "ui.h"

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

static void vblank_handler(void) { s_vblanks++; }

// ---------------------------------------------------------------- platform API
const char *plat_sd_root(void) { return "sd:/"; }
unsigned long plat_millis(void) { return (unsigned long)((unsigned long long)s_vblanks * 1000ULL / 60ULL); }
void plat_yield(void) { cothread_yield(); }
bool plat_cancelled(void) { return s_cancel; }
void plat_lock(void) { comutex_acquire(&s_mutex); }
void plat_unlock(void) { comutex_release(&s_mutex); }
void plat_status(const char *msg) { ui_set_status(msg); }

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
    if (Wifi_AssocStatus() != ASSOCSTATUS_ASSOCIATED) { snprintf(buf, n, "not connected"); return; }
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
    applog_line(tag, text);
    if (role != 'd') ui_add_message(role, text, NULL, 0, 0);
}

void plat_show(char role, const char *text) { ui_add_message(role, text, NULL, 0, 0); }
void plat_stream_begin(void) { ui_stream_begin(); }
void plat_stream_text(const char *delta) { ui_stream_append(delta); }
void plat_stream_end(const char *full_text) { ui_stream_end(); applog_line("Claude", full_text); }
void plat_quick_replies(char opts[][24], int n) { ui_set_quick_replies(opts, n, false); }

bool plat_confirm(const char *question)
{
    applog_line("approval asked", question);
    ui_set_status("Waiting for your approval");
    ui_confirm_begin(question);
    while (ui_confirm_result() < 0) cothread_yield();
    bool ok = ui_confirm_result() == 1;
    applog_line("approval", ok ? "allowed" : "denied");
    ui_set_status("Thinking");
    return ok;
}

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
    disableSleep();              // closing the lid must not cut a reply off; we sleep afterwards
    ui_set_busy(true);
    if (cothread_create(worker, NULL, 64 * 1024, COTHREAD_DETACHED) < 0) {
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
    const char *text = ui_get_text();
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
        if (s_send_png) applog_save_png(s_send_png, s_send_png_len, name, sizeof(name));
    }
    if (photo) {
        s_send_jpeg = s_photo_jpeg;            // ownership moves to the worker
        s_send_jpeg_len = s_photo_jpeg_len;
        s_photo_jpeg = NULL;
    }
    snprintf(logline, sizeof(logline), "%s%s%s%s", drawing ? "[drawing " : "", drawing ? name : "", drawing ? "] " : "",
             photo ? "[photo] " : "");
    strncat(logline, text, sizeof(logline) - strlen(logline) - 1);
    applog_line("You", logline);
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
static void camera_wait_idle(void)
{
    while (ndmaBusy(CAM_NDMA)) cothread_yield_irq(IRQ_VBLANK);
    cameraStopTransfer();
}

// Takes a 640x480 picture and attaches a 320x240 JPEG of it to the next message.
static bool camera_capture(void)
{
    // The capture buffer is filled by NDMA behind the data cache, so it must own
    // whole cache lines (32 bytes): invalidating a line shared with another
    // allocation would throw that allocation's unwritten data away. 640*480*2 is
    // a multiple of 32.
    uint16_t *yuv = memalign(32, 640 * 480 * 2);
    uint8_t *rgb = malloc(640 * 480 * 3);
    uint8_t *small = malloc(SEND_W * SEND_H * 3);
    bool ok = false;
    if (yuv && rgb && small) {
        DC_FlushRange(yuv, 640 * 480 * 2);
        if (cameraStartTransfer(yuv, MCUREG_APT_SEQ_CMD_CAPTURE, CAM_NDMA)) {
            camera_wait_idle();
            DC_InvalidateRange(yuv, 640 * 480 * 2);
            photo_yuv422_to_rgb(yuv, rgb, 640, 480);
            photo_half(rgb, 640, 480, small);
            size_t len = 0;
            uint8_t *jpg = photo_jpeg(small, SEND_W, SEND_H, 80, &len);
            if (jpg) {
                static uint8_t thumb[PHOTO_TW * PHOTO_TH];
                photo_thumb(small, SEND_W, SEND_H, thumb, PHOTO_TW, PHOTO_TH);
                free(s_photo_jpeg);
                s_photo_jpeg = jpg;
                s_photo_jpeg_len = len;
                ui_set_photo(thumb);
                ok = true;
                char m[80];
                snprintf(m, sizeof(m), "photo taken (%u bytes JPEG)", (unsigned)len);
                applog_line("info", m);
            }
        }
    }
    free(yuv); free(rgb); free(small);
    return ok;
}

// Camera mode: live preview on the bottom screen, A takes the photo.
static void camera_run(void)
{
    if (!cameraInit()) { ui_add_message('e', "The camera could not start.", NULL, 0, 0); return; }
    CameraDevice dev = CAMERA_OUTER;
    if (!cameraSelect(dev)) { cameraDeinit(); ui_add_message('e', "The camera could not start.", NULL, 0, 0); return; }
    int bg = bgInitSub(3, BgType_Bmp16, BgSize_B16_256x256, 0, 0);
    u16 *view = bgGetGfxPtr(bg);
    memset(view, 0, 256 * 192 * 2);
    ui_set_banner("A: take photo   X: flip camera   B: back");
    bool taken = false, done = false;
    while (!done) {
        cothread_yield_irq(IRQ_VBLANK);
        flip_if_pending(&s_scr_top);
        bgUpdate();
        if (!ndmaBusy(CAM_NDMA) || !cameraTransferActive())
            cameraStartTransfer(view, MCUREG_APT_SEQ_CMD_PREVIEW, CAM_NDMA);
        scanKeys();
        u32 d = keysDown();
        if (d & KEY_X) {
            camera_wait_idle();
            dev = dev == CAMERA_OUTER ? CAMERA_INNER : CAMERA_OUTER;
            cameraSelect(dev);
        } else if (d & (KEY_B | KEY_Y | KEY_SELECT)) {
            done = true;
        } else if (d & (KEY_A | KEY_L | KEY_R)) {
            ui_set_banner("Taking photo...");
            if (ui_render_top(&s_top, plat_millis())) present(&s_scr_top, s_top_px);
            camera_wait_idle();
            taken = camera_capture();
            if (!taken) ui_add_message('e', "Could not take the photo (out of memory?).", NULL, 0, 0);
            done = true;
        }
        if (ui_render_top(&s_top, plat_millis())) present(&s_scr_top, s_top_px);
    }
    camera_wait_idle();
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

static void load_chat(int idx)
{
    if (idx < 0 || idx >= s_nchats) return;
    ui_clear_transcript();
    if (claude_load_chat(s_chats[idx].file)) {
        char m[96];
        snprintf(m, sizeof(m), "Reopened the chat from %s.", s_chats[idx].when);
        ui_add_message('i', m, NULL, 0, 0);
        main_log("info", m);
    } else {
        claude_reset();
        ui_add_message('e', "Could not open that chat.", NULL, 0, 0);
    }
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
    ui_setting_row rows[6] = {
        { "Model", MODEL_LABELS, s_n_models, mi },
        { "Max tokens", TOKENS, s_n_tokens, ti },
        { "Effort", EFFORTS, 4, ei },
        { "Web search", ONOFF, 2, g_cfg.web_search ? 0 : 1 },
        { "Theme", THEMES, 2, g_cfg.dark_theme ? 1 : 0 },
        { "Save logs", ONOFF, 2, g_cfg.save_logs ? 0 : 1 },
    };
    ui_show_settings(rows, 6);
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
    char err[120] = "";
    bool ok = config_save_settings(err, sizeof(err));
    claude_reconfigure();
    apply_palette();
    ui_init(g_cfg.model);
    ui_force_redraw();
    if (ok) ui_add_message('i', "Settings saved.", NULL, 0, 0);
    else {
        char m[200];
        snprintf(m, sizeof(m), "Settings apply now, but could not be saved: %s", err);
        ui_add_message('e', m, NULL, 0, 0);
    }
    main_log("info", ok ? "settings saved" : "settings save failed");
}

static const char *HELP =
    "Type on the bottom screen, tap Draw (Y) to sketch or Photo (X) for the camera. START or Send sends. "
    "Up/Down and L/R scroll. B deletes, or stops Claude. SELECT: menu (new chat, saved chats, settings, usage).";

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
        // Wi-Fi must be running before TLS setup: mbedTLS gets its entropy
        // from Wifi_Random(), which reads DSWiFi's shared state.
        Wifi_InitDefault(INIT_ONLY | WIFI_ATTEMPT_DSI_MODE);
        start_wifi();
        wifi_started = true;
    }
    ui_add_message('i', APP_NAME " " APP_VERSION " - unofficial Claude client", NULL, 0, 0);

    keysSetRepeat(20, 4);
    cothread_setup_time_slicing(1, 60 * 10);   // ARM9 timer 1 (2 = system counter, 3 = DSWiFi)

    bool tls_ready = false;
    int last_assoc = -1;
    bool was_online = false;
    unsigned long offline_since = 0, last_reconnect = 0;
    bool lid_dark = false;
    while (1) {
        cothread_yield_irq(IRQ_VBLANK);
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
        ui_action_t act = lid ? UI_ACT_NONE : ui_input(&in);

        switch (act) {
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
                claude_reset();
                ui_clear_transcript();
                ui_add_message('i', "New conversation.", NULL, 0, 0);
                main_log("info", "--- new chat ---");
                break;
            case UI_ACT_CAMERA:
                if (!s_worker_running) camera_run();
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
            int a = Wifi_AssocStatus();
            unsigned long now = plat_millis();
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
                            ui_add_message('i', "Connected. Say hi!", NULL, 0, 0);
                            ui_add_message('i', HELP, NULL, 0, 0);
                        } else if (offline_since) {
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
            if (was_online && offline_since && !s_worker_running &&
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
            ui_set_busy(false);
            if (!s_worker_ok && g_claude_net_failure) ui_set_quick_replies(NULL, 0, true);
            enableSleep();
            if (keysHeld() & KEY_LID) {          // the lid was closed during the reply
                if (lid_dark) { powerOn(PM_BACKLIGHT_TOP | PM_BACKLIGHT_BOTTOM); lid_dark = false; }
                systemSleep();
            }
        }

        unsigned long now = plat_millis();
        if (ui_render_top(&s_top, now)) present(&s_scr_top, s_top_px);
        if (ui_render_bottom(&s_bot, now)) present(&s_scr_bot, s_bot_px);
    }
out:
    applog_line("info", "exit");
    Wifi_DisconnectAP();
    Wifi_DisableWifi();
    return 0;
}
