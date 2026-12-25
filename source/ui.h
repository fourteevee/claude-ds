// Claude DS user interface (portable; the DSi glue is in main_ds.c).
// Top screen: header + scrollable chat transcript with a "thinking" animation.
// Bottom screen: tabs for an on-screen keyboard, a PictoChat-style canvas and
// the camera, plus menus and dialogs. Rendering goes into 8-bit framebuffers.
#ifndef UI_H
#define UI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "gfx.h"

// Portable key bits (main_ds.c maps libnds keys onto these)
enum {
    UIK_A = 1 << 0, UIK_B = 1 << 1, UIK_X = 1 << 2, UIK_Y = 1 << 3,
    UIK_L = 1 << 4, UIK_R = 1 << 5, UIK_START = 1 << 6, UIK_SELECT = 1 << 7,
    UIK_UP = 1 << 8, UIK_DOWN = 1 << 9, UIK_LEFT = 1 << 10, UIK_RIGHT = 1 << 11,
};

typedef struct {
    uint32_t down, held, repeat;   // keysDown / keysHeld / keysDownRepeat
    bool touch;                    // stylus on screen
    int tx, ty;
    unsigned long now_ms;
} ui_input_t;

typedef enum {
    UI_ACT_NONE, UI_ACT_SEND, UI_ACT_CANCEL, UI_ACT_NEWCHAT, UI_ACT_RETRY, UI_ACT_EXIT,
    UI_ACT_CAMERA,          // take a photo: main enters camera mode
    UI_ACT_OPEN_PHOTOS,     // choose a photo from the SD card: main calls ui_show_photos()
    UI_ACT_PICK_PHOTO,      // one was chosen: ui_selected_photo()
    UI_ACT_RETRY_SEND,      // "Try again" quick reply: resend the last message
    UI_ACT_OPEN_CHATS,      // menu: main calls ui_show_chats()
    UI_ACT_LOAD_CHAT,       // a saved chat was picked: ui_selected_chat()
    UI_ACT_OPEN_SETTINGS,   // menu: main calls ui_show_settings()
    UI_ACT_SAVE_SETTINGS,   // settings confirmed: ui_setting_value()
    UI_ACT_OPEN_USAGE,      // menu: main calls ui_show_info()
    UI_ACT_MIC,             // Mic tab: start voice input
    UI_ACT_MIC_DONE,        // stop recording and use it
    UI_ACT_MIC_CANCEL,
    UI_ACT_SAVE_CHAT,       // Save: keep this session (and keep saving it)
    UI_ACT_SAVE_LEAVE,      // save it, then do ui_leave_action()
    UI_ACT_DELETE_CHAT,     // delete the saved session ui_selected_chat()
    UI_ACT_TITLE,           // back to the title screen
} ui_action_t;

typedef enum { UIM_CONNECTING, UIM_SETUP, UIM_WIFI_FAIL, UIM_READY } ui_mode_t;

#define CANVAS_W 248
#define CANVAS_H 148
#define THUMB_W (CANVAS_W / 2)
#define THUMB_H (CANVAS_H / 2)
#define PHOTO_TW 96
#define PHOTO_TH 72
#define UI_INPUT_MAX 500

void ui_init(const char *model_name);
void ui_set_mode(ui_mode_t m, const char *text);   // text: setup error / Wi-Fi status
void ui_set_busy(bool busy);
void ui_set_online(bool online);

// Title screen: shown at start (over every mode except UIM_SETUP) until ui_leave_title().
void ui_show_title(void);
void ui_leave_title(void);
bool ui_title_shown(void);
// Tells the UI about the session: leaving one with unsaved messages asks first.
void ui_set_session(bool has_messages, bool saved);
ui_action_t ui_leave_action(void);

// Thread-safe (called from the worker): add a transcript entry.
// role: 'u' user, 'c' Claude, 't' tool, 'e' error, 'i' info.
// thumb: optional image of palette indices (tw x th), copied.
void ui_add_message(char role, const char *text, const uint8_t *thumb, int tw, int th);
void ui_set_status(const char *msg);
void ui_clear_transcript(void);

// Streaming Claude bubble (thread-safe). The last line is hidden while it looks
// like a quick-reply "Options:" line.
void ui_stream_begin(void);
void ui_stream_append(const char *utf8);
void ui_stream_end(void);

// Quick-reply chips shown in the empty text box (thread-safe). retry adds a
// "Try again" chip that resends the last message.
void ui_set_quick_replies(char opts[][24], int n, bool retry);

// File-change approval dialog (worker side): starts it; poll ui_confirm_result.
void ui_confirm_begin(const char *question);
int  ui_confirm_result(void);   // -1 pending, 0 denied, 1 allowed

// The same as a full-screen red warning: locked for 2 seconds, B cancels, X allows.
void ui_confirm_risky_begin(const char *question);

// Voice input dialog. level 0..20.
enum { UI_MIC_OFF, UI_MIC_WAIT, UI_MIC_LISTEN, UI_MIC_BUSY };
void ui_mic_show(int state, int level, int secs, int max_secs);
// Inserts text at the cursor (spaces added around it as needed).
void ui_insert_text(const char *utf8);

// Menus filled in by main_ds.c
void ui_show_chats(const char *const *labels, int n);   // n = 0 shows "no saved chats"
int  ui_selected_chat(void);
typedef struct { const char *label; const char *const *choices; int n_choices; int value; } ui_setting_row;
void ui_show_settings(const ui_setting_row *rows, int n);   // up to 8 rows
int  ui_setting_value(int row);
void ui_show_info(const char *title, const char *text);

// Camera: banner on the top screen while the camera owns the bottom screen.
void ui_set_banner(const char *text);   // NULL hides it
void ui_set_photo(const uint8_t *thumb); // PHOTO_TW x PHOTO_TH palette indices; NULL clears
bool ui_has_photo(void);

// Photo picker: shows n photos in pages. After that main calls ui_photo_wanted() once per
// frame and answers with ui_photo_cell() until nothing is missing (-1).
#define GRID_TW 72
#define GRID_TH 54
void ui_show_photos(int n);
int  ui_photo_wanted(void);
void ui_photo_cell(int photo, const char *name, const uint8_t *px);  // GRID_TW x GRID_TH palette indices; NULL: unreadable
int  ui_selected_photo(void);
const uint8_t *ui_photo_thumb(void);
void ui_force_redraw(void);

ui_action_t ui_input(const ui_input_t *in);

// Outgoing message (valid after UI_ACT_SEND until ui_clear_input()).
const char *ui_get_text(void);
bool ui_has_drawing(void);
const uint8_t *ui_get_canvas(void);        // CANVAS_W x CANVAS_H, values 0..4
void ui_make_thumb(uint8_t *out);          // THUMB_W x THUMB_H palette indices
void ui_clear_input(void);

// Render if needed. Return true when the framebuffer changed.
bool ui_render_top(fb_t *fb, unsigned long now_ms);
bool ui_render_bottom(fb_t *fb, unsigned long now_ms);

#endif
