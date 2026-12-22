// PC implementation of platform.h for tests.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

#include "../source/platform.h"

const char *g_host_sd_root = "./sdroot/";
int g_confirm_answer = 1;          // what plat_confirm returns
int g_confirm_calls = 0;
char g_last_confirm[700];
char g_transcript[65536];

const char *plat_sd_root(void) { return g_host_sd_root; }
int plat_battery_percent(bool *charging) { *charging = false; return 75; }
void plat_wifi_info(char *buf, size_t n) { snprintf(buf, n, "host test"); }
bool plat_confirm(const char *q)
{
    g_confirm_calls++;
    snprintf(g_last_confirm, sizeof(g_last_confirm), "%s", q);
    return g_confirm_answer;
}
void plat_status(const char *msg) { (void)msg; }
void plat_lock(void) {}
void plat_unlock(void) {}
bool plat_cancelled(void) { return false; }
void plat_yield(void) { usleep(200); }
unsigned long plat_millis(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (unsigned long)(tv.tv_sec * 1000UL + tv.tv_usec / 1000);
}
void plat_transcript(char role, const char *text)
{
    size_t l = strlen(g_transcript);
    snprintf(g_transcript + l, sizeof(g_transcript) - l, "[%c] %s\n", role, text);
    if (getenv("VERBOSE")) printf("    [%c] %s\n", role, text);
}

// Streaming / replay / quick replies (recorded for tests)
char g_stream_text[65536];
int g_stream_bubbles;
char g_quick[3][24];
int g_quick_n;
void plat_stream_begin(void) { g_stream_bubbles++; plat_transcript('s', "(stream begin)"); }
void plat_stream_text(const char *d) { size_t l = strlen(g_stream_text); snprintf(g_stream_text + l, sizeof(g_stream_text) - l, "%s", d); }
void plat_stream_end(const char *full) { plat_transcript('c', full); }
void plat_show(char role, const char *text) { plat_transcript((char)(role - 32), text); }   // upper-case role = replay
void plat_quick_replies(char opts[][24], int n)
{
    g_quick_n = n;
    for (int i = 0; i < n && i < 3; i++) snprintf(g_quick[i], 24, "%s", opts[i]);
}
