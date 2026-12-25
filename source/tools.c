// Tools Claude can call on the DSi. Reads are allowed anywhere on the SD card
// except the app's own config (API key). Changes are limited: notes go to
// _nds/claude/notes/ freely; move/copy/mkdir elsewhere need on-screen approval
// and are refused inside the SD-NAND / CFW folders.
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>

#include "config.h"
#include "download.h"
#include "homebrew.h"
#include "platform.h"
#include "program.h"
#include "rescue.h"
#include "rompatch.h"
#include "textutil.h"
#include "tools.h"

// ---------------------------------------------------------------- helpers

typedef struct { char *buf; size_t len, cap; } sbuf;

static void sb_printf(sbuf *s, const char *fmt, ...)
{
    va_list ap;
    for (;;) {
        size_t avail = s->cap - s->len;
        va_start(ap, fmt);
        int n = vsnprintf(s->buf ? s->buf + s->len : NULL, s->buf ? avail : 0, fmt, ap);
        va_end(ap);
        if (n < 0) return;
        if (s->buf && (size_t)n < avail) { s->len += (size_t)n; return; }
        size_t nc = (s->cap ? s->cap * 2 : 512);
        while (nc < s->len + (size_t)n + 1) nc *= 2;
        char *nb = realloc(s->buf, nc);
        if (!nb) return;
        s->buf = nb; s->cap = nc;
    }
}

static char *sb_take(sbuf *s)
{
    if (!s->buf) return strdup("");
    return s->buf;
}

static char *errf(int *is_error, const char *fmt, ...)
{
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    *is_error = 1;
    return strdup(tmp);
}

int tools_normalize_path(const char *in, char *out, size_t outn)
{
    if (!in) in = "";
    while (isspace((unsigned char)*in)) in++;
    if (!strncasecmp(in, "sd:", 3)) in += 3;
    else if (!strncasecmp(in, "sdmc:", 5)) in += 5;
    else if (!strncasecmp(in, "fat:", 4)) return -1; // flashcart, not supported
    size_t o = 0;
    const char *p = in;
    while (*p) {
        while (*p == '/' || *p == '\\') p++;
        if (!*p) break;
        const char *s = p;
        while (*p && *p != '/' && *p != '\\') p++;
        size_t l = (size_t)(p - s);
        if (l == 1 && s[0] == '.') continue;
        if (l == 2 && s[0] == '.' && s[1] == '.') return -1;
        // FatFs drops trailing dots and spaces from each segment, so "claude./x"
        // would open "claude/x" while looking different to the checks below.
        if (s[l - 1] == '.' || s[l - 1] == ' ') return -1;
        for (size_t i = 0; i < l; i++)
            if ((unsigned char)s[i] < 32 || strchr(":*?\"<>|", s[i])) return -1;
        if (o + l + 2 >= outn) return -1;
        if (o) out[o++] = '/';
        memcpy(out + o, s, l);
        o += l;
    }
    out[o] = '\0';
    return 0;
}

static void full_path(const char *rel, char *out, size_t n)
{
    snprintf(out, n, "%s%s", plat_sd_root(), rel);
}

static const char *ci_strstr(const char *h, const char *n)
{
    size_t nl = strlen(n);
    for (; *h; h++)
        if (strncasecmp(h, n, nl) == 0) return h;
    return NULL;
}

static int starts_with_ci(const char *s, const char *prefix)
{
    return strncasecmp(s, prefix, strlen(prefix)) == 0;
}

// Folder or file is part of the console's SD-NAND / CFW / launcher setup.
static int path_protected(const char *rel)
{
    static const char *dirs[] = { "title", "ticket", "sys", "shared1", "shared2", "private",
                                  "import", "progress", "tmp", "photo", "hiya", "_nds" };
    static const char *files[] = { "hiya.dsi", "boot.nds" };
    if (!strcasecmp(rel, "_nds/claude")) return 1;
    if (starts_with_ci(rel, CLAUDE_DIR_REL)) {
        // The app's own folder: notes, the recycle folder, logs and saved chats may
        // be moved or copied. Everything else there is state the tools rely on
        // (config.ini, installed.txt, downloads.txt, memory.txt, the catalog).
        static const char *open_dirs[] = { "notes", "recycle", "logs", "chats" };
        const char *sub = rel + strlen(CLAUDE_DIR_REL);
        for (size_t i = 0; i < sizeof(open_dirs) / sizeof(open_dirs[0]); i++) {
            size_t l = strlen(open_dirs[i]);
            if (!strncasecmp(sub, open_dirs[i], l) && sub[l] == '/' && sub[l + 1]) return 0;
        }
        return 1;
    }
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        size_t l = strlen(dirs[i]);
        if (!strncasecmp(rel, dirs[i], l) && (rel[l] == '\0' || rel[l] == '/')) return 1;
    }
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++)
        if (!strcasecmp(rel, files[i])) return 1;
    return 0;
}

int tools_path_writable(const char *rel)
{
    return rel[0] != '\0' && !path_protected(rel);
}

static int is_config(const char *rel)
{
    return config_is_secret_path(rel);
}

