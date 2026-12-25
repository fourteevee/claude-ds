// Homebrew tools: search the Universal-DB catalog, download a file it lists,
// and add a game to the hiyaCFW DSi Menu as an SD-card forwarder.
//
// Safety rules:
//  - Downloads only use URLs that appear in Universal-DB's own catalog, over
//    HTTPS, from a short list of hosts (also checked on every redirect).
//  - Only .nds/.dsi files (or one of those inside a .zip) are saved, always to
//    /roms/nds/Homebrew/, never overwriting anything, after on-screen approval.
//  - Installing only ever ADDS one new folder under title/00030004/ (a forwarder
//    built from the template bundled in the app). Nothing existing is changed,
//    the 39-icon limit is respected, and every install is recorded in
//    /_nds/claude/installed.txt so it can be removed later.
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <mbedtls/sha1.h>

#include "cJSON.h"
#include "config.h"
#include "fwd_template.h"
#include "homebrew.h"
#include "net.h"
#include "platform.h"
#include "textutil.h"
#include "unzip.h"

#define CATALOG_URL     "https://db.universal-team.net/data/full.json"
#define UDB_DIR         CLAUDE_DIR_REL "udb"
#define INDEX_FILE      UDB_DIR "/index.json"
#define CATALOG_MAX     (8u * 1024 * 1024)
#define CATALOG_MAX_AGE (3 * 24 * 3600)
#define DL_DIR          "roms/nds/Homebrew"
#define DL_MAX          (32u * 1024 * 1024)   // .nds/.dsi straight to the card
#define ZIP_MAX         (32u * 1024 * 1024)
#define ZIP_MEMBER_MAX  (64u * 1024 * 1024)
#define MENU_LIMIT      39
#define BANNER_SIZE     0x23C0
#define PATH_FIELD_LEN  252

// ---------------------------------------------------------------- helpers

static char *errf(int *is_error, const char *fmt, ...)
{
    char tmp[600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    *is_error = 1;
    return strdup(tmp);
}

static void fullp(const char *rel, char *out, size_t n) { snprintf(out, n, "%s%s", plat_sd_root(), rel); }

static void mkdirs(const char *rel)
{
    char tmp[300], fp[400];
    snprintf(tmp, sizeof(tmp), "%s", rel);
    for (char *p = tmp + 1; ; p++) {
        if (*p == '/' || *p == '\0') {
            char c = *p;
            *p = '\0';
            fullp(tmp, fp, sizeof(fp));
            mkdir(fp, 0777);
            if (!c) break;
            *p = c;
        }
    }
}

static int exists_rel(const char *rel)
{
    char fp[400];
    struct stat st;
    fullp(rel, fp, sizeof(fp));
    return stat(fp, &st) == 0;
}

static const char *jstr(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static int ends_with_ci(const char *s, const char *suf)
{
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && !strcasecmp(s + a - b, suf);
}

static void fmt_size(double b, char *out, size_t n)
{
    if (b >= 1024 * 1024) snprintf(out, n, "%.1f MB", b / (1024.0 * 1024));
    else if (b >= 1024) snprintf(out, n, "%.0f KB", b / 1024.0);
    else snprintf(out, n, "%.0f B", b);
}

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
        size_t nc = s->cap ? s->cap * 2 : 1024;
        while (nc < s->len + (size_t)n + 1) nc *= 2;
        char *nb = realloc(s->buf, nc);
        if (!nb) return;
        s->buf = nb; s->cap = nc;
    }
}

int hb_host_allowed(const char *host)
{
    static const char *ok[] = { "db.universal-team.net", "github.com", "objects.githubusercontent.com",
                                "release-assets.githubusercontent.com", "raw.githubusercontent.com",
                                "codeberg.org", "gitlab.com" };
    for (size_t i = 0; i < sizeof(ok) / sizeof(ok[0]); i++)
        if (!strcasecmp(host, ok[i])) return 1;
    return 0;
}

static int catalog_host_allowed(const char *host) { return !strcasecmp(host, "db.universal-team.net"); }

uint16_t hb_crc16(const uint8_t *d, size_t n)
{
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < n; i++) {
        crc ^= d[i];
        for (int k = 0; k < 8; k++) crc = (crc & 1) ? (uint16_t)((crc >> 1) ^ 0xA001) : (uint16_t)(crc >> 1);
    }
    return crc;
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

// Reads and checks an NDS header. Returns 0 if the file looks like a DS ROM.
static int read_nds_header(const char *fp, uint8_t hdr[0x200], long *size)
{
    FILE *f = fopen(fp, "rb");
    if (!f) return -1;
    size_t n = fread(hdr, 1, 0x200, f);
    fseek(f, 0, SEEK_END);
    *size = ftell(f);
    fclose(f);
    if (n != 0x200) return -2;
    if (hb_crc16(hdr, 0x15E) != rd16(hdr + 0x15E)) return -3;
    return 0;
}

// ---------------------------------------------------------------- catalog

static void index_add(cJSON *index, cJSON *e)
{
    const cJSON *sys = cJSON_GetObjectItemCaseSensitive(e, "systems");
    int ds = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, sys)
        if (cJSON_IsString(it) && !strcasecmp(it->valuestring, "DS")) ds = 1;
    if (!ds) return;
    cJSON *o = cJSON_CreateObject();
    static const char *keys[] = { "slug", "title", "author", "description", "version", "license_name", "updated" };
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        const char *v = jstr(e, keys[i]);
        if (v) cJSON_AddStringToObject(o, keys[i], v);
    }
    const cJSON *cats = cJSON_GetObjectItemCaseSensitive(e, "categories");
    if (cJSON_IsArray(cats)) cJSON_AddItemToObject(o, "categories", cJSON_Duplicate(cats, 1));
    cJSON *dls = cJSON_AddArrayToObject(o, "downloads");
    const cJSON *d;
    cJSON_ArrayForEach(d, cJSON_GetObjectItemCaseSensitive(e, "downloads")) {
        const char *url = jstr(d, "url");
        if (!url || !d->string) continue;
        cJSON *x = cJSON_CreateObject();
        cJSON_AddStringToObject(x, "name", d->string);
        cJSON_AddStringToObject(x, "url", url);
        const cJSON *sz = cJSON_GetObjectItemCaseSensitive(d, "size");
        if (cJSON_IsNumber(sz)) cJSON_AddNumberToObject(x, "size", sz->valuedouble);
        cJSON_AddItemToArray(dls, x);
    }
    cJSON_AddItemToArray(index, o);
}

