// Claude DS user interface: see ui.h.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "font.h"
#include "palette.h"
#include "platform.h"
#include "textutil.h"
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
static int s_text_len;
static bool s_shift, s_caps, s_sym;
static unsigned long s_shift_ms;

static uint8_t s_canvas[CANVAS_W * CANVAS_H];
static bool s_has_drawing;
enum { TOOL_PEN, TOOL_ERASER };
static int s_tool = TOOL_PEN, s_pen_color = 1, s_pen_big;
static int s_last_cx = -1, s_last_cy = -1, s_touch_frames;

enum { DLG_NONE, DLG_CONFIRM, DLG_NEWCHAT, DLG_MENU, DLG_CHATS, DLG_SETTINGS, DLG_INFO };
static int s_dialog = DLG_NONE;
static char s_dialog_text[700];
static char s_info_title[40];
#define MAX_CHATS 30
#define CHATS_PER_PAGE 5
static char s_chat_labels[MAX_CHATS][48];
static int s_nchats, s_chat_page, s_chat_sel = -1;
#define MAX_SET 6
static ui_setting_row s_set[MAX_SET];
static int s_nset, s_set_cursor;
static volatile int s_confirm_answer = -1;
// An approval dialog can appear while the user is typing. It only accepts an
// answer once it has been on screen for a moment and the stylus and the A/B
// buttons have been released, so a keystroke already under way cannot approve it.
#define CONFIRM_ARM_MS 700
static volatile bool s_confirm_armed, s_confirm_timed;
static unsigned long s_confirm_ms;      // input clock when the dialog was first seen by ui_input

// touch tracking for buttons/keys
static int s_pressed = -1;           // id of the key/button under the stylus
static unsigned long s_press_ms, s_repeat_ms;
static bool s_touch_prev;

// ---------------------------------------------------------------- keyboard layout
enum { K_BKSP = -1, K_ENTER = -2, K_SHIFT = -3, K_SYM = -4, K_SEND = -5 };
typedef struct { int code; const char *label; int units2; } kdef_t;   // units2 = width in half-units
typedef struct { int code; const char *label; int x, y, w, h; } ukey_t;

#define KC(c) { c, NULL, 2 }
static const kdef_t kb_norm[5][13] = {
    { KC('1'),KC('2'),KC('3'),KC('4'),KC('5'),KC('6'),KC('7'),KC('8'),KC('9'),KC('0'),{K_BKSP,"<--",4},{0,0,0} },
    { KC('q'),KC('w'),KC('e'),KC('r'),KC('t'),KC('y'),KC('u'),KC('i'),KC('o'),KC('p'),KC('\''),KC('-'),{0,0,0} },
    { KC('a'),KC('s'),KC('d'),KC('f'),KC('g'),KC('h'),KC('j'),KC('k'),KC('l'),KC('!'),{K_ENTER,"Enter",4},{0,0,0} },
    { {K_SHIFT,"Shift",4},KC('z'),KC('x'),KC('c'),KC('v'),KC('b'),KC('n'),KC('m'),KC(','),KC('.'),KC('?'),{0,0,0} },
    { {K_SYM,"#+=",4},KC('/'),{' ',"",10},KC('@'),{K_SEND,"Send",6},{0,0,0} },
};
static const kdef_t kb_sym[5][13] = {
    { KC('!'),KC('@'),KC('#'),KC('$'),KC('%'),KC('^'),KC('&'),KC('*'),KC('('),KC(')'),{K_BKSP,"<--",4},{0,0,0} },
    { KC('~'),KC('`'),KC('|'),KC('\\'),KC('{'),KC('}'),KC('['),KC(']'),KC('<'),KC('>'),KC('+'),KC('='),{0,0,0} },
    { KC('_'),KC(':'),KC('"'),KC('\''),KC(';'),KC('/'),KC('*'),KC('&'),KC('%'),KC('$'),{K_ENTER,"Enter",4},{0,0,0} },
    { {K_SHIFT,"Shift",4},KC('-'),KC('+'),KC('='),KC('('),KC(')'),KC(','),KC('.'),KC('?'),KC('!'),KC('#'),{0,0,0} },
    { {K_SYM,"abc",4},KC('/'),{' ',"",10},KC('@'),{K_SEND,"Send",6},{0,0,0} },
};
static ukey_t s_keys[2][64];
static int s_nkeys[2];