static const char *jstr(const cJSON *in, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(in, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static int jint(const cJSON *in, const char *key, int def)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(in, key);
    return cJSON_IsNumber(v) ? v->valueint : def;
}

static void fmt_size(unsigned long long b, char *out, size_t n)
{
    if (b >= 1024ULL * 1024 * 1024) snprintf(out, n, "%.1f GB", b / (1024.0 * 1024 * 1024));
    else if (b >= 1024 * 1024) snprintf(out, n, "%.1f MB", b / (1024.0 * 1024));
    else if (b >= 1024) snprintf(out, n, "%.1f KB", b / 1024.0);
    else snprintf(out, n, "%llu B", b);
}

// ---------------------------------------------------------------- tools

static char *t_system_status(int *is_error)
{
    (void)is_error;
    sbuf s = {0};
    bool chg = false;
    int bat = plat_battery_percent(&chg);
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    char tbuf[64];
    strftime(tbuf, sizeof(tbuf), "%Y-%m-%d %H:%M (%A)", tm);
    sb_printf(&s, "App: %s %s\nDate/time (console clock): %s\n", APP_NAME, APP_VERSION, tbuf);
    if (bat >= 0) sb_printf(&s, "Battery: ~%d%%%s\n", bat, chg ? " (charging)" : "");
    struct statvfs v;
    if (statvfs(plat_sd_root(), &v) == 0) {
        char f[32], t[32];
        fmt_size((unsigned long long)v.f_bfree * v.f_frsize, f, sizeof(f));
        fmt_size((unsigned long long)v.f_blocks * v.f_frsize, t, sizeof(t));
        sb_printf(&s, "SD card: %s free of %s\n", f, t);
    }
    char w[96];
    plat_wifi_info(w, sizeof(w));
    sb_printf(&s, "Wi-Fi: %s\nModel: %s (max_tokens %d)\n", w, g_cfg.model, g_cfg.max_tokens);
    sb_printf(&s, "File changes: %s\n", g_cfg.allow_file_changes ? "allowed with on-screen approval" : "disabled in config");
    return sb_take(&s);
}

static char *t_list_directory(const cJSON *in, int *is_error)
{
    char rel[256], fp[300];
    if (tools_normalize_path(jstr(in, "path"), rel, sizeof(rel))) return errf(is_error, "Invalid path");
    int offset = jint(in, "offset", 0);
    if (offset < 0) offset = 0;
    full_path(rel, fp, sizeof(fp));
    DIR *d = opendir(fp);
    if (!d) return errf(is_error, "Cannot open folder '/%s': %s", rel, strerror(errno));
    sbuf s = {0};
    sb_printf(&s, "Folder /%s:\n", rel);
    int idx = 0, shown = 0, total = 0;
    const int max_show = 60;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        total++;
        if (idx++ < offset || shown >= max_show) continue;
        char ep[600];
        snprintf(ep, sizeof(ep), "%s/%s", fp, e->d_name);
        struct stat st;
        if (stat(ep, &st) == 0 && S_ISDIR(st.st_mode)) sb_printf(&s, "[dir] %s/\n", e->d_name);
        else {
            char sz[32];
            fmt_size(stat(ep, &st) == 0 ? (unsigned long long)st.st_size : 0, sz, sizeof(sz));
            sb_printf(&s, "%s  (%s)\n", e->d_name, sz);
        }
        shown++;
    }
    closedir(d);
    if (total == 0) sb_printf(&s, "(empty)\n");
    else if (offset + shown < total)
        sb_printf(&s, "... %d more entries (call again with offset=%d)\n", total - offset - shown, offset + shown);
    return sb_take(&s);
}

static char *t_read_text_file(const cJSON *in, int *is_error)
{
    char rel[256], fp[300];
    if (tools_normalize_path(jstr(in, "path"), rel, sizeof(rel)) || !rel[0]) return errf(is_error, "Invalid path");
    if (is_config(rel)) return errf(is_error, "That file holds the API key and cannot be read.");
    int offset = jint(in, "offset", 0);
    int maxb = jint(in, "max_bytes", 3000);
    if (maxb < 1) maxb = 1;
    if (maxb > 6000) maxb = 6000;
    full_path(rel, fp, sizeof(fp));
    FILE *f = fopen(fp, "rb");
    if (!f) return errf(is_error, "Cannot open '/%s': %s", rel, strerror(errno));
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    if (offset < 0 || offset > size) offset = 0;
    fseek(f, offset, SEEK_SET);
    char *buf = malloc((size_t)maxb + 1);
    if (!buf) { fclose(f); return errf(is_error, "Out of memory"); }
    size_t n = fread(buf, 1, (size_t)maxb, f);
    fclose(f);
    if (offset + (long)n < size) n = text_utf8_complete_len(buf, n);   // do not cut a character in half
    buf[n] = '\0';
    size_t bad = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)buf[i];
        if (c == 0 || (c < 32 && c != '\n' && c != '\r' && c != '\t')) bad++;
    }
    if (n > 0 && bad * 20 > n) {
        free(buf);
        char sz[32]; fmt_size((unsigned long long)size, sz, sizeof(sz));
        return errf(is_error, "'/%s' looks like a binary file (%s); only text files can be read.", rel, sz);
    }
    sbuf s = {0};
    sb_printf(&s, "/%s (%ld bytes, showing %d-%d):\n%s", rel, size, offset, offset + (int)n, buf);
    if (offset + (long)n < size) sb_printf(&s, "\n[... truncated; next offset=%d]", offset + (int)n);
    free(buf);
    return sb_take(&s);
}