// Walks the top-level array of full.json one object at a time (the whole file
// does not fit comfortably in RAM as a parsed tree) and keeps the DS apps.
int hb_build_index(const char *full_json_path, const char *index_path, int *count)
{
    FILE *f = fopen(full_json_path, "rb");
    if (!f) return -1;
    FILE *g = fopen(full_json_path, "rb");
    if (!g) { fclose(f); return -1; }
    cJSON *index = cJSON_CreateArray();
    char *blk = malloc(16384);
    int depth = 0, in_str = 0, esc = 0, ok = blk != NULL;
    long pos = 0, start = -1;
    size_t n;
    while (ok && (n = fread(blk, 1, 16384, f)) > 0) {
        for (size_t i = 0; i < n; i++, pos++) {
            char c = blk[i];
            if (in_str) {
                if (esc) esc = 0;
                else if (c == '\\') esc = 1;
                else if (c == '"') in_str = 0;
                continue;
            }
            if (c == '"') in_str = 1;
            else if (c == '{' || c == '[') {
                if (depth == 1 && c == '{') start = pos;
                depth++;
            } else if (c == '}' || c == ']') {
                depth--;
                if (depth == 1 && c == '}' && start >= 0) {
                    long len = pos - start + 1;
                    if (len < 1024 * 1024) {
                        char *obj = malloc((size_t)len + 1);
                        if (obj && fseek(g, start, SEEK_SET) == 0 && fread(obj, 1, (size_t)len, g) == (size_t)len) {
                            obj[len] = '\0';
                            if (strstr(obj, "\"DS\"")) {
                                cJSON *e = cJSON_Parse(obj);
                                if (e) { index_add(index, e); cJSON_Delete(e); }
                            }
                        }
                        free(obj);
                    }
                    start = -1;
                }
            }
        }
        plat_yield();
    }
    free(blk);
    fclose(f);
    fclose(g);
    int cnt = cJSON_GetArraySize(index);
    if (count) *count = cnt;
    if (!ok || cnt == 0) { cJSON_Delete(index); return -2; }
    char *txt = cJSON_PrintUnformatted(index);
    cJSON_Delete(index);
    if (!txt) return -3;
    FILE *o = fopen(index_path, "wb");
    int w = o && fputs(txt, o) >= 0;
    if (o && fclose(o) != 0) w = 0;
    free(txt);
    return w ? 0 : -4;
}

