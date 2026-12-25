// Claude DS user interface: see ui.h.
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "font.h"
#include "palette.h"
#include "platform.h"
#include "textutil.h"
#include "swipe.h"
#include "ui.h"

// ---------------------------------------------------------------- layout constants
#define HEADER_H    16
#define VIEW_Y      HEADER_H
#define VIEW_H      (SCREEN_H - HEADER_H)
#define BUB_PAD     5
#define MSG_GAP     6
#define LINE_H      FONT_HEIGHT
#define CLAUDE_COLS 38
#define USER_COLS   33
#define PLAIN_COLS  40
#define SCROLL_X    251

#define TAB_H       18
#define BOX_Y       20
#define BOX_H       54
#define BOX_LINES   4
#define BOX_COLS    40
#define KB_Y        77
#define KEY_H       22
#define KEY_GAP     1
#define CANVAS_X    4
#define CANVAS_Y    20
#define TOOL_Y      171
#define TOOL_H      20

// ---------------------------------------------------------------- transcript
typedef struct {
    char role;
    char **lines;
    int nlines;
    int bub_w;       // bubble width (bubble roles)
    int h;           // total height incl. gap
    uint8_t *thumb;  // palette indices
    int tw, th;
    size_t bytes;
} tmsg_t;

static tmsg_t *s_msgs;
static int s_nmsgs, s_capmsgs;
static size_t s_total_bytes;
static int s_content_h;          // sum of message heights
static int s_scroll;             // pixels scrolled up from the bottom
static bool s_new_below;
static char s_status[80];
static char s_model[24];
static tmsg_t s_stream;          // Claude bubble being streamed (not yet in s_msgs)
static bool s_streaming;
static char *s_stream_raw;
static size_t s_stream_len, s_stream_cap;
static char s_banner[80];

// ---------------------------------------------------------------- state
static ui_mode_t s_mode = UIM_CONNECTING;
static char s_mode_text[300];
static bool s_busy, s_online;
static bool s_title = true;              // title screen (hides everything but a setup message)
static bool s_has_session, s_session_saved;
static ui_action_t s_leave;              // what to do once an unsaved session may go
static bool title_on(void) { return s_title && s_mode != UIM_SETUP; }
static bool ready(void) { return s_mode == UIM_READY && !s_title; }
static bool s_top_dirty = true, s_bot_dirty = true;
static unsigned long s_last_header_ms, s_last_anim_top, s_last_anim_bot;

enum { TAB_KEYS, TAB_DRAW };
static char s_qr[3][24];
static int s_nqr;
static bool s_qr_retry;
static uint8_t s_photo[PHOTO_TW * PHOTO_TH];
static bool s_has_photo;
static int s_tab = TAB_KEYS;

static char s_text[UI_INPUT_MAX + 1];
static int s_text_len, s_cur;        // length and cursor position
static int s_first_line;             // first visible line of the text box
static unsigned long s_blink_ms;     // the cursor is solid right after it moved
// D-pad focus on the keyboard tab: hidden until the D-pad is used, then a key, or
// the text box (which moves the cursor, or picks a quick reply).
enum { FOCUS_NONE, FOCUS_KEYS, FOCUS_TEXT };
static int s_focus = FOCUS_NONE, s_fkey = 27, s_qr_cur;
static bool s_shift, s_caps;
enum { LAYER_ABC, LAYER_123, LAYER_MORE, LAYERS };       // letters, then two pages of symbols
static int s_layer = LAYER_ABC;

// Swipe typing: a stylus stroke from letter to letter. The first letter is typed as
// soon as it is touched and taken back when the touch turns out to be a stroke.
static swipe_pt s_stroke[SWIPE_POINTS];
static int s_nstroke;
static swipe_pt s_pending;           // newest point, kept back: the last one before lifting is often wild
static bool s_swiping, s_typed_first, s_first_shift;
static int s_first_code, s_first_at, s_first_len;       // cursor and text length after typing it
// The word just swiped, while it can still be swapped for another guess.
static char s_guess[SWIPE_BEST][SWIPE_WORD];
static int s_nguess, s_word_at, s_word_len, s_word_lead, s_word_trail;     // lead, trail: spaces put around it
static bool s_auto_space;            // the space before the cursor was put there after a swiped word
static int box_lines(void);
static unsigned long s_shift_ms;

static uint8_t s_canvas[CANVAS_W * CANVAS_H];
static bool s_has_drawing;
enum { TOOL_PEN, TOOL_ERASER };
static int s_tool = TOOL_PEN, s_pen_color = 1, s_pen_big;
static int s_last_cx = -1, s_last_cy = -1, s_touch_frames;

enum { DLG_NONE, DLG_CONFIRM, DLG_LEAVE, DLG_MENU, DLG_CHATS, DLG_SETTINGS, DLG_INFO, DLG_RISK, DLG_MIC, DLG_DELETE, DLG_PHOTO, DLG_GRID };
static int s_dialog = DLG_NONE;
static char s_dialog_text[PLAT_CONFIRM_MAX];
static int s_dlg_top, s_dlg_lines;     // long dialog text: first line shown, number of lines
static char s_info_title[40];
static int s_list_cur;               // D-pad position in the menu and the chat list
static int s_mic_state, s_mic_level, s_mic_secs, s_mic_max;
#define MAX_CHATS 30
#define CHATS_PER_PAGE 5
static char s_chat_labels[MAX_CHATS][48];
static int s_nchats, s_chat_page, s_chat_sel = -1;
// Photo picker: the previews of the page shown
#define GRID_CELLS 6
#define GRID_COLS 3
static struct { bool known, bad; char name[13]; uint8_t px[GRID_TW * GRID_TH]; } s_cell[GRID_CELLS];
static int s_nphotos, s_grid_page, s_photo_sel = -1;
#define MAX_SET 8
static ui_setting_row s_set[MAX_SET];
static int s_nset, s_set_cursor;
static volatile int s_confirm_answer = -1;
// An approval dialog can appear while the user is typing. It only accepts an
// answer once it has been on screen for a moment and the stylus and the A/B
// buttons have been released, so a keystroke already under way cannot approve it.
#define CONFIRM_ARM_MS 700
#define RISK_ARM_MS 2000
static volatile bool s_confirm_armed, s_confirm_timed;
static unsigned long s_confirm_ms;      // input clock when the dialog was first seen by ui_input

// touch tracking for buttons/keys
static int s_pressed = -1;           // id of the key/button under the stylus
static unsigned long s_press_ms, s_repeat_ms;
static bool s_touch_prev;

// ---------------------------------------------------------------- keyboard layout
enum { K_BKSP = -1, K_ENTER = -2, K_SHIFT = -3, K_SYM = -4, K_SEND = -5, K_PAGE = -6 };
typedef struct { int code; const char *label; int units2; } kdef_t;   // units2 = width in half-units
typedef struct { int code; const char *label; int x, y, w, h; } ukey_t;

#define KC(c) { c, NULL, 2 }
#define ROWS 5
// Letters: around them only keys that a normal (ANSI) keyboard has, too. Shift works as it does there: 1 -> !
static const kdef_t kb_abc[ROWS][13] = {
    { KC('1'),KC('2'),KC('3'),KC('4'),KC('5'),KC('6'),KC('7'),KC('8'),KC('9'),KC('0'),{K_BKSP,"<--",4},{0,0,0} },
    { KC('q'),KC('w'),KC('e'),KC('r'),KC('t'),KC('y'),KC('u'),KC('i'),KC('o'),KC('p'),KC('-'),KC('='),{0,0,0} },
    { KC('a'),KC('s'),KC('d'),KC('f'),KC('g'),KC('h'),KC('j'),KC('k'),KC('l'),KC('\''),KC('"'),{K_ENTER,"",2},{0,0,0} },
    { {K_SHIFT,"Shift",4},KC('z'),KC('x'),KC('c'),KC('v'),KC('b'),KC('n'),KC('m'),KC(','),KC('.'),KC('?'),{0,0,0} },
    { {K_SYM,"?123",4},KC('/'),{' ',"",10},KC(';'),{K_SEND,"Send",6},{0,0,0} },
};
// Symbols: two pages arranged like Gboard's, with fewer and larger keys.
static const kdef_t kb_123[ROWS][13] = {
    { KC('1'),KC('2'),KC('3'),KC('4'),KC('5'),KC('6'),KC('7'),KC('8'),KC('9'),KC('0'),{K_BKSP,"<--",4},{0,0,0} },
    { KC('@'),KC('#'),KC('$'),KC('_'),KC('&'),KC('-'),KC('+'),KC('('),KC(')'),KC('/'),{0,0,0} },
    { {K_PAGE,"=\\<",4},KC('*'),KC('"'),KC('\''),KC(':'),KC(';'),KC('!'),KC('?'),{K_ENTER,"Enter",4},{0,0,0} },
    { {K_SYM,"abc",4},KC(','),{' ',"",10},KC('.'),{K_SEND,"Send",6},{0,0,0} },
};
static const kdef_t kb_more[ROWS][13] = {
    { KC('1'),KC('2'),KC('3'),KC('4'),KC('5'),KC('6'),KC('7'),KC('8'),KC('9'),KC('0'),{K_BKSP,"<--",4},{0,0,0} },
    { KC('~'),KC('`'),KC('|'),KC('^'),KC('='),KC('{'),KC('}'),KC('\\'),{0,0,0} },
    { {K_PAGE,"?123",4},KC('%'),KC('['),KC(']'),KC('<'),KC('>'),{K_ENTER,"Enter",4},{0,0,0} },
    { {K_SYM,"abc",4},KC(','),{' ',"",10},KC('.'),{K_SEND,"Send",6},{0,0,0} },
};
static ukey_t s_keys[LAYERS][56];
static int s_nkeys[LAYERS];

static void layout_keys(void)
{
    static const kdef_t (*const layers[LAYERS])[13] = { kb_abc, kb_123, kb_more };
    for (int layer = 0; layer < LAYERS; layer++) {
        const kdef_t (*rows)[13] = layers[layer];
        int n = 0, nrows = 0;
        while (nrows < ROWS && rows[nrows][0].units2) nrows++;
        for (int r = 0; r < nrows; r++) {
            int count = 0, units = 0;
            while (rows[r][count].units2) { units += rows[r][count].units2; count++; }
            int avail = 252 - (count - 1) * KEY_GAP;
            int x = 2, acc = 0;
            // All layers fill the same area.
            int all = ROWS * KEY_H + (ROWS - nrows) * KEY_GAP, y = KB_Y + all * r / nrows + r * KEY_GAP;
            for (int i = 0; i < count; i++) {
                acc += rows[r][i].units2;
                int xend = 2 + (avail * acc) / units + i * KEY_GAP;
                ukey_t *k = &s_keys[layer][n++];
                k->code = rows[r][i].code;
                k->label = rows[r][i].label;
                k->x = x;
                k->y = y;
                k->w = xend - x;
                k->h = KB_Y + all * (r + 1) / nrows + r * KEY_GAP - y;
                x = xend + KEY_GAP;
            }
        }
        s_nkeys[layer] = n;
    }
    swipe_pt c[26] = {0};
    for (int i = 0; i < s_nkeys[0]; i++) {
        const ukey_t *k = &s_keys[0][i];
        if (k->code >= 'a' && k->code <= 'z') c[k->code - 'a'] = (swipe_pt){ (int16_t)(k->x + k->w / 2), (int16_t)(k->y + k->h / 2) };
    }
    swipe_keys(c);
}

// The character a key types now, with Shift. Caps Lock is only for letters, as on a PC.
static int key_char(const ukey_t *k)
{
    static const char shifted[] = "1!2@3#4$5%6^7&8*9(0)-_=+,<.>/?;:";
    int c = k->code;
    if (c >= 'a' && c <= 'z') return s_shift || s_caps ? c - 32 : c;
    if (s_shift && !s_caps && s_layer == LAYER_ABC)
        for (const char *p = shifted; *p; p += 2) if (*p == c) return p[1];
    return c;
}

// Another page of keys. The D-pad stays on the key that switched.
static void set_layer(int layer, int code)
{
    s_layer = layer;
    for (int i = 0; i < s_nkeys[layer]; i++) if (s_keys[layer][i].code == code) s_fkey = i;
}