static char *t_file_info(const cJSON *in, int *is_error)
{
    char rel[256], fp[300];
    if (tools_normalize_path(jstr(in, "path"), rel, sizeof(rel))) return errf(is_error, "Invalid path");
    full_path(rel, fp, sizeof(fp));
    struct stat st;
    if (stat(fp, &st) != 0) return errf(is_error, "'/%s' does not exist", rel);
    char sz[32], tb[40];
    fmt_size((unsigned long long)st.st_size, sz, sizeof(sz));
    struct tm *tm = localtime(&st.st_mtime);
    strftime(tb, sizeof(tb), "%Y-%m-%d %H:%M", tm);
    sbuf s = {0};
    sb_printf(&s, "/%s: %s, %s (%lld bytes), modified %s", rel, S_ISDIR(st.st_mode) ? "folder" : "file",
              sz, (long long)st.st_size, tb);
    return sb_take(&s);
}

static void search_rec(const char *rel, const char *needle, int depth, sbuf *s, int *found)
{
    if (depth > 5 || *found >= 60) return;
    char fp[300];
    full_path(rel, fp, sizeof(fp));
    DIR *d = opendir(fp);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL && *found < 60) {
        if (e->d_name[0] == '.') continue;
        char crel[512];
        snprintf(crel, sizeof(crel), "%s%s%s", rel, rel[0] ? "/" : "", e->d_name);
        if (depth == 0 && path_protected(crel) && strcasecmp(e->d_name, "_nds")) continue; // skip SD-NAND
        char cfp[600];
        snprintf(cfp, sizeof(cfp), "%s/%s", fp, e->d_name);
        struct stat st;
        int isdir = stat(cfp, &st) == 0 && S_ISDIR(st.st_mode);
        if (ci_strstr(e->d_name, needle)) {
            sb_printf(s, "/%s%s\n", crel, isdir ? "/" : "");
            (*found)++;
        }
        if (isdir) search_rec(crel, needle, depth + 1, s, found);
        plat_yield();
    }
    closedir(d);
}

static char *t_search_files(const cJSON *in, int *is_error)
{
    const char *needle = jstr(in, "name_contains");
    if (!needle || strlen(needle) < 2) return errf(is_error, "name_contains must have at least 2 characters");
    char rel[256];
    if (tools_normalize_path(jstr(in, "path"), rel, sizeof(rel))) return errf(is_error, "Invalid path");
    sbuf s = {0};
    int found = 0;
    plat_status("Searching SD card...");
    search_rec(rel, needle, 0, &s, &found);
    if (!found) sb_printf(&s, "No names containing '%s' under /%s", needle, rel);
    else if (found >= 60) sb_printf(&s, "(stopped at 60 results)");
    return sb_take(&s);
}

static char *t_list_dsi_menu(int *is_error)
{
    (void)is_error;
    static const char *groups[] = { "00030004", "00030005", "00030015" };
    sbuf s = {0};
    int count = 0;
    for (int g = 0; g < 3; g++) {
        char rel[64], fp[128];
        snprintf(rel, sizeof(rel), "title/%s", groups[g]);
        full_path(rel, fp, sizeof(fp));
        DIR *d = opendir(fp);
        if (!d) continue;
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (e->d_name[0] == '.') continue;
            count++;
            char cdir[400];
            snprintf(cdir, sizeof(cdir), "%s/%s/content", fp, e->d_name);
            DIR *cd = opendir(cdir);
            char name[160] = "?";
            char code[5] = "????";
            if (cd) {
                struct dirent *ce;
                while ((ce = readdir(cd)) != NULL) {
                    size_t l = strlen(ce->d_name);
                    if (l > 4 && !strcasecmp(ce->d_name + l - 4, ".app")) {
                        char ap[700];
                        snprintf(ap, sizeof(ap), "%s/%s", cdir, ce->d_name);
                        FILE *f = fopen(ap, "rb");
                        if (f) {
                            unsigned char h[0x70];
                            if (fread(h, 1, sizeof(h), f) == sizeof(h)) {
                                memcpy(code, h + 12, 4);
                                unsigned bo = h[0x68] | h[0x69] << 8 | h[0x6A] << 16 | (unsigned)h[0x6B] << 24;
                                unsigned char t[0x100];
                                if (bo && fseek(f, (long)bo + 0x340, SEEK_SET) == 0 && fread(t, 1, sizeof(t), f) == sizeof(t)) {
                                    size_t o = 0;
                                    for (int i = 0; i < 0x80 && o + 1 < sizeof(name); i++) {
                                        unsigned c = t[i * 2] | t[i * 2 + 1] << 8;
                                        if (!c) break;
                                        name[o++] = c == '\n' ? '/' : (c < 128 ? (char)c : (c == 0xE9 ? 'e' : '?'));
                                    }
                                    name[o] = '\0';
                                }
                            }
                            fclose(f);
                        }
                        break;
                    }
                }
                closedir(cd);
            }
            sb_printf(&s, "%s %s [%s] %s\n", groups[g], e->d_name, code, name);
        }
        closedir(d);
    }
    sb_printf(&s, "Total icons: %d of 39 allowed by the DSi Menu.", count);
    return sb_take(&s);
}

