// Renders Claude DS UI scenarios to PNG files (both screens stacked) so the
// layout can be checked on a PC. Usage: ui_preview <out_dir>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../source/palette.h"
#include "../source/photo.h"
#include "../source/png.h"
#include "../source/ui.h"

// minimal platform layer
static unsigned long s_now = 1000;
const char *plat_sd_root(void) { return "./"; }
int plat_battery_percent(bool *c) { *c = false; return 75; }
void plat_wifi_info(char *b, size_t n) { snprintf(b, n, "test"); }
bool plat_confirm(const char *q) { (void)q; return true; }
void plat_status(const char *m) { ui_set_status(m); }
bool plat_cancelled(void) { return false; }
void plat_yield(void) {}
unsigned long plat_millis(void) { return s_now; }
void plat_lock(void) {}
void plat_unlock(void) {}
void plat_transcript(char role, const char *text) { ui_add_message(role, text, NULL, 0, 0); }
static int s_dark;

static uint8_t top_px[SCREEN_W * SCREEN_H], bot_px[SCREEN_W * SCREEN_H];
static fb_t top = { top_px, 0, 0, SCREEN_W, SCREEN_H }, bot = { bot_px, 0, 0, SCREEN_W, SCREEN_H };
static const char *outdir;

static void snap(const char *name)
{
    s_now += 1000;  // force blink/anim redraw
    ui_render_top(&top, s_now);
    ui_render_bottom(&bot, s_now);
    // stack: top, 8px gap, bottom
    static uint8_t both[SCREEN_W * (SCREEN_H * 2 + 8)];
    memcpy(both, top_px, sizeof(top_px));
    memset(both + SCREEN_W * SCREEN_H, C_HEADER, SCREEN_W * 8);
    memcpy(both + SCREEN_W * (SCREEN_H + 8), bot_px, sizeof(bot_px));
    size_t n;
    static uint32_t pal[256];
    for (int i = 0; i < 256; i++)
        pal[i] = i < C_COUNT ? (s_dark ? palette_dark : palette_rgb)[i] : i >= PHOTO_PAL_BASE ? photo_pal_rgb(i - PHOTO_PAL_BASE) : 0;
    uint8_t *png = png_encode_indexed(both, SCREEN_W, SCREEN_H * 2 + 8, 2, pal, 256, &n);
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.png", outdir, name);
    FILE *f = fopen(path, "wb");
    fwrite(png, 1, n, f);
    fclose(f);
    free(png);
    printf("wrote %s\n", path);
}

static void press(uint32_t key)
{
    ui_input_t in = { key, key, key, false, 0, 0, s_now += 16 };
    ui_input(&in);
    ui_input_t up = { 0, 0, 0, false, 0, 0, s_now += 16 };
    ui_input(&up);
}

// An approval dialog only takes an answer after it has been up for a moment.
static void wait_confirm(void)
{
    ui_input_t idle = { 0, 0, 0, false, 0, 0, s_now += 16 };
    ui_input(&idle);
    idle.now_ms = s_now += 800;
    ui_input(&idle);
}

static ui_action_t tap(int x, int y)
{
    ui_action_t a = UI_ACT_NONE;
    for (int i = 0; i < 3; i++) {
        ui_input_t in = { 0, 0, 0, true, x, y, s_now += 16 };
        ui_action_t r = ui_input(&in);
        if (r != UI_ACT_NONE) a = r;
    }
    ui_input_t up = { 0, 0, 0, false, 0, 0, s_now += 16 };
    ui_input(&up);
    return a;
}

static void stroke(const int *pts, int n)
{
    for (int i = 0; i < n; i++) {
        ui_input_t in = { 0, 0, 0, true, pts[i * 2], pts[i * 2 + 1], s_now += 16 };
        ui_input(&in);
        if (i == 0) ui_input(&in);   // first sample is skipped by the UI
    }
    ui_input_t up = { 0, 0, 0, false, 0, 0, s_now += 16 };
    ui_input(&up);
}

// find the on-screen key for a character by scanning taps is overkill: type by
// tapping known key centres of the normal layer
static void type_text(const char *s);

