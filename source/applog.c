#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "applog.h"
#include "config.h"
#include "platform.h"

static void log_dir(char *out, size_t n)
{
    char base[128];
    snprintf(base, sizeof(base), "%s" CLAUDE_DIR_REL, plat_sd_root());
    mkdir(base, 0777);
    snprintf(out, n, "%slogs", base);
    mkdir(out, 0777);
}

void applog_line(const char *tag, const char *text)
{
    if (!g_cfg.save_logs) return;
    char dir[160], path[220];
    log_dir(dir, sizeof(dir));
    time_t now = time(NULL);
    struct tm tmb, *tm = localtime_r(&now, &tmb);
    snprintf(path, sizeof(path), "%s/chat-%04d-%02d-%02d.txt", dir, tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday);
    FILE *f = fopen(path, "a");
    if (!f) return;
    fprintf(f, "[%02d:%02d:%02d] %s: %s\n", tm->tm_hour, tm->tm_min, tm->tm_sec, tag, text ? text : "");
    fclose(f);
}

int applog_save_png(const uint8_t *png, size_t len, char *name_out, size_t name_n)
{
    if (!g_cfg.save_logs) return -1;
    char dir[160], name[64], path[240];
    log_dir(dir, sizeof(dir));
    time_t now = time(NULL);
    struct tm tmb, *tm = localtime_r(&now, &tmb);
    snprintf(name, sizeof(name), "drawing-%04d%02d%02d-%02d%02d%02d.png", tm->tm_year + 1900, tm->tm_mon + 1,
             tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec);
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    size_t w = fwrite(png, 1, len, f);
    int rc = fclose(f);
    if (w != len || rc != 0) return -1;
    if (name_out) snprintf(name_out, name_n, "%s", name);
    return 0;
}