// ---------------------------------------------------------------- buttons (ids >= 1000)
enum {
    B_TAB_KEYS = 1000, B_TAB_DRAW, B_TAB_PHOTO, B_TAB_MIC, B_SAVE, B_MENU, B_STOP,
    B_PEN, B_ERASER, B_SIZE, B_COLOR0, B_COLOR1, B_COLOR2, B_COLOR3, B_CLEAR, B_DRAW_SEND,
    B_DLG_YES, B_DLG_NO, B_DLG_DROP, B_RETRY,
    B_M_SAVE, B_M_NEW, B_M_CHATS, B_M_SETTINGS, B_M_USAGE, B_M_TITLE, B_M_CLOSE,
    B_T_NEW, B_T_CHATS, B_T_SETTINGS,
    B_DEL0, B_DEL1, B_DEL2, B_DEL3, B_DEL4,
    B_LIST0, B_LIST1, B_LIST2, B_LIST3, B_LIST4, B_PREV, B_NEXT, B_BACK,
    B_SET0, B_SET1, B_SET2, B_SET3, B_SET4, B_SET5, B_SET6, B_SET7, B_SET_SAVE, B_SET_CANCEL,
    B_DLG_MORE, B_RISK_MORE, B_INFO_OK, B_RISK_NO, B_RISK_YES, B_MIC_DONE, B_MIC_CANCEL,
    B_P_CAMERA, B_P_PICK, B_P_REMOVE, B_P_CLOSE,
    B_CELL0, B_CELL1, B_CELL2, B_CELL3, B_CELL4, B_CELL5, B_G_PREV, B_G_NEXT, B_G_BACK,
    B_QR0 = 1100, B_QR1, B_QR2, B_QR3,     // dynamic rectangles (see qr_rect)
    B_GUESS0 = 1110, B_GUESS1, B_GUESS2,   // other words for a swipe (see guess_rect)
};
typedef struct { int id, x, y, w, h; } btn_t;
static const btn_t s_btns[] = {
    { B_TAB_KEYS, 2, 1, 36, 16 }, { B_TAB_DRAW, 40, 1, 38, 16 }, { B_TAB_PHOTO, 80, 1, 42, 16 },
    { B_TAB_MIC, 124, 1, 28, 16 }, { B_SAVE, 160, 1, 46, 16 }, { B_MENU, 210, 1, 44, 16 }, { B_STOP, 184, 1, 70, 16 },
    { B_PEN, 2, TOOL_Y, 28, TOOL_H }, { B_ERASER, 32, TOOL_Y, 36, TOOL_H }, { B_SIZE, 70, TOOL_Y, 22, TOOL_H },
    { B_COLOR0, 95, TOOL_Y, 16, TOOL_H }, { B_COLOR1, 113, TOOL_Y, 16, TOOL_H },
    { B_COLOR2, 131, TOOL_Y, 16, TOOL_H }, { B_COLOR3, 149, TOOL_Y, 16, TOOL_H },
    { B_CLEAR, 168, TOOL_Y, 36, TOOL_H }, { B_DRAW_SEND, 206, TOOL_Y, 48, TOOL_H },
    { B_DLG_YES, 22, 146, 100, 24 }, { B_DLG_NO, 134, 146, 100, 24 }, { B_DLG_DROP, 22, 110, 212, 24 },
    { B_RETRY, 78, 140, 100, 24 },
    { B_M_SAVE, 40, 41, 176, 17 }, { B_M_NEW, 40, 60, 176, 17 }, { B_M_CHATS, 40, 79, 176, 17 }, { B_M_SETTINGS, 40, 98, 176, 17 },
    { B_M_USAGE, 40, 117, 176, 17 }, { B_M_TITLE, 40, 136, 176, 17 }, { B_M_CLOSE, 78, 157, 100, 18 },
    { B_T_NEW, 34, 18, 188, 26 }, { B_T_CHATS, 34, 50, 188, 26 }, { B_T_SETTINGS, 34, 82, 188, 26 },
    { B_LIST0, 16, 42, 202, 20 }, { B_LIST1, 16, 63, 202, 20 }, { B_LIST2, 16, 84, 202, 20 },
    { B_LIST3, 16, 105, 202, 20 }, { B_LIST4, 16, 126, 202, 20 },
    { B_DEL0, 220, 42, 20, 20 }, { B_DEL1, 220, 63, 20, 20 }, { B_DEL2, 220, 84, 20, 20 },
    { B_DEL3, 220, 105, 20, 20 }, { B_DEL4, 220, 126, 20, 20 },
    { B_PREV, 16, 150, 56, 22 }, { B_NEXT, 76, 150, 56, 22 }, { B_BACK, 164, 150, 76, 22 },
    { B_SET0, 16, 39, 224, 13 }, { B_SET1, 16, 53, 224, 13 }, { B_SET2, 16, 67, 224, 13 }, { B_SET3, 16, 81, 224, 13 },
    { B_SET4, 16, 95, 224, 13 }, { B_SET5, 16, 109, 224, 13 }, { B_SET6, 16, 123, 224, 13 }, { B_SET7, 16, 137, 224, 13 },
    { B_SET_SAVE, 22, 154, 100, 20 }, { B_SET_CANCEL, 134, 154, 100, 20 },
    { B_RISK_NO, 8, 162, 116, 24 }, { B_RISK_YES, 132, 162, 116, 24 },
    { B_DLG_MORE, 20, 124, 216, 16 }, { B_RISK_MORE, 8, 134, 240, 20 },     // the "more text" line, with some room above it
    { B_MIC_DONE, 22, 140, 100, 24 }, { B_MIC_CANCEL, 134, 140, 100, 24 },
    { B_INFO_OK, 78, 150, 100, 22 },
    { B_P_CAMERA, 40, 44, 176, 20 }, { B_P_PICK, 40, 68, 176, 20 }, { B_P_REMOVE, 40, 92, 176, 20 }, { B_P_CLOSE, 78, 154, 100, 20 },
    { B_CELL0, 5, 17, 78, 70 }, { B_CELL1, 89, 17, 78, 70 }, { B_CELL2, 173, 17, 78, 70 },
    { B_CELL3, 5, 90, 78, 70 }, { B_CELL4, 89, 90, 78, 70 }, { B_CELL5, 173, 90, 78, 70 },
    { B_G_PREV, 5, 165, 70, 23 }, { B_G_NEXT, 80, 165, 70, 23 }, { B_G_BACK, 173, 165, 78, 23 },
};

static const btn_t *find_btn(int id)
{
    for (size_t i = 0; i < sizeof(s_btns) / sizeof(s_btns[0]); i++)
        if (s_btns[i].id == id) return &s_btns[i];
    return NULL;
}