static char *t_write_note(const cJSON *in, int *is_error)
{
    const char *fname = jstr(in, "filename");
    const char *text = jstr(in, "text");
    const cJSON *ap = cJSON_GetObjectItemCaseSensitive(in, "append");
    if (!fname || !text) return errf(is_error, "filename and text are required");
    char clean[64];
    size_t o = 0;
    for (const char *p = fname; *p && o < 40; p++)
        if (isalnum((unsigned char)*p) || *p == '-' || *p == '_' || *p == ' ') clean[o++] = *p;
    clean[o] = '\0';
    if (!o) return errf(is_error, "Invalid filename");
    char dir[256], fp[400];
    full_path(CLAUDE_DIR_REL "notes", dir, sizeof(dir));
    mkdir(dir, 0777);
    snprintf(fp, sizeof(fp), "%s/%s.txt", dir, clean);
    FILE *f = fopen(fp, cJSON_IsTrue(ap) ? "a" : "w");
    if (!f) return errf(is_error, "Cannot write note: %s", strerror(errno));
    fputs(text, f);
    fputc('\n', f);
    fclose(f);
    char *r = malloc(200);
    if (!r) return NULL;
    snprintf(r, 200, "Saved to /" CLAUDE_DIR_REL "notes/%s.txt", clean);
    return r;
}

