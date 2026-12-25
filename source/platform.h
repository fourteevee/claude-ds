// Platform layer: implemented by main_ds.c on the DSi and by tools/host_main.c on a PC (tests).
#ifndef PLATFORM_H
#define PLATFORM_H

#include <stdbool.h>
#include <stddef.h>

#define APP_NAME    "Claude DS"
#define APP_VERSION "1.4.0"

// Root of the SD card, with trailing slash ("sd:/" on DSi).
const char *plat_sd_root(void);

// Battery percentage (0-100) or -1 if unknown. *charging set if known.
int plat_battery_percent(bool *charging);

// One-line Wi-Fi description (IP address etc).
void plat_wifi_info(char *buf, size_t n);

// Ask the user to approve an action on screen. Blocks the calling (worker)
// thread until the user answers. Returns true if approved.
// Long questions scroll, but put what matters most first. Text that comes from
// Claude or a file goes through text_one_line(), so it cannot pose as our own lines.
#define PLAT_CONFIRM_MAX 2400       // longest question, with the terminating 0
bool plat_confirm(const char *question);

// The same with a much louder red warning, for things nobody has checked
// (downloads from any site): a longer lock and other buttons than plat_confirm.
bool plat_confirm_risky(const char *question);

// Short progress message shown in the status bar.
void plat_status(const char *msg);

// What the worker is about to do, as a fixed text (kept as a pointer). It goes to the
// log and onto the "stopped responding" screen, so a hang can be placed.
void plat_step(const char *what);

// Is the Wi-Fi connected? Waits up to `ms` for it (0: only looks), ends early on Stop.
bool plat_wait_online(unsigned long ms);

// A connection failed although the Wi-Fi seemed fine: connect to the router again.
void plat_wifi_restart(void);

// True if the user asked to cancel the running request.
bool plat_cancelled(void);

// Let other threads run (UI) while waiting on the network.
void plat_yield(void);

// Milliseconds since start (monotonic).
unsigned long plat_millis(void);

// Mutual exclusion between the UI and the worker thread (no-op on PC tests).
void plat_lock(void);
void plat_unlock(void);

// Streaming reply text: begin a new Claude bubble, append text as it arrives,
// then end it (full_text is the whole block; it is also written to the log).
void plat_stream_begin(void);
void plat_stream_text(const char *delta);
void plat_stream_end(const char *full_text);

// Show a transcript entry without logging it (used when reopening a saved chat).
void plat_show(char role, const char *text);

// Quick-reply buttons for the user's next message (n = 0 clears them).
void plat_quick_replies(char opts[][24], int n);

// Transcript output: role is 'u' (user), 'c' (Claude), 't' (tool activity), 'e' (error), 'i' (info)
void plat_transcript(char role, const char *text);

#endif