static cJSON *load_index(void)
{
    char fp[300];
    fullp(INDEX_FILE, fp, sizeof(fp));
    FILE *f = fopen(fp, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = sz > 0 && sz < 4 * 1024 * 1024 ? malloc((size_t)sz + 1) : NULL;
    cJSON *j = NULL;
    if (buf && fread(buf, 1, (size_t)sz, f) == (size_t)sz) {
        buf[sz] = '\0';
        j = cJSON_Parse(buf);
    }
    free(buf);
    fclose(f);
    if (j && !cJSON_IsArray(j)) { cJSON_Delete(j); j = NULL; }
    return j;
}

// Makes sure a recent catalog index is on the SD card (downloads ~2.3 MB if not).
static int ensure_catalog(int refresh, char *err, size_t errn)
{
    char ip[300];
    fullp(INDEX_FILE, ip, sizeof(ip));
    struct stat st;
    if (!refresh && stat(ip, &st) == 0 && st.st_size > 2 && time(NULL) - st.st_mtime < CATALOG_MAX_AGE) return 0;
    mkdirs(UDB_DIR);
    char tmp[300];
    fullp(UDB_DIR "/full.json.part", tmp, sizeof(tmp));
    plat_transcript('t', "Downloading the Universal-DB catalog (~2 MB)...");
    size_t got = 0;
    if (https_get_file(CATALOG_URL, tmp, CATALOG_MAX, catalog_host_allowed, "Catalog", &got, err, errn) != 0) {
        if (stat(ip, &st) == 0 && st.st_size > 2) return 0;   // fall back to the old index
        return -1;
    }
    plat_status("Indexing catalog...");
    char ntmp[300];
    fullp(UDB_DIR "/index.json.part", ntmp, sizeof(ntmp));
    int cnt = 0;
    int r = hb_build_index(tmp, ntmp, &cnt);
    remove(tmp);
    if (r != 0) { remove(ntmp); snprintf(err, errn, "Could not read the catalog (%d)", r); return -1; }
    remove(ip);
    if (rename(ntmp, ip) != 0) { snprintf(err, errn, "Could not save the catalog index"); return -1; }
    return 0;
}

static const cJSON *find_app(const cJSON *index, const char *slug)
{
    const cJSON *e;
    cJSON_ArrayForEach(e, index) {
        const char *s = jstr(e, "slug"), *t = jstr(e, "title");
        if ((s && !strcasecmp(s, slug)) || (t && !strcasecmp(t, slug))) return e;
    }
    return NULL;
}

static const char *ci_strstr(const char *h, const char *n)
{
    if (!h || !*n) return NULL;
    size_t nl = strlen(n);
    for (; *h; h++)
        if (!strncasecmp(h, n, nl)) return h;
    return NULL;
}

static const char *file_kind(const char *name)
{
    if (ends_with_ci(name, ".nds") || ends_with_ci(name, ".dsi")) return "DS ROM";
    if (ends_with_ci(name, ".zip")) return "zip";
    return "not usable here";
}

static void describe_app(sbuf *s, const cJSON *e, int full)
{
    sb_printf(s, "- %s [slug: %s]", jstr(e, "title") ? jstr(e, "title") : "?", jstr(e, "slug") ? jstr(e, "slug") : "?");
    if (jstr(e, "author")) sb_printf(s, " by %s", jstr(e, "author"));
    const cJSON *c;
    int first = 1;
    cJSON_ArrayForEach(c, cJSON_GetObjectItemCaseSensitive(e, "categories")) {
        if (cJSON_IsString(c)) { sb_printf(s, "%s%s", first ? " (" : ", ", c->valuestring); first = 0; }
    }
    if (!first) sb_printf(s, ")");
    sb_printf(s, "\n");
    if (!full) return;
    const char *d = jstr(e, "description");
    if (d) sb_printf(s, "  %.220s\n", d);
    if (jstr(e, "version")) sb_printf(s, "  version %s", jstr(e, "version"));
    if (jstr(e, "license_name")) sb_printf(s, "%slicense %s", jstr(e, "version") ? ", " : "  ", jstr(e, "license_name"));
    sb_printf(s, "\n  files:");
    const cJSON *dl;
    int any = 0;
    cJSON_ArrayForEach(dl, cJSON_GetObjectItemCaseSensitive(e, "downloads")) {
        const char *name = jstr(dl, "name");
        if (!name) continue;
        const cJSON *sz = cJSON_GetObjectItemCaseSensitive(dl, "size");
        char szs[24] = "size ?";
        if (cJSON_IsNumber(sz)) fmt_size(sz->valuedouble, szs, sizeof(szs));
        sb_printf(s, " %s (%s, %s);", name, szs, file_kind(name));
        any = 1;
    }
    if (!any) sb_printf(s, " none listed");
    sb_printf(s, "\n");
}

static char *t_search(const cJSON *in, int *is_error)
{
    const char *q = jstr(in, "query");
    const char *cat = jstr(in, "category");
    const cJSON *rf = cJSON_GetObjectItemCaseSensitive(in, "refresh");
    char err[256] = "";
    if (ensure_catalog(cJSON_IsTrue(rf), err, sizeof(err)) != 0)
        return errf(is_error, "Could not get the Universal-DB catalog: %s", err);
    cJSON *index = load_index();
    if (!index) return errf(is_error, "The catalog index on the SD card is unreadable; try again with refresh=true.");

    sbuf s = {0};
    int shown = 0, total = cJSON_GetArraySize(index);
    const cJSON *e;
    if (!q || !*q) {
        // Compact list of everything (optionally one category).
        sb_printf(&s, "Universal-DB DS apps%s%s:\n", cat ? " in category " : "", cat ? cat : "");
        cJSON_ArrayForEach(e, index) {
            if (cat) {
                int m = 0; const cJSON *c;
                cJSON_ArrayForEach(c, cJSON_GetObjectItemCaseSensitive(e, "categories"))
                    if (cJSON_IsString(c) && !strcasecmp(c->valuestring, cat)) m = 1;
                if (!m) continue;
            }
            describe_app(&s, e, 0);
            shown++;
        }
    } else {
        // Score each app by where the words of the query appear.
        int scores[512] = {0};
        int i = 0;
        cJSON_ArrayForEach(e, index) {
            if (i >= 512) break;
            char words[128];
            snprintf(words, sizeof(words), "%s", q);
            int sc = 0;
            for (char *w = strtok(words, " ,"); w; w = strtok(NULL, " ,")) {
                if (strlen(w) < 2) continue;
                if (ci_strstr(jstr(e, "title"), w)) sc += 5;
                if (ci_strstr(jstr(e, "slug"), w)) sc += 3;
                if (ci_strstr(jstr(e, "description"), w)) sc += 2;
                if (ci_strstr(jstr(e, "author"), w)) sc += 2;
                const cJSON *c;
                cJSON_ArrayForEach(c, cJSON_GetObjectItemCaseSensitive(e, "categories"))
                    if (cJSON_IsString(c) && ci_strstr(c->valuestring, w)) sc += 3;
            }
            if (cat) {
                int m = 0; const cJSON *c;
                cJSON_ArrayForEach(c, cJSON_GetObjectItemCaseSensitive(e, "categories"))
                    if (cJSON_IsString(c) && !strcasecmp(c->valuestring, cat)) m = 1;
                if (!m) sc = 0;
            }
            scores[i++] = sc;
        }
        sb_printf(&s, "Universal-DB results for '%s':\n", q);
        for (int round = 0; round < 10; round++) {
            int best = -1, bi = -1;
            for (int k = 0; k < i; k++) if (scores[k] > best) { best = scores[k]; bi = k; }
            if (best <= 0) break;
            describe_app(&s, cJSON_GetArrayItem(index, bi), 1);
            scores[bi] = 0;
            shown++;
        }
    }
    if (!shown) sb_printf(&s, "No matches among %d DS apps. Call with no query to list them all.\n", total);
    sb_printf(&s, "(Data from Universal-DB, db.universal-team.net. Use download_homebrew with the slug and a file name.)");
    cJSON_Delete(index);
    return s.buf ? s.buf : strdup("");
}

// ---------------------------------------------------------------- download

static void clean_name(const char *in, char *out, size_t n)
{
    const char *b = strrchr(in, '/');
    b = b ? b + 1 : in;
    size_t o = 0;
    for (; *b && o + 1 < n; b++) {
        unsigned char c = (unsigned char)*b;
        out[o++] = (isalnum(c) || c == '.' || c == '-' || c == '_' || c == ' ' || c == '(' || c == ')') ? (char)c : '_';
    }
    out[o] = '\0';
    while (o > 0 && (out[o - 1] == ' ' || out[o - 1] == '.')) out[--o] = '\0';
}

static int usable_member(const char *name)
{
    if (!strncmp(name, "__MACOSX", 8)) return 0;
    const char *b = strrchr(name, '/');
    b = b ? b + 1 : name;
    if (b[0] == '.') return 0;
    return ends_with_ci(b, ".nds") || ends_with_ci(b, ".dsi");
}

#define DOWNLOADS_LOG CLAUDE_DIR_REL "downloads.txt"
#define RECYCLE_DIR   CLAUDE_DIR_REL "recycle"

// Moves a file or folder into the recycle folder (never deletes). Returns 0 on success.
static int recycle(const char *rel, char *dest_rel_out, size_t dn)
{
    mkdirs(RECYCLE_DIR);
    const char *base = strrchr(rel, '/');
    base = base ? base + 1 : rel;
    char stamp[24];
    time_t now = time(NULL);
    strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", localtime(&now));
    char dest[300], a[400], b[400];
    snprintf(dest, sizeof(dest), RECYCLE_DIR "/%s-%.200s", stamp, base);
    fullp(rel, a, sizeof(a));
    fullp(dest, b, sizeof(b));
    if (rename(a, b) != 0) return -1;
    if (dest_rel_out) snprintf(dest_rel_out, dn, "%s", dest);
    return 0;
}

static void log_download(const char *slug, const char *file, const char *version, double listed, const char *rel)
{
    char fp[300];
    fullp(DOWNLOADS_LOG, fp, sizeof(fp));
    FILE *f = fopen(fp, "a");
    if (!f) return;
    time_t now = time(NULL);
    char tb[24];
    strftime(tb, sizeof(tb), "%Y-%m-%d", localtime(&now));
    fprintf(f, "%s\t%s\t%s\t%s\t%.0f\t%s\n", tb, slug, file, version && *version ? version : "?", listed, rel);
    fclose(f);
}

static char *t_download(const cJSON *in, int *is_error)
{
    if (!g_cfg.allow_file_changes)
        return errf(is_error, "File changes are disabled in the app config (allow_file_changes=0).");
    const char *slug = jstr(in, "app"), *file = jstr(in, "file"), *want = jstr(in, "extract");
    int replace = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(in, "replace_existing"));
    if (!slug || !file) return errf(is_error, "app (slug) and file are required");
    char err[300] = "";
    if (ensure_catalog(0, err, sizeof(err)) != 0) return errf(is_error, "Could not get the catalog: %s", err);
    cJSON *index = load_index();
    if (!index) return errf(is_error, "Catalog index unreadable; call search_homebrew with refresh=true.");
    const cJSON *app = find_app(index, slug);
    if (!app) { cJSON_Delete(index); return errf(is_error, "No app '%s' in Universal-DB. Use search_homebrew first.", slug); }
    const cJSON *dl = NULL, *d;
    cJSON_ArrayForEach(d, cJSON_GetObjectItemCaseSensitive(app, "downloads"))
        if (jstr(d, "name") && !strcmp(jstr(d, "name"), file)) dl = d;
    if (!dl) { cJSON_Delete(index); return errf(is_error, "'%s' has no file named '%s'. Use one listed by search_homebrew.", slug, file); }

    char title[96], author[64], url[1024], host[128], pathbuf[1024], version[48], app_slug[64];
    // The catalog's texts are shown in the approval dialog: one line each.
    text_one_line(jstr(app, "title") ? jstr(app, "title") : slug, title, sizeof(title));
    text_one_line(jstr(app, "author") ? jstr(app, "author") : "unknown", author, sizeof(author));
    text_one_line(jstr(app, "version") ? jstr(app, "version") : "", version, sizeof(version));
    snprintf(app_slug, sizeof(app_slug), "%s", jstr(app, "slug") ? jstr(app, "slug") : slug);
    snprintf(url, sizeof(url), "%s", jstr(dl, "url"));
    const cJSON *szj = cJSON_GetObjectItemCaseSensitive(dl, "size");
    double listed = cJSON_IsNumber(szj) ? szj->valuedouble : -1;
    cJSON_Delete(index);

    int is_zip = ends_with_ci(file, ".zip");
    if (!is_zip && !ends_with_ci(file, ".nds") && !ends_with_ci(file, ".dsi"))
        return errf(is_error, "Refused: only .nds, .dsi or .zip files can be downloaded (this is '%s').", file);
    if (url_split(url, host, sizeof(host), pathbuf, sizeof(pathbuf)) != 0)
        return errf(is_error, "Refused: the catalog link is not HTTPS (%s).", url);
    if (!hb_host_allowed(host))
        return errf(is_error, "Refused: downloads from %s are not allowed (only GitHub, Codeberg, GitLab and Universal-DB).", host);
    if (listed > (is_zip ? ZIP_MAX : DL_MAX))
        return errf(is_error, "Refused: the file is too large for the DSi (%.0f bytes).", listed);

    char fname[128], dest_rel[256];
    clean_name(file, fname, sizeof(fname));
    snprintf(dest_rel, sizeof(dest_rel), DL_DIR "/%s", fname);
    if (!is_zip && exists_rel(dest_rel) && !replace)
        return errf(is_error, "Already downloaded: /%s exists (nothing was changed). Use replace_existing=true to update it.", dest_rel);

    char szs[24] = "size unknown";
    if (listed >= 0) fmt_size(listed, szs, sizeof(szs));
    char q[PLAT_CONFIRM_MAX], shown[256];
    text_one_line(file, shown, sizeof(shown));
    snprintf(q, sizeof(q), "%s (Universal-DB)\n%s %s\nby %s\n%s (%s)\nfrom %s\n%s /" DL_DIR "/%s%s",
             replace ? "UPDATE" : "DOWNLOAD", title, version, author, shown, szs, host,
             replace ? "replaces" : "save to", is_zip ? "(the .nds in the zip)" : fname,
             replace ? "\n(old copy goes to the recycle folder)" : "");
    if (!plat_confirm(q)) return errf(is_error, "The user declined the download on the DSi.");

    mkdirs(DL_DIR);
    char part_fp[400], new_rel[300], new_fp[400];
    fullp(DL_DIR "/.download.part", part_fp, sizeof(part_fp));
    snprintf(new_rel, sizeof(new_rel), DL_DIR "/.new.part");
    fullp(new_rel, new_fp, sizeof(new_fp));
    remove(part_fp);
    remove(new_fp);
    size_t got = 0;
    plat_transcript('t', "Downloading...");
    if (https_get_file(url, part_fp, is_zip ? ZIP_MAX : DL_MAX, hb_host_allowed, "Downloading", &got, err, sizeof(err)) != 0)
        return errf(is_error, "Download failed: %s", err);

    char final_rel[300], final_fp[400];
    if (is_zip) {
        unzip_archive z;
        if (unzip_open(part_fp, ZIP_MAX, &z, err, sizeof(err)) != 0) { remove(part_fp); return errf(is_error, "%s", err); }
        const unzip_entry *pick = NULL;
        int cands = 0;
        sbuf names = {0};
        for (int i = 0; i < z.count; i++) {
            const unzip_entry *e = &z.entries[i];
            if (!usable_member(e->name)) continue;
            cands++;
            sb_printf(&names, "%s%s", cands > 1 ? ", " : "", e->name);
            if (want) {
                const char *b = strrchr(e->name, '/');
                if (!strcasecmp(e->name, want) || (b && !strcasecmp(b + 1, want))) pick = e;
            } else pick = e;
        }
        if (!want && cands > 1) pick = NULL;
        if (!pick) {
            unzip_close(&z);
            remove(part_fp);
            char *r = errf(is_error, cands == 0 ? "The zip has no .nds or .dsi file; nothing was saved."
                                                : "The zip has several DS files: %s. Call again with extract set to one of them.",
                           names.buf ? names.buf : "");
            free(names.buf);
            return r;
        }
        free(names.buf);
        char mname[128];
        clean_name(pick->name, mname, sizeof(mname));
        snprintf(final_rel, sizeof(final_rel), DL_DIR "/%s", mname);
        if (exists_rel(final_rel) && !replace) {
            unzip_close(&z); remove(part_fp);
            return errf(is_error, "Already downloaded: /%s exists (nothing was changed). Use replace_existing=true to update it.", final_rel);
        }
        plat_status("Unzipping...");
        int r = unzip_extract(&z, pick, new_fp, ZIP_MEMBER_MAX, err, sizeof(err));
        got = pick->size;
        unzip_close(&z);
        remove(part_fp);
        if (r != 0) return errf(is_error, "%s", err);
    } else {
        snprintf(final_rel, sizeof(final_rel), "%s", dest_rel);
        if (rename(part_fp, new_fp) != 0) { remove(part_fp); return errf(is_error, "Could not save the file: %s", strerror(errno)); }
    }
    fullp(final_rel, final_fp, sizeof(final_fp));

    // Check the new file before it replaces anything.
    uint8_t hdr[0x200];
    long rsz;
    if (read_nds_header(new_fp, hdr, &rsz) != 0) {
        remove(new_fp);
        return errf(is_error, "The downloaded file is not a valid DS ROM (header check failed), so it was deleted.");
    }
    char recycled[300] = "";
    if (exists_rel(final_rel)) {
        if (!replace) { remove(new_fp); return errf(is_error, "Already downloaded: /%s exists.", final_rel); }
        if (recycle(final_rel, recycled, sizeof(recycled)) != 0) { remove(new_fp); return errf(is_error, "Could not move the old copy aside; nothing was changed."); }
    }
    if (rename(new_fp, final_fp) != 0) {
        if (recycled[0]) { char a[400]; fullp(recycled, a, sizeof(a)); rename(a, final_fp); }   // put the old one back
        remove(new_fp);
        return errf(is_error, "Could not save the file: %s", strerror(errno));
    }
    log_download(app_slug, file, version, listed, final_rel);

    char gs[24];
    fmt_size((double)got, gs, sizeof(gs));
    char *res = malloc(800);
    if (!res) return NULL;
    if (recycled[0])
        snprintf(res, 800, "Updated %s %s at /%s (%s). The old copy is in /%s. DSi Menu icons for this path keep working.",
                 title, version, final_rel, gs, recycled);
    else
        snprintf(res, 800, "Downloaded %s %s to /%s (%s). It shows up in TWiLight Menu++ under /roms/nds/Homebrew. "
                           "To add a DSi Menu icon, use install_to_dsi_menu with this path.", title, version, final_rel, gs);
    char log[400];
    snprintf(log, sizeof(log), "%s /%s (%s)", recycled[0] ? "Updated" : "Downloaded", final_rel, gs);
    plat_transcript('t', log);
    return res;
}

