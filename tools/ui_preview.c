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

// Swipes over the letters of a word like a stylus would (6 pixels per frame); lift = false keeps it down.
static void swipe_word(const char *w, bool lift)
{
    static const char *rows[3] = { "qwertyuiop", "asdfghjkl", "zxcvbnm" };
    int px = -1, py = 0;
    for (; *w; w++) for (int r = 0; r < 3; r++) {
        const char *p = strchr(rows[r], *w);
        if (!p) continue;
        int x = (r == 2 ? 43 : 2) + (int)(p - rows[r]) * 21 + 10, y = 77 + (r + 1) * 23 + 11;
        int st = px < 0 ? 3 : (abs(x - px) + abs(y - py)) / 6 + 1;
        if (px < 0) { px = x; py = y; }
        for (int i = 1; i <= st; i++) {
            ui_input_t in = { 0, 0, 0, true, px + (x - px) * i / st, py + (y - py) * i / st, s_now += 16 };
            ui_input(&in);
        }
        px = x; py = y;
    }
    if (!lift) return;
    ui_input_t up = { 0, 0, 0, false, 0, 0, s_now += 16 };
    ui_input(&up);
}
static void check(const char *what, int got, int want) { printf("%s: %d %s\n", what, got, got == want ? "ok" : "WRONG"); }
static void expect(const char *what, const char *text) { printf("%s: %s%s\n", what, strcmp(ui_get_text(), text) ? "WRONG " : "ok", strcmp(ui_get_text(), text) ? ui_get_text() : ""); }