int main(int argc, char **argv)
{
    outdir = argc > 1 ? argv[1] : ".";
    ui_init("claude-opus-5-5");

    ui_set_mode(UIM_CONNECTING, "Searching for access points...\n\nUses the networks saved in System Settings > Internet.");
    snap("01_connecting");

    ui_set_mode(UIM_READY, NULL);
    ui_set_online(true);
    ui_add_message('i', "Claude DS 1.1.0 - connected (192.168.1.40)", NULL, 0, 0);
    ui_add_message('i', "Type below or tap Draw. START sends. Up/Down/L/R scroll. Y switches keyboard/draw.", NULL, 0, 0);
    snap("02_ready_empty");

    ui_add_message('u', "hi! what's on my SD card?", NULL, 0, 0);
    ui_add_message('t', "> list_directory {\"path\":\"/\"}", NULL, 0, 0);
    ui_add_message('c', "Hi Amelia! Your SD card has your ROMs in /roms (NDS, GBA, GB, SNES and more), your favourites in /Favorites and the Pokemon Mystery Dungeon hacks in /PMD. There's 15.1 GB free.\n\nWant me to look at anything in particular?", NULL, 0, 0);
    type_text("Show me my PMD saves");
    snap("03_chat_typing");

    // busy state
    ui_add_message('u', "Show me my PMD saves", NULL, 0, 0);
    ui_clear_input();
    ui_set_busy(true);
    ui_set_status("Running list_directory...");
    snap("04_busy");

    // drawing
    ui_set_busy(false);
    ui_add_message('c', "You have 5 saves in /PMD/saves, the newest is Echoes (yesterday).", NULL, 0, 0);
    press(UIK_Y);
    int smile[] = { 60,40, 62,60, 64,80, 66,100, 70,110 };
    stroke(smile, 5);
    int arc[] = { 100,120, 120,140, 140,148, 160,148, 180,140, 200,120 };
    stroke(arc, 6);
    tap(119, 181);   // blue
    int sq[] = { 150,40, 220,40, 220,90, 150,90, 150,40 };
    stroke(sq, 5);
    snap("05_drawing");

    // sent drawing shows as a thumbnail
    uint8_t thumb[THUMB_W * THUMB_H];
    ui_make_thumb(thumb);
    ui_add_message('u', "what is this?", thumb, THUMB_W, THUMB_H);
    ui_clear_input();
    ui_add_message('c', "A smiley face next to a blue square - nice!", NULL, 0, 0);
    ui_add_message('e', "API error 529 overloaded_error: Overloaded\nAPI busy - try again shortly.", NULL, 0, 0);
    snap("06_thumb_error");

    // scrolled up a bit
    press(UIK_L);
    ui_add_message('c', "(a newer message arrived)", NULL, 0, 0);
    snap("07_scrolled");
    press(UIK_R); press(UIK_R); press(UIK_R);

    ui_set_busy(true);
    ui_confirm_begin("COPY\n/PMD/saves/echoes.sav\n  -> /PMD/saves/echoes-backup.sav");
    snap("08_confirm_locked");           // greyed out: no answer accepted yet
    press(UIK_A);
    printf("confirm result while locked: %d (expect -1)\n", ui_confirm_result());
    tap(60, 150);
    printf("confirm result after an early tap: %d (expect -1)\n", ui_confirm_result());
    wait_confirm();
    snap("08_confirm");
    press(UIK_A);
    printf("confirm result: %d (expect 1)\n", ui_confirm_result());
    ui_confirm_begin("DOWNLOAD (Universal-DB)\nPixel Doodle\nby Thomas Armstrong\nPixelDoodle.nds (394 KB)\nfrom github.com\nsave to /roms/nds/Homebrew/PixelDoodle.nds");
    wait_confirm();
    snap("08b_confirm_download");
    press(UIK_A);
    ui_confirm_begin("ADD DSi MENU ICON\nPixel Doodle by Thomas Armstrong\nlaunches /roms/nds/Homebrew/PixelDoodle.nds\nicon 39 of 39\nadds title/00030004/5651424d\n(changes nothing else)");
    wait_confirm();
    snap("08c_confirm_install");
    press(UIK_A);
    ui_set_busy(false);

    // streaming reply: the Options line is hidden while it arrives
    ui_set_busy(true);
    ui_add_message('u', "Find me a small puzzle game", NULL, 0, 0);
    ui_stream_begin();
    ui_stream_append("Pixel Doodle is not a game, but 2048 DS is a small puzzle game (90 KB, MIT). ");
    ui_stream_append("Want me to download it?\nOptions: Ye");
    snap("12_streaming");
    ui_stream_append("s | No");
    ui_stream_end();
    ui_set_busy(false);
    char qo[3][24] = { "Yes", "No", "Something else" };
    ui_set_quick_replies(qo, 3, false);
    snap("13_quick_replies");
    ui_set_quick_replies(NULL, 0, true);
    ui_add_message('e', "The reply was cut off (connection dropped).", NULL, 0, 0);
    snap("14_retry");
    ui_set_quick_replies(NULL, 0, false);

    // photo: attached, then sent
    {
        static uint8_t rgb[320 * 240 * 3];
        for (int y = 0; y < 240; y++) for (int x = 0; x < 320; x++) {
            uint8_t *p = rgb + (y * 320 + x) * 3;
            int cx = x - 160, cy = y - 120;
            bool disc = cx * cx + cy * cy < 70 * 70;
            p[0] = disc ? 220 : (uint8_t)(60 + y / 3); p[1] = disc ? 150 : (uint8_t)(110 + x / 6); p[2] = disc ? 40 : (uint8_t)(170 - y / 4);
        }
        static uint8_t pt[PHOTO_TW * PHOTO_TH];
        photo_thumb(rgb, 320, 240, pt, PHOTO_TW, PHOTO_TH);
        ui_set_photo(pt);
        ui_set_banner("A: take photo   X: flip camera   B: back");
        snap("15_photo_attached_banner");
        ui_set_banner(NULL);
        ui_add_message('u', "What fruit is this?", pt, PHOTO_TW, PHOTO_TH);
        ui_clear_input();
        ui_add_message('c', "Looks like an orange on a blue table.", NULL, 0, 0);
        snap("16_photo_sent");
    }

    // menu and its screens
    press(UIK_SELECT);
    snap("09_menu");
    press(UIK_B);
    {
        const char *labels[] = { "12-22 11:52 Find me a small puzzle game", "12-22 10:31 what's on my SD card?",
                                 "12-21 21:05 hello", "12-21 20:40 help me back up my saves", "12-21 19:12 test",
                                 "12-20 09:00 older chat" };
        ui_show_chats(labels, 6);
        snap("09b_saved_chats");
        press(UIK_B);
        static const char *models[] = { "Opus 5.5", "Sonnet 5.5", "Haiku 5.5", "Fable 5.2" };
        static const char *tok[] = { "512", "1024", "2048", "4096" };
        static const char *eff[] = { "Default", "Low", "Medium", "High" };
        static const char *onoff[] = { "On", "Off" };
        static const char *th[] = { "Light", "Dark" };
        ui_setting_row rows[6] = { { "Model", models, 4, 0 }, { "Max tokens", tok, 4, 2 }, { "Effort", eff, 4, 0 },
                                   { "Web search", onoff, 2, 0 }, { "Theme", th, 2, 0 }, { "Save logs", onoff, 2, 0 } };
        ui_show_settings(rows, 6);
        press(UIK_DOWN); press(UIK_RIGHT);
        snap("09c_settings");
        printf("setting row1 after RIGHT: %d (expect 3)\n", ui_setting_value(1));
        press(UIK_B);
        ui_show_info("Usage and cost", "This session: 18200 in, 96000 cached, 2400 out, 2 searches - about $0.162\n"
                     "Today: 40100 in, 210000 cached, 5100 out, 3 searches - about $0.342\n\n"
                     "List-price estimate for claude-opus-5-5; the Claude Console shows the real bill.");
        snap("09d_usage");
        press(UIK_A);
    }
    // dark theme
    s_dark = 1;
    snap("20_dark_chat");
    press(UIK_SELECT);
    snap("21_dark_menu");
    press(UIK_B);
    s_dark = 0;

    ui_set_mode(UIM_SETUP, "No API key in sd:/_nds/claude/config.ini\n\nCopy config.ini.example to config.ini on your PC and paste your key after api_key=");
    snap("10_setup");
    ui_set_mode(UIM_WIFI_FAIL, "Check that a connection is set up in System Settings > Internet and that the router is in range.");
    snap("11_wifi_fail");
    return 0;
}

// Tap the keys of the normal layer: rows of characters as laid out in ui.c.
static void type_text(const char *s)
{
    static const char *rows[4] = { "1234567890", "qwertyuiop'-", "asdfghjkl!", "\x01zxcvbnm,.?" };
    for (; *s; s++) {
        char c = *s;
        bool upper = c >= 'A' && c <= 'Z';
        if (upper) { c = (char)(c + 32); tap(20, 77 + 3 * 23 + 11); }   // shift
        if (c == ' ') { tap(128, 77 + 4 * 23 + 11); continue; }
        for (int r = 0; r < 4; r++) {
            const char *p = strchr(rows[r], c);
            if (!p) continue;
            int i = (int)(p - rows[r]);
            // approximate key centres: each unit ~20px; row 3 starts after a 2-unit shift
            int units = r == 3 ? 12 : 12;
            (void)units;
            int x = 2 + i * 21 + 10;
            if (r == 3) x = 2 + 41 + (i - 1) * 21 + 10;
            tap(x, 77 + r * 23 + 11);
            break;
        }
    }
}