// ---------------------------------------------------------------- update check

static char *t_check_updates(int *is_error)
{
    char err[300] = "";
    if (ensure_catalog(1, err, sizeof(err)) != 0) return errf(is_error, "Could not get the catalog: %s", err);
    cJSON *index = load_index();
    if (!index) return errf(is_error, "Catalog index unreadable.");
    sbuf s = {0};
    int checked = 0;
    // 1) Files downloaded by Claude DS: compare the recorded version.
    char lp[300], line[700];
    fullp(DOWNLOADS_LOG, lp, sizeof(lp));
    char seen[40][128];
    int nseen = 0;
    FILE *f = fopen(lp, "r");
    // later lines win, so read everything first
    typedef struct { char slug[64], file[128], ver[48], rel[256]; } dl_rec;
    dl_rec *recs = calloc(60, sizeof(dl_rec));
    int nrec = 0;
    while (f && recs && fgets(line, sizeof(line), f)) {
        char *fld[6] = {0};
        int k = 0;
        for (char *tok = strtok(line, "\t\r\n"); tok && k < 6; tok = strtok(NULL, "\t\r\n")) fld[k++] = tok;
        if (k < 6) continue;
        int slot = -1;
        for (int i = 0; i < nrec; i++) if (!strcmp(recs[i].rel, fld[5])) slot = i;
        if (slot < 0) { if (nrec >= 60) continue; slot = nrec++; }
        snprintf(recs[slot].slug, sizeof(recs[slot].slug), "%s", fld[1]);
        snprintf(recs[slot].file, sizeof(recs[slot].file), "%s", fld[2]);
        snprintf(recs[slot].ver, sizeof(recs[slot].ver), "%s", fld[3]);
        snprintf(recs[slot].rel, sizeof(recs[slot].rel), "%s", fld[5]);
    }
    if (f) fclose(f);
    for (int i = 0; i < nrec; i++) {
        if (!exists_rel(recs[i].rel)) continue;
        const cJSON *app = find_app(index, recs[i].slug);
        const char *cur = app ? jstr(app, "version") : NULL;
        if (!app) sb_printf(&s, "- /%s: %s is no longer in Universal-DB\n", recs[i].rel, recs[i].slug);
        else if (cur && strcmp(cur, recs[i].ver))
            sb_printf(&s, "- /%s: UPDATE AVAILABLE %s -> %s (app %s, file %s)\n", recs[i].rel, recs[i].ver, cur, recs[i].slug, recs[i].file);
        else sb_printf(&s, "- /%s: up to date (%s)\n", recs[i].rel, recs[i].ver);
        if (nseen < 40) snprintf(seen[nseen++], 128, "%s", strrchr(recs[i].rel, '/') ? strrchr(recs[i].rel, '/') + 1 : recs[i].rel);
        checked++;
    }
    free(recs);
    // 2) Other .nds files in the Homebrew folder: match by file name, compare sizes.
    char dp[300];
    fullp(DL_DIR, dp, sizeof(dp));
    DIR *dir = opendir(dp);
    struct dirent *e;
    while (dir && (e = readdir(dir)) != NULL) {
        if (e->d_name[0] == '.' || !(ends_with_ci(e->d_name, ".nds") || ends_with_ci(e->d_name, ".dsi"))) continue;
        int dup = 0;
        for (int i = 0; i < nseen; i++) if (!strcasecmp(seen[i], e->d_name)) dup = 1;
        if (dup) continue;
        const cJSON *ap, *hit_app = NULL, *hit_dl = NULL;
        cJSON_ArrayForEach(ap, index) {
            const cJSON *dl;
            cJSON_ArrayForEach(dl, cJSON_GetObjectItemCaseSensitive(ap, "downloads"))
                if (jstr(dl, "name") && !strcasecmp(jstr(dl, "name"), e->d_name)) { hit_app = ap; hit_dl = dl; }
        }
        char rel[300], fp[400];
        snprintf(rel, sizeof(rel), DL_DIR "/%s", e->d_name);
        fullp(rel, fp, sizeof(fp));
        struct stat st;
        long sz = stat(fp, &st) == 0 ? (long)st.st_size : -1;
        if (!hit_app) { sb_printf(&s, "- /%s: not found in Universal-DB by file name\n", rel); continue; }
        const cJSON *ls = cJSON_GetObjectItemCaseSensitive(hit_dl, "size");
        const char *ver = jstr(hit_app, "version");
        if (cJSON_IsNumber(ls) && (long)ls->valuedouble == sz)
            sb_printf(&s, "- /%s: same size as the current release %s (probably up to date)\n", rel, ver ? ver : "");
        else
            sb_printf(&s, "- /%s: differs from the current release %s - maybe outdated (app %s, file %s)\n",
                      rel, ver ? ver : "", jstr(hit_app, "slug") ? jstr(hit_app, "slug") : "?", jstr(hit_dl, "name"));
        checked++;
    }
    if (dir) closedir(dir);
    cJSON_Delete(index);
    if (!checked) sb_printf(&s, "No homebrew found in /" DL_DIR ".\n");
    sb_printf(&s, "To update, use download_homebrew with replace_existing=true (the user approves on screen).");
    return s.buf ? s.buf : strdup("");
}

