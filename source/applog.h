// Chat/debug log on the SD card: sd:/_nds/claude/logs/
#ifndef APPLOG_H
#define APPLOG_H

#include <stddef.h>
#include <stdint.h>

// Appends "[HH:MM:SS] tag: text" to logs/chat-YYYY-MM-DD.txt. Each call opens,
// appends and closes the file so nothing is lost if the console is switched off.
void applog_line(const char *tag, const char *text);

// Saves a PNG as logs/drawing-YYYYMMDD-HHMMSS.png; writes the file name into
// name_out (may be NULL). Returns 0 on success.
int applog_save_png(const uint8_t *png, size_t len, char *name_out, size_t name_n);

#endif