static bool in_rect(int x, int y, int rx, int ry, int rw, int rh)
{
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

// The text of the approval and info dialogs can be longer than its panel. Then the last
// row says so and the text scrolls: nothing the user approves may be cut off silently.
static bool dlg_text(void) { return s_dialog == DLG_CONFIRM || s_dialog == DLG_RISK || s_dialog == DLG_INFO; }
static int dlg_rows(void) { return s_dialog == DLG_RISK ? 11 : 9; }
static int dlg_cols(void) { return s_dialog == DLG_RISK ? 40 : 36; }
static bool dlg_scrolls(void) { return dlg_text() && s_dlg_lines > dlg_rows(); }
static bool dlg_at_end(void) { return s_dlg_top + dlg_rows() - 1 >= s_dlg_lines; }
static void dlg_scroll(int lines)
{
    int max = s_dlg_lines - (dlg_rows() - 1);
    s_dlg_top += lines;
    if (s_dlg_top > max) s_dlg_top = max;
    if (s_dlg_top < 0) s_dlg_top = 0;
    s_bot_dirty = true;
}
static void count_line(const char *line, void *n) { (void)line; ++*(int *)n; }
static void dlg_open(int dialog, const char *text)
{
    snprintf(s_dialog_text, sizeof(s_dialog_text), "%s", text);
    s_dialog = dialog;
    s_dlg_top = s_dlg_lines = 0;
    text_wrap(s_dialog_text, dlg_cols(), count_line, &s_dlg_lines);
    s_pressed = -1;
    s_bot_dirty = true;
}

// Which buttons are live in the current state
static bool btn_active(int id)
{
    if (id == B_DLG_MORE) return dlg_scrolls() && s_dialog != DLG_RISK;
    if (id == B_RISK_MORE) return dlg_scrolls() && s_dialog == DLG_RISK;
    switch (s_dialog) {
        case DLG_CONFIRM: case DLG_DELETE: return id == B_DLG_YES || id == B_DLG_NO;
        case DLG_LEAVE: return id >= B_DLG_YES && id <= B_DLG_DROP;
        case DLG_MENU: return id >= B_M_SAVE && id <= B_M_CLOSE;
        case DLG_CHATS:
            if (id >= B_LIST0 && id <= B_LIST4) return s_chat_page * CHATS_PER_PAGE + (id - B_LIST0) < s_nchats;
            if (id >= B_DEL0 && id <= B_DEL4) return s_chat_page * CHATS_PER_PAGE + (id - B_DEL0) < s_nchats;
            if (id == B_PREV) return s_chat_page > 0;
            if (id == B_NEXT) return (s_chat_page + 1) * CHATS_PER_PAGE < s_nchats;
            return id == B_BACK;
        case DLG_SETTINGS:
            if (id >= B_SET0 && id <= B_SET7) return id - B_SET0 < s_nset;
            return id == B_SET_SAVE || id == B_SET_CANCEL;
        case DLG_INFO: return id == B_INFO_OK;
        case DLG_RISK: return id == B_RISK_NO || id == B_RISK_YES;
        case DLG_MIC: return id == B_MIC_CANCEL || (id == B_MIC_DONE && s_mic_state == UI_MIC_LISTEN);
        case DLG_PHOTO: return id == B_P_CAMERA || id == B_P_PICK || id == B_P_CLOSE || (id == B_P_REMOVE && s_has_photo);
        case DLG_GRID:
            if (id >= B_CELL0 && id <= B_CELL5) return s_grid_page * GRID_CELLS + (id - B_CELL0) < s_nphotos;
            if (id == B_G_PREV) return s_grid_page > 0;
            if (id == B_G_NEXT) return (s_grid_page + 1) * GRID_CELLS < s_nphotos;
            return id == B_G_BACK;
        default: break;
    }
    if (title_on()) return id >= B_T_NEW && id <= B_T_SETTINGS;
    if (s_mode == UIM_WIFI_FAIL) return id == B_RETRY;
    if (s_mode != UIM_READY) return false;
    switch (id) {
        case B_TAB_KEYS: case B_TAB_DRAW: return true;
        case B_TAB_PHOTO: case B_TAB_MIC: case B_MENU: return !s_busy;
        case B_SAVE: return !s_busy && !s_session_saved;
        case B_STOP: return s_busy;
        case B_PEN: case B_ERASER: case B_SIZE: case B_COLOR0: case B_COLOR1: case B_COLOR2: case B_COLOR3:
        case B_CLEAR: case B_DRAW_SEND: return s_tab == TAB_DRAW;
        default: return false;
    }
}

// Quick-reply chips: laid out left to right inside the text box, wrapping.
static int qr_count(void) { return s_nqr + (s_qr_retry ? 1 : 0); }
static const char *qr_label(int i) { return i < s_nqr ? s_qr[i] : "Try again"; }
static bool qr_visible(void)
{
    return s_dialog == DLG_NONE && ready() && s_tab == TAB_KEYS && !s_busy && s_text_len == 0 &&
           !s_has_drawing && !s_has_photo && qr_count() > 0;
}
static bool qr_rect(int i, int *x, int *y, int *w, int *h)
{
    int cx = 8, cy = BOX_Y + 17;
    for (int k = 0; k <= i; k++) {
        int cw = (int)strlen(qr_label(k)) * FONT_WIDTH + 14;
        if (cx + cw > 248) { cx = 8; cy += 19; }
        if (k == i) { *x = cx; *y = cy; *w = cw; *h = 17; return cy + 17 <= BOX_Y + BOX_H; }
        cx += cw + 4;
    }
    return false;
}

// ---------------------------------------------------------------- transcript helpers
typedef struct { char **lines; int n, cap, maxw; } wrapacc_t;

static void wrap_cb(const char *line, void *ctx)
{
    wrapacc_t *w = ctx;
    if (w->n == w->cap) {
        int nc = w->cap ? w->cap * 2 : 8;
        char **nl = realloc(w->lines, sizeof(char *) * (size_t)nc);
        if (!nl) return;            // out of memory: drop the line
        w->lines = nl;
        w->cap = nc;
    }
    char *copy = strdup(line);
    if (!copy) return;
    w->lines[w->n++] = copy;
    int l = (int)strlen(line);
    if (l > w->maxw) w->maxw = l;
}

static bool is_bubble(char role) { return role == 'u' || role == 'c' || role == 'e'; }

static void free_msg(tmsg_t *m)
{
    for (int i = 0; i < m->nlines; i++) free(m->lines[i]);
    free(m->lines);
    free(m->thumb);
    memset(m, 0, sizeof(*m));
}

// Wraps text into a transcript entry (no locking; the caller publishes it).
static tmsg_t build_msg(char role, const char *text, const uint8_t *thumb, int tw, int th)
{
    tmsg_t m = {0};
    m.role = role;
    char *ascii = text_to_ascii(text ? text : "");
    if (!ascii) return m;
    size_t l = strlen(ascii);
    while (l && (ascii[l - 1] == '\n' || ascii[l - 1] == ' ')) ascii[--l] = '\0';
    int cols = role == 'u' ? USER_COLS : role == 'c' || role == 'e' ? CLAUDE_COLS : PLAIN_COLS;
    wrapacc_t w = {0};
    if (*ascii) text_wrap(ascii, cols, wrap_cb, &w);
    free(ascii);
    m.lines = w.lines;
    m.nlines = w.n;
    if (thumb && tw > 0 && th > 0) {
        m.thumb = malloc((size_t)(tw * th));
        if (m.thumb) { memcpy(m.thumb, thumb, (size_t)(tw * th)); m.tw = tw; m.th = th; }
    }
    if (is_bubble(role)) {
        int tagw = role == 'c' ? 6 : role == 'e' ? 5 : 3;
        int inner = (w.maxw > tagw ? w.maxw : tagw) * FONT_WIDTH;
        if (m.thumb && inner < m.tw + 2) inner = m.tw + 2;
        m.bub_w = inner + 2 * BUB_PAD;
        m.h = LINE_H + m.nlines * LINE_H + 2 * BUB_PAD + (m.thumb ? m.th + 4 : 0) + MSG_GAP;
    } else {
        m.h = m.nlines * LINE_H + (role == 't' ? 2 : 4);
        if (m.nlines == 0) m.h = 0;
    }
    m.bytes = 64;
    for (int i = 0; i < m.nlines; i++) m.bytes += strlen(m.lines[i]) + 16;
    if (m.thumb) m.bytes += (size_t)(m.tw * m.th);
    return m;
}

// Appends an entry to the transcript. Call with the lock held.
static void push_msg_locked(tmsg_t m)
{
    if (s_nmsgs == s_capmsgs) {
        int nc = s_capmsgs ? s_capmsgs * 2 : 32;
        tmsg_t *nm = realloc(s_msgs, sizeof(tmsg_t) * (size_t)nc);
        if (!nm) { free_msg(&m); return; }
        s_msgs = nm;
        s_capmsgs = nc;
    }
    s_msgs[s_nmsgs++] = m;
    s_content_h += m.h;
    s_total_bytes += m.bytes;
    if (s_scroll > 0) { s_scroll += m.h; s_new_below = true; }
    // keep memory bounded: drop the oldest entries
    while ((s_total_bytes > 96 * 1024 || s_nmsgs > 300) && s_nmsgs > 1) {
        s_content_h -= s_msgs[0].h;
        s_total_bytes -= s_msgs[0].bytes;
        free_msg(&s_msgs[0]);
        memmove(&s_msgs[0], &s_msgs[1], sizeof(tmsg_t) * (size_t)(s_nmsgs - 1));
        s_nmsgs--;
    }
    s_top_dirty = true;
}

void ui_add_message(char role, const char *text, const uint8_t *thumb, int tw, int th)
{
    tmsg_t m = build_msg(role, text, thumb, tw, th);
    plat_lock();
    push_msg_locked(m);
    plat_unlock();
}

// ---------------------------------------------------------------- streaming bubble

static void stream_rebuild(void)
{
    // Hide a last line that is (or is becoming) the quick-reply "Options:" line.
    size_t len = s_stream_len;
    size_t ls = len;
    while (ls > 0 && s_stream_raw[ls - 1] != '\n') ls--;
    const char *last = s_stream_raw + ls;
    size_t ll = len - ls;
    if (ls > 0 && ll > 0 && (strncasecmp(last, "Options:", ll < 8 ? ll : 8) == 0)) len = ls;
    char save = s_stream_raw[len];
    s_stream_raw[len] = '\0';
    tmsg_t m = build_msg('c', s_stream_raw, NULL, 0, 0);
    s_stream_raw[len] = save;
    if (m.nlines == 0) {            // nothing yet: keep a one-line bubble
        m.bub_w = 6 * FONT_WIDTH + 2 * BUB_PAD;
        m.h = LINE_H + 2 * BUB_PAD + MSG_GAP;
    }
    plat_lock();
    int dh = m.h - s_stream.h;
    free_msg(&s_stream);
    s_stream = m;
    s_content_h += dh;
    if (s_scroll > 0 && dh) { s_scroll += dh; s_new_below = true; }
    s_top_dirty = true;
    plat_unlock();
}

void ui_stream_begin(void)
{
    if (s_streaming) ui_stream_end();
    s_stream_len = 0;
    if (!s_stream_raw) { s_stream_cap = 1024; s_stream_raw = malloc(s_stream_cap); }
    if (!s_stream_raw) return;
    s_stream_raw[0] = '\0';
    plat_lock();
    memset(&s_stream, 0, sizeof(s_stream));
    s_streaming = true;
    plat_unlock();
    stream_rebuild();
}

void ui_stream_append(const char *t)
{
    if (!s_streaming || !s_stream_raw || !t) return;
    size_t n = strlen(t);
    if (s_stream_len + n + 1 > s_stream_cap) {
        size_t nc = s_stream_cap * 2;
        while (nc < s_stream_len + n + 1) nc *= 2;
        char *nb = realloc(s_stream_raw, nc);
        if (!nb) return;
        s_stream_raw = nb;
        s_stream_cap = nc;
    }
    memcpy(s_stream_raw + s_stream_len, t, n + 1);
    s_stream_len += n;
    stream_rebuild();
}

void ui_stream_end(void)
{
    if (!s_streaming) return;
    stream_rebuild();
    plat_lock();
    s_streaming = false;
    s_content_h -= s_stream.h;       // push_msg adds it back
    tmsg_t m = s_stream;
    memset(&s_stream, 0, sizeof(s_stream));
    if (m.nlines > 0) {
        int sc = s_scroll;
        s_scroll = 0;                // the height is already accounted for in the scroll offset
        push_msg_locked(m);
        s_scroll = sc;
    } else {
        if (s_scroll > 0) {          // the bubble that was counted while streaming is gone
            s_scroll -= m.h;
            if (s_scroll < 0) s_scroll = 0;
        }
        free_msg(&m);
    }
    s_top_dirty = true;
    plat_unlock();
}

void ui_set_quick_replies(char opts[][24], int n, bool retry)
{
    plat_lock();
    s_nqr = 0;
    for (int i = 0; i < n && i < 3; i++) snprintf(s_qr[s_nqr++], sizeof(s_qr[0]), "%s", opts[i]);
    s_qr_retry = retry;
    s_bot_dirty = true;
    plat_unlock();
}

void ui_set_banner(const char *t) { plat_lock(); snprintf(s_banner, sizeof(s_banner), "%s", t ? t : ""); s_top_dirty = true; plat_unlock(); }
void ui_set_photo(const uint8_t *thumb)
{
    if (thumb) { memcpy(s_photo, thumb, sizeof(s_photo)); s_has_photo = true; }
    else s_has_photo = false;
    s_bot_dirty = true;
}
bool ui_has_photo(void) { return s_has_photo; }
const uint8_t *ui_photo_thumb(void) { return s_photo; }
void ui_force_redraw(void) { s_top_dirty = s_bot_dirty = true; }

void ui_show_chats(const char *const *labels, int n)
{
    s_nchats = n > MAX_CHATS ? MAX_CHATS : n;
    for (int i = 0; i < s_nchats; i++) snprintf(s_chat_labels[i], sizeof(s_chat_labels[0]), "%s", labels[i]);
    s_chat_page = 0;
    s_chat_sel = -1;
    s_list_cur = 0;
    s_dialog = DLG_CHATS;
    s_pressed = -1;
    s_bot_dirty = true;
}
int ui_selected_chat(void) { return s_chat_sel; }

static void grid_page(int page, int cur)
{
    s_grid_page = page;
    s_list_cur = cur;
    for (int i = 0; i < GRID_CELLS; i++) s_cell[i].known = false;
    int here = s_nphotos - page * GRID_CELLS;
    if (s_list_cur >= here) s_list_cur = here - 1;
    if (s_list_cur < 0) s_list_cur = 0;
    s_bot_dirty = true;
}

void ui_show_photos(int n)
{
    s_nphotos = n;
    s_photo_sel = -1;
    s_dialog = DLG_GRID;
    s_pressed = -1;
    grid_page(0, 0);
}

int ui_photo_wanted(void)
{
    if (s_dialog != DLG_GRID) return -1;
    for (int i = 0; i < GRID_CELLS && s_grid_page * GRID_CELLS + i < s_nphotos; i++)
        if (!s_cell[i].known) return s_grid_page * GRID_CELLS + i;
    return -1;
}

void ui_photo_cell(int photo, const char *name, const uint8_t *px)
{
    int i = photo - s_grid_page * GRID_CELLS;
    if (i < 0 || i >= GRID_CELLS) return;           // another page by now
    s_cell[i].known = true;
    s_cell[i].bad = !px;
    snprintf(s_cell[i].name, sizeof(s_cell[i].name), "%s", name);
    if (px) memcpy(s_cell[i].px, px, sizeof(s_cell[i].px));
    s_bot_dirty = true;
}

int ui_selected_photo(void) { return s_photo_sel; }

// D-pad in the picker: over the edge it goes to the next page.
static void grid_move(int d)
{
    int k = s_grid_page * GRID_CELLS + s_list_cur + d;
    if (k < 0 || (k >= s_nphotos && (d == 1 || s_grid_page * GRID_CELLS + GRID_CELLS >= s_nphotos))) return;
    if (k >= s_nphotos) k = s_nphotos - 1;
    s_bot_dirty = true;
    if (k / GRID_CELLS != s_grid_page) grid_page(k / GRID_CELLS, k % GRID_CELLS);
    else s_list_cur = k % GRID_CELLS;
}

void ui_show_settings(const ui_setting_row *rows, int n)
{
    s_nset = n > MAX_SET ? MAX_SET : n;
    for (int i = 0; i < s_nset; i++) s_set[i] = rows[i];
    s_set_cursor = 0;
    s_dialog = DLG_SETTINGS;
    s_pressed = -1;
    s_bot_dirty = true;
}
int ui_setting_value(int row) { return row >= 0 && row < s_nset ? s_set[row].value : 0; }

void ui_show_info(const char *title, const char *text)
{
    snprintf(s_info_title, sizeof(s_info_title), "%s", title);
    dlg_open(DLG_INFO, text);
}

void ui_clear_transcript(void)
{
    plat_lock();
    for (int i = 0; i < s_nmsgs; i++) free_msg(&s_msgs[i]);
    if (s_streaming) { free_msg(&s_stream); s_streaming = false; }
    s_nmsgs = 0;
    s_content_h = 0;
    s_total_bytes = 0;
    s_scroll = 0;
    s_new_below = false;
    s_top_dirty = true;
    plat_unlock();
}

void ui_set_status(const char *msg)
{
    plat_lock();
    snprintf(s_status, sizeof(s_status), "%s", msg ? msg : "");
    s_top_dirty = true;
    s_bot_dirty = true;
    plat_unlock();
}

// ---------------------------------------------------------------- public state setters
static void model_short(const char *id, char *out, size_t n)
{
    // "claude-opus-5-5" -> "Opus 5.5"
    const char *p = strncmp(id, "claude-", 7) == 0 ? id + 7 : id;
    char tmp[48];
    snprintf(tmp, sizeof(tmp), "%s", p);
    char *dash = strchr(tmp, '-');
    if (!dash) { snprintf(out, n, "%s", tmp); return; }
    *dash = '\0';
    if (tmp[0] >= 'a' && tmp[0] <= 'z') tmp[0] = (char)(tmp[0] - 32);
    char ver[24] = "";
    size_t o = 0;
    for (char *q = dash + 1; *q && o + 1 < sizeof(ver); q++) ver[o++] = *q == '-' ? '.' : *q;
    ver[o] = '\0';
    snprintf(out, n, "%s %s", tmp, ver);
}

void ui_init(const char *model)
{
    layout_keys();
    model_short(model ? model : "", s_model, sizeof(s_model));
    s_top_dirty = s_bot_dirty = true;
}

void ui_set_mode(ui_mode_t m, const char *text)
{
    s_mode = m;
    snprintf(s_mode_text, sizeof(s_mode_text), "%s", text ? text : "");
    s_top_dirty = s_bot_dirty = true;
}

void ui_set_busy(bool busy)
{
    plat_lock();
    s_busy = busy;
    if (busy) snprintf(s_status, sizeof(s_status), "Thinking");
    s_top_dirty = s_bot_dirty = true;
    plat_unlock();
}

void ui_show_title(void)
{
    s_title = true;
    s_dialog = DLG_NONE;
    s_list_cur = 0;
    s_pressed = -1;
    s_top_dirty = s_bot_dirty = true;
}

void ui_leave_title(void)
{
    s_title = false;
    s_dialog = DLG_NONE;
    s_pressed = -1;
    s_focus = FOCUS_NONE;
    s_top_dirty = s_bot_dirty = true;
}

bool ui_title_shown(void) { return s_title; }

void ui_set_session(bool has_messages, bool saved)
{
    if (saved != s_session_saved) s_bot_dirty = s_top_dirty = true;
    s_has_session = has_messages;
    s_session_saved = saved;
}

ui_action_t ui_leave_action(void) { return s_leave; }

void ui_set_online(bool online) { s_online = online; s_top_dirty = s_bot_dirty = true; }

static void confirm_begin(const char *question, int dialog)
{
    s_confirm_answer = -1;
    s_confirm_armed = false;
    s_confirm_timed = false;
    dlg_open(dialog, question);
}

void ui_confirm_begin(const char *question) { confirm_begin(question, DLG_CONFIRM); }
void ui_confirm_risky_begin(const char *question) { confirm_begin(question, DLG_RISK); }

void ui_mic_show(int state, int level, int secs, int max_secs)
{
    if (state == UI_MIC_OFF) {
        if (s_dialog == DLG_MIC) { s_dialog = DLG_NONE; s_bot_dirty = true; }
        s_mic_state = state;
        return;
    }
    if (s_dialog != DLG_MIC || state != s_mic_state || level != s_mic_level || secs != s_mic_secs) s_bot_dirty = true;
    if (s_dialog != DLG_MIC) s_pressed = -1;
    s_dialog = DLG_MIC;
    s_mic_state = state;
    s_mic_level = level;
    s_mic_secs = secs;
    s_mic_max = max_secs;
}

int ui_confirm_result(void) { return s_confirm_answer; }

const char *ui_get_text(void) { s_text[s_text_len] = '\0'; return s_text; }
bool ui_has_drawing(void) { return s_has_drawing; }
const uint8_t *ui_get_canvas(void) { return s_canvas; }

static const uint8_t pen_cmap[5] = { C_WHITE, C_PEN0, C_PEN1, C_PEN2, C_PEN3 };

void ui_make_thumb(uint8_t *out)
{
    for (int y = 0; y < THUMB_H; y++)
        for (int x = 0; x < THUMB_W; x++) {
            const uint8_t *p = s_canvas + (y * 2) * CANVAS_W + x * 2;
            uint8_t v = p[0] ? p[0] : p[1] ? p[1] : p[CANVAS_W] ? p[CANVAS_W] : p[CANVAS_W + 1];
            out[y * THUMB_W + x] = pen_cmap[v];
        }
}

void ui_clear_input(void)
{
    s_text_len = s_cur = s_first_line = s_nguess = 0;
    s_text[0] = '\0';
    memset(s_canvas, 0, sizeof(s_canvas));
    s_has_drawing = false;
    s_has_photo = false;
    s_auto_space = false;
    s_tab = TAB_KEYS;
    s_bot_dirty = true;
}

// ---------------------------------------------------------------- input handling

// ---- text box: wrapping that keeps track of where each line starts
typedef struct { int start, len; } tline_t;
static tline_t s_lines[UI_INPUT_MAX + 2];
static int s_nlines;

static int box_cols(void)
{
    return s_has_photo ? (250 - PHOTO_TW / 2 - 4 - 8) / FONT_WIDTH : BOX_COLS;
}

static void layout_text(void)
{
    int cols = box_cols(), i = 0;
    s_nlines = 0;
    for (;;) {
        int start = i, k = i, space = -1;
        while (k < s_text_len && s_text[k] != '\n' && k - start < cols) { if (s_text[k] == ' ') space = k; k++; }
        tline_t *l = &s_lines[s_nlines++];
        l->start = start;
        if (k >= s_text_len) { l->len = k - start; return; }
        if (s_text[k] == '\n' || s_text[k] == ' ') { l->len = k - start; i = k + 1; }
        else if (space > start) { l->len = space - start; i = space + 1; }
        else { l->len = k - start; i = k; }              // one very long word: cut it
    }
}

static int cursor_line(void)
{
    int l = 0;
    while (l + 1 < s_nlines && s_lines[l + 1].start <= s_cur) l++;
    return l;
}

static int cursor_col(int line)
{
    int c = s_cur - s_lines[line].start;
    return c > s_lines[line].len ? s_lines[line].len : c;
}

static void cursor_to(int line, int col)
{
    if (line < 0) line = 0;
    if (line >= s_nlines) line = s_nlines - 1;
    if (col < 0) col = 0;
    int len = s_lines[line].len;
    // The end of a cut word is the same position as the start of the next line.
    if (line + 1 < s_nlines && s_lines[line + 1].start == s_lines[line].start + len && len > 0) len--;
    s_cur = s_lines[line].start + (col < len ? col : len);
}

// Keeps the cursor in view.
static void show_cursor(void)
{
    layout_text();
    int l = cursor_line(), v = box_lines();
    if (l < s_first_line) s_first_line = l;
    if (l >= s_first_line + v) s_first_line = l - v + 1;
    int mx = s_nlines > v ? s_nlines - v : 0;
    if (s_first_line > mx) s_first_line = mx;
    s_blink_ms = plat_millis();
    s_bot_dirty = true;
}

// Call after the text or the cursor changed. Ends the choice of other words for a swipe.
static void cursor_moved(void)
{
    s_nguess = 0;
    s_auto_space = false;
    show_cursor();
}

static void insert_char(int c)
{
    if (s_text_len >= UI_INPUT_MAX) return;
    memmove(s_text + s_cur + 1, s_text + s_cur, (size_t)(s_text_len - s_cur) + 1);
    s_text[s_cur++] = (char)c;
    s_text_len++;
}

void ui_insert_text(const char *utf8)
{
    char *t = text_to_ascii(utf8);
    if (!t) return;
    size_t n = strlen(t), i = strspn(t, " \n");
    while (n > i && (t[n - 1] == ' ' || t[n - 1] == '\n')) n--;
    if (i < n) {
        if (s_cur > 0 && s_text[s_cur - 1] != ' ' && s_text[s_cur - 1] != '\n') insert_char(' ');
        for (; i < n; i++) insert_char(t[i]);
        if (s_cur < s_text_len && s_text[s_cur] != ' ' && s_text[s_cur] != '\n') insert_char(' ');
    }
    free(t);
    s_tab = TAB_KEYS;
    cursor_moved();
}

// ---- swipe typing
// The lowest line of the text box shows the other guesses while there are any.
static bool guesses_shown(void) { return s_nguess > 1 && s_dialog == DLG_NONE && ready() && s_tab == TAB_KEYS; }
static int box_lines(void) { return guesses_shown() ? BOX_LINES - 1 : BOX_LINES; }

static bool guess_rect(int i, int *x, int *y, int *w, int *h)
{
    if (!guesses_shown() || i < 0 || i >= s_nguess - 1) return false;
    int px = 6;
    for (int k = 0; k <= i; k++) {
        int pw = gfx_text_w(s_guess[k + 1]) + 12;
        if (px + pw > (s_has_photo ? 250 - PHOTO_TW / 2 - 4 : 248)) return false;
        *x = px; *y = BOX_Y + BOX_H - 15; *w = pw; *h = 13;
        px += pw + 4;
    }
    return true;
}

static void cut_text(int at, int n)
{
    memmove(s_text + at, s_text + at + n, (size_t)(s_text_len - at - n) + 1);
    s_text_len -= n;
    s_cur = at;
}

// Puts guess i at the cursor, in the case that Shift asks for.
static void put_guess(int i)
{
    s_word_at = s_cur;
    s_word_len = 0;
    for (const char *p = s_guess[i]; *p; p++, s_word_len++) {
        int c = (unsigned char)*p;
        if (c >= 'a' && c <= 'z' && (s_caps || (s_first_shift && p == s_guess[i]))) c -= 32;
        insert_char(c);
    }
}

static void swipe_end(void)
{
    s_swiping = false;
    s_bot_dirty = true;
    char g[SWIPE_BEST][SWIPE_WORD];
    int n = swipe_match(s_stroke, s_nstroke, g);
    int need = n ? (int)strlen(g[0]) + 2 : 0;
    for (int i = 1; i < n; i++) if ((int)strlen(g[i]) + 2 > need) need = (int)strlen(g[i]) + 2;
    if (n == 0 || s_text_len + need > UI_INPUT_MAX) {       // no such word: keep the letter
        if (s_typed_first) { insert_char(s_first_code); cursor_moved(); }
        return;
    }
    memcpy(s_guess, g, sizeof(g));
    // A space after the word before, but not after an opening bracket or the like.
    s_word_lead = s_cur > 0 && !strchr(" \n([{<\"'/@#$_-", s_text[s_cur - 1]);
    if (s_word_lead) insert_char(' ');
    // And one behind it, ready for the next word, unless a space or a closing bracket follows.
    s_word_trail = s_cur >= s_text_len || s_text[s_cur] == '\n' || isalnum((unsigned char)s_text[s_cur]);
    put_guess(0);
    if (s_word_trail) insert_char(' ');
    s_auto_space = s_word_trail;
    if (s_shift && !s_caps) s_shift = false;
    s_nguess = n;
    show_cursor();
}

static void choose_guess(int i)         // swaps the word for guess i, which trades places with it
{
    if (i < 1 || i >= s_nguess) return;
    cut_text(s_word_at, s_word_len);
    char t[SWIPE_WORD];
    memcpy(t, s_guess[0], sizeof(t));
    memcpy(s_guess[0], s_guess[i], sizeof(t));
    memcpy(s_guess[i], t, sizeof(t));
    put_guess(0);
    s_cur += s_word_trail;
    show_cursor();
}

static void stroke_add(swipe_pt p)
{
    if (s_nstroke) {
        swipe_pt l = s_stroke[s_nstroke - 1];
        if (abs(p.x - l.x) + abs(p.y - l.y) < 2) return;            // resting
        if (s_nstroke >= SWIPE_POINTS) {                            // very long stroke: thin it out
            for (int i = 0; i < SWIPE_POINTS / 2; i++) s_stroke[i] = s_stroke[i * 2];
            s_nstroke = SWIPE_POINTS / 2;
        }
    }
    s_stroke[s_nstroke++] = p;
}

// Typing right after a swiped word: what becomes of the space behind the word.
enum { SPACE_STAYS, SPACE_GOES, SPACE_SWAPS };
static int space_rule(int c)
{
    if (c == '\n' || strchr("'-/_@", c)) return SPACE_GOES;                // new line, dog's, well-known, and/or
    if (strchr(".,!?;:)]}>%", c)) return SPACE_SWAPS;                      // "word, " keeps one for the next word
    if (c != '"') return SPACE_STAYS;
    int quotes = 0;                                                         // an open quote is closed, otherwise opened
    for (int i = 0; i < s_cur; i++) quotes += s_text[i] == '"';
    return quotes & 1 ? SPACE_SWAPS : SPACE_STAYS;
}

static void type_char(int c)
{
    bool swapped = false;
    if (s_auto_space && s_cur > 0 && s_text[s_cur - 1] == ' ') {
        if (c == ' ') { cursor_moved(); if (!s_caps) s_shift = false; return; }     // it is there already
        int rule = space_rule(c);
        if (rule != SPACE_STAYS) cut_text(s_cur - 1, 1);
        swapped = rule == SPACE_SWAPS;
    }
    if (s_text_len >= UI_INPUT_MAX) return;
    insert_char(c);
    if (swapped) insert_char(' ');
    if (s_shift && !s_caps) s_shift = false;
    cursor_moved();
    s_auto_space = swapped;
}

static void backspace(void)
{
    if (s_cur <= 0) return;
    if (s_nguess) {                 // right after a swipe: take the whole word back
        cut_text(s_word_at - s_word_lead, s_word_lead + s_word_len + s_word_trail);
        cursor_moved();
        return;
    }
    memmove(s_text + s_cur - 1, s_text + s_cur, (size_t)(s_text_len - s_cur) + 1);
    s_cur--;
    s_text_len--;
    cursor_moved();
}

// Stylus in the text box: put the cursor at the nearest gap between characters.
static void cursor_from_touch(int x, int y)
{
    layout_text();
    int line = y < BOX_Y + 4 ? 0 : (y - BOX_Y - 4) / LINE_H;
    if (line >= BOX_LINES) line = BOX_LINES - 1;
    cursor_to(s_first_line + line, (x - 8 + FONT_WIDTH / 2) / FONT_WIDTH);
    cursor_moved();
}

// ---- D-pad on the keyboard
static int key_beside(int from, int dx, int dy)
{
    const ukey_t *ks = s_keys[s_layer], *f = &ks[from];
    int n = s_nkeys[s_layer], best = from, bd = 100000;
    if (dx) {                       // along the row, around its ends
        int k = from + dx;
        if (k < 0 || k >= n || ks[k].y != f->y) {
            k = from;
            while (k - dx >= 0 && k - dx < n && ks[k - dx].y == f->y) k -= dx;
        }
        return k;
    }
    int cx = f->x + f->w / 2, y = dy < 0 ? -1 : 1000;
    for (int i = 0; i < n; i++)     // the row above or below
        if (dy < 0 ? ks[i].y < f->y && ks[i].y > y : ks[i].y > f->y && ks[i].y < y) y = ks[i].y;
    for (int i = 0; i < n; i++) {
        if (ks[i].y != y) continue;
        int d = cx < ks[i].x ? ks[i].x - cx : cx > ks[i].x + ks[i].w ? cx - ks[i].x - ks[i].w : 0;
        if (d < bd) { bd = d; best = i; }
    }
    return best;                    // from itself when there is no row there
}

static void dpad(uint32_t rep)
{
    s_bot_dirty = true;
    if (s_focus == FOCUS_NONE) { s_focus = FOCUS_KEYS; return; }      // first press only shows it
    int dx = (rep & UIK_RIGHT) ? 1 : (rep & UIK_LEFT) ? -1 : 0;
    int dy = dx ? 0 : (rep & UIK_DOWN) ? 1 : -1;
    if (s_focus == FOCUS_KEYS) {
        int k = key_beside(s_fkey, dx, dy);
        if (k != s_fkey) s_fkey = k;
        else if (dy < 0 && (s_text_len > 0 || qr_visible())) { s_focus = FOCUS_TEXT; s_qr_cur = 0; s_blink_ms = plat_millis(); }
        return;
    }
    if (qr_visible()) {             // quick replies
        if (dy > 0) s_focus = FOCUS_KEYS;
        s_qr_cur = (s_qr_cur + dx + qr_count()) % qr_count();
        return;
    }
    layout_text();
    int l = cursor_line();
    if (dx) { if (s_cur + dx >= 0 && s_cur + dx <= s_text_len) s_cur += dx; }
    else if (dy > 0 && l + 1 >= s_nlines) s_focus = FOCUS_KEYS;       // below the last line: back to the keys
    else if (dy < 0 && l == 0) s_cur = 0;
    else cursor_to(l + dy, cursor_col(l));
    cursor_moved();
}

static void canvas_stamp(int cx, int cy, int r, uint8_t v)
{
    for (int dy = -r; dy <= r; dy++)
        for (int dx = -r; dx <= r; dx++) {
            if (dx * dx + dy * dy > r * r + (r ? r : 0)) continue;
            int x = cx + dx, y = cy + dy;
            if (x >= 0 && x < CANVAS_W && y >= 0 && y < CANVAS_H) s_canvas[y * CANVAS_W + x] = v;
        }
}

static void canvas_line(int x0, int y0, int x1, int y1)
{
    int r = s_tool == TOOL_ERASER ? 5 : s_pen_big ? 2 : 1;
    uint8_t v = s_tool == TOOL_ERASER ? 0 : (uint8_t)s_pen_color;
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        canvas_stamp(x0, y0, r, v);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
    if (v) s_has_drawing = true;
    else {
        s_has_drawing = false;
        for (size_t i = 0; i < sizeof(s_canvas); i++) if (s_canvas[i]) { s_has_drawing = true; break; }
    }
}

// id of the key/button at a touch point, or -1
static int hit_test(int x, int y)
{
    for (int i = 0; i < SWIPE_BEST - 1; i++) {
        int rx, ry, rw, rh;
        if (guess_rect(i, &rx, &ry, &rw, &rh) && in_rect(x, y, rx, ry - 2, rw + 2, rh + 3)) return B_GUESS0 + i;
    }
    if (qr_visible()) {
        for (int i = 0; i < qr_count(); i++) {
            int rx, ry, rw, rh;
            if (qr_rect(i, &rx, &ry, &rw, &rh) && in_rect(x, y, rx, ry, rw, rh)) return B_QR0 + i;
        }
    }
    for (size_t i = 0; i < sizeof(s_btns) / sizeof(s_btns[0]); i++)
        if (btn_active(s_btns[i].id) && in_rect(x, y, s_btns[i].x, s_btns[i].y, s_btns[i].w, s_btns[i].h))
            return s_btns[i].id;
    if (s_dialog == DLG_NONE && ready() && s_tab == TAB_KEYS) {
        for (int i = 0; i < s_nkeys[s_layer]; i++) {
            ukey_t *k = &s_keys[s_layer][i];
            if (in_rect(x, y, k->x, k->y - 1, k->w + KEY_GAP, k->h + KEY_GAP)) return i;
        }
    }
    return -1;
}

static int scroll_max(void)
{
    int thinking = s_busy && !s_streaming ? 40 : 0;
    int m = s_content_h + thinking + 4 - VIEW_H;
    return m > 0 ? m : 0;
}

static void scroll_by(int d)
{
    plat_lock();
    int old = s_scroll;
    s_scroll += d;
    int mx = scroll_max();
    if (s_scroll > mx) s_scroll = mx;
    if (s_scroll < 0) s_scroll = 0;
    if (s_scroll == 0) s_new_below = false;
    if (old != s_scroll) s_top_dirty = true;
    plat_unlock();
}

static bool can_send(void)
{
    return ready() && !s_busy && s_dialog == DLG_NONE && (s_text_len > 0 || s_has_drawing || s_has_photo);
}

// Leaving the session: an unsaved one asks first.
static ui_action_t leave(ui_action_t act)
{
    if (s_has_session && !s_session_saved) {
        s_leave = act;
        s_dialog = DLG_LEAVE;
        s_bot_dirty = true;
        return UI_ACT_NONE;
    }
    s_dialog = DLG_NONE;
    return act;
}

// Activate a key/button (on stylus press, or physical button)
static ui_action_t activate(int id)
{
    if (id >= B_QR0 && id <= B_QR3) {
        int i = id - B_QR0;
        if (i >= qr_count()) return UI_ACT_NONE;
        if (i >= s_nqr) return UI_ACT_RETRY_SEND;
        snprintf(s_text, sizeof(s_text), "%s", s_qr[i]);
        s_text_len = s_cur = (int)strlen(s_text);
        s_nguess = 0;
        return can_send() ? UI_ACT_SEND : UI_ACT_NONE;
    }
    if (id >= B_GUESS0 && id <= B_GUESS2) { choose_guess(id - B_GUESS0 + 1); return UI_ACT_NONE; }
    if (id >= 1000) {
        switch (id) {
            case B_TAB_KEYS: s_tab = TAB_KEYS; break;
            case B_TAB_DRAW: s_tab = TAB_DRAW; break;
            case B_TAB_PHOTO: s_dialog = DLG_PHOTO; s_list_cur = 0; break;
            case B_P_CAMERA: s_dialog = DLG_NONE; return UI_ACT_CAMERA;
            case B_P_PICK: s_dialog = DLG_NONE; return UI_ACT_OPEN_PHOTOS;
            case B_P_REMOVE: s_has_photo = false; s_dialog = DLG_NONE; break;
            case B_CELL0: case B_CELL1: case B_CELL2: case B_CELL3: case B_CELL4: case B_CELL5: {
                int k = s_grid_page * GRID_CELLS + (id - B_CELL0);
                if (k >= s_nphotos) break;
                s_photo_sel = k;
                s_dialog = DLG_NONE;
                return UI_ACT_PICK_PHOTO;
            }
            case B_G_PREV: if (s_grid_page > 0) grid_page(s_grid_page - 1, 0); break;
            case B_G_NEXT: if (btn_active(B_G_NEXT)) grid_page(s_grid_page + 1, 0); break;
            case B_TAB_MIC: return UI_ACT_MIC;
            case B_MIC_DONE: return UI_ACT_MIC_DONE;
            case B_MIC_CANCEL: return UI_ACT_MIC_CANCEL;
            case B_MENU: s_dialog = DLG_MENU; s_list_cur = 0; break;
            case B_DLG_MORE: case B_RISK_MORE: dlg_scroll(dlg_at_end() ? -s_dlg_lines : dlg_rows() - 2); break;
            case B_RISK_YES: s_dialog = DLG_NONE; s_confirm_answer = 1; break;
            case B_RISK_NO: s_dialog = DLG_NONE; s_confirm_answer = 0; break;
            case B_STOP: return UI_ACT_CANCEL;
            case B_PEN: s_tool = TOOL_PEN; break;
            case B_ERASER: s_tool = TOOL_ERASER; break;
            case B_SIZE: s_pen_big = !s_pen_big; s_tool = TOOL_PEN; break;
            case B_COLOR0: case B_COLOR1: case B_COLOR2: case B_COLOR3:
                s_pen_color = id - B_COLOR0 + 1; s_tool = TOOL_PEN; break;
            case B_CLEAR: memset(s_canvas, 0, sizeof(s_canvas)); s_has_drawing = false; break;
            case B_DRAW_SEND: if (can_send()) return UI_ACT_SEND; break;
            case B_DLG_YES: {
                int d = s_dialog;
                s_dialog = DLG_NONE;
                if (d == DLG_CONFIRM) s_confirm_answer = 1;
                else if (d == DLG_LEAVE) return UI_ACT_SAVE_LEAVE;
                else if (d == DLG_DELETE) return UI_ACT_DELETE_CHAT;
                break;
            }
            case B_DLG_NO:
                if (s_dialog == DLG_CONFIRM) s_confirm_answer = 0;
                s_dialog = s_dialog == DLG_DELETE ? DLG_CHATS : DLG_NONE;
                break;
            case B_DLG_DROP: s_dialog = DLG_NONE; return s_leave;
            case B_SAVE: case B_M_SAVE: s_dialog = DLG_NONE; return s_session_saved ? UI_ACT_NONE : UI_ACT_SAVE_CHAT;
            case B_T_NEW: return UI_ACT_NEWCHAT;
            case B_T_CHATS: return UI_ACT_OPEN_CHATS;
            case B_T_SETTINGS: return UI_ACT_OPEN_SETTINGS;
            case B_M_TITLE: return leave(UI_ACT_TITLE);
            case B_DEL0: case B_DEL1: case B_DEL2: case B_DEL3: case B_DEL4: {
                int idx = s_chat_page * CHATS_PER_PAGE + (id - B_DEL0);
                if (idx < s_nchats) { s_chat_sel = idx; s_list_cur = id - B_DEL0; s_dialog = DLG_DELETE; }
                break;
            }
            case B_RETRY: return UI_ACT_RETRY;
            case B_M_NEW: return leave(UI_ACT_NEWCHAT);
            case B_M_CHATS: s_dialog = DLG_NONE; return UI_ACT_OPEN_CHATS;
            case B_M_SETTINGS: s_dialog = DLG_NONE; return UI_ACT_OPEN_SETTINGS;
            case B_M_USAGE: s_dialog = DLG_NONE; return UI_ACT_OPEN_USAGE;
            case B_M_CLOSE: case B_BACK: case B_INFO_OK: case B_SET_CANCEL: case B_P_CLOSE: case B_G_BACK: s_dialog = DLG_NONE; break;
            case B_PREV: if (s_chat_page > 0) s_chat_page--; break;
            case B_NEXT: if ((s_chat_page + 1) * CHATS_PER_PAGE < s_nchats) s_chat_page++; break;
            case B_LIST0: case B_LIST1: case B_LIST2: case B_LIST3: case B_LIST4: {
                int idx = s_chat_page * CHATS_PER_PAGE + (id - B_LIST0);
                if (idx < s_nchats) { s_chat_sel = idx; return leave(UI_ACT_LOAD_CHAT); }
                break;
            }
            case B_SET0: case B_SET1: case B_SET2: case B_SET3: case B_SET4: case B_SET5:
            case B_SET6: case B_SET7: {
                ui_setting_row *r = &s_set[id - B_SET0];
                s_set_cursor = id - B_SET0;
                if (r->n_choices > 0) r->value = (r->value + 1) % r->n_choices;
                break;
            }
            case B_SET_SAVE: s_dialog = DLG_NONE; return UI_ACT_SAVE_SETTINGS;
        }
        return UI_ACT_NONE;
    }
    ukey_t *k = &s_keys[s_layer][id];
    switch (k->code) {
        case K_BKSP: backspace(); break;
        case K_ENTER: type_char('\n'); break;
        case K_SHIFT: {
            unsigned long now = plat_millis();
            if (s_caps) { s_caps = false; s_shift = false; }
            else if (s_shift && now - s_shift_ms < 450) { s_caps = true; }
            else s_shift = !s_shift;
            s_shift_ms = now;
            break;
        }
        case K_SYM: set_layer(s_layer == LAYER_ABC ? LAYER_123 : LAYER_ABC, K_SYM); break;
        case K_PAGE: set_layer(s_layer == LAYER_123 ? LAYER_MORE : LAYER_123, K_PAGE); break;
        case K_SEND: if (can_send()) return UI_ACT_SEND; break;
        default: type_char(key_char(k)); break;
    }
    return UI_ACT_NONE;
}

ui_action_t ui_input(const ui_input_t *in)
{
    ui_action_t act = UI_ACT_NONE;
    uint32_t down = in->down, rep = in->repeat;

    // L and R scroll the chat everywhere: five lines per press, faster when held.
    // Up and Down do it too where they have nothing else to do. In a dialog with more
    // text than fits they scroll that text, also while its buttons are still locked.
    bool dpad_keys = s_dialog == DLG_NONE && ready() && s_tab == TAB_KEYS;
    if (rep & UIK_L) scroll_by((down & UIK_L ? 5 : 3) * LINE_H);
    if (rep & UIK_R) scroll_by(-(down & UIK_R ? 5 : 3) * LINE_H);
    if (dlg_scrolls()) {
        if (rep & UIK_UP) dlg_scroll(-3);
        if (rep & UIK_DOWN) dlg_scroll(3);
    } else if (!dpad_keys && s_dialog != DLG_SETTINGS && s_dialog != DLG_MENU && s_dialog != DLG_CHATS &&
               s_dialog != DLG_PHOTO && s_dialog != DLG_GRID) {
        if (rep & UIK_UP) scroll_by(LINE_H);
        if (rep & UIK_DOWN) scroll_by(-LINE_H);
    }

    if ((in->held & UIK_START) && (in->held & UIK_SELECT) && !s_busy && s_dialog == DLG_NONE) return leave(UI_ACT_EXIT);

    // Approval dialog: wait until it has been visible for a moment and nothing is held.
    bool confirm_locked = false;
    if ((s_dialog == DLG_CONFIRM || s_dialog == DLG_RISK) && !s_confirm_armed) {
        unsigned long lock = s_dialog == DLG_RISK ? RISK_ARM_MS : CONFIRM_ARM_MS;
        if (!s_confirm_timed) { s_confirm_ms = in->now_ms; s_confirm_timed = true; }
        if (in->now_ms - s_confirm_ms >= lock && !in->touch && !(in->held & (UIK_A | UIK_B | UIK_X))) {
            s_confirm_armed = true;
            s_bot_dirty = true;
        } else {
            confirm_locked = true;
        }
    }

    // physical buttons
    if (confirm_locked) {
        // no answer accepted yet
    } else if (s_dialog == DLG_CONFIRM || s_dialog == DLG_LEAVE || s_dialog == DLG_DELETE) {
        if ((down & UIK_X) && s_dialog == DLG_LEAVE) { s_bot_dirty = true; return activate(B_DLG_DROP); }
        if (down & UIK_A) { act = activate(B_DLG_YES); s_bot_dirty = true; return act; }
        if (down & UIK_B) { act = activate(B_DLG_NO); s_bot_dirty = true; return act; }
    } else if (s_dialog == DLG_RISK) {        // other buttons on purpose: A does nothing here
        if (down & UIK_B) { s_bot_dirty = true; return activate(B_RISK_NO); }
        if (down & UIK_X) { s_bot_dirty = true; return activate(B_RISK_YES); }
    } else if (s_dialog == DLG_MIC) {
        if ((down & (UIK_A | UIK_START)) && s_mic_state == UI_MIC_LISTEN) return UI_ACT_MIC_DONE;
        if (down & UIK_B) return UI_ACT_MIC_CANCEL;
    } else if (s_dialog == DLG_MENU || s_dialog == DLG_CHATS || s_dialog == DLG_INFO) {
        int first = s_dialog == DLG_MENU ? B_M_SAVE : B_LIST0, n = s_dialog == DLG_MENU ? B_M_CLOSE - B_M_SAVE + 1 : 0;
        if (s_dialog == DLG_CHATS) while (n < CHATS_PER_PAGE && btn_active(B_LIST0 + n)) n++;
        if (n) {
            if (rep & UIK_DOWN) s_list_cur = (s_list_cur + 1) % n;
            if (rep & UIK_UP) s_list_cur = (s_list_cur + n - 1) % n;
            if (s_dialog == DLG_CHATS && (down & (UIK_LEFT | UIK_RIGHT))) {
                int b = (down & UIK_LEFT) ? B_PREV : B_NEXT;
                if (btn_active(b)) { s_list_cur = 0; activate(b); }
            } else if ((down & UIK_X) && s_dialog == DLG_CHATS) { s_bot_dirty = true; return activate(B_DEL0 + s_list_cur); }
            else if (down & UIK_A) { s_bot_dirty = true; return activate(first + s_list_cur); }
        }
        if (down & (UIK_B | UIK_SELECT)) { s_dialog = DLG_NONE; s_list_cur = title_on() ? 1 : 0; s_bot_dirty = true; return UI_ACT_NONE; }
        if ((down & UIK_A) && s_dialog == DLG_INFO) { s_dialog = DLG_NONE; s_bot_dirty = true; return UI_ACT_NONE; }
    } else if (s_dialog == DLG_PHOTO) {
        int n = s_has_photo ? 3 : 2;
        if (rep & UIK_DOWN) s_list_cur = (s_list_cur + 1) % n;
        if (rep & UIK_UP) s_list_cur = (s_list_cur + n - 1) % n;
        if (rep) s_bot_dirty = true;
        if (down & UIK_A) return activate(B_P_CAMERA + s_list_cur);
        if (down & UIK_X) return activate(B_P_CAMERA);
        if (down & (UIK_B | UIK_SELECT)) { s_dialog = DLG_NONE; return UI_ACT_NONE; }
    } else if (s_dialog == DLG_GRID) {
        if (rep & UIK_LEFT) grid_move(-1);
        if (rep & UIK_RIGHT) grid_move(1);
        if (rep & UIK_UP) grid_move(-GRID_COLS);
        if (rep & UIK_DOWN) grid_move(GRID_COLS);
        if (rep) s_bot_dirty = true;
        if (down & UIK_A) return activate(B_CELL0 + s_list_cur);
        if (down & (UIK_B | UIK_SELECT)) { s_dialog = DLG_NONE; return UI_ACT_NONE; }
    } else if (s_dialog == DLG_SETTINGS) {
        if (down & UIK_A) { s_bot_dirty = true; return activate(B_SET_SAVE); }
        if (down & UIK_B) { s_dialog = DLG_NONE; s_bot_dirty = true; return UI_ACT_NONE; }
        if ((rep & UIK_DOWN) && s_set_cursor + 1 < s_nset) s_set_cursor++;
        if ((rep & UIK_UP) && s_set_cursor > 0) s_set_cursor--;
        if (s_nset && (rep & (UIK_LEFT | UIK_RIGHT))) {
            ui_setting_row *r = &s_set[s_set_cursor];
            if (r->n_choices > 0) r->value = (r->value + ((rep & UIK_RIGHT) ? 1 : r->n_choices - 1)) % r->n_choices;
        }
        if (rep & (UIK_UP | UIK_DOWN | UIK_LEFT | UIK_RIGHT)) s_bot_dirty = true;
    } else if (title_on()) {
        if (rep & UIK_DOWN) { s_list_cur = (s_list_cur + 1) % 3; s_bot_dirty = true; }
        if (rep & UIK_UP) { s_list_cur = (s_list_cur + 2) % 3; s_bot_dirty = true; }
        if (s_list_cur > 2) s_list_cur = 0;
        if (down & (UIK_A | UIK_START)) return activate(B_T_NEW + ((down & UIK_A) ? s_list_cur : 0));
    } else if (s_mode == UIM_WIFI_FAIL) {
        if (down & UIK_A) return UI_ACT_RETRY;
    } else if (ready()) {
        if (down & UIK_START) {
            if (can_send()) return UI_ACT_SEND;
        }
        if (dpad_keys && (rep & (UIK_UP | UIK_DOWN | UIK_LEFT | UIK_RIGHT))) dpad(rep);
        if (dpad_keys && (rep & UIK_A)) {
            s_bot_dirty = true;
            if (s_focus == FOCUS_KEYS) {
                // Held down, only the delete key repeats.
                if ((down & UIK_A) || s_keys[s_layer][s_fkey].code == K_BKSP) {
                    ui_action_t a = activate(s_fkey);
                    if (a != UI_ACT_NONE) return a;
                }
            } else if (down & UIK_A) {
                if (s_focus == FOCUS_TEXT && qr_visible()) return activate(B_QR0 + s_qr_cur);
                s_focus = FOCUS_KEYS;
            }
        }
        if (down & UIK_SELECT && !s_busy) { s_dialog = DLG_MENU; s_list_cur = 0; s_bot_dirty = true; }
        if (down & UIK_X && !s_busy) return UI_ACT_CAMERA;
        if (down & UIK_Y) { s_tab = s_tab == TAB_KEYS ? TAB_DRAW : TAB_KEYS; s_bot_dirty = true; }
        if (rep & UIK_B) {
            if (s_busy) { if (down & UIK_B) act = UI_ACT_CANCEL; }
            else if (s_tab == TAB_KEYS) { backspace(); s_bot_dirty = true; }
        }
    }

    // stylus
    bool touching = in->touch;
    if (touching) s_touch_frames++;
    else s_touch_frames = 0;

    if (touching && !s_touch_prev) {
        // stylus down: ignore the very first sample (often noisy), handle on frame 2
    }
    if (touching && s_touch_frames == 2) {
        bool on_canvas = s_dialog == DLG_NONE && ready() && s_tab == TAB_DRAW &&
                         in_rect(in->tx, in->ty, CANVAS_X, CANVAS_Y, CANVAS_W, CANVAS_H);
        if (on_canvas) {
            s_pressed = -2;    // drawing
            s_last_cx = in->tx - CANVAS_X;
            s_last_cy = in->ty - CANVAS_Y;
            canvas_line(s_last_cx, s_last_cy, s_last_cx, s_last_cy);
        } else {
            s_pressed = confirm_locked ? -1 : hit_test(in->tx, in->ty);
            if (s_pressed != -1) s_focus = FOCUS_NONE;      // the stylus takes over from the D-pad
            if (s_pressed == -1 && dpad_keys && s_text_len > 0 && in_rect(in->tx, in->ty, 2, BOX_Y, 252, BOX_H)) {
                s_pressed = -3;    // moving the text cursor
                s_focus = FOCUS_NONE;
                cursor_from_touch(in->tx, in->ty);
            }
            s_press_ms = s_repeat_ms = in->now_ms;
            s_nstroke = 0;
            if (s_pressed >= 0 && s_pressed < 1000 && s_layer == LAYER_ABC) {
                int c = s_keys[0][s_pressed].code;
                if (c >= 'a' && c <= 'z') {                 // could become a swipe
                    s_pending = (swipe_pt){ (int16_t)in->tx, (int16_t)in->ty };
                    s_stroke[s_nstroke++] = s_pending;
                    s_first_shift = s_shift;
                    s_first_code = s_shift || s_caps ? c - 32 : c;
                    s_typed_first = s_text_len < UI_INPUT_MAX;
                }
            }
            if (s_pressed >= 0) {
                ui_action_t a = activate(s_pressed);
                if (a != UI_ACT_NONE) act = a;
            }
            s_first_at = s_cur;
            s_first_len = s_text_len;
        }
        s_bot_dirty = true;
    } else if (touching && s_touch_frames > 2) {
        if (s_pressed == -2) {
            int cx = in->tx - CANVAS_X, cy = in->ty - CANVAS_Y;
            if (cx < 0) cx = 0;
            if (cy < 0) cy = 0;
            if (cx >= CANVAS_W) cx = CANVAS_W - 1;
            if (cy >= CANVAS_H) cy = CANVAS_H - 1;
            // ignore wild jumps (touch noise)
            if (abs(cx - s_last_cx) + abs(cy - s_last_cy) < 60) {
                canvas_line(s_last_cx, s_last_cy, cx, cy);
                s_last_cx = cx;
                s_last_cy = cy;
                s_bot_dirty = true;
            }
        } else if (s_pressed == -3 && dpad_keys) {
            // Dragging moves the cursor along; above or below the box it scrolls.
            if (in->ty < BOX_Y - 2 || in->ty > BOX_Y + BOX_H + 6) {
                if (in->now_ms - s_repeat_ms > 150) {
                    layout_text();
                    int l = cursor_line();
                    cursor_to(l + (in->ty < BOX_Y ? -1 : 1), (in->tx - 8 + FONT_WIDTH / 2) / FONT_WIDTH);
                    cursor_moved();
                    s_repeat_ms = in->now_ms;
                }
            } else cursor_from_touch(in->tx, in->ty);
        } else if (s_nstroke > 0 && s_dialog == DLG_NONE) {
            swipe_pt p = { (int16_t)in->tx, (int16_t)in->ty };
            stroke_add(s_pending);
            s_pending = p;
            // A button changed the text in the meantime: the letter cannot be taken back any more.
            if (!s_swiping && (s_cur != s_first_at || s_text_len != s_first_len)) s_nstroke = 0;
            // Off the first key and clearly moving on: it is a swipe, not a tap.
            if (!s_swiping && s_nstroke > 2 && s_pressed >= 0) {
                const ukey_t *k = &s_keys[0][s_pressed];
                swipe_pt a = s_stroke[0], b = s_stroke[s_nstroke - 1];
                if (abs(b.x - a.x) + abs(b.y - a.y) >= 16 && !in_rect(b.x, b.y, k->x - 2, k->y - 2, k->w + 4, k->h + 4)) {
                    s_swiping = true;
                    s_pressed = -4;
                    if (s_typed_first) cut_text(s_cur - 1, 1);
                    s_shift = s_first_shift;
                    cursor_moved();
                }
            }
            if (s_swiping) s_bot_dirty = true;
        } else if (s_pressed >= 0 && s_pressed < 1000) {
            // key repeat for backspace
            ukey_t *k = &s_keys[s_layer][s_pressed];
            if (k->code == K_BKSP && in->now_ms - s_press_ms > 450 && in->now_ms - s_repeat_ms > 60) {
                backspace();
                s_repeat_ms = in->now_ms;
                s_bot_dirty = true;
            }
        }
    } else if (!touching && s_touch_prev) {
        if (s_pressed != -1) s_bot_dirty = true;
        if (s_swiping) {
            swipe_pt l = s_stroke[s_nstroke - 1];
            if (abs(s_pending.x - l.x) + abs(s_pending.y - l.y) <= 24) stroke_add(s_pending);
            swipe_end();
        }
        s_nstroke = 0;
        s_pressed = -1;
    }
    s_touch_prev = touching;

    if (down || rep) s_bot_dirty = true;
    return act;
}

// ---------------------------------------------------------------- rendering: top

static void draw_header(fb_t *fb)
{
    gfx_fill(fb, 0, 0, SCREEN_W, HEADER_H, C_HEADER);
    gfx_text(fb, 4, 2, APP_NAME, -1, C_HEADER_TXT, true);
    char right[48], clock[8] = "";
    bool chg = false;
    int bat = plat_battery_percent(&chg);
    time_t now = time(NULL);
    struct tm tmb;
    strftime(clock, sizeof(clock), "%H:%M", localtime_r(&now, &tmb));   // the worker thread uses localtime() too
    const char *net = s_mode == UIM_READY ? (s_online ? "" : "offline ") : s_mode == UIM_CONNECTING ? "Wi-Fi... " : "";
    if (bat >= 0) snprintf(right, sizeof(right), "%s%s %s %s%d%%", net, s_model, clock, chg ? "+" : "", bat);
    else snprintf(right, sizeof(right), "%s%s %s", net, s_model, clock);
    gfx_text(fb, SCREEN_W - 4 - gfx_text_w(right), 2, right, -1, C_HEADER_DIM, false);
}

static int draw_msg(fb_t *fb, const tmsg_t *m, int y)
{
    if (m->role == 'i' || m->role == 't') {
        uint8_t col = m->role == 'i' ? C_INFO : C_TOOL;
        for (int i = 0; i < m->nlines; i++) {
            int x = m->role == 'i' ? (SCROLL_X - (int)strlen(m->lines[i]) * FONT_WIDTH) / 2 : 10;
            gfx_text(fb, x, y + 1 + i * LINE_H, m->lines[i], -1, col, false);
        }
        return m->h;
    }
    int bh = m->h - MSG_GAP;
    int x = m->role == 'u' ? SCROLL_X - 3 - m->bub_w : 4;
    uint8_t fill = m->role == 'u' ? C_USER_BUB : m->role == 'e' ? C_ERR_BUB : C_CLAUDE_BUB;
    uint8_t border = m->role == 'u' ? C_USER_BUB : m->role == 'e' ? C_ERR : C_BORDER;
    gfx_round(fb, x, y, m->bub_w, bh, fill, border);
    const char *tag = m->role == 'u' ? "You" : m->role == 'e' ? "Error" : "Claude";
    uint8_t tagc = m->role == 'u' ? C_USER_TAG : m->role == 'e' ? C_ERR : C_CLAUDE_TAG;
    gfx_text(fb, x + BUB_PAD, y + BUB_PAD - 1, tag, -1, tagc, true);
    int ty = y + BUB_PAD + LINE_H;
    if (m->thumb) {
        gfx_fill(fb, x + BUB_PAD, ty + 1, m->tw + 2, m->th + 2, C_BORDER);
        gfx_blit(fb, x + BUB_PAD + 1, ty + 2, m->thumb, m->tw, m->th);
        ty += m->th + 4;
    }
    uint8_t tc = m->role == 'e' ? C_ERR : C_TEXT;
    for (int i = 0; i < m->nlines; i++) gfx_text(fb, x + BUB_PAD, ty + i * LINE_H, m->lines[i], -1, tc, false);
    return m->h;
}

static void draw_thinking(fb_t *fb, int y, unsigned long now)
{
    int w = 236;
    gfx_round(fb, 4, y, w, 34, C_CLAUDE_BUB, C_BORDER);
    gfx_text(fb, 4 + BUB_PAD, y + BUB_PAD - 1, "Claude", -1, C_CLAUDE_TAG, true);
    int phase = (int)((now / 180) % 6);
    for (int i = 0; i < 3; i++) {
        bool on = phase == i || phase == i + 1;
        gfx_disc(fb, 4 + BUB_PAD + 4 + i * 11, y + 24, on ? 3 : 2, on ? C_CLAUDE_TAG : C_DOT_DIM);
    }
    gfx_text(fb, 4 + BUB_PAD + 36, y + 18, s_status, 30, C_DIM, false);
}

static void text_scaled(fb_t *fb, int x, int y, const char *t, int k, uint8_t c)
{
    static uint8_t px[SCREEN_W * FONT_HEIGHT];          // one line of text at normal size
    fb_t line = { px, 0, 0, SCREEN_W, FONT_HEIGHT };
    memset(px, 0, sizeof(px));
    gfx_text(&line, 0, 0, t, -1, 1, true);
    for (int yy = 0; yy < FONT_HEIGHT; yy++)
        for (int xx = 0; xx < gfx_text_w(t) && xx < SCREEN_W; xx++)
            if (px[yy * SCREEN_W + xx]) gfx_fill(fb, x + xx * k, y + yy * k, k, k, c);
}

static void draw_note(fb_t *fb, int x, int y, uint8_t c)
{
    gfx_disc(fb, x, y, 3, c);
    gfx_fill(fb, x + 2, y - 13, 2, 13, c);
    gfx_fill(fb, x + 4, y - 13, 4, 2, c);
    gfx_fill(fb, x + 6, y - 11, 2, 3, c);
}

// The title: a name plate and a small console with a face that bobs, blinks and hums.
static void draw_title_top(fb_t *fb, unsigned long now)
{
    unsigned step = (unsigned)(now / 400);
    int bob = step & 1;
    gfx_fill(fb, 0, 0, SCREEN_W, SCREEN_H, C_BG);
    for (int y = 6; y < SCREEN_H; y += 12)
        for (int x = 6; x < SCREEN_W; x += 12) gfx_fill(fb, x, y, 1, 1, C_BORDER);
    gfx_round(fb, 15, 15, 230, 72, C_BORDER, C_BORDER);
    gfx_round(fb, 12, 11, 232, 72, C_CARD, C_ACCENT);
    gfx_rect(fb, 15, 14, 226, 66, C_DOT_DIM);
    text_scaled(fb, 20 + 2, 16 + 2, APP_NAME, 4, C_DOT_DIM);
    text_scaled(fb, 20, 16, APP_NAME, 4, C_ACCENT);
    gfx_text_center(fb, 12, 64, 232, "a pocket-sized Claude client", C_DIM, false);

    int x = 88, y = 96 + bob;
    gfx_round(fb, x, y, 80, 42, C_USER_TAG, C_HEADER);               // upper half
    gfx_round(fb, x + 14, y + 5, 52, 32, C_WHITE, C_HEADER);
    bool blink = step % 9 == 0;
    for (int e = 0; e < 2; e++) {
        int ex = x + 29 + e * 22;
        if (blink) gfx_fill(fb, ex - 3, y + 18, 6, 2, C_PEN0);
        else { gfx_disc(fb, ex, y + 17, 3, C_PEN0); gfx_fill(fb, ex - 1, y + 15, 2, 2, C_WHITE); }
        gfx_fill(fb, ex + (e ? 4 : -7), y + 23, 4, 2, C_KEY_DOWN);  // cheeks
    }
    gfx_fill(fb, x + 37, y + 25, 6, 2, C_PEN0);                      // smile
    gfx_fill(fb, x + 35, y + 23, 2, 2, C_PEN0);
    gfx_fill(fb, x + 43, y + 23, 2, 2, C_PEN0);
    gfx_fill(fb, x + 8, y + 41, 64, 4, C_HEADER);                    // hinge
    y = 141;
    gfx_round(fb, x, y, 80, 42, C_USER_TAG, C_HEADER);               // lower half
    gfx_round(fb, x + 18, y + 5, 44, 32, C_USER_BUB, C_HEADER);
    gfx_fill(fb, x + 24, y + 12, 24, 2, C_USER_TAG);
    gfx_fill(fb, x + 24, y + 18, 30, 2, C_USER_TAG);
    gfx_fill(fb, x + 24, y + 24, 6 + (step % 4) * 6, 2, C_USER_TAG); // typing
    gfx_fill(fb, x + 7, y + 13, 3, 9, C_WHITE);                      // D-pad
    gfx_fill(fb, x + 4, y + 16, 9, 3, C_WHITE);
    gfx_disc(fb, x + 71, y + 12, 1, C_WHITE); gfx_disc(fb, x + 71, y + 22, 1, C_WHITE);
    gfx_disc(fb, x + 67, y + 17, 1, C_WHITE); gfx_disc(fb, x + 75, y + 17, 1, C_WHITE);

    gfx_round(fb, 184, 94, 40, 20, C_CARD, C_BORDER);                // speech bubble
    gfx_text_center(fb, 184, 98, 40, "Hi!", C_ACCENT, true);
    for (int i = 0; i < 5; i++) gfx_fill(fb, 184 - 4 + i, 112 - i, 8 - i, 1, i ? C_CARD : C_BORDER);
    draw_note(fb, 52, 124 - (int)(step % 4) * 2, C_USER_TAG);
    draw_note(fb, 30, 150 - (int)((step + 2) % 4) * 2, C_ACCENT);
}

bool ui_render_top(fb_t *fb, unsigned long now)
{
    bool anim = s_busy || s_mode == UIM_CONNECTING;
    if (anim && now - s_last_anim_top >= 120) s_top_dirty = true;
    if (title_on() && now / 400 != s_last_anim_top / 400) s_top_dirty = true;
    if (now - s_last_header_ms >= 10000) s_top_dirty = true;
    if (!s_top_dirty) return false;
    s_last_anim_top = now;
    s_last_header_ms = now;

    if (title_on()) {
        s_top_dirty = false;
        gfx_noclip(fb);
        draw_title_top(fb, now);
        return true;
    }
    plat_lock();
    s_top_dirty = false;
    gfx_noclip(fb);
    draw_header(fb);
    gfx_clip(fb, 0, VIEW_Y, SCREEN_W, SCREEN_H);
    gfx_fill(fb, 0, VIEW_Y, SCREEN_W, VIEW_H, C_BG);

    int thinking_h = s_busy && !s_streaming ? 40 : 0;
    int total = s_content_h + thinking_h + 4;
    int mx = total - VIEW_H;
    if (mx < 0) mx = 0;
    if (s_scroll > mx) s_scroll = mx;
    // y of the first message in screen coordinates
    int y0 = total <= VIEW_H ? VIEW_Y + 4 : VIEW_Y + VIEW_H - total + s_scroll + 4;
    int y = y0;
    for (int i = 0; i < s_nmsgs; i++) {
        const tmsg_t *m = &s_msgs[i];
        if (y + m->h > VIEW_Y && y < SCREEN_H) draw_msg(fb, m, y);
        y += m->h;
    }
    if (s_streaming) {
        if (y + s_stream.h > VIEW_Y && y < SCREEN_H) draw_msg(fb, &s_stream, y);
        y += s_stream.h;
    }
    if (s_busy && !s_streaming && y < SCREEN_H) draw_thinking(fb, y, now);

    // scrollbar
    if (total > VIEW_H) {
        int bar_h = VIEW_H * VIEW_H / total;
        if (bar_h < 10) bar_h = 10;
        int top_off = total - VIEW_H - s_scroll;   // pixels hidden above
        int bar_y = VIEW_Y + (VIEW_H - bar_h) * top_off / (total - VIEW_H);
        gfx_fill(fb, SCROLL_X + 1, bar_y, 3, bar_h, C_SCROLL);
    }
    if (s_banner[0]) {
        int w = gfx_text_w(s_banner) + 12;
        int x = (SCREEN_W - w) / 2;
        gfx_round(fb, x, SCREEN_H - 20, w, 17, C_HEADER, C_HEADER);
        gfx_text(fb, x + 6, SCREEN_H - 17, s_banner, -1, C_HEADER_TXT, false);
    } else if (s_new_below && s_scroll > 0) {
        const char *t = "v  newer below  v";
        int w = gfx_text_w(t) + 10;
        int x = (SCREEN_W - w) / 2;
        gfx_round(fb, x, SCREEN_H - 18, w, 16, C_ACCENT, C_ACCENT);
        gfx_text(fb, x + 5, SCREEN_H - 16, t, -1, C_ACCENT_TXT, true);
    }
    gfx_noclip(fb);
    plat_unlock();
    return true;
}

// ---------------------------------------------------------------- rendering: bottom
static void draw_button(fb_t *fb, int id, const char *label, uint8_t fill, uint8_t txt, uint8_t border)
{
    const btn_t *b = find_btn(id);
    if (!b) return;
    if (s_pressed == id) fill = C_KEY_DOWN;
    gfx_round(fb, b->x, b->y, b->w, b->h, fill, border);
    gfx_text_center(fb, b->x, b->y + (b->h - FONT_HEIGHT) / 2, b->w, label, txt, true);
}

static void draw_focus(fb_t *fb, int x, int y, int w, int h)
{
    gfx_rect(fb, x, y, w, h, C_ACCENT);
    gfx_rect(fb, x + 1, y + 1, w - 2, h - 2, C_ACCENT);
}

static void draw_wrapped(fb_t *fb, int x, int y, int cols, int max_lines, const char *text, uint8_t col, bool bold)
{
    wrapacc_t w = {0};
    text_wrap(text, cols, wrap_cb, &w);
    for (int i = 0; i < w.n; i++) {
        bool cut = i == max_lines - 1 && w.n > max_lines;       // there is more: end this line with "..."
        int l = cut && (int)strlen(w.lines[i]) > cols - 4 ? cols - 4 : (int)strlen(w.lines[i]);
        if (i < max_lines) gfx_text(fb, x, y + i * LINE_H, w.lines[i], l, col, bold);
        if (cut) gfx_text(fb, x + l * FONT_WIDTH, y + i * LINE_H, " ...", -1, col, bold);
        free(w.lines[i]);
    }
    free(w.lines);
}

// The text of an approval or info dialog, from the line it is scrolled to.
static void draw_dlg_text(fb_t *fb, int x, int y)
{
    int rows = dlg_rows(), cols = dlg_cols();
    if (!dlg_scrolls()) { draw_wrapped(fb, x, y, cols, rows, s_dialog_text, C_TEXT, false); return; }
    wrapacc_t w = {0};
    text_wrap(s_dialog_text, cols, wrap_cb, &w);
    for (int i = 0; i < w.n; i++) {
        if (i >= s_dlg_top && i < s_dlg_top + rows - 1) gfx_text(fb, x, y + (i - s_dlg_top) * LINE_H, w.lines[i], -1, C_TEXT, false);
        free(w.lines[i]);
    }
    free(w.lines);
    char t[64];
    int last = s_dlg_top + rows - 1 < s_dlg_lines ? s_dlg_top + rows - 1 : s_dlg_lines;
    snprintf(t, sizeof(t), "%s (%d-%d of %d)", !s_dlg_top ? "Down: more text" : dlg_at_end() ? "Up: back" : "Up/Down: more text",
             s_dlg_top + 1, last, s_dlg_lines);
    gfx_fill(fb, x - 2, y + (rows - 1) * LINE_H, cols * FONT_WIDTH + 4, LINE_H - 1, C_ACCENT);
    gfx_text_center(fb, x, y + (rows - 1) * LINE_H, cols * FONT_WIDTH, t, C_ACCENT_TXT, false);
}

static void draw_tabs(fb_t *fb)
{
    gfx_fill(fb, 0, 0, SCREEN_W, TAB_H, C_HEADER);
    char draw_label[16];
    snprintf(draw_label, sizeof(draw_label), s_has_drawing ? "Draw*" : "Draw");
    draw_button(fb, B_TAB_KEYS, "Keys", s_tab == TAB_KEYS ? C_ACCENT : C_HEADER,
                s_tab == TAB_KEYS ? C_ACCENT_TXT : C_HEADER_DIM, s_tab == TAB_KEYS ? C_ACCENT : C_HEADER_DIM);
    draw_button(fb, B_TAB_DRAW, draw_label, s_tab == TAB_DRAW ? C_ACCENT : C_HEADER,
                s_tab == TAB_DRAW ? C_ACCENT_TXT : C_HEADER_DIM, s_tab == TAB_DRAW ? C_ACCENT : C_HEADER_DIM);
    draw_button(fb, B_TAB_PHOTO, s_has_photo ? "Photo*" : "Photo", C_HEADER, s_busy ? C_DIALOG_SHADE : C_HEADER_DIM,
                s_busy ? C_DIALOG_SHADE : C_HEADER_DIM);
    draw_button(fb, B_TAB_MIC, "Mic", C_HEADER, s_busy ? C_DIALOG_SHADE : C_HEADER_DIM, s_busy ? C_DIALOG_SHADE : C_HEADER_DIM);
    if (s_busy) draw_button(fb, B_STOP, "Stop (B)", C_DANGER, C_WHITE, C_DANGER);
    else {
        if (s_session_saved) draw_button(fb, B_SAVE, "Saved", C_HEADER, C_DIALOG_SHADE, C_HEADER);
        else draw_button(fb, B_SAVE, "Save", C_HEADER, C_HEADER_TXT, C_ACCENT);
        draw_button(fb, B_MENU, "Menu", C_HEADER, C_HEADER_DIM, C_HEADER_DIM);
    }
}

static void draw_text_box(fb_t *fb, unsigned long now)
{
    gfx_round(fb, 2, BOX_Y, 252, BOX_H, C_CARD, C_BORDER);
    int tx = 8, ty = BOX_Y + 4;
    int cols = box_cols();
    if (s_has_photo) {              // small preview of the attached photo on the right
        int pw = PHOTO_TW / 2, ph = PHOTO_TH / 2, px0 = 250 - pw, py0 = BOX_Y + 4;
        gfx_fill(fb, px0 - 1, py0 - 1, pw + 2, ph + 2, C_BORDER);
        for (int y = 0; y < ph; y++)
            for (int x = 0; x < pw; x++) {
                int X = px0 + x, Y = py0 + y;
                if (X >= 0 && X < SCREEN_W && Y >= 0 && Y < SCREEN_H) fb->px[Y * SCREEN_W + X] = s_photo[(y * 2) * PHOTO_TW + x * 2];
            }
    }
    if (s_text_len == 0) {
        if (qr_visible()) {
            gfx_text(fb, tx, ty, "Quick reply:", -1, C_DIM, false);
            for (int i = 0; i < qr_count(); i++) {
                int x, y, w, h;
                if (!qr_rect(i, &x, &y, &w, &h)) break;
                bool retry = i >= s_nqr;
                uint8_t fill = s_pressed == B_QR0 + i ? C_KEY_DOWN : retry ? C_DANGER : C_ACCENT;
                gfx_round(fb, x, y, w, h, fill, fill);
                gfx_text_center(fb, x, y + (h - FONT_HEIGHT) / 2, w, qr_label(i), C_ACCENT_TXT, false);
                if (s_focus == FOCUS_TEXT && s_qr_cur == i) { gfx_rect(fb, x - 1, y - 1, w + 2, h + 2, C_TEXT); gfx_rect(fb, x, y, w, h, C_TEXT); }
            }
            return;
        }
        const char *ph = s_busy ? "Claude is replying... you can type your next message."
                       : s_has_photo ? "Photo attached. Add a question, or press Send."
                       : s_has_drawing ? "Add a caption, or press Send to send your drawing."
                                       : "Type a message, tap Draw to sketch or Photo to add a picture.";
        draw_wrapped(fb, tx, ty, cols, BOX_LINES, ph, C_DIM, false);
        if ((now / 500) % 2 == 0 && !s_busy) gfx_fill(fb, tx, ty, 1, FONT_HEIGHT, C_ACCENT);
        return;
    }
    layout_text();
    if (s_first_line > (s_nlines > box_lines() ? s_nlines - box_lines() : 0)) s_first_line = s_nlines > box_lines() ? s_nlines - box_lines() : 0;
    if (s_focus == FOCUS_TEXT) draw_focus(fb, 2, BOX_Y, 252, BOX_H);
    for (int i = 0; i < box_lines() && s_first_line + i < s_nlines; i++) {
        const tline_t *l = &s_lines[s_first_line + i];
        if (l->len) gfx_text(fb, tx, ty + i * LINE_H, s_text + l->start, l->len, C_TEXT, false);
    }
    if (((now - s_blink_ms) / 500) % 2 == 0 || now < s_blink_ms) {
        int l = cursor_line();
        int cx = tx + cursor_col(l) * FONT_WIDTH - (cursor_col(l) ? 1 : 0);
        if (l >= s_first_line && l < s_first_line + box_lines())
            gfx_fill(fb, cx, ty + (l - s_first_line) * LINE_H, 2, FONT_HEIGHT, C_ACCENT);
    }
    if (s_nlines > box_lines()) {         // position in a longer text
        int h = (BOX_H - 6) * box_lines() / s_nlines;
        if (h < 6) h = 6;
        gfx_fill(fb, 250, BOX_Y + 3 + (BOX_H - 6 - h) * s_first_line / (s_nlines - box_lines()), 2, h, C_SCROLL);
    }
    for (int i = 0; i < SWIPE_BEST - 1; i++) {
        int x, y, w, h;
        if (!guess_rect(i, &x, &y, &w, &h)) break;
        gfx_round(fb, x, y, w, h, s_pressed == B_GUESS0 + i ? C_KEY_DOWN : C_KEY_SPECIAL, C_ACCENT);
        gfx_text_center(fb, x, y + (h - FONT_HEIGHT) / 2 + 1, w, s_guess[i + 1], C_KEY_TXT, false);
    }
    if (s_text_len > UI_INPUT_MAX - 100) {
        char cnt[16];
        snprintf(cnt, sizeof(cnt), "%d/%d", s_text_len, UI_INPUT_MAX);
        gfx_text(fb, 250 - gfx_text_w(cnt), BOX_Y + BOX_H - 13, cnt, -1, C_DIM, false);
    }
}

static void draw_keyboard(fb_t *fb)
{
    gfx_fill(fb, 0, KB_Y - 2, SCREEN_W, SCREEN_H - KB_Y + 2, C_KB_BG);
    for (int i = 0; i < s_nkeys[s_layer]; i++) {
        ukey_t *k = &s_keys[s_layer][i];
        bool special = k->code < 0;
        uint8_t fill = special ? C_KEY_SPECIAL : C_KEY, txt = C_KEY_TXT;
        char lbl[8];
        if (k->label) snprintf(lbl, sizeof(lbl), "%s", k->label);
        else {
            lbl[0] = (char)key_char(k);
            lbl[1] = '\0';
        }
        if (k->code == K_SEND) {
            bool ok = can_send();
            fill = ok ? C_ACCENT : C_KEY_SPECIAL;
            txt = ok ? C_ACCENT_TXT : C_DIM;
            if (s_busy) snprintf(lbl, sizeof(lbl), "Wait");
        }
        if (k->code == K_SHIFT && (s_shift || s_caps)) {
            fill = C_KEY_DOWN;
            if (s_caps) snprintf(lbl, sizeof(lbl), "CAPS");
        }
        if (s_pressed == i) fill = C_KEY_DOWN;
        gfx_round(fb, k->x, k->y, k->w, k->h, fill, C_BORDER);
        if (k->code == ' ') {
            gfx_fill(fb, k->x + k->w / 2 - 14, k->y + k->h - 7, 28, 1, C_DIM);
        } else if (k->code == K_ENTER && k->w < 34) {       // no room for the word: an arrow
            int cx = k->x + k->w / 2, cy = k->y + k->h / 2 + 1;
            gfx_fill(fb, cx + 4, cy - 5, 2, 6, txt);
            gfx_fill(fb, cx - 5, cy, 11, 2, txt);
            for (int d = 0; d < 4; d++) gfx_fill(fb, cx - 6 + d, cy - d, 1, 2 + 2 * d, txt);
        } else {
            gfx_text_center(fb, k->x, k->y + (k->h - FONT_HEIGHT) / 2 + 1, k->w, lbl, txt, special || k->code == K_SEND);
        }
        if (s_focus == FOCUS_KEYS && s_fkey == i) draw_focus(fb, k->x, k->y, k->w, k->h);
    }
    if (s_swiping) {                    // the stroke so far
        gfx_clip(fb, 0, TAB_H, SCREEN_W, SCREEN_H);
        for (int i = 1; i < s_nstroke; i++) {
            int dx = s_stroke[i].x - s_stroke[i - 1].x, dy = s_stroke[i].y - s_stroke[i - 1].y;
            int st = (abs(dx) > abs(dy) ? abs(dx) : abs(dy)) / 2 + 1;
            for (int k = 0; k < st; k++) gfx_fill(fb, s_stroke[i - 1].x + dx * k / st - 1, s_stroke[i - 1].y + dy * k / st - 1, 3, 3, C_ACCENT);
        }
        gfx_noclip(fb);
    }
}

static void draw_canvas_mode(fb_t *fb)
{
    gfx_fill(fb, 0, TAB_H, SCREEN_W, SCREEN_H - TAB_H, C_KB_BG);
    gfx_rect(fb, CANVAS_X - 1, CANVAS_Y - 1, CANVAS_W + 2, CANVAS_H + 2, C_BORDER);
    // canvas + guide lines (guides are display-only)
    for (int y = 0; y < CANVAS_H; y++) {
        uint8_t *row = fb->px + (CANVAS_Y + y) * SCREEN_W + CANVAS_X;
        const uint8_t *src = s_canvas + y * CANVAS_W;
        uint8_t bgc = (y % 16 == 15) ? C_GUIDE : C_WHITE;
        for (int x = 0; x < CANVAS_W; x++) row[x] = src[x] ? pen_cmap[src[x]] : bgc;
    }
    draw_button(fb, B_PEN, "Pen", s_tool == TOOL_PEN ? C_KEY_DOWN : C_KEY, C_KEY_TXT, C_BORDER);
    draw_button(fb, B_ERASER, "Erase", s_tool == TOOL_ERASER ? C_KEY_DOWN : C_KEY, C_KEY_TXT, C_BORDER);
    const btn_t *sb = find_btn(B_SIZE);
    gfx_round(fb, sb->x, sb->y, sb->w, sb->h, s_pressed == B_SIZE ? C_KEY_DOWN : C_KEY, C_BORDER);
    gfx_disc(fb, sb->x + sb->w / 2, sb->y + sb->h / 2, s_pen_big ? 3 : 1, C_KEY_TXT);
    for (int i = 0; i < 4; i++) {
        const btn_t *b = find_btn(B_COLOR0 + i);
        bool sel = s_tool == TOOL_PEN && s_pen_color == i + 1;
        gfx_round(fb, b->x, b->y, b->w, b->h, sel ? C_KEY_DOWN : C_KEY, sel ? C_KEY_TXT : C_BORDER);
        gfx_fill(fb, b->x + 3, b->y + 4, b->w - 6, b->h - 8, pen_cmap[i + 1]);
    }
    draw_button(fb, B_CLEAR, "Clear", C_KEY, C_KEY_TXT, C_BORDER);
    bool ok = can_send();
    draw_button(fb, B_DRAW_SEND, s_busy ? "Wait" : "Send", ok ? C_ACCENT : C_KEY_SPECIAL, ok ? C_ACCENT_TXT : C_DIM,
                ok ? C_ACCENT : C_BORDER);
}

static void draw_panel(fb_t *fb, const char *title, const char *body, uint8_t title_col)
{
    gfx_fill(fb, 0, 0, SCREEN_W, SCREEN_H, C_KB_BG);
    gfx_round(fb, 10, 14, 236, 164, C_CARD, C_BORDER);
    gfx_text(fb, 20, 22, title, -1, title_col, true);
    gfx_hline(fb, 20, 37, 216, C_BORDER);
    draw_wrapped(fb, 20, 42, 36, 9, body, C_TEXT, false);
}

static void draw_title_bottom(fb_t *fb)
{
    gfx_fill(fb, 0, 0, SCREEN_W, SCREEN_H, C_KB_BG);
    for (int y = 6; y < SCREEN_H; y += 12)              // faint dots, like squared paper
        for (int x = 6; x < SCREEN_W; x += 12) gfx_fill(fb, x, y, 1, 1, C_SCROLL);
    draw_button(fb, B_T_NEW, "Start new session", C_ACCENT, C_ACCENT_TXT, C_ACCENT);
    draw_button(fb, B_T_CHATS, "Load saved session", C_KEY, C_KEY_TXT, C_BORDER);
    draw_button(fb, B_T_SETTINGS, "Settings", C_KEY, C_KEY_TXT, C_BORDER);
    const btn_t *b = find_btn(B_T_NEW + (s_list_cur > 2 ? 0 : s_list_cur));
    gfx_rect(fb, b->x - 3, b->y - 3, b->w + 6, b->h + 6, C_ACCENT);
    gfx_rect(fb, b->x - 2, b->y - 2, b->w + 4, b->h + 4, C_ACCENT);
    gfx_fill(fb, 0, 118, SCREEN_W, 74, C_HEADER);
    const char *net = s_mode == UIM_READY ? (s_online ? "Wi-Fi: connected" : "Wi-Fi: reconnecting")
                    : s_mode == UIM_WIFI_FAIL ? "Wi-Fi: not connected" : "Wi-Fi: connecting...";
    gfx_text_center(fb, 0, 122, SCREEN_W, net, C_HEADER_DIM, false);
    gfx_hline(fb, 28, 136, 200, C_DIALOG_SHADE);
    gfx_text_center(fb, 0, 140, SCREEN_W, "v" APP_VERSION " by fourteevee, with Claude Code", C_HEADER_TXT, false);
    gfx_text_center(fb, 0, 152, SCREEN_W, "BlocksDS, DSWiFi, Mbed TLS, cJSON", C_HEADER_DIM, false);
    gfx_text_center(fb, 0, 164, SCREEN_W, "Font: Monogram by datagoblin", C_HEADER_DIM, false);
    gfx_text_center(fb, 0, 176, SCREEN_W, "Not affiliated with Anthropic", C_HEADER_DIM, false);
}

static void draw_risk(fb_t *fb)
{
    gfx_fill(fb, 0, 0, SCREEN_W, SCREEN_H, C_DANGER);
    gfx_text_center(fb, 0, 3, SCREEN_W, "!!  WARNING  !!", C_WHITE, true);
    gfx_text_center(fb, 0, 15, SCREEN_W, "Download from an unchecked site", C_WHITE, true);
    gfx_fill(fb, 4, 29, SCREEN_W - 8, 129, C_CARD);
    draw_dlg_text(fb, 8, 32);
    if (s_confirm_armed) {
        draw_button(fb, B_RISK_NO, "Cancel (B)", C_OK, C_WHITE, C_WHITE);
        draw_button(fb, B_RISK_YES, "Allow (X)", C_DANGER, C_WHITE, C_WHITE);
    } else {
        draw_button(fb, B_RISK_NO, "Read first...", C_KEY_SPECIAL, C_DIM, C_BORDER);
        draw_button(fb, B_RISK_YES, "Read first...", C_KEY_SPECIAL, C_DIM, C_BORDER);
    }
}

static void draw_mic(fb_t *fb)
{
    draw_panel(fb, "Voice input", s_mic_state == UI_MIC_WAIT ? "Turning the music down..."
                   : s_mic_state == UI_MIC_LISTEN ? "Speak now, close to the microphone (below the screen, in the middle)."
                                                  : "Turning speech into text...", C_TEXT);
    if (s_mic_state == UI_MIC_LISTEN) {
        char t[40];
        snprintf(t, sizeof(t), "%d s of %d s", s_mic_secs, s_mic_max);
        gfx_disc(fb, 34, 91, 6, C_DANGER);
        gfx_text(fb, 48, 85, t, -1, C_TEXT, true);
        for (int i = 0; i < 20; i++)
            gfx_fill(fb, 28 + i * 10, 108, 8, 16, i < s_mic_level ? (i >= 18 ? C_DANGER : C_OK) : C_KEY_SPECIAL);
        draw_button(fb, B_MIC_DONE, "Done (A)", C_ACCENT, C_ACCENT_TXT, C_ACCENT);
    }
    draw_button(fb, B_MIC_CANCEL, "Cancel (B)", C_KEY_SPECIAL, C_KEY_TXT, C_BORDER);
}

static void draw_grid(fb_t *fb)
{
    char t[48];
    gfx_fill(fb, 0, 0, SCREEN_W, SCREEN_H, C_KB_BG);
    int pages = (s_nphotos + GRID_CELLS - 1) / GRID_CELLS;
    snprintf(t, sizeof(t), "Choose a photo (page %d of %d)", s_grid_page + 1, pages);
    gfx_text(fb, 6, 3, t, -1, C_TEXT, true);
    for (int i = 0; i < GRID_CELLS && btn_active(B_CELL0 + i); i++) {
        const btn_t *b = find_btn(B_CELL0 + i);
        gfx_round(fb, b->x, b->y, b->w, b->h, s_pressed == B_CELL0 + i ? C_KEY_DOWN : C_CARD, C_BORDER);
        if (s_cell[i].known && !s_cell[i].bad) gfx_blit(fb, b->x + 3, b->y + 3, s_cell[i].px, GRID_TW, GRID_TH);
        else gfx_text_center(fb, b->x, b->y + 24, b->w, s_cell[i].known ? "no preview" : "...", C_DIM, false);
        if (s_cell[i].known) gfx_text_center(fb, b->x, b->y + b->h - 12, b->w, s_cell[i].name, C_KEY_TXT, false);
        if (i == s_list_cur) draw_focus(fb, b->x, b->y, b->w, b->h);
    }
    if (btn_active(B_G_PREV)) draw_button(fb, B_G_PREV, "< Prev", C_KEY, C_KEY_TXT, C_BORDER);
    if (btn_active(B_G_NEXT)) draw_button(fb, B_G_NEXT, "Next >", C_KEY, C_KEY_TXT, C_BORDER);
    draw_button(fb, B_G_BACK, "Back (B)", C_KEY_SPECIAL, C_KEY_TXT, C_BORDER);
}

bool ui_render_bottom(fb_t *fb, unsigned long now)
{
    bool blink = ready() && s_tab == TAB_KEYS && s_dialog == DLG_NONE;
    bool anim = s_mode == UIM_CONNECTING;
    if ((blink && now - s_last_anim_bot >= 500) || (anim && now - s_last_anim_bot >= 150)) s_bot_dirty = true;
    if (!s_bot_dirty) return false;
    s_bot_dirty = false;
    s_last_anim_bot = now;
    gfx_noclip(fb);

    if (s_dialog != DLG_NONE) {
        if (s_dialog == DLG_CONFIRM) {
            draw_panel(fb, "Allow this change?", "", C_TEXT);
            draw_dlg_text(fb, 20, 42);
            if (s_confirm_armed) {
                draw_button(fb, B_DLG_YES, "Allow (A)", C_OK, C_WHITE, C_OK);
                draw_button(fb, B_DLG_NO, "Deny (B)", C_DANGER, C_WHITE, C_DANGER);
            } else {                // greyed out until the dialog accepts an answer
                draw_button(fb, B_DLG_YES, "Allow (A)", C_KEY_SPECIAL, C_DIM, C_BORDER);
                draw_button(fb, B_DLG_NO, "Deny (B)", C_KEY_SPECIAL, C_DIM, C_BORDER);
            }
        } else if (s_dialog == DLG_RISK) {
            draw_risk(fb);
        } else if (s_dialog == DLG_MIC) {
            draw_mic(fb);
        } else if (s_dialog == DLG_LEAVE) {
            draw_panel(fb, "Keep this session?", "It has not been saved. Without saving, it is gone for good.", C_TEXT);
            draw_button(fb, B_DLG_DROP, "Don't save (X)", C_KEY, C_DANGER, C_BORDER);
            draw_button(fb, B_DLG_YES, "Save (A)", C_ACCENT, C_ACCENT_TXT, C_ACCENT);
            draw_button(fb, B_DLG_NO, "Cancel (B)", C_KEY_SPECIAL, C_KEY_TXT, C_BORDER);
        } else if (s_dialog == DLG_DELETE) {
            char t[140];
            snprintf(t, sizeof(t), "%s\n\nThis cannot be undone.", s_chat_sel >= 0 && s_chat_sel < s_nchats ? s_chat_labels[s_chat_sel] : "");
            draw_panel(fb, "Delete this saved session?", t, C_ERR);
            draw_button(fb, B_DLG_YES, "Delete (A)", C_DANGER, C_WHITE, C_DANGER);
            draw_button(fb, B_DLG_NO, "Cancel (B)", C_KEY_SPECIAL, C_KEY_TXT, C_BORDER);
        } else if (s_dialog == DLG_MENU) {
            draw_panel(fb, "Menu", "", C_TEXT);
            draw_button(fb, B_M_SAVE, s_session_saved ? "Saved (keeps saving)" : "Save session", C_KEY, s_session_saved ? C_DIM : C_KEY_TXT, C_BORDER);
            draw_button(fb, B_M_NEW, "New session", C_KEY, C_KEY_TXT, C_BORDER);
            draw_button(fb, B_M_CHATS, "Saved sessions", C_KEY, C_KEY_TXT, C_BORDER);
            draw_button(fb, B_M_SETTINGS, "Settings", C_KEY, C_KEY_TXT, C_BORDER);
            draw_button(fb, B_M_USAGE, "Usage and cost", C_KEY, C_KEY_TXT, C_BORDER);
            draw_button(fb, B_M_TITLE, "Title screen", C_KEY, C_KEY_TXT, C_BORDER);
            draw_button(fb, B_M_CLOSE, "Close (B)", C_KEY_SPECIAL, C_KEY_TXT, C_BORDER);
            const btn_t *b = find_btn(B_M_SAVE + s_list_cur);
            if (b) draw_focus(fb, b->x, b->y, b->w, b->h);
        } else if (s_dialog == DLG_PHOTO) {
            draw_panel(fb, "Photo", "", C_TEXT);
            draw_button(fb, B_P_CAMERA, "Take a photo", C_KEY, C_KEY_TXT, C_BORDER);
            draw_button(fb, B_P_PICK, "Choose from the SD card", C_KEY, C_KEY_TXT, C_BORDER);
            if (s_has_photo) draw_button(fb, B_P_REMOVE, "Remove the photo", C_KEY, C_DANGER, C_BORDER);
            draw_button(fb, B_P_CLOSE, "Close (B)", C_KEY_SPECIAL, C_KEY_TXT, C_BORDER);
            const btn_t *b = find_btn(B_P_CAMERA + s_list_cur);
            draw_focus(fb, b->x, b->y, b->w, b->h);
        } else if (s_dialog == DLG_GRID) {
            draw_grid(fb);
        } else if (s_dialog == DLG_CHATS) {
            char title[40];
            int pages = (s_nchats + CHATS_PER_PAGE - 1) / CHATS_PER_PAGE;
            snprintf(title, sizeof(title), pages > 1 ? "Saved sessions (%d/%d)" : "Saved sessions", s_chat_page + 1, pages);
            draw_panel(fb, title, s_nchats ? "" : "No saved sessions yet. In a session, press Save to keep it.", C_TEXT);
            for (int i = 0; i < CHATS_PER_PAGE; i++) {
                int idx = s_chat_page * CHATS_PER_PAGE + i;
                if (idx >= s_nchats) break;
                const btn_t *b = find_btn(B_LIST0 + i);
                gfx_round(fb, b->x, b->y, b->w, b->h, s_pressed == B_LIST0 + i ? C_KEY_DOWN : C_KEY, C_BORDER);
                gfx_text(fb, b->x + 4, b->y + (b->h - FONT_HEIGHT) / 2, s_chat_labels[idx], (b->w - 8) / FONT_WIDTH, C_KEY_TXT, false);
                if (i == s_list_cur) draw_focus(fb, b->x, b->y, b->w, b->h);
                draw_button(fb, B_DEL0 + i, "x", C_KEY, C_DANGER, C_BORDER);
            }
            if (s_nchats && !(s_chat_page > 0 && (s_chat_page + 1) * CHATS_PER_PAGE < s_nchats) && s_nchats <= CHATS_PER_PAGE)
                gfx_text(fb, 18, 155, "A: open  X: delete", -1, C_DIM, false);
            if (s_chat_page > 0) draw_button(fb, B_PREV, "< Prev", C_KEY, C_KEY_TXT, C_BORDER);
            if ((s_chat_page + 1) * CHATS_PER_PAGE < s_nchats) draw_button(fb, B_NEXT, "Next >", C_KEY, C_KEY_TXT, C_BORDER);
            draw_button(fb, B_BACK, "Back (B)", C_KEY_SPECIAL, C_KEY_TXT, C_BORDER);
        } else if (s_dialog == DLG_SETTINGS) {
            draw_panel(fb, "Settings", "", C_TEXT);
            for (int i = 0; i < s_nset; i++) {
                const btn_t *b = find_btn(B_SET0 + i);
                bool cur = i == s_set_cursor;
                gfx_round(fb, b->x, b->y, b->w, b->h, s_pressed == B_SET0 + i ? C_KEY_DOWN : C_KEY, cur ? C_ACCENT : C_BORDER);
                gfx_text(fb, b->x + 4, b->y + (b->h - FONT_HEIGHT) / 2, s_set[i].label, -1, C_KEY_TXT, false);
                const char *v = s_set[i].n_choices ? s_set[i].choices[s_set[i].value] : "";
                char vb[40];
                snprintf(vb, sizeof(vb), "< %s >", v);
                gfx_text(fb, b->x + b->w - 4 - gfx_text_w(vb), b->y + (b->h - FONT_HEIGHT) / 2, vb, -1, C_ACCENT, false);
            }
            draw_button(fb, B_SET_SAVE, "Save (A)", C_ACCENT, C_ACCENT_TXT, C_ACCENT);
            draw_button(fb, B_SET_CANCEL, "Cancel (B)", C_KEY_SPECIAL, C_KEY_TXT, C_BORDER);
        } else if (s_dialog == DLG_INFO) {
            draw_panel(fb, s_info_title, "", C_TEXT);
            draw_dlg_text(fb, 20, 42);
            draw_button(fb, B_INFO_OK, "OK (A)", C_ACCENT, C_ACCENT_TXT, C_ACCENT);
        }
        return true;
    }
    if (title_on()) { draw_title_bottom(fb); return true; }
    switch (s_mode) {
        case UIM_CONNECTING: {
            draw_panel(fb, "Connecting to Wi-Fi", s_mode_text, C_TEXT);
            int phase = (int)((now / 180) % 6);
            for (int i = 0; i < 3; i++) {
                bool on = phase == i || phase == i + 1;
                gfx_disc(fb, 112 + i * 14, 150, on ? 4 : 3, on ? C_CLAUDE_TAG : C_DOT_DIM);
            }
            return true;
        }
        case UIM_SETUP:
            draw_panel(fb, "Setup needed", s_mode_text, C_ERR);
            gfx_text_center(fb, 10, 160, 236, "START+SELECT: exit", C_DIM, false);
            return true;
        case UIM_WIFI_FAIL:
            draw_panel(fb, "Could not connect", s_mode_text, C_ERR);
            draw_button(fb, B_RETRY, "Retry (A)", C_ACCENT, C_ACCENT_TXT, C_ACCENT);
            return true;
        case UIM_READY:
            break;
    }
    draw_tabs(fb);
    if (s_tab == TAB_KEYS) {
        gfx_fill(fb, 0, TAB_H, SCREEN_W, KB_Y - 2 - TAB_H, C_KB_BG);
        draw_text_box(fb, now);
        draw_keyboard(fb);
    } else {
        draw_canvas_mode(fb);
    }
    return true;
}