// ---------------------------------------------------------------- DSi Menu forwarder

static const char *MENU_GROUPS[] = { "00030004", "00030005", "00030015" };

static int count_icons(void)
{
    int n = 0;
    for (int g = 0; g < 3; g++) {
        char rel[64], fp[300];
        snprintf(rel, sizeof(rel), "title/%s", MENU_GROUPS[g]);
        fullp(rel, fp, sizeof(fp));
        DIR *d = opendir(fp);
        if (!d) continue;
        struct dirent *e;
        while ((e = readdir(d)) != NULL) if (e->d_name[0] != '.') n++;
        closedir(d);
    }
    return n;
}

static int tid_in_use(const char *hex8)
{
    static const char *highs[] = { "00030004", "00030005", "00030015", "00030017", "00030000", "00030001" };
    for (size_t i = 0; i < sizeof(highs) / sizeof(highs[0]); i++) {
        char rel[64];
        snprintf(rel, sizeof(rel), "title/%s/%s", highs[i], hex8);
        if (exists_rel(rel)) return 1;
        snprintf(rel, sizeof(rel), "ticket/%s/%s.tik", highs[i], hex8);
        if (exists_rel(rel)) return 1;
    }
    return 0;
}

// Returns the title folder of an existing forwarder pointing at sd_path, if any.
static int find_forwarder_for(const char *sd_path, char *tid_out)
{
    char fp[300];
    fullp("title/00030004", fp, sizeof(fp));
    DIR *d = opendir(fp);
    if (!d) return 0;
    struct dirent *e;
    int found = 0;
    size_t pl = strlen(sd_path);
    while (!found && (e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        char ap[600];
        snprintf(ap, sizeof(ap), "%s/%.255s/content/00000000.app", fp, e->d_name);
        FILE *f = fopen(ap, "rb");
        if (!f) continue;
        uint8_t field[PATH_FIELD_LEN];
        if (fseek(f, FWD_TEMPLATE_PATH_OFFSET, SEEK_SET) == 0 && fread(field, 1, sizeof(field), f) == sizeof(field) &&
            pl < sizeof(field) && !strncasecmp((const char *)field, sd_path, pl) && field[pl] == 0) {
            snprintf(tid_out, 9, "%.8s", e->d_name);
            found = 1;
        }
        fclose(f);
    }
    closedir(d);
    return found;
}

// Port of NDSForwarder's banner fix-up (see SD-card rebuild tools/make_forwarder.py).
static int fix_banner(uint8_t *b)
{
    uint16_t ver = rd16(b);
    size_t span = ver == 3 ? 0xA20 : ver == 2 ? 0x920 : ver == 1 ? 0x820 : 0;
    int idx = ver == 3 ? 2 : ver == 2 ? 1 : 0;
    if (span && hb_crc16(b + 0x20, span) != rd16(b + 2 + 2 * idx)) return -1;
    if (!span && ver != 0x0103) return -1;
#define TITLE(i) (b + 0x240 + (i) * 0x100)
    if (ver == 1) memcpy(TITLE(6), TITLE(1), 0x100);
    if (ver == 1 || ver == 2) memcpy(TITLE(7), TITLE(1), 0x100);
#undef TITLE
    uint16_t crc_dsi = hb_crc16(b + 0x1240, 0x23C0 - 0x1240);
    if (ver != 0x0103 || crc_dsi != rd16(b + 8)) {
        memset(b + 0xA40, 0xFF, 0x23C0 - 0xA40);
        wr16(b + 8, 0);
        wr16(b, 0x0003);
    } else {
        wr16(b + 8, crc_dsi);
    }
    wr16(b + 2, hb_crc16(b + 0x20, 0x820));
    wr16(b + 4, hb_crc16(b + 0x20, 0x920));
    wr16(b + 6, hb_crc16(b + 0x20, 0xA20));
    return 0;
}

int hb_build_forwarder(const uint8_t rom_hdr[0x200], const uint8_t *rom_banner, const char *sd_path,
                       const char code[4], uint8_t **app_out, size_t *app_len)
{
    size_t pl = strlen(sd_path);
    if (pl >= PATH_FIELD_LEN) return -1;
    uint32_t tbo = rd32(fwd_template + 0x68);
    size_t len = fwd_template_size;
    int pad = tbo == fwd_template_size - 0x1C00;
    if (pad) len += 0x7C0;
    uint8_t *t = calloc(1, len);
    if (!t) return -2;
    memcpy(t, fwd_template, fwd_template_size);
    memcpy(t, rom_hdr, 0x0C);                       // game title
    memcpy(t + 0x0C, code, 4);                      // game code = title ID low
    wr32(t + 0x230, (uint32_t)(uint8_t)code[0] << 24 | (uint32_t)(uint8_t)code[1] << 16 |
                    (uint32_t)(uint8_t)code[2] << 8 | (uint8_t)code[3]);
    wr32(t + 0x234, 0x00030004);
    wr16(t + 0x15E, hb_crc16(t, 0x15E));
    if (rom_banner) {
        uint8_t *b = malloc(BANNER_SIZE);
        if (!b) { free(t); return -2; }
        memcpy(b, rom_banner, BANNER_SIZE);
        if (fix_banner(b) == 0) memcpy(t + tbo, b, BANNER_SIZE);
        free(b);
    }
    memset(t + FWD_TEMPLATE_PATH_OFFSET, 0, PATH_FIELD_LEN);
    memcpy(t + FWD_TEMPLATE_PATH_OFFSET, sd_path, pl);
    mbedtls_sha1(t, 0xE00, t + 0xFEC);
    *app_out = t;
    *app_len = len;
    return 0;
}

void hb_make_tmd(const uint8_t *app, size_t len, uint8_t tmd[0x208])
{
    memset(tmd, 0, 0x208);
    uint32_t high = rd32(app + 0x234);
    tmd[0x18C] = (uint8_t)(high >> 24); tmd[0x18D] = (uint8_t)(high >> 16);
    tmd[0x18E] = (uint8_t)(high >> 8);  tmd[0x18F] = (uint8_t)high;
    memcpy(tmd + 0x190, app + 0x0C, 4);
    memcpy(tmd + 0x198, app + 0x10, 2);
    memset(tmd + 0x1AA, 0x80, 0x10);
    tmd[0x1DF] = 1;
    tmd[0x1EB] = 1;
    tmd[0x1F0] = (uint8_t)(len >> 24); tmd[0x1F1] = (uint8_t)(len >> 16);
    tmd[0x1F2] = (uint8_t)(len >> 8);  tmd[0x1F3] = (uint8_t)len;
    mbedtls_sha1(app, len, tmd + 0x1F4);
}

static int write_file(const char *fp, const uint8_t *d, size_t n)
{
    FILE *f = fopen(fp, "wb");
    if (!f) return -1;
    int ok = fwrite(d, 1, n, f) == n;
    if (fclose(f) != 0) ok = 0;
    return ok ? 0 : -1;
}

static int file_equals(const char *fp, const uint8_t *d, size_t n)
{
    FILE *f = fopen(fp, "rb");
    if (!f) return 0;
    uint8_t buf[4096];
    size_t off = 0, r;
    int same = 1;
    while (same && (r = fread(buf, 1, sizeof(buf), f)) > 0) {
        if (off + r > n || memcmp(buf, d + off, r)) same = 0;
        off += r;
    }
    fclose(f);
    return same && off == n;
}

static void banner_title(const uint8_t *banner, char *out, size_t n)
{
    size_t o = 0;
    for (int i = 0; i < 0x80 && o + 1 < n; i++) {
        unsigned c = banner ? (unsigned)(banner[0x340 + i * 2] | banner[0x341 + i * 2] << 8) : 0;  // English title
        if (!c) break;
        out[o++] = c < 32 ? ' ' : c < 127 ? (char)c : '?';
    }
    out[o] = '\0';
}

static char *t_install(const cJSON *in, int *is_error, int (*normalize)(const char *, char *, size_t),
                       int (*writable)(const char *))
{
    if (!g_cfg.allow_file_changes)
        return errf(is_error, "File changes are disabled in the app config (allow_file_changes=0).");
    char rel[256], fp[400];
    if (normalize(jstr(in, "path"), rel, sizeof(rel)) || !rel[0]) return errf(is_error, "Invalid path");
    if (!ends_with_ci(rel, ".nds") && !ends_with_ci(rel, ".dsi")) return errf(is_error, "Only .nds or .dsi files can get a DSi Menu icon.");
    if (!writable(rel)) return errf(is_error, "Refused: the ROM must live in a normal folder (like /roms/nds), not a system folder.");
    fullp(rel, fp, sizeof(fp));
    uint8_t hdr[0x200];
    long rsz = 0;
    int hr = read_nds_header(fp, hdr, &rsz);
    if (hr == -1) return errf(is_error, "'/%s' does not exist", rel);
    if (hr != 0) return errf(is_error, "'/%s' is not a valid DS ROM (header check failed).", rel);

    // The forwarder launches "sd:/" + this field, so store "/roms/nds/x.nds"
    // (the same form NDSForwarder writes).
    char sd_path[PATH_FIELD_LEN + 8], alt[PATH_FIELD_LEN + 8];
    snprintf(sd_path, sizeof(sd_path), "/%s", rel);
    snprintf(alt, sizeof(alt), "sd://%s", rel);
    if (strlen(sd_path) >= PATH_FIELD_LEN) return errf(is_error, "Path too long for a forwarder (max 250 characters).");
    char existing[12];
    if (find_forwarder_for(sd_path, existing) || find_forwarder_for(alt, existing)) return errf(is_error, "Already on the DSi Menu (title/00030004/%s); nothing was changed.", existing);

    int icons = count_icons();
    if (icons >= MENU_LIMIT)
        return errf(is_error, "Refused: the DSi Menu already has %d of %d icons. Remove one first (e.g. with NAND Title Manager).", icons, MENU_LIMIT);

    // Banner (icon + title) from the ROM.
    uint8_t *banner = NULL;
    uint32_t bo = rd32(hdr + 0x68);
    if (bo && bo + 0x840 <= (uint32_t)rsz) {
        banner = calloc(1, BANNER_SIZE);
        FILE *f = fopen(fp, "rb");
        if (banner && f && fseek(f, (long)bo, SEEK_SET) == 0) fread(banner, 1, BANNER_SIZE, f);
        if (f) fclose(f);
    }

    // Unused 4-letter code / title ID.
    char code[5], hex[9];
    srand((unsigned)time(NULL) ^ (unsigned)plat_millis());
    for (int tries = 0; ; tries++) {
        code[0] = (char)('B' + rand() % 25);
        for (int i = 1; i < 4; i++) code[i] = (char)('A' + rand() % 26);
        code[4] = '\0';
        snprintf(hex, sizeof(hex), "%02x%02x%02x%02x", code[0], code[1], code[2], code[3]);
        if (!tid_in_use(hex)) break;
        if (tries > 200) { free(banner); return errf(is_error, "Could not find a free title ID"); }
    }

    uint8_t *app = NULL;
    size_t app_len = 0;
    if (hb_build_forwarder(hdr, banner, sd_path, code, &app, &app_len) != 0) { free(banner); return errf(is_error, "Out of memory"); }
    char name[100];
    banner_title(banner, name, sizeof(name));
    if (!name[0]) { memcpy(name, hdr, 12); name[12] = '\0'; }
    free(banner);
    uint8_t tmd[0x208];
    hb_make_tmd(app, app_len, tmd);

    char q[700];
    snprintf(q, sizeof(q), "ADD DSi MENU ICON\n%s\nlaunches /%s\nicon %d of %d\nadds title/00030004/%s\n(changes nothing else)",
             name, rel, icons + 1, MENU_LIMIT, hex);
    if (!plat_confirm(q)) { free(app); return errf(is_error, "The user declined the install on the DSi."); }

    char trel[64], tdir[300], cdir[320], app_fp[400], tmd_fp[400];
    snprintf(trel, sizeof(trel), "title/00030004/%s", hex);
    if (exists_rel(trel)) { free(app); return errf(is_error, "Title folder appeared meanwhile; nothing was changed."); }
    mkdirs("title/00030004");
    fullp(trel, tdir, sizeof(tdir));
    snprintf(cdir, sizeof(cdir), "%.300s/content", tdir);
    snprintf(app_fp, sizeof(app_fp), "%s/00000000.app", cdir);
    snprintf(tmd_fp, sizeof(tmd_fp), "%s/title.tmd", cdir);
    plat_status("Installing...");
    int ok = mkdir(tdir, 0777) == 0 && mkdir(cdir, 0777) == 0 &&
             write_file(app_fp, app, app_len) == 0 && write_file(tmd_fp, tmd, sizeof(tmd)) == 0 &&
             file_equals(app_fp, app, app_len) && file_equals(tmd_fp, tmd, sizeof(tmd));
    free(app);
    if (!ok) {
        remove(app_fp); remove(tmd_fp); rmdir(cdir); rmdir(tdir);
        return errf(is_error, "Install failed while writing to the SD card; the partial files were removed.");
    }

    // Record what was added so it can be removed later.
    char lp[300];
    fullp(CLAUDE_DIR_REL "installed.txt", lp, sizeof(lp));
    FILE *lf = fopen(lp, "a");
    if (lf) {
        time_t now = time(NULL);
        char tb[32];
        strftime(tb, sizeof(tb), "%Y-%m-%d %H:%M", localtime(&now));
        fprintf(lf, "%s  added title/00030004/%s (%s)  ->  /%s  [%s]\n", tb, hex, code, rel, name);
        fclose(lf);
    }
    char log[400];
    snprintf(log, sizeof(log), "Added DSi Menu icon %s (%s) for /%s", hex, name, rel);
    plat_transcript('t', log);
    char *res = malloc(800);
    if (!res) return NULL;
    snprintf(res, 800, "Installed: '%s' now has a DSi Menu icon (title/00030004/%s, code %s), icon %d of %d. "
                       "It appears after returning to the DSi Menu (close Claude DS or restart the console). "
                       "The ROM must stay at /%s. To remove it later, delete title/00030004/%s with NAND Title Manager "
                       "or on a PC (recorded in /_nds/claude/installed.txt).",
             name, hex, code, icons + 1, MENU_LIMIT, rel, hex);
    return res;
}

// ---------------------------------------------------------------- remove an icon we added

static char *t_remove_icon(const cJSON *in, int *is_error)
{
    if (!g_cfg.allow_file_changes)
        return errf(is_error, "File changes are disabled in the app config (allow_file_changes=0).");
    const char *tid = jstr(in, "title_id");
    if (!tid || strlen(tid) != 8) return errf(is_error, "title_id must be 8 hex digits");
    char hex[9];
    for (int i = 0; i < 8; i++) {
        if (!isxdigit((unsigned char)tid[i])) return errf(is_error, "title_id must be 8 hex digits");
        hex[i] = (char)tolower((unsigned char)tid[i]);
    }
    hex[8] = '\0';
    // Must be one Claude DS added (and not removed since).
    char lp[300], line[600], name[100] = "", rom[260] = "";
    fullp(CLAUDE_DIR_REL "installed.txt", lp, sizeof(lp));
    FILE *f = fopen(lp, "r");
    int added = 0;
    char needle_add[64], needle_rm[64];
    snprintf(needle_add, sizeof(needle_add), "added title/00030004/%s", hex);
    snprintf(needle_rm, sizeof(needle_rm), "removed title/00030004/%s", hex);
    while (f && fgets(line, sizeof(line), f)) {
        // "YYYY-MM-DD HH:MM  added title/..." - the record type sits right after the
        // date. Matching it anywhere in the line would let a ROM path or banner
        // title that contains such text pass for a record of another title.
        const char *rec = strlen(line) > 18 && line[16] == ' ' && line[17] == ' ' ? line + 18 : "";
        if (!strncmp(rec, needle_add, strlen(needle_add))) {
            added = 1;
            const char *arrow = strstr(line, "->  /");
            const char *br = strrchr(line, '[');
            if (arrow && br && br > arrow + 4) {   // "->  /path with spaces.nds  [Name]"
                const char *p = arrow + 4, *e = br;
                while (e > p && e[-1] == ' ') e--;
                snprintf(rom, sizeof(rom), "%.*s", (int)(e - p), p);
            }
            if (br) { const char *p = br + 1; size_t l = strcspn(p, "]\r\n"); snprintf(name, sizeof(name), "%.*s", (int)l, p); }
        } else if (!strncmp(rec, needle_rm, strlen(needle_rm))) added = 0;
    }
    if (f) fclose(f);
    if (!added) return errf(is_error, "Refused: title %s was not added by Claude DS (only icons listed in /_nds/claude/installed.txt can be removed).", hex);
    char trel[64];
    snprintf(trel, sizeof(trel), "title/00030004/%s", hex);
    if (!exists_rel(trel)) return errf(is_error, "title/00030004/%s is already gone.", hex);
    char q[500];
    snprintf(q, sizeof(q), "REMOVE DSi MENU ICON\n%s\nlaunched %s\ntitle/00030004/%s\n(moved to /_nds/claude/recycle,\nnot deleted; the ROM stays)",
             name[0] ? name : "?", rom[0] ? rom : "?", hex);
    if (!plat_confirm(q)) return errf(is_error, "The user declined on the DSi.");
    char dest[300];
    if (recycle(trel, dest, sizeof(dest)) != 0) return errf(is_error, "Could not move the title folder: %s", strerror(errno));
    f = fopen(lp, "a");
    if (f) {
        time_t now = time(NULL);
        char tb[32];
        strftime(tb, sizeof(tb), "%Y-%m-%d %H:%M", localtime(&now));
        fprintf(f, "%s  removed title/00030004/%s  (moved to /%s)\n", tb, hex, dest);
        fclose(f);
    }
    char log[300];
    snprintf(log, sizeof(log), "Removed DSi Menu icon %s (%s)", hex, name);
    plat_transcript('t', log);
    char *r = malloc(500);
    if (!r) return NULL;
    snprintf(r, 500, "Removed the DSi Menu icon %s (%s). The folder is in /%s; the ROM was not touched. "
                     "The change shows after returning to the DSi Menu.", hex, name, dest);
    return r;
}

// ---------------------------------------------------------------- registry glue

int hb_handles(const char *name)
{
    return !strcmp(name, "search_homebrew") || !strcmp(name, "download_homebrew") || !strcmp(name, "install_to_dsi_menu") ||
           !strcmp(name, "check_homebrew_updates") || !strcmp(name, "remove_dsi_menu_icon");
}

char *hb_run(const char *name, const cJSON *in, int *is_error,
             int (*normalize)(const char *, char *, size_t), int (*writable)(const char *))
{
    if (!strcmp(name, "search_homebrew")) return t_search(in, is_error);
    if (!strcmp(name, "download_homebrew")) return t_download(in, is_error);
    if (!strcmp(name, "check_homebrew_updates")) return t_check_updates(is_error);
    if (!strcmp(name, "remove_dsi_menu_icon")) return t_remove_icon(in, is_error);
    return t_install(in, is_error, normalize, writable);
}