int main(int argc, char **argv)
{
    outdir = argc > 1 ? argv[1] : ".";
    ui_init("claude-opus-5-5");

    snap("00_title");
    press(UIK_DOWN); snap("00b_title_load");
    { ui_input_t in = { UIK_A, UIK_A, UIK_A, false, 0, 0, s_now += 16 }; printf("title load: %s\n", ui_input(&in) == UI_ACT_OPEN_CHATS ? "ok" : "WRONG"); }
    printf("title new: %s\n", tap(100, 30) == UI_ACT_NEWCHAT ? "ok" : "WRONG");
    ui_leave_title();
    ui_set_mode(UIM_CONNECTING, "Searching for access points...\n\nUses the networks saved in System Settings > Internet.");
    snap("01_connecting");

    ui_set_mode(UIM_READY, NULL);
    ui_set_online(true);
    ui_add_message('i', "Claude DS 1.1.0 - connected (192.168.1.40)", NULL, 0, 0);
    ui_add_message('i', "Type below or tap Draw. START sends. Up/Down/L/R scroll. Y switches keyboard/draw.", NULL, 0, 0);
    snap("02_ready_empty");

    ui_add_message('u', "hi! what's on my SD card?", NULL, 0, 0);
    ui_add_message('t', "> list_directory {\"path\":\"/\"}", NULL, 0, 0);
    ui_add_message('c', "Hi Robin! Your SD card has your ROMs in /roms (NDS, GBA, GB, SNES and more), your favourites in /Favorites and the Pokemon Mystery Dungeon hacks in /PMD. There's 15.1 GB free.\n\nWant me to look at anything in particular?", NULL, 0, 0);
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
    check("confirm result while locked", ui_confirm_result(), -1);
    tap(60, 150);
    check("confirm result after an early tap", ui_confirm_result(), -1);
    wait_confirm();
    snap("08_confirm");
    press(UIK_A);
    check("confirm result", ui_confirm_result(), 1);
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

    // warning for downloads from any site
    ui_set_busy(true);
    ui_confirm_risky_begin("SITE: files.example.org\nSAVE AS: /downloads/tools/SuperGame-v1.2.nds\nThis is a PROGRAM nobody has checked. Once started it can read, change or erase the whole SD card, including your API key.\nADDRESS: /releases/2024/SuperGame-v1.2.nds\nClaude says: the game you asked for, from its author's site");
    snap("17_risk_locked");
    wait_confirm();
    press(UIK_X);
    check("risky result while locked", ui_confirm_result(), -1);
    s_now += 1500; wait_confirm();
    snap("17_risk");
    press(UIK_A);
    check("risky result after A", ui_confirm_result(), -1);
    press(UIK_X);
    check("risky result after X", ui_confirm_result(), 1);
    ui_set_busy(false);

    // Text that does not fit: the dialog says so and scrolls (D-pad and stylus), also while locked.
    {
        char q[1200];
        int o = snprintf(q, sizeof(q), "RUN PROGRAM written by Claude\nIt creates:");
        for (int i = 0; i < 8; i++) o += snprintf(q + o, sizeof(q) - (size_t)o, "\n/downloads/a folder with a long name/result number %d.bin", i + 1);
        snprintf(q + o, sizeof(q) - (size_t)o, "\n(only new files; it can touch nothing else)\nName: split.c");
        ui_set_busy(true);
        ui_confirm_begin(q);
        press(UIK_DOWN); snap("24_long_locked");
        wait_confirm();
        for (int i = 0; i < 12; i++) press(UIK_DOWN);
        snap("24b_long_end");
        tap(100, 130); snap("24c_long_top");                // the "more" line: from the end back to the top
        tap(100, 130);
        for (int i = 0; i < 3; i++) press(UIK_UP);
        check("still waiting after scrolling", ui_confirm_result(), -1);
        press(UIK_A);
        check("answer after scrolling", ui_confirm_result(), 1);
        ui_confirm_risky_begin(q);
        press(UIK_DOWN); snap("24d_long_risk");
        s_now += 1500; wait_confirm();
        press(UIK_B);
        check("risky, B after scrolling", ui_confirm_result(), 0);
        ui_set_busy(false);
        ui_show_info("Voice input", "stt_url must start with https:// (or http:// for a computer in your own network)\n\nClaude's API takes no audio, so a speech service turns it into text first. "
                     "On a PC, add its address and your key for it to config.ini (stt_url, stt_key); config.ini.example shows how. "
                     "Your recordings are sent to that service.");
        press(UIK_DOWN); press(UIK_DOWN); snap("25_info_long");
        press(UIK_A);
    }

    // D-pad typing, cursor by stylus and D-pad
    type_text("hello world this is a longer line that needs to wrap around in the box");
    tap(8 + 6 * 5, 28);                                   // after "hello"
    type_text(",");
    snap("18_cursor_stylus");
    printf("cursor by stylus: %s\n", strncmp(ui_get_text(), "hello, world", 12) ? "WRONG" : "ok");
    press(UIK_RIGHT);                                     // shows the highlight on g
    press(UIK_A); press(UIK_RIGHT); press(UIK_A);
    snap("18b_dpad_keys");
    printf("d-pad keys: %s\n", strncmp(ui_get_text(), "hello,gh world", 14) ? "WRONG" : "ok");
    press(UIK_B); press(UIK_B);
    press(UIK_UP); press(UIK_UP); press(UIK_UP);          // into the text box
    press(UIK_LEFT); press(UIK_B); press(UIK_DOWN);
    snap("18c_dpad_text");
    printf("d-pad cursor: %s\n", strncmp(ui_get_text(), "hell, world", 11) ? "WRONG" : "ok");
    ui_insert_text("  spoken words\n");
    printf("insert: %s\n", strstr(ui_get_text(), " spoken words ") ? "ok" : "WRONG");
    ui_clear_input();
    // swipe typing: a space follows each word
    tap(20, 77 + 3 * 23 + 11);                            // shift
    swipe_word("hello", true); expect("swipe", "Hello ");
    swipe_word("there", true); expect("swipe 2", "Hello there ");
    snap("23_swipe_guesses");
    swipe_word("world", false); snap("23b_swiping");
    { ui_input_t up = { 0, 0, 0, false, 0, 0, s_now += 16 }; ui_input(&up); }
    expect("swipe 3", "Hello there world ");
    press(UIK_B); expect("undo a swipe", "Hello there ");
    press(UIK_B); press(UIK_B); expect("then letters", "Hello ther");
    type_text("e s"); expect("taps after", "Hello there s");
    ui_clear_input();
    swipe_word("dont", true); expect("apostrophe", "don't ");
    ui_clear_input();
    swipe_word("to", true); tap(20, 68); expect("other guess", "too ");
    tap(20, 68); expect("and back", "to ");
    swipe_word("hello", true); expect("next word after another guess", "to hello ");
    press(UIK_B); expect("undo only that one", "to ");
    ui_clear_input();
    // what is typed right after a swiped word
    static const char *after[][2] = { { ".", "hello. " }, { ",", "hello, " }, { "?", "hello? " }, { " ", "hello " }, { "  ", "hello  " },
        { "-", "hello-" }, { "'s", "hello's" }, { " -", "hello -" }, { "x", "hello x" }, { "...", "hello... " }, { "\"", "hello \"" }, { ".x", "hello. x" } };
    for (size_t i = 0; i < sizeof(after) / sizeof(after[0]); i++) {
        swipe_word("hello", true); type_text(after[i][0]); expect("after a swipe", after[i][1]);
        ui_clear_input();
    }
    type_text("\""); swipe_word("hello", true); type_text("\""); expect("quotes", "\"hello\" ");
    swipe_word("there", true); expect("a word after quotes", "\"hello\" there ");
    ui_clear_input();
    swipe_word("hello", true); tap(240, 77 + 2 * 23 + 11); expect("enter after a swipe", "hello\n");
    swipe_word("there", true); expect("on the next line", "hello\nthere ");
    ui_clear_input();
    type_text("a b"); tap(8 + 6 * 2, 28);                // before the b
    swipe_word("hello", true); expect("in the middle", "a hello b"); 
    type_text("x"); expect("and on", "a hello xb");
    ui_clear_input();
    // symbols: every printable ASCII character can be typed
    {
        bool have[128] = { false };
        const int KX = 20, KY = 180, PX = 20, PY = 77 + 2 * 28 + 14;      // the keys that switch pages
        for (int page = 0; page < 4; page++) {      // letters, letters with Shift, ?123, =\<
            if (page == 2) tap(KX, KY);
            if (page == 3) tap(PX, PY);
            for (int y = 80; y < 190; y += 9) for (int x = 6; x < 252; x += 9) {
                if (page < 2 ? y > 77 + 3 * 23 && x < 44 : (y > 160 && x < 44) || (y > 131 && y < 163 && x < 62)) continue;     // Shift and the switches
                if (y > 160 && x > 190) continue;                         // Send
                if (page == 1) tap(20, 77 + 3 * 23 + 11);
                tap(x, y);
                const char *t = ui_get_text();
                if (*t) have[t[strlen(t) - 1] & 127] = true;
                ui_clear_input();
                if (page == 1) { tap(100, 77 + 3 * 23 + 11); ui_clear_input(); }      // uses up Shift if it is still on
            }
            if (page == 0) snap("26_keys_abc");
            if (page == 1) { tap(20, 77 + 3 * 23 + 11); snap("26b_keys_shift"); tap(20, 77 + 3 * 23 + 11); }
            if (page == 2) snap("26c_keys_123");
            if (page == 3) snap("26d_keys_more");
        }
        char miss[128]; int n = 0;
        for (int c = 32; c < 127; c++) if (!have[c]) miss[n++] = (char)c;
        miss[n] = 0;
        printf("all characters: %s%s\n", n ? "WRONG, missing " : "ok", miss);
        tap(KX, KY);                                // back to the letters
        type_text("ab"); expect("letters again", "ab");
        ui_clear_input();
        tap(20, 77 + 3 * 23 + 11); tap(20, 77 + 3 * 23 + 11);       // Shift twice: Caps Lock, for letters only
        type_text("hello, world. 123-'"); snap("26e_caps"); expect("caps lock", "HELLO, WORLD. 123-'");
        tap(20, 77 + 3 * 23 + 11); type_text("A1"); expect("caps lock off", "HELLO, WORLD. 123-'A1");
        // the same with the D-pad: from the letters to the symbols and back
        for (int i = 0; i < 5; i++) press(UIK_DOWN);
        for (int i = 0; i < 5; i++) { snap("27_dpad_symbols"); press(UIK_LEFT); }
        ui_clear_input();
    }
    ui_mic_show(UI_MIC_LISTEN, 11, 4, 30);
    snap("19_mic");
    ui_mic_show(UI_MIC_OFF, 0, 0, 0);
    // random input: the cursor and text must stay consistent
    srand(3);
    for (int i = 0; i < 200000; i++) {
        uint32_t k = rand() % 3 ? 0 : 1u << (rand() % 12);
        if (k & (UIK_X | UIK_START | UIK_SELECT | UIK_Y)) k = 0;
        bool t = rand() % 4 != 0;
        ui_input_t in = { k, k, k, t, rand() % 256, rand() % 8 ? 18 + rand() % 174 : 30, s_now += 16 };
        ui_input(&in);
        if (i % 40 == 0) swipe_word((const char *[]){ "hello", "to", "zebra", "qpqpqp", "it" }[rand() % 5], rand() % 2);
        if (i % 500 == 0) ui_insert_text("some words that wrap over the end of the line and\nmore");
        if (i % 16 == 0) ui_render_bottom(&bot, s_now);
        if (strlen(ui_get_text()) > UI_INPUT_MAX) { printf("TEXT TOO LONG\n"); break; }
        if (i % 9000 == 0) ui_clear_input();
    }
    { ui_input_t up = { 0, 0, 0, false, 0, 0, s_now += 16 }; ui_input(&up); }
    for (int i = 0; i < 3; i++) press(UIK_B);
    ui_clear_input();
    tap(30, 8);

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

        printf("photo tab: %s\n", tap(100, 8) == UI_ACT_NONE ? "ok" : "WRONG");
        snap("28_photo_menu");
        printf("camera: %s\n", tap(100, 54) == UI_ACT_CAMERA ? "ok" : "WRONG");
        ui_set_photo(pt); tap(100, 8); snap("28b_photo_menu_attached");
        tap(100, 102); check("remove the photo", ui_has_photo(), 0);
        tap(100, 8); press(UIK_DOWN);
        { ui_input_t in = { UIK_A, UIK_A, UIK_A, false, 0, 0, s_now += 16 }; printf("choose: %s\n", ui_input(&in) == UI_ACT_OPEN_PHOTOS ? "ok" : "WRONG"); }
        static uint8_t cell[GRID_TW * GRID_TH];
        photo_thumb(rgb, 320, 240, cell, GRID_TW, GRID_TH);
        ui_show_photos(14);
        for (int k = 0, i; (i = ui_photo_wanted()) >= 0; k++) {
            char nm[32];
            if (k == 4) snap("29_photos_loading");
            snprintf(nm, sizeof(nm), "HNI_%04d.JPG", 14 - i);
            ui_photo_cell(i, nm, i == 2 ? NULL : cell);
        }
        press(UIK_RIGHT); press(UIK_DOWN); snap("29b_photos");
        press(UIK_DOWN); check("next page by D-pad", ui_photo_wanted(), 6);
        tap(100, 175); check("next page by touch", ui_photo_wanted(), 12);
        press(UIK_RIGHT); press(UIK_RIGHT); press(UIK_DOWN); snap("29c_photos_last");
        { ui_input_t in = { UIK_A, UIK_A, UIK_A, false, 0, 0, s_now += 16 }; printf("pick: %s\n", ui_input(&in) == UI_ACT_PICK_PHOTO && ui_selected_photo() == 13 ? "ok" : "WRONG"); }
        ui_show_photos(14);
        printf("pick by touch: %s\n", tap(200, 120) == UI_ACT_PICK_PHOTO && ui_selected_photo() == 5 ? "ok" : "WRONG");
        ui_show_photos(2);
        printf("empty cell: %s\n", tap(200, 120) == UI_ACT_NONE ? "ok" : "WRONG");
        for (int i = 0; i < 9; i++) press(1u << (8 + i % 4));
        press(UIK_B); check("closed", ui_photo_wanted(), -1);
    }

    // menu and its screens
    press(UIK_SELECT);
    snap("09_menu");
    press(UIK_B);
    ui_set_session(true, false);
    printf("save: %s\n", tap(180, 8) == UI_ACT_SAVE_CHAT ? "ok" : "WRONG");
    press(UIK_SELECT); press(UIK_DOWN); press(UIK_A);           // New session with unsaved text
    snap("09e_leave");
    printf("don't save: %s\n", tap(100, 120) == UI_ACT_NEWCHAT ? "ok" : "WRONG");
    press(UIK_SELECT); press(UIK_DOWN); press(UIK_A);
    printf("save first: %s\n", tap(60, 150) == UI_ACT_SAVE_LEAVE && ui_leave_action() == UI_ACT_NEWCHAT ? "ok" : "WRONG");
    ui_set_session(true, true);
    snap("09f_saved");
    press(UIK_SELECT);
    printf("saved, new: %s\n", tap(100, 68) == UI_ACT_NEWCHAT ? "ok" : "WRONG");
    {
        const char *labels[] = { "12-22 11:52 Find me a small puzzle game", "12-22 10:31 what's on my SD card?",
                                 "12-21 21:05 hello", "12-21 20:40 help me back up my saves", "12-21 19:12 test",
                                 "12-20 09:00 older chat" };
        ui_show_chats(labels, 6);
        snap("09b_saved_chats");
        press(UIK_DOWN); press(UIK_X); snap("09g_delete");
        press(UIK_B); tap(230, 52);
        printf("delete: %s\n", tap(60, 150) == UI_ACT_DELETE_CHAT && ui_selected_chat() == 0 ? "ok" : "WRONG");
        ui_show_chats(labels, 6);
        press(UIK_B);
        static const char *models[] = { "Opus 5.5", "Sonnet 5.5", "Haiku 5.5", "Fable 5.2" };
        static const char *tok[] = { "512", "1024", "2048", "4096" };
        static const char *eff[] = { "Default", "Low", "Medium", "High" };
        static const char *onoff[] = { "On", "Off" };
        static const char *th[] = { "Light", "Dark" };
        ui_setting_row rows[8] = { { "Model", models, 4, 0 }, { "Max tokens", tok, 4, 2 }, { "Effort", eff, 4, 0 },
                                   { "Web search", onoff, 2, 0 }, { "Theme", th, 2, 0 }, { "Save logs", onoff, 2, 0 },
                                   { "Music", onoff, 2, 0 }, { "Music volume", eff, 4, 1 } };
        ui_show_settings(rows, 8);
        press(UIK_DOWN); press(UIK_RIGHT);
        snap("09c_settings");
        check("setting row1 after RIGHT", ui_setting_value(1), 3);
        press(UIK_B);
        ui_show_info("Usage and cost", "This session: 18200 in, 96000 cached, 2400 out, 2 searches - about $0.162\n"
                     "Today: 40100 in, 210000 cached, 5100 out, 3 searches - about $0.342\n\n"
                     "List-price estimate for claude-opus-5-5; the Claude Console shows the real bill.");
        snap("09d_usage");
        press(UIK_A);
    }
    // dark theme
    s_dark = 1;
    ui_show_title(); snap("22_dark_title"); ui_leave_title();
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
    static const char *rows[4] = { "1234567890", "qwertyuiop-=", "asdfghjkl'\"", "\x01zxcvbnm,.?" };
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