static int copy_file(const char *src, const char *dst)
{
    FILE *in = fopen(src, "rb");
    if (!in) return -1;
    FILE *out = fopen(dst, "wb");
    if (!out) { fclose(in); return -1; }
    char *buf = malloc(32 * 1024);
    int ok = buf != NULL;
    size_t n;
    while (ok && (n = fread(buf, 1, 32 * 1024, in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) ok = 0;
        plat_yield();
    }
    free(buf);
    fclose(in);
    if (fclose(out) != 0) ok = 0;
    if (!ok) remove(dst);
    return ok ? 0 : -1;
}

static char *t_change(const char *tool, const cJSON *in, int *is_error)
{
    if (!g_cfg.allow_file_changes)
        return errf(is_error, "File changes are disabled in the app config (allow_file_changes=0).");
    char a[256], b[520], fa[300], fb[600];
    int two = strcmp(tool, "make_directory") != 0;
    if (tools_normalize_path(jstr(in, two ? "from" : "path"), a, sizeof(a)) || !a[0]) return errf(is_error, "Invalid path");
    if (two && (tools_normalize_path(jstr(in, "to"), b, sizeof(b)) || !b[0])) return errf(is_error, "Invalid destination path");
    if (!tools_path_writable(a) || (two && !tools_path_writable(b)))
        return errf(is_error, "Refused: that location is part of the console's system / CFW setup.");
    full_path(a, fa, sizeof(fa));
    struct stat st;
    if (two) {
        full_path(b, fb, sizeof(fb));
        if (stat(fa, &st) != 0) return errf(is_error, "'/%s' does not exist", a);
        if (!strcmp(tool, "copy_file") && S_ISDIR(st.st_mode)) return errf(is_error, "copy_file only copies single files");
        struct stat st2;
        if (stat(fb, &st2) == 0) {
            if (!S_ISDIR(st2.st_mode)) return errf(is_error, "Refused: '/%s' already exists (no overwriting).", b);
            // Destination is a folder: put the item inside it.
            const char *base = strrchr(a, '/');
            base = base ? base + 1 : a;
            size_t bl = strlen(b);
            if (bl + 1 + strlen(base) + 1 > sizeof(b)) return errf(is_error, "Path too long");
            snprintf(b + bl, sizeof(b) - bl, "/%s", base);
            full_path(b, fb, sizeof(fb));
            if (stat(fb, &st2) == 0) return errf(is_error, "Refused: '/%s' already exists (no overwriting).", b);
        }
    } else if (stat(fa, &st) == 0) {
        return errf(is_error, "'/%s' already exists", a);
    }
    if (!strcmp(tool, "move_file")) {
        // FAT has no check for this: the folder would end up inside itself, unreachable.
        size_t al = strlen(a);
        if (!strncasecmp(b, a, al) && (b[al] == '/' || b[al] == '\0'))
            return errf(is_error, "Refused: cannot move '/%s' into itself.", a);
    }

    char q[700];
    if (!strcmp(tool, "move_file")) snprintf(q, sizeof(q), "MOVE/RENAME\n/%s\n  -> /%s", a, b);
    else if (!strcmp(tool, "copy_file")) snprintf(q, sizeof(q), "COPY\n/%s\n  -> /%s", a, b);
    else snprintf(q, sizeof(q), "CREATE FOLDER\n/%s", a);
    if (!plat_confirm(q)) return errf(is_error, "The user declined this change on the DSi.");

    plat_step("files: change");
    int r;
    if (!strcmp(tool, "move_file")) r = rename(fa, fb);
    else if (!strcmp(tool, "copy_file")) { plat_status("Copying..."); r = copy_file(fa, fb); }
    else r = mkdir(fa, 0777);
    if (r != 0) return errf(is_error, "Failed: %s", strerror(errno));
    char *res = malloc(700);
    if (!res) return NULL;
    if (two) snprintf(res, 700, "Done: /%s -> /%s", a, b);
    else snprintf(res, 700, "Done: created /%s", a);
    char log[760];
    snprintf(log, sizeof(log), "%s", res);
    plat_transcript('t', log);
    return res;
}


// ---------------------------------------------------------------- memory file

#define MEMORY_REL CLAUDE_DIR_REL "memory.txt"
#define MEMORY_MAX_BYTES 3000

static char *t_remember(const cJSON *in, int *is_error)
{
    const char *fact = jstr(in, "fact");
    if (!fact || !*fact) return errf(is_error, "fact is required");
    char clean[200];
    size_t o = 0;
    for (const char *p = fact; *p && o + 1 < sizeof(clean); p++) clean[o++] = (*p == '\n' || *p == '\r') ? ' ' : *p;
    o = text_utf8_complete_len(clean, o);      // the fact may have been cut at the buffer size
    clean[o] = '\0';
    text_utf8_clean(clean);
    char fp[300];
    full_path(MEMORY_REL, fp, sizeof(fp));
    struct stat st;
    if (stat(fp, &st) == 0 && st.st_size + (long)o + 3 > MEMORY_MAX_BYTES)
        return errf(is_error, "Memory is full (%d bytes). Use forget to remove something first.", MEMORY_MAX_BYTES);
    FILE *f = fopen(fp, "a");
    if (!f) return errf(is_error, "Cannot write memory: %s", strerror(errno));
    fprintf(f, "- %s\n", clean);
    fclose(f);
    char log[260];
    snprintf(log, sizeof(log), "Remembered: %s", clean);
    plat_transcript('t', log);
    return strdup("Saved to memory. It is part of what you remember in future chats (you already know it now).");
}

static char *t_forget(const cJSON *in, int *is_error)
{
    const char *what = jstr(in, "text");
    if (!what || strlen(what) < 3) return errf(is_error, "text (at least 3 characters) is required");
    char fp[300], tmp[310];
    full_path(MEMORY_REL, fp, sizeof(fp));
    snprintf(tmp, sizeof(tmp), "%s.tmp", fp);
    FILE *f = fopen(fp, "r");
    if (!f) return errf(is_error, "Memory is empty.");
    FILE *o = fopen(tmp, "w");
    if (!o) { fclose(f); return errf(is_error, "Cannot update memory"); }
    char line[400];
    int removed = 0;
    while (fgets(line, sizeof(line), f)) {
        if (ci_strstr(line, what)) { removed++; continue; }
        fputs(line, o);
    }
    fclose(f);
    if (fclose(o) != 0) { remove(tmp); return errf(is_error, "Cannot update memory"); }
    if (!removed) { remove(tmp); return errf(is_error, "Nothing in memory contains '%s'.", what); }
    remove(fp);
    if (rename(tmp, fp) != 0) return errf(is_error, "Cannot update memory");
    char *r = malloc(120);
    if (!r) return NULL;
    snprintf(r, 120, "Removed %d line%s from memory (takes effect in the next chat).", removed, removed == 1 ? "" : "s");
    plat_transcript('t', r);
    return r;
}

// ---------------------------------------------------------------- play stats (TWiLight Menu++)

typedef struct { char name[160]; int count; } play_ent;

static int cmp_play(const void *a, const void *b) { return ((const play_ent *)b)->count - ((const play_ent *)a)->count; }

static char *t_play_stats(int *is_error)
{
    (void)is_error;
    sbuf s = {0};
    char fp[300];
    full_path("_nds/TWiLightMenu/extras/timesplayed.ini", fp, sizeof(fp));
    FILE *f = fopen(fp, "r");
    play_ent *ents = calloc(200, sizeof(play_ent));
    int n = 0;
    char section[160] = "", line[400];
    if (f && ents) {
        while (fgets(line, sizeof(line), f) && n < 200) {
            size_t l = strlen(line);
            while (l && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = '\0';
            if (line[0] == '[') { snprintf(section, sizeof(section), "%.*s", (int)(l > 2 ? l - 2 : 0), line + 1); continue; }
            char *eq = strrchr(line, '=');
            if (!eq) continue;
            *eq = '\0';
            char *name = line;
            while (*name == ' ') name++;
            char *e = eq - 1;
            while (e > name && *e == ' ') *e-- = '\0';
            const char *dir = !strncasecmp(section, "sd:", 3) ? section + 3 : section;
            snprintf(ents[n].name, sizeof(ents[n].name), "%s%s", dir, name);
            ents[n].count = atoi(eq + 1);
            n++;
        }
    }
    if (f) fclose(f);
    if (n) {
        qsort(ents, (size_t)n, sizeof(play_ent), cmp_play);
        sb_printf(&s, "Times played (launched from TWiLight Menu++):\n");
        for (int i = 0; i < n && i < 15; i++) sb_printf(&s, "%d x %s\n", ents[i].count, ents[i].name);
    } else {
        sb_printf(&s, "No TWiLight Menu++ play counts yet.\n");
    }
    free(ents);
    full_path("_nds/TWiLightMenu/extras/recentlyplayed.ini", fp, sizeof(fp));
    f = fopen(fp, "r");
    if (f) {
        sb_printf(&s, "Recently played, newest first:\n");
        while (fgets(line, sizeof(line), f)) {
            char *eq = strchr(line, '=');
            if (!eq || line[0] == '[') continue;
            *eq = '\0';
            char *dir = line;
            while (*dir == ' ') dir++;
            char *e = eq - 1;
            while (e > dir && *e == ' ') *e-- = '\0';
            if (!strncasecmp(dir, "sd:", 3)) dir += 3;
            char *list = eq + 1;
            while (*list == ' ') list++;
            int k = 0;
            for (char *tok = strtok(list, ":\r\n"); tok && k < 8; tok = strtok(NULL, ":\r\n"), k++)
                sb_printf(&s, "- %s%s\n", dir, tok);
        }
        fclose(f);
    }
    sb_printf(&s, "(Games started straight from the DSi Menu are not counted by TWiLight.)");
    return sb_take(&s);
}

// ---------------------------------------------------------------- registry

static cJSON *tool_def(const char *name, const char *desc, const char *props_json, const char *required_csv)
{
    cJSON *t = cJSON_CreateObject();
    cJSON_AddStringToObject(t, "name", name);
    cJSON_AddStringToObject(t, "description", desc);
    cJSON *schema = cJSON_AddObjectToObject(t, "input_schema");
    cJSON_AddStringToObject(schema, "type", "object");
    cJSON *props = cJSON_Parse(props_json ? props_json : "{}");
    cJSON_AddItemToObject(schema, "properties", props ? props : cJSON_CreateObject());
    if (required_csv && *required_csv) {
        cJSON *req = cJSON_AddArrayToObject(schema, "required");
        char tmp[128];
        snprintf(tmp, sizeof(tmp), "%s", required_csv);
        for (char *tok = strtok(tmp, ","); tok; tok = strtok(NULL, ","))
            cJSON_AddItemToArray(req, cJSON_CreateString(tok));
    }
    return t;
}

#define P_PATH(desc) "\"path\":{\"type\":\"string\",\"description\":\"" desc "\"}"

cJSON *tools_definitions(void)
{
    cJSON *a = cJSON_CreateArray();
    cJSON_AddItemToArray(a, tool_def("get_system_status",
        "Battery level, date/time, SD card free space, Wi-Fi and app settings of the user's DSi.", NULL, NULL));
    cJSON_AddItemToArray(a, tool_def("list_directory",
        "List a folder on the DSi's SD card (max 60 entries per call).",
        "{" P_PATH("Folder, e.g. / or /roms/nds") ",\"offset\":{\"type\":\"integer\"}}", NULL));
    cJSON_AddItemToArray(a, tool_def("read_text_file",
        "Read part of a small text file (ini, txt, cfg) on the SD card.",
        "{" P_PATH("File path") ",\"offset\":{\"type\":\"integer\"},\"max_bytes\":{\"type\":\"integer\",\"description\":\"<= 6000\"}}",
        "path"));
    cJSON_AddItemToArray(a, tool_def("get_file_info", "Size, type and modification time of a file or folder.",
        "{" P_PATH("File or folder") "}", "path"));
    cJSON_AddItemToArray(a, tool_def("search_files",
        "Find files/folders whose name contains some text (case-insensitive, max 60 results).",
        "{\"name_contains\":{\"type\":\"string\"}," P_PATH("Folder to search, default /") "}", "name_contains"));
    cJSON_AddItemToArray(a, tool_def("list_dsi_menu_titles",
        "List the icons installed on the hiyaCFW DSi Menu (SD-NAND titles, incl. forwarders).", NULL, NULL));
    cJSON_AddItemToArray(a, tool_def("write_note",
        "Save a text note to the SD card in /_nds/claude/notes/ (no approval needed).",
        "{\"filename\":{\"type\":\"string\"},\"text\":{\"type\":\"string\"},\"append\":{\"type\":\"boolean\"}}",
        "filename,text"));
    cJSON_AddItemToArray(a, tool_def("move_file",
        "Move or rename a file/folder on the SD card. The user must approve on screen. Never overwrites. "
        "System/CFW folders are refused.",
        "{\"from\":{\"type\":\"string\"},\"to\":{\"type\":\"string\",\"description\":\"New path, or an existing folder to move into\"}}",
        "from,to"));
    cJSON_AddItemToArray(a, tool_def("copy_file",
        "Copy one file (e.g. back up a save). The user must approve on screen. Never overwrites.",
        "{\"from\":{\"type\":\"string\"},\"to\":{\"type\":\"string\"}}", "from,to"));
    cJSON_AddItemToArray(a, tool_def("make_directory", "Create a folder. The user must approve on screen.",
        "{" P_PATH("New folder") "}", "path"));
    cJSON_AddItemToArray(a, tool_def("search_homebrew",
        "Search Universal-DB (db.universal-team.net), the homebrew catalog, for DS/DSi apps and games. "
        "Returns slug, author, description, license and downloadable files. No query lists every DS app. "
        "The first call downloads the ~2 MB catalog (cached on the SD card for 3 days).",
        "{\"query\":{\"type\":\"string\",\"description\":\"Words to look for, e.g. puzzle or tetris\"},"
        "\"category\":{\"type\":\"string\",\"description\":\"Optional exact category: game, emulator, utility, app...\"},"
        "\"refresh\":{\"type\":\"boolean\",\"description\":\"Re-download the catalog\"}}", NULL));
    cJSON_AddItemToArray(a, tool_def("download_homebrew",
        "Download one file listed for an app in Universal-DB to /roms/nds/Homebrew/ (the user approves on screen). "
        "Only .nds/.dsi files, or a .zip containing one (unpacked automatically). Never overwrites.",
        "{\"app\":{\"type\":\"string\",\"description\":\"slug from search_homebrew\"},"
        "\"file\":{\"type\":\"string\",\"description\":\"exact file name from search_homebrew\"},"
        "\"extract\":{\"type\":\"string\",\"description\":\"zip only: which .nds to unpack if there are several\"},"
        "\"replace_existing\":{\"type\":\"boolean\",\"description\":\"update: replace the copy already in /roms/nds/Homebrew (old one goes to the recycle folder)\"}}",
        "app,file"));
    cJSON_AddItemToArray(a, tool_def("check_homebrew_updates",
        "Compare homebrew in /roms/nds/Homebrew with the latest Universal-DB versions. Only use this when the "
        "user asks to check for updates.", NULL, NULL));
    cJSON_AddItemToArray(a, tool_def("remove_dsi_menu_icon",
        "Remove a DSi Menu icon that install_to_dsi_menu added (listed in /_nds/claude/installed.txt). The user "
        "approves on screen; the title folder is moved to /_nds/claude/recycle, not deleted.",
        "{\"title_id\":{\"type\":\"string\",\"description\":\"8 hex digits, e.g. 5651424d\"}}", "title_id"));
    cJSON_AddItemToArray(a, tool_def("get_play_stats",
        "Play counts and recently played games recorded by TWiLight Menu++.", NULL, NULL));
    cJSON_AddItemToArray(a, tool_def("remember",
        "Save a short fact about the user to your memory for future chats (no approval needed).",
        "{\"fact\":{\"type\":\"string\",\"description\":\"One short sentence\"}}", "fact"));
    cJSON_AddItemToArray(a, tool_def("forget",
        "Remove every memory line that contains this text.",
        "{\"text\":{\"type\":\"string\"}}", "text"));
    cJSON_AddItemToArray(a, tool_def("install_to_dsi_menu",
        "Add a DSi Menu (hiyaCFW) icon for a .nds on the SD card, as a forwarder that launches it in place. "
        "The user approves on screen. Only adds a new title; refuses if the menu has 39 icons or the ROM already has one.",
        "{" P_PATH("The .nds file, e.g. /roms/nds/Homebrew/game.nds") "}", "path"));
    cJSON_AddItemToArray(a, tool_def("download_file",
        "Download one file from any https:// address to the SD card, for things that are not in "
        "Universal-DB. The user sees a red warning with the site and must approve; a redirect to another "
        "site asks again. Never overwrites and never starts anything. The address must point at the file "
        "itself, not at a web page about it. Reports size, type and SHA-256.",
        "{\"url\":{\"type\":\"string\"},\"folder\":{\"type\":\"string\",\"description\":\"default "
        "/downloads\"},\"filename\":{\"type\":\"string\",\"description\":\"default: the name in the "
        "address\"},\"sha256\":{\"type\":\"string\",\"description\":\"optional: expected hash published by the site; a "
        "mismatch deletes the file\"},\"reason\":{\"type\":\"string\",\"description\":\"what it is, under 80 "
        "characters; shown in the warning\"}}",
        "url"));
    cJSON_AddItemToArray(a, tool_def("extract_zip",
        "Unpack a .zip on the SD card (user approves). Keeps existing files and the zip.",
        "{\"path\":{\"type\":\"string\"},\"to\":{\"type\":\"string\",\"description\":\"folder; default: a new one named "
        "after the zip, next to it\"},\"only\":{\"type\":\"string\",\"description\":\"optional wildcard on the path "
        "inside the zip, e.g. *.nds\"}}",
        "path"));
    cJSON_AddItemToArray(a, tool_def("run_program",
        "Compile a small C program on the DSi and run it, for work that needs exact computing or raw bytes: "
        "checksums, hashes, encryption, compression, converting or inspecting binary files, long arithmetic. "
        "It runs in a sandbox and only reaches the files listed here. Language: C subset with int/short/char "
        "(signed and unsigned), pointers, arrays, structs, enums, typedef, #define constants, initialisers "
        "and functions; main may take (int argc, char **argv). Not available: float, 64-bit integers, goto, "
        "unions, function pointers, bit-fields, #if, standard headers. Built in: printf puts putchar malloc "
        "free memcpy memmove memset memcmp strlen strcmp strcpy exit; umulh(a,b) high word; in_size(i), "
        "in_read(i,pos,buf,n) returns the bytes read; out_write(i,buf,n) appends (i counts from 0 in the "
        "file lists); crc32(crc,p,n); sha256/sha1/md5(p,n,out); aes_cbc(encrypt,key,key_bits,iv,in,out,n); "
        "deflate/inflate(src,n,dst,cap) raw DEFLATE, returns size or -1; millis() random() progress(str). "
        "Output text is returned (4000 characters at most). Stops after 2 minutes.",
        "{\"source\":{\"type\":\"string\",\"description\":\"the C code; leave out to rerun a saved program by "
        "name\"},\"name\":{\"type\":\"string\",\"description\":\"save the source under this name, or run the one saved "
        "before\"},\"input_files\":{\"type\":\"array\",\"items\":{\"type\":\"string\"}},\"output_files\":{\"type\":\"array\",\"it"
        "ems\":{\"type\":\"string\"},\"description\":\"new files to create (user "
        "approves)\"},\"args\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},\"description\":\"become "
        "argv[1]...\"},\"memory_mb\":{\"type\":\"integer\",\"description\":\"1, 2 or 4 (default 1)\"}}",
        NULL));
    cJSON_AddItemToArray(a, tool_def("rom_info",
        "Describe a DS game file: header, ARM9/ARM7 load addresses and sizes, whether they are compressed, "
        "and its overlays.",
        "{\"path\":{\"type\":\"string\"},\"overlay_offset\":{\"type\":\"integer\"}}",
        "path"));
    cJSON_AddItemToArray(a, tool_def("read_rom_code",
        "Disassemble or hex-dump part of a DS game by memory address (compressed parts are unpacked for you).",
        "{\"path\":{\"type\":\"string\"},\"address\":{\"type\":\"string\",\"description\":\"hex, e.g. "
        "0x02000800\"},\"region\":{\"type\":\"string\",\"description\":\"arm9, arm7 or 'overlay N'; default: found "
        "from the "
        "address\"},\"as\":{\"type\":\"string\",\"enum\":[\"arm\",\"thumb\",\"hex\"]},\"count\":{\"type\":\"integer\",\"description"
        "\":\"instructions, or bytes for hex\"}}",
        "path,address"));
    cJSON_AddItemToArray(a, tool_def("search_rom",
        "Find bytes, text or a 32-bit value in a DS game's code. Stops after 40 matches.",
        "{\"path\":{\"type\":\"string\"},\"hex\":{\"type\":\"string\",\"description\":\"bytes with ?? as wildcard, e.g. 01 "
        "20 ?? 47\"},\"text\":{\"type\":\"string\"},\"word\":{\"type\":\"string\",\"description\":\"32-bit value, e.g. "
        "0x021A4C00 (finds pointers)\"},\"region\":{\"type\":\"string\",\"description\":\"all (default), arm9, arm7, "
        "'overlay N' or file\"}}",
        "path"));
    cJSON_AddItemToArray(a, tool_def("patch_rom",
        "Apply ARM/Thumb assembly or byte patches to a DS game. Always writes a patched COPY to a new file "
        "after the user approves; the original is never changed. Each patch must give the bytes expected "
        "there now, so read the code first.",
        "{\"path\":{\"type\":\"string\"},\"output\":{\"type\":\"string\",\"description\":\"new .nds "
        "file\"},\"description\":{\"type\":\"string\",\"description\":\"what the patch does, shown to the "
        "user\"},\"patches\":{\"type\":\"array\",\"items\":{\"type\":\"object\",\"properties\":{\"address\":{\"type\":\"string\"},"
        "\"region\":{\"type\":\"string\",\"description\":\"arm9, arm7, 'overlay N' or file (then address is a file "
        "offset); default: found from the address\"},\"expect\":{\"type\":\"string\",\"description\":\"the bytes there "
        "now in hex (at least the first "
        "2)\"},\"mode\":{\"type\":\"string\",\"enum\":[\"arm\",\"thumb\"]},\"asm\":{\"type\":\"string\",\"description\":\"one "
        "instruction per line\"},\"hex\":{\"type\":\"string\",\"description\":\"instead of "
        "asm\"}},\"required\":[\"address\",\"expect\"]}}}",
        "path,output,description,patches"));
    cJSON_AddItemToArray(a, tool_def("pmd_rescue",
        "Friend rescues in Pokemon Mystery Dungeon: Explorers of Time, Darkness and Sky, including ROM hacks of "
        "them (not Red/Blue Rescue Team). action list: find these saves on the SD card and tell which ones have a "
        "fainted team waiting for a rescue. action solve: answer the SOS with an A-OK mail inside the save, for the "
        "save in path or, without path, for every waiting save; the user approves on screen and each save is backed "
        "up first. Then the user picks Revive Team in the game's main menu. action code: only makes the A-OK password "
        "for an SOS password the user typed, e.g. for a game cartridge.",
        "{\"action\":{\"type\":\"string\",\"enum\":[\"list\",\"solve\",\"code\"]},"
        "\"path\":{\"type\":\"string\",\"description\":\"a .sav file or a folder; default: the whole card\"},"
        "\"sos_password\":{\"type\":\"string\",\"description\":\"action code: the 54 characters\"}}",
        "action"));
    return a;
}

char *tools_run(const char *name, const cJSON *input, int *is_error)
{
    static char step[4][48];        // plat_step keeps the pointers of the last few
    static int at;
    at = (at + 1) & 3;
    snprintf(step[at], sizeof(step[at]), "tool: %s", name);
    plat_step(step[at]);
    *is_error = 0;
    if (!strcmp(name, "get_system_status")) return t_system_status(is_error);
    if (!strcmp(name, "list_directory")) return t_list_directory(input, is_error);
    if (!strcmp(name, "read_text_file")) return t_read_text_file(input, is_error);
    if (!strcmp(name, "get_file_info")) return t_file_info(input, is_error);
    if (!strcmp(name, "search_files")) return t_search_files(input, is_error);
    if (!strcmp(name, "list_dsi_menu_titles")) return t_list_dsi_menu(is_error);
    if (!strcmp(name, "write_note")) return t_write_note(input, is_error);
    if (!strcmp(name, "move_file") || !strcmp(name, "copy_file") || !strcmp(name, "make_directory"))
        return t_change(name, input, is_error);
    if (!strcmp(name, "remember")) return t_remember(input, is_error);
    if (!strcmp(name, "forget")) return t_forget(input, is_error);
    if (!strcmp(name, "get_play_stats")) return t_play_stats(is_error);
    if (prog_handles(name)) return prog_run_tool(name, input, is_error, tools_normalize_path, tools_path_writable);
    if (dl_handles(name)) return dl_run_tool(name, input, is_error, tools_normalize_path, tools_path_writable);
    if (rescue_handles(name)) return rescue_run_tool(name, input, is_error, tools_normalize_path, tools_path_writable);
    if (rom_handles(name)) return rom_run_tool(name, input, is_error, tools_normalize_path, tools_path_writable);
    if (hb_handles(name)) return hb_run(name, input, is_error, tools_normalize_path, tools_path_writable);
    return errf(is_error, "Unknown tool '%s'", name);
}