static void layout_keys(void)
{
    for (int layer = 0; layer < 2; layer++) {
        const kdef_t (*rows)[13] = layer ? kb_sym : kb_norm;
        int n = 0;
        for (int r = 0; r < 5; r++) {
            int count = 0, units = 0;
            while (rows[r][count].units2) { units += rows[r][count].units2; count++; }
            int avail = 252 - (count - 1) * KEY_GAP;
            int x = 2, acc = 0;
            for (int i = 0; i < count; i++) {
                acc += rows[r][i].units2;
                int xend = 2 + (avail * acc) / units + i * KEY_GAP;
                ukey_t *k = &s_keys[layer][n++];
                k->code = rows[r][i].code;
                k->label = rows[r][i].label;
                k->x = x;
                k->y = KB_Y + r * (KEY_H + KEY_GAP);
                k->w = xend - x;
                k->h = KEY_H;
                x = xend + KEY_GAP;
            }
        }
        s_nkeys[layer] = n;
    }
}

// ---------------------------------------------------------------- buttons (ids >= 1000)
enum {
    B_TAB_KEYS = 1000, B_TAB_DRAW, B_TAB_PHOTO, B_MENU, B_STOP,
    B_PEN, B_ERASER, B_SIZE, B_COLOR0, B_COLOR1, B_COLOR2, B_COLOR3, B_CLEAR, B_DRAW_SEND,
    B_DLG_YES, B_DLG_NO, B_RETRY,
    B_M_NEW, B_M_CHATS, B_M_SETTINGS, B_M_USAGE, B_M_CLOSE,
    B_LIST0, B_LIST1, B_LIST2, B_LIST3, B_LIST4, B_PREV, B_NEXT, B_BACK,
    B_SET0, B_SET1, B_SET2, B_SET3, B_SET4, B_SET5, B_SET_SAVE, B_SET_CANCEL,
    B_INFO_OK,
    B_QR0 = 1100, B_QR1, B_QR2, B_QR3,     // dynamic rectangles (see qr_rect)
};
typedef struct { int id, x, y, w, h; } btn_t;
static const btn_t s_btns[] = {
    { B_TAB_KEYS, 2, 1, 62, 16 }, { B_TAB_DRAW, 66, 1, 46, 16 }, { B_TAB_PHOTO, 114, 1, 52, 16 },
    { B_MENU, 196, 1, 58, 16 }, { B_STOP, 184, 1, 70, 16 },
    { B_PEN, 2, TOOL_Y, 28, TOOL_H }, { B_ERASER, 32, TOOL_Y, 36, TOOL_H }, { B_SIZE, 70, TOOL_Y, 22, TOOL_H },
    { B_COLOR0, 95, TOOL_Y, 16, TOOL_H }, { B_COLOR1, 113, TOOL_Y, 16, TOOL_H },
    { B_COLOR2, 131, TOOL_Y, 16, TOOL_H }, { B_COLOR3, 149, TOOL_Y, 16, TOOL_H },
    { B_CLEAR, 168, TOOL_Y, 36, TOOL_H }, { B_DRAW_SEND, 206, TOOL_Y, 48, TOOL_H },
    { B_DLG_YES, 22, 140, 100, 24 }, { B_DLG_NO, 134, 140, 100, 24 },
    { B_RETRY, 78, 140, 100, 24 },
    { B_M_NEW, 40, 44, 176, 22 }, { B_M_CHATS, 40, 70, 176, 22 }, { B_M_SETTINGS, 40, 96, 176, 22 },
    { B_M_USAGE, 40, 122, 176, 22 }, { B_M_CLOSE, 78, 150, 100, 22 },
    { B_LIST0, 16, 42, 224, 20 }, { B_LIST1, 16, 63, 224, 20 }, { B_LIST2, 16, 84, 224, 20 },
    { B_LIST3, 16, 105, 224, 20 }, { B_LIST4, 16, 126, 224, 20 },
    { B_PREV, 16, 150, 56, 22 }, { B_NEXT, 76, 150, 56, 22 }, { B_BACK, 164, 150, 76, 22 },
    { B_SET0, 16, 41, 224, 17 }, { B_SET1, 16, 59, 224, 17 }, { B_SET2, 16, 77, 224, 17 },
    { B_SET3, 16, 95, 224, 17 }, { B_SET4, 16, 113, 224, 17 }, { B_SET5, 16, 131, 224, 17 },
    { B_SET_SAVE, 22, 153, 100, 20 }, { B_SET_CANCEL, 134, 153, 100, 20 },
    { B_INFO_OK, 78, 150, 100, 22 },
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

// Which buttons are live in the current state
static bool btn_active(int id)
{
    switch (s_dialog) {
        case DLG_CONFIRM: case DLG_NEWCHAT: return id == B_DLG_YES || id == B_DLG_NO;
        case DLG_MENU: return id >= B_M_NEW && id <= B_M_CLOSE;
        case DLG_CHATS:
            if (id >= B_LIST0 && id <= B_LIST4) return s_chat_page * CHATS_PER_PAGE + (id - B_LIST0) < s_nchats;
            if (id == B_PREV) return s_chat_page > 0;
            if (id == B_NEXT) return (s_chat_page + 1) * CHATS_PER_PAGE < s_nchats;
            return id == B_BACK;
        case DLG_SETTINGS:
            if (id >= B_SET0 && id <= B_SET5) return id - B_SET0 < s_nset;
            return id == B_SET_SAVE || id == B_SET_CANCEL;
        case DLG_INFO: return id == B_INFO_OK;
        default: break;
    }
    if (s_mode == UIM_WIFI_FAIL) return id == B_RETRY;
    if (s_mode != UIM_READY) return false;
    switch (id) {
        case B_TAB_KEYS: case B_TAB_DRAW: return true;
        case B_TAB_PHOTO: case B_MENU: return !s_busy;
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
    return s_dialog == DLG_NONE && s_mode == UIM_READY && s_tab == TAB_KEYS && !s_busy && s_text_len == 0 &&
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
    s_dialog = DLG_CHATS;
    s_pressed = -1;
    s_bot_dirty = true;
}
int ui_selected_chat(void) { return s_chat_sel; }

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
    snprintf(s_dialog_text, sizeof(s_dialog_text), "%s", text);
    s_dialog = DLG_INFO;
    s_pressed = -1;
    s_bot_dirty = true;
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

void ui_set_online(bool online) { s_online = online; s_top_dirty = true; }

void ui_confirm_begin(const char *question)
{
    snprintf(s_dialog_text, sizeof(s_dialog_text), "%s", question);
    s_confirm_answer = -1;
    s_confirm_armed = false;
    s_confirm_timed = false;
    s_dialog = DLG_CONFIRM;
    s_pressed = -1;
    s_bot_dirty = true;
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
    s_text_len = 0;
    s_text[0] = '\0';
    memset(s_canvas, 0, sizeof(s_canvas));
    s_has_drawing = false;
    s_has_photo = false;
    s_tab = TAB_KEYS;
    s_bot_dirty = true;
}

// ---------------------------------------------------------------- input handling
static void type_char(int c)
{
    if (s_text_len >= UI_INPUT_MAX) return;
    if (c >= 'a' && c <= 'z' && (s_shift || s_caps)) c -= 32;
    s_text[s_text_len++] = (char)c;
    s_text[s_text_len] = '\0';
    if (s_shift && !s_caps) s_shift = false;
}

static void backspace(void)
{
    if (s_text_len > 0) s_text[--s_text_len] = '\0';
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
    if (qr_visible()) {
        for (int i = 0; i < qr_count(); i++) {
            int rx, ry, rw, rh;
            if (qr_rect(i, &rx, &ry, &rw, &rh) && in_rect(x, y, rx, ry, rw, rh)) return B_QR0 + i;
        }
    }
    for (size_t i = 0; i < sizeof(s_btns) / sizeof(s_btns[0]); i++)
        if (btn_active(s_btns[i].id) && in_rect(x, y, s_btns[i].x, s_btns[i].y, s_btns[i].w, s_btns[i].h))
            return s_btns[i].id;
    if (s_dialog == DLG_NONE && s_mode == UIM_READY && s_tab == TAB_KEYS) {
        int layer = s_sym ? 1 : 0;
        for (int i = 0; i < s_nkeys[layer]; i++) {
            ukey_t *k = &s_keys[layer][i];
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
    return s_mode == UIM_READY && !s_busy && s_dialog == DLG_NONE && (s_text_len > 0 || s_has_drawing || s_has_photo);
}

// Activate a key/button (on stylus press, or physical button)
static ui_action_t activate(int id)
{
    if (id >= B_QR0 && id <= B_QR3) {
        int i = id - B_QR0;
        if (i >= qr_count()) return UI_ACT_NONE;
        if (i >= s_nqr) return UI_ACT_RETRY_SEND;
        snprintf(s_text, sizeof(s_text), "%s", s_qr[i]);
        s_text_len = (int)strlen(s_text);
        return can_send() ? UI_ACT_SEND : UI_ACT_NONE;
    }
    if (id >= 1000) {
        switch (id) {
            case B_TAB_KEYS: s_tab = TAB_KEYS; break;
            case B_TAB_DRAW: s_tab = TAB_DRAW; break;
            case B_TAB_PHOTO: return UI_ACT_CAMERA;
            case B_MENU: s_dialog = DLG_MENU; break;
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
                else if (d == DLG_NEWCHAT) return UI_ACT_NEWCHAT;
                break;
            }
            case B_DLG_NO:
                if (s_dialog == DLG_CONFIRM) s_confirm_answer = 0;
                s_dialog = DLG_NONE;
                break;
            case B_RETRY: return UI_ACT_RETRY;
            case B_M_NEW: s_dialog = DLG_NEWCHAT; break;
            case B_M_CHATS: s_dialog = DLG_NONE; return UI_ACT_OPEN_CHATS;
            case B_M_SETTINGS: s_dialog = DLG_NONE; return UI_ACT_OPEN_SETTINGS;
            case B_M_USAGE: s_dialog = DLG_NONE; return UI_ACT_OPEN_USAGE;
            case B_M_CLOSE: case B_BACK: case B_INFO_OK: case B_SET_CANCEL: s_dialog = DLG_NONE; break;
            case B_PREV: if (s_chat_page > 0) s_chat_page--; break;
            case B_NEXT: if ((s_chat_page + 1) * CHATS_PER_PAGE < s_nchats) s_chat_page++; break;
            case B_LIST0: case B_LIST1: case B_LIST2: case B_LIST3: case B_LIST4: {
                int idx = s_chat_page * CHATS_PER_PAGE + (id - B_LIST0);
                if (idx < s_nchats) { s_chat_sel = idx; s_dialog = DLG_NONE; return UI_ACT_LOAD_CHAT; }
                break;
            }
            case B_SET0: case B_SET1: case B_SET2: case B_SET3: case B_SET4: case B_SET5: {
                ui_setting_row *r = &s_set[id - B_SET0];
                s_set_cursor = id - B_SET0;
                if (r->n_choices > 0) r->value = (r->value + 1) % r->n_choices;
                break;
            }
            case B_SET_SAVE: s_dialog = DLG_NONE; return UI_ACT_SAVE_SETTINGS;
        }
        return UI_ACT_NONE;
    }
    ukey_t *k = &s_keys[s_sym ? 1 : 0][id];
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
        case K_SYM: s_sym = !s_sym; break;
        case K_SEND: if (can_send()) return UI_ACT_SEND; break;
        default: type_char(k->code); break;
    }
    return UI_ACT_NONE;
}

ui_action_t ui_input(const ui_input_t *in)
{
    ui_action_t act = UI_ACT_NONE;
    uint32_t down = in->down, rep = in->repeat;

    // scrolling works everywhere (except the settings list, which uses the D-pad)
    if (s_dialog != DLG_SETTINGS) {
        if (rep & UIK_UP) scroll_by(LINE_H);
        if (rep & UIK_DOWN) scroll_by(-LINE_H);
    }
    if (down & UIK_L) scroll_by(VIEW_H - 24);
    if (down & UIK_R) scroll_by(-(VIEW_H - 24));

    if ((in->held & UIK_START) && (in->held & UIK_SELECT) && !s_busy && s_dialog == DLG_NONE) return UI_ACT_EXIT;

    // Approval dialog: wait until it has been visible for a moment and nothing is held.
    bool confirm_locked = false;
    if (s_dialog == DLG_CONFIRM && !s_confirm_armed) {
        if (!s_confirm_timed) { s_confirm_ms = in->now_ms; s_confirm_timed = true; }
        if (in->now_ms - s_confirm_ms >= CONFIRM_ARM_MS && !in->touch && !(in->held & (UIK_A | UIK_B))) {
            s_confirm_armed = true;
            s_bot_dirty = true;
        } else {
            confirm_locked = true;
        }
    }

    // physical buttons
    if (confirm_locked) {
        // no answer accepted yet
    } else if (s_dialog == DLG_CONFIRM || s_dialog == DLG_NEWCHAT) {
        if (down & UIK_A) { act = activate(B_DLG_YES); s_bot_dirty = true; return act; }
        if (down & UIK_B) { act = activate(B_DLG_NO); s_bot_dirty = true; return act; }
    } else if (s_dialog == DLG_MENU || s_dialog == DLG_CHATS || s_dialog == DLG_INFO) {
        if (down & (UIK_B | UIK_SELECT)) { s_dialog = DLG_NONE; s_bot_dirty = true; return UI_ACT_NONE; }
        if ((down & UIK_A) && s_dialog == DLG_INFO) { s_dialog = DLG_NONE; s_bot_dirty = true; return UI_ACT_NONE; }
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
    } else if (s_mode == UIM_WIFI_FAIL) {
        if (down & UIK_A) return UI_ACT_RETRY;
    } else if (s_mode == UIM_READY) {
        if (down & UIK_START) {
            if (can_send()) return UI_ACT_SEND;
        }
        if (down & UIK_SELECT && !s_busy) { s_dialog = DLG_MENU; s_bot_dirty = true; }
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
        bool on_canvas = s_dialog == DLG_NONE && s_mode == UIM_READY && s_tab == TAB_DRAW &&
                         in_rect(in->tx, in->ty, CANVAS_X, CANVAS_Y, CANVAS_W, CANVAS_H);
        if (on_canvas) {
            s_pressed = -2;    // drawing
            s_last_cx = in->tx - CANVAS_X;
            s_last_cy = in->ty - CANVAS_Y;
            canvas_line(s_last_cx, s_last_cy, s_last_cx, s_last_cy);
        } else {
            s_pressed = confirm_locked ? -1 : hit_test(in->tx, in->ty);
            s_press_ms = s_repeat_ms = in->now_ms;
            if (s_pressed >= 0) {
                ui_action_t a = activate(s_pressed);
                if (a != UI_ACT_NONE) act = a;
            }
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
        } else if (s_pressed >= 0 && s_pressed < 1000) {
            // key repeat for backspace
            ukey_t *k = &s_keys[s_sym ? 1 : 0][s_pressed];
            if (k->code == K_BKSP && in->now_ms - s_press_ms > 450 && in->now_ms - s_repeat_ms > 60) {
                backspace();
                s_repeat_ms = in->now_ms;
                s_bot_dirty = true;
            }
        }
    } else if (!touching && s_touch_prev) {
        if (s_pressed != -1) s_bot_dirty = true;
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

bool ui_render_top(fb_t *fb, unsigned long now)
{
    bool anim = s_busy || s_mode == UIM_CONNECTING;
    if (anim && now - s_last_anim_top >= 120) s_top_dirty = true;
    if (now - s_last_header_ms >= 10000) s_top_dirty = true;
    if (!s_top_dirty) return false;
    s_last_anim_top = now;
    s_last_header_ms = now;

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

static void draw_wrapped(fb_t *fb, int x, int y, int cols, int max_lines, const char *text, uint8_t col, bool bold)
{
    wrapacc_t w = {0};
    text_wrap(text, cols, wrap_cb, &w);
    for (int i = 0; i < w.n; i++) {
        if (i < max_lines) gfx_text(fb, x, y + i * LINE_H, w.lines[i], -1, col, bold);
        free(w.lines[i]);
    }
    free(w.lines);
}

static void draw_tabs(fb_t *fb)
{
    gfx_fill(fb, 0, 0, SCREEN_W, TAB_H, C_HEADER);
    char draw_label[16];
    snprintf(draw_label, sizeof(draw_label), s_has_drawing ? "Draw*" : "Draw");
    draw_button(fb, B_TAB_KEYS, "Keyboard", s_tab == TAB_KEYS ? C_ACCENT : C_HEADER,
                s_tab == TAB_KEYS ? C_ACCENT_TXT : C_HEADER_DIM, s_tab == TAB_KEYS ? C_ACCENT : C_HEADER_DIM);
    draw_button(fb, B_TAB_DRAW, draw_label, s_tab == TAB_DRAW ? C_ACCENT : C_HEADER,
                s_tab == TAB_DRAW ? C_ACCENT_TXT : C_HEADER_DIM, s_tab == TAB_DRAW ? C_ACCENT : C_HEADER_DIM);
    draw_button(fb, B_TAB_PHOTO, s_has_photo ? "Photo*" : "Photo", C_HEADER, s_busy ? C_DIALOG_SHADE : C_HEADER_DIM,
                s_busy ? C_DIALOG_SHADE : C_HEADER_DIM);
    if (s_busy) draw_button(fb, B_STOP, "Stop (B)", C_DANGER, C_WHITE, C_DANGER);
    else draw_button(fb, B_MENU, "Menu", C_HEADER, C_HEADER_DIM, C_HEADER_DIM);
}

static void draw_text_box(fb_t *fb, unsigned long now)
{
    gfx_round(fb, 2, BOX_Y, 252, BOX_H, C_CARD, C_BORDER);
    int tx = 8, ty = BOX_Y + 4;
    int cols = BOX_COLS;
    if (s_has_photo) {              // small preview of the attached photo on the right
        int pw = PHOTO_TW / 2, ph = PHOTO_TH / 2, px0 = 250 - pw, py0 = BOX_Y + 4;
        gfx_fill(fb, px0 - 1, py0 - 1, pw + 2, ph + 2, C_BORDER);
        for (int y = 0; y < ph; y++)
            for (int x = 0; x < pw; x++) {
                int X = px0 + x, Y = py0 + y;
                if (X >= 0 && X < SCREEN_W && Y >= 0 && Y < SCREEN_H) fb->px[Y * SCREEN_W + X] = s_photo[(y * 2) * PHOTO_TW + x * 2];
            }
        cols = (px0 - 4 - tx) / FONT_WIDTH;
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
            }
            return;
        }
        const char *ph = s_busy ? "Claude is replying... you can type your next message."
                       : s_has_photo ? "Photo attached. Add a question, or press Send."
                       : s_has_drawing ? "Add a caption, or press Send to send your drawing."
                                       : "Type a message, tap Draw to sketch or Photo for the camera.";
        draw_wrapped(fb, tx, ty, cols, BOX_LINES, ph, C_DIM, false);
        if ((now / 500) % 2 == 0 && !s_busy) gfx_fill(fb, tx, ty, 1, FONT_HEIGHT, C_ACCENT);
        return;
    }
    // Wrap the typed text (char wrap for very long words is handled by text_wrap's hard cut)
    wrapacc_t w = {0};
    text_wrap(s_text, cols, wrap_cb, &w);
    if (w.n == 0) wrap_cb("", &w);
    if (w.n == 0) return;           // out of memory
    int first = w.n > BOX_LINES ? w.n - BOX_LINES : 0;
    for (int i = first; i < w.n; i++)
        gfx_text(fb, tx, ty + (i - first) * LINE_H, w.lines[i], -1, C_TEXT, false);
    if ((now / 500) % 2 == 0) {
        int last = w.n - 1 - first;
        int cx = tx + (int)strlen(w.lines[w.n - 1]) * FONT_WIDTH;
        if (cx > 250) cx = 250;
        gfx_fill(fb, cx, ty + last * LINE_H, 1, FONT_HEIGHT, C_ACCENT);
    }
    for (int i = 0; i < w.n; i++) free(w.lines[i]);
    free(w.lines);
    if (s_text_len > UI_INPUT_MAX - 100) {
        char cnt[16];
        snprintf(cnt, sizeof(cnt), "%d/%d", s_text_len, UI_INPUT_MAX);
        gfx_text(fb, 250 - gfx_text_w(cnt), BOX_Y + BOX_H - 13, cnt, -1, C_DIM, false);
    }
}

static void draw_keyboard(fb_t *fb)
{
    gfx_fill(fb, 0, KB_Y - 2, SCREEN_W, SCREEN_H - KB_Y + 2, C_KB_BG);
    int layer = s_sym ? 1 : 0;
    for (int i = 0; i < s_nkeys[layer]; i++) {
        ukey_t *k = &s_keys[layer][i];
        bool special = k->code < 0;
        uint8_t fill = special ? C_KEY_SPECIAL : C_KEY, txt = C_KEY_TXT;
        char lbl[8];
        if (k->label) snprintf(lbl, sizeof(lbl), "%s", k->label);
        else {
            int c = k->code;
            if (c >= 'a' && c <= 'z' && (s_shift || s_caps)) c -= 32;
            lbl[0] = (char)c;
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
        } else {
            gfx_text_center(fb, k->x, k->y + (k->h - FONT_HEIGHT) / 2 + 1, k->w, lbl, txt, special || k->code == K_SEND);
        }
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

bool ui_render_bottom(fb_t *fb, unsigned long now)
{
    bool blink = s_mode == UIM_READY && s_tab == TAB_KEYS && s_dialog == DLG_NONE;
    bool anim = s_mode == UIM_CONNECTING;
    if ((blink && now - s_last_anim_bot >= 500) || (anim && now - s_last_anim_bot >= 150)) s_bot_dirty = true;
    if (!s_bot_dirty) return false;
    s_bot_dirty = false;
    s_last_anim_bot = now;
    gfx_noclip(fb);

    if (s_dialog != DLG_NONE) {
        if (s_dialog == DLG_CONFIRM) {
            draw_panel(fb, "Allow this change?", s_dialog_text, C_TEXT);
            if (s_confirm_armed) {
                draw_button(fb, B_DLG_YES, "Allow (A)", C_OK, C_WHITE, C_OK);
                draw_button(fb, B_DLG_NO, "Deny (B)", C_DANGER, C_WHITE, C_DANGER);
            } else {                // greyed out until the dialog accepts an answer
                draw_button(fb, B_DLG_YES, "Allow (A)", C_KEY_SPECIAL, C_DIM, C_BORDER);
                draw_button(fb, B_DLG_NO, "Deny (B)", C_KEY_SPECIAL, C_DIM, C_BORDER);
            }
        } else if (s_dialog == DLG_NEWCHAT) {
            draw_panel(fb, "Start a new chat?",
                       "This chat is saved: you can reopen it later from Menu > Saved chats.", C_TEXT);
            draw_button(fb, B_DLG_YES, "New chat (A)", C_ACCENT, C_ACCENT_TXT, C_ACCENT);
            draw_button(fb, B_DLG_NO, "Cancel (B)", C_KEY_SPECIAL, C_KEY_TXT, C_BORDER);
        } else if (s_dialog == DLG_MENU) {
            draw_panel(fb, "Menu", "", C_TEXT);
            draw_button(fb, B_M_NEW, "New chat", C_KEY, C_KEY_TXT, C_BORDER);
            draw_button(fb, B_M_CHATS, "Saved chats", C_KEY, C_KEY_TXT, C_BORDER);
            draw_button(fb, B_M_SETTINGS, "Settings", C_KEY, C_KEY_TXT, C_BORDER);
            draw_button(fb, B_M_USAGE, "Usage and cost", C_KEY, C_KEY_TXT, C_BORDER);
            draw_button(fb, B_M_CLOSE, "Close (B)", C_KEY_SPECIAL, C_KEY_TXT, C_BORDER);
        } else if (s_dialog == DLG_CHATS) {
            char title[40];
            int pages = (s_nchats + CHATS_PER_PAGE - 1) / CHATS_PER_PAGE;
            snprintf(title, sizeof(title), pages > 1 ? "Saved chats (%d/%d)" : "Saved chats", s_chat_page + 1, pages);
            draw_panel(fb, title, s_nchats ? "" : "No saved chats yet. Chats are saved after each reply.", C_TEXT);
            for (int i = 0; i < CHATS_PER_PAGE; i++) {
                int idx = s_chat_page * CHATS_PER_PAGE + i;
                if (idx >= s_nchats) break;
                const btn_t *b = find_btn(B_LIST0 + i);
                gfx_round(fb, b->x, b->y, b->w, b->h, s_pressed == B_LIST0 + i ? C_KEY_DOWN : C_KEY, C_BORDER);
                gfx_text(fb, b->x + 4, b->y + (b->h - FONT_HEIGHT) / 2, s_chat_labels[idx], (b->w - 8) / FONT_WIDTH, C_KEY_TXT, false);
            }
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
            draw_panel(fb, s_info_title, s_dialog_text, C_TEXT);
            draw_button(fb, B_INFO_OK, "OK (A)", C_ACCENT, C_ACCENT_TXT, C_ACCENT);
        }
        return true;
    }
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
