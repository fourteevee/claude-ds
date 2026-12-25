// PC version of Claude DS (same agent/tools/network code) for testing your
// config and API key before using the DSi.
//   ./claudeds-pc /run/media/$USER/<SD card>/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

#include "../source/claude.h"
#include "../source/config.h"
#include "../source/net.h"
#include "../source/platform.h"

static char s_root[512] = "./";

const char *plat_sd_root(void) { return s_root; }
int plat_battery_percent(bool *charging) { *charging = false; return -1; }
void plat_wifi_info(char *buf, size_t n) { snprintf(buf, n, "PC test client (not on the DSi)"); }
void plat_step(const char *what) { (void)what; }
bool plat_wait_online(unsigned long ms) { (void)ms; return true; }
void plat_wifi_restart(void) { }
void plat_status(const char *msg) { fprintf(stderr, "\r\033[2m%-40s\033[0m\r", msg); }
bool plat_cancelled(void) { return false; }
void plat_lock(void) {}
void plat_unlock(void) {}
void plat_yield(void) { usleep(1000); }
unsigned long plat_millis(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (unsigned long)(tv.tv_sec * 1000UL + tv.tv_usec / 1000);
}
bool plat_confirm(const char *q)
{
    printf("\n\033[33mClaude wants to change files:\n%s\nAllow? [y/N] \033[0m", q);
    fflush(stdout);
    char b[16];
    return fgets(b, sizeof b, stdin) && (b[0] == 'y' || b[0] == 'Y');
}
bool plat_confirm_risky(const char *q) { printf("\n\033[41m UNCHECKED SOURCE \033[0m"); return plat_confirm(q); }
void plat_stream_begin(void) { printf("\033[1;33mClaude:\033[0m "); fflush(stdout); }
void plat_stream_text(const char *d) { fputs(d, stdout); fflush(stdout); }
void plat_stream_end(const char *full) { (void)full; printf("\n"); }
void plat_show(char role, const char *text) { printf("[%c] %s\n", role, text); }
void plat_quick_replies(char opts[][24], int n) { for (int i = 0; i < n; i++) printf("  [quick reply] %s\n", opts[i]); }
void plat_transcript(char role, const char *text)
{
    if (role == 'd') return;
    const char *c = role == 'c' ? "\033[1m" : role == 't' ? "\033[33m" : role == 'e' ? "\033[31m" : "\033[32m";
    fprintf(stderr, "\r%-40s\r", "");
    printf("%s%s\033[0m\n", c, text);
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        snprintf(s_root, sizeof s_root, "%s", argv[1]);
        size_t l = strlen(s_root);
        if (l && s_root[l - 1] != '/') strcat(s_root, "/");
    }
    char err[300];
    if (!config_load(err, sizeof err)) { fprintf(stderr, "%s\n", err); return 1; }
    if (net_init(err, sizeof err)) { fprintf(stderr, "%s\n", err); return 1; }
    claude_init();
    printf(APP_NAME " PC test client - SD root %s, model %s. Empty line quits.\n", s_root, g_cfg.model);
    char line[1024];
    for (;;) {
        printf("\n\033[36m> \033[0m");
        fflush(stdout);
        if (!fgets(line, sizeof line, stdin)) break;
        line[strcspn(line, "\n")] = '\0';
        if (!line[0]) break;
        claude_send(line, NULL, 0);
        printf("\033[2m[%lu in / %lu cached / %lu out tokens]\033[0m\n", g_tokens_in, g_tokens_cached, g_tokens_out);
    }
    return 0;
}
