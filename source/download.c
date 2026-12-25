// Downloads from any HTTPS site, and unpacking zips.
//
// Safety rules:
//  - Nothing is fetched before the user has approved it in the red warning
//    dialog, which shows the site, the full address (or how much of it is cut
//    off) and the destination. A redirect to an unrelated site asks again.
//  - Only HTTPS, with the certificate checked. Only new files in folders the
//    file tools may write to; nothing is overwritten and nothing is started.
//  - A download is written to a ".part" file and renamed when it is complete.
//  - extract_zip checks every path in the archive the same way, so a zip
//    cannot place files outside its destination folder.
#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

#include <mbedtls/sha256.h>

#include "config.h"
#include "download.h"
#include "net.h"
#include "platform.h"
#include "textutil.h"
#include "unzip.h"

#define DEFAULT_DIR  "downloads"
#define FILE_MAX     (256u * 1024 * 1024)
#define KEEP_FREE    (16u * 1024 * 1024)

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

static const char *jstr(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static void fullp(const char *rel, char *out, size_t n) { snprintf(out, n, "%s%s", plat_sd_root(), rel); }

static int stat_rel(const char *rel, struct stat *st)
{
    char fp[600];
    fullp(rel, fp, sizeof(fp));
    return stat(fp, st);
}

static void mkdirs(const char *rel)
{
    char tmp[300], fp[400];
    snprintf(tmp, sizeof(tmp), "%s", rel);
    if (!tmp[0]) return;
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

static void fmt_size(double b, char *out, size_t n)
{
    if (b >= 1024 * 1024) snprintf(out, n, "%.1f MB", b / (1024.0 * 1024));
    else if (b >= 1024) snprintf(out, n, "%.0f KB", b / 1024.0);
    else snprintf(out, n, "%.0f B", b);
}

// Bytes that may still be written to the card (leaves some space free).
static double space_left(void)
{
    struct statvfs v;
    if (statvfs(plat_sd_root(), &v) != 0) return 1e18;
    double f = (double)v.f_bfree * (double)v.f_frsize - KEEP_FREE;
    return f > 0 ? f : 0;
}

static int ends_with_ci(const char *s, const char *suf)
{
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && !strcasecmp(s + a - b, suf);
}

static int is_program(const char *name)
{
    static const char *ext[] = { ".nds", ".dsi", ".srl", ".app", ".firm", ".cia", ".3dsx", ".dol", ".gba", ".plg" };
    for (size_t i = 0; i < sizeof(ext) / sizeof(ext[0]); i++) if (ends_with_ci(name, ext[i])) return 1;
    return 0;
}

// ---------------------------------------------------------------- download_file

static int hexv(int c) { return isdigit(c) ? c - '0' : tolower(c) - 'a' + 10; }

static void clean_name(const char *in, size_t len, char *out, size_t n)
{
    size_t o = 0;
    for (size_t i = 0; i < len && o + 1 < n; i++) {
        unsigned char c = (unsigned char)in[i];
        out[o++] = (isalnum(c) || strchr("._- ()+,'!&", c)) && c ? (char)c : '_';
    }
    while (o > 0 && (out[o - 1] == ' ' || out[o - 1] == '.')) o--;
    out[o] = '\0';
    size_t lead = strspn(out, " .");
    if (lead) memmove(out, out + lead, strlen(out + lead) + 1);
}

void dl_name_from_path(const char *url_path, char *out, size_t n)
{
    size_t l = strcspn(url_path, "?#");
    const char *b = url_path + l;
    while (b > url_path && b[-1] != '/') b--;
    char dec[200];
    size_t o = 0;
    for (const char *p = b; p < url_path + l && o + 1 < sizeof(dec); p++) {
        if (*p == '%' && p + 2 < url_path + l && isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2])) {
            dec[o++] = (char)(hexv((unsigned char)p[1]) << 4 | hexv((unsigned char)p[2]));
            p += 2;
        } else dec[o++] = *p;
    }
    clean_name(dec, o, out, n);
}

// Hosts the user approved for the running download.
static char s_host[128];
static int s_declined;

// Same site: equal, or one is a subdomain of the other (www.x.org / x.org).
static int same_site(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    if (la < lb) { const char *t = a; a = b; b = t; size_t k = la; la = lb; lb = k; }
    if (strcasecmp(a + la - lb, b)) return 0;
    return la == lb || (a[la - lb - 1] == '.' && strchr(b, '.'));
}

static int redirect_ok(const char *host)
{
    if (same_site(host, s_host)) return 1;
    // GitHub always sends release files from these two.
    if (!strcasecmp(s_host, "github.com") && (!strcasecmp(host, "objects.githubusercontent.com") ||
        !strcasecmp(host, "release-assets.githubusercontent.com") || !strcasecmp(host, "codeload.github.com"))) return 1;
    char q[500];
    snprintf(q, sizeof(q), "%s sends this download to another site:\n\n%s\n\nIs that the site you expect? If you are not sure, cancel.",
             s_host, host);
    if (!plat_confirm_risky(q)) { s_declined = 1; return 0; }
    snprintf(s_host, sizeof(s_host), "%s", host);
    return 1;
}

static const char *sniff(const uint8_t *b, size_t n, const char *name)
{
    if (n >= 4 && !memcmp(b, "PK\3\4", 4)) return "a zip archive (extract_zip can unpack it)";
    if (n >= 6 && !memcmp(b, "7z\xBC\xAF\x27\x1C", 6)) return "a 7z archive (cannot be unpacked on the DSi)";
    if (n >= 4 && !memcmp(b, "Rar!", 4)) return "a RAR archive (cannot be unpacked on the DSi)";
    if (n >= 2 && b[0] == 0x1F && b[1] == 0x8B) return "a gzip file";
    size_t i = 0;
    while (i < n && isspace(b[i])) i++;
    if (n - i >= 9 && (!strncasecmp((const char *)b + i, "<!doctype", 9) || !strncasecmp((const char *)b + i, "<html", 5)))
        return ends_with_ci(name, ".htm") || ends_with_ci(name, ".html") ? "a web page"
               : "a WEB PAGE, not the file itself: the address is probably a page with a download link";
    if (ends_with_ci(name, ".nds") || ends_with_ci(name, ".dsi")) return n >= 0x200 ? "a DS program" : "too short for a DS program";
    return "saved as it is";
}

static char *t_download_file(const cJSON *in, int *is_error, int (*normalize)(const char *, char *, size_t),
                             int (*writable)(const char *))
{
    if (!g_cfg.allow_file_changes)
        return errf(is_error, "File changes are disabled in the app config (allow_file_changes=0).");
    const char *url = jstr(in, "url"), *why = jstr(in, "reason"), *want = jstr(in, "sha256");
    if (!url) return errf(is_error, "url is required");
    if (strlen(url) > 1500) return errf(is_error, "The address is too long.");
    char host[128], path[1600], dir[200], name[128] = "", rel[340];
    if (url_split(url, host, sizeof(host), path, sizeof(path)) != 0 || !strchr(host, '.'))
        return errf(is_error, "Refused: only plain https:// addresses work (no http, ports or logins).");
    if (want && (strlen(want) != 64 || strspn(want, "0123456789abcdefABCDEF") != 64))
        return errf(is_error, "sha256 must be 64 hex digits (leave it out if unknown)");
    if (normalize(jstr(in, "folder") ? jstr(in, "folder") : DEFAULT_DIR, dir, sizeof(dir))) return errf(is_error, "Invalid folder");
    if (!dir[0]) snprintf(dir, sizeof(dir), DEFAULT_DIR);
    const char *fn = jstr(in, "filename");
    if (fn) clean_name(fn, strlen(fn), name, sizeof(name));
    else dl_name_from_path(path, name, sizeof(name));
    if (!name[0]) return errf(is_error, "The address has no file name; call again with filename.");
    snprintf(rel, sizeof(rel), "%s/%s", dir, name);
    char norm[340];
    if (normalize(rel, norm, sizeof(norm)) || strcmp(norm, rel) || !writable(rel))
        return errf(is_error, "Refused: '/%s' is part of the console's system / CFW setup or not a valid path.", rel);
    if (strlen(rel) > 130) return errf(is_error, "The path is too long; use a shorter folder or filename.");
    struct stat st;
    if (stat_rel(rel, &st) == 0) return errf(is_error, "'/%s' already exists (nothing is overwritten). Use another filename or folder.", rel);
    if (stat_rel(dir, &st) == 0 && !S_ISDIR(st.st_mode)) return errf(is_error, "'/%s' is a file, not a folder", dir);

    char addr[220], q[PLAT_CONFIRM_MAX], say[200] = "";     // Claude's words, on one line so they cannot pose as ours
    if (why) text_one_line(why, say, sizeof(say));
    size_t pl = strlen(path);
    if (pl <= 90) snprintf(addr, sizeof(addr), "%.90s", path);
    else snprintf(addr, sizeof(addr), "%.60s... (+%u more characters)", path, (unsigned)(pl - 60));
    // The dialog shows about 11 lines of 40 characters: the parts that matter most come first.
    snprintf(q, sizeof(q), "SITE: %s\nSAVE AS: /%.130s\n%s\nADDRESS: %s%s%s", host, rel,
             is_program(name)
                 ? "This is a PROGRAM nobody has checked. Once started it can read, change or erase the whole SD card, "
                   "including your API key."
                 : "Nobody has checked this site or file. Only go on if you trust the site.",
             addr, say[0] ? "\nClaude says: " : "", say);
    if (!plat_confirm_risky(q)) return errf(is_error, "The user declined the download on the DSi.");

    char part[420], fp[400], err[300] = "";
    fullp(dir, fp, sizeof(fp));
    plat_step("download: make the folder");
    mkdirs(dir);
    snprintf(part, sizeof(part), "%s/.claude-dl.part", fp);
    fullp(rel, fp, sizeof(fp));
    plat_step("download: free space");
    double room = space_left();
    size_t max = room < FILE_MAX ? (size_t)room : FILE_MAX, got = 0;
    if (max < 1024) return errf(is_error, "The SD card is full.");
    snprintf(s_host, sizeof(s_host), "%s", host);
    s_declined = 0;
    plat_step("download: remove an old part file");
    remove(part);
    plat_transcript('t', "Downloading...");
    plat_step("download: connect");
    if (https_get_any(url, part, max, redirect_ok, "Downloading", &got, err, sizeof(err)) != 0) {
        remove(part);
        if (s_declined) return errf(is_error, "The user declined the redirect to another site.");
        return errf(is_error, "Download failed: %s", err);
    }

    // Hash it (and look at the first bytes) before giving it its real name.
    plat_step("download: check");
    uint8_t *buf = malloc(16384), head[0x200], sum[32];
    size_t hn = 0, n;
    FILE *f = buf ? fopen(part, "rb") : NULL;
    if (!f) { free(buf); remove(part); return errf(is_error, "Could not read the download back."); }
    plat_status("Checking...");
    mbedtls_sha256_context sh;
    mbedtls_sha256_init(&sh);
    mbedtls_sha256_starts(&sh, 0);
    size_t total = 0;
    while ((n = fread(buf, 1, 16384, f)) > 0) {
        if (!total) { hn = n < sizeof(head) ? n : sizeof(head); memcpy(head, buf, hn); }
        mbedtls_sha256_update(&sh, buf, n);
        total += n;
        plat_yield();
    }
    mbedtls_sha256_finish(&sh, sum);
    mbedtls_sha256_free(&sh);
    fclose(f);
    free(buf);
    char hex[65];
    for (int i = 0; i < 32; i++) snprintf(hex + i * 2, 3, "%02x", sum[i]);
    if (total != got) { remove(part); return errf(is_error, "The file on the SD card does not match what was received; it was removed."); }
    if (want && strcasecmp(want, hex)) {
        remove(part);
        return errf(is_error, "SHA-256 mismatch: expected %s, got %s. The file was removed; it is not the one you described.", want, hex);
    }
    if (stat(fp, &st) == 0 || rename(part, fp) != 0) { remove(part); return errf(is_error, "Could not save the file as /%s", rel); }

    char gs[24], log[460];
    fmt_size((double)got, gs, sizeof(gs));
    snprintf(log, sizeof(log), "Downloaded /%s (%s) from %s", rel, gs, host);
    plat_transcript('t', log);
    char *res = malloc(900);
    if (res)
        snprintf(res, 900, "Saved /%s (%s, %u bytes) from %s. It is %s. SHA-256 %s%s. Nothing was started or installed.", rel, gs,
                 (unsigned)got, s_host, sniff(head, hn, name), hex, want ? " (matches)" : "");
    return res;
}

// ---------------------------------------------------------------- extract_zip

// Simple wildcard match (* and ?), ignoring case.
static int wild(const char *p, const char *s)
{
    const char *star = NULL, *back = NULL;
    while (*s) {
        if (*p == '*') { star = p++; back = s; }
        else if (*p == '?' || tolower((unsigned char)*p) == tolower((unsigned char)*s)) { p++; s++; }
        else if (star) { p = star + 1; s = ++back; }
        else return 0;
    }
    while (*p == '*') p++;
    return !*p;
}

static char *t_extract_zip(const cJSON *in, int *is_error, int (*normalize)(const char *, char *, size_t),
                           int (*writable)(const char *))
{
    if (!g_cfg.allow_file_changes)
        return errf(is_error, "File changes are disabled in the app config (allow_file_changes=0).");
    char src[256], dst[256], fp[400], err[200] = "";
    if (normalize(jstr(in, "path"), src, sizeof(src)) || !src[0]) return errf(is_error, "Invalid path");
    if (config_is_secret_path(src)) return errf(is_error, "Invalid path");
    if (jstr(in, "to")) {
        if (normalize(jstr(in, "to"), dst, sizeof(dst))) return errf(is_error, "Invalid destination");
    } else {                                  // a new folder named after the zip, beside it
        snprintf(dst, sizeof(dst), "%s", src);
        size_t l = strlen(dst);
        if (l > 4 && ends_with_ci(dst, ".zip")) dst[l - 4] = '\0';
        else return errf(is_error, "Say where to unpack it (to).");
        while (dst[0] && strchr(" .", dst[strlen(dst) - 1])) dst[strlen(dst) - 1] = '\0';
    }
    if (dst[0] && !writable(dst)) return errf(is_error, "Refused: '/%s' is part of the console's system / CFW setup.", dst);
    const char *only = jstr(in, "only");
    fullp(src, fp, sizeof(fp));
    unzip_archive z;
    if (unzip_open(fp, FILE_MAX, &z, err, sizeof(err)) != 0) return errf(is_error, "/%s: %s", src, err);

    // First pass: check every path before anything is written.
    uint8_t *take = calloc((size_t)z.count + 1, 1);
    int files = 0, exist = 0, bad = z.skipped, progs = 0;
    double bytes = 0;
    char bad_name[80] = "", list[400] = "";
    if (z.skipped) snprintf(bad_name, sizeof(bad_name), "%d with a name that is too long", z.skipped);
    for (int i = 0; take && i < z.count; i++) {
        const unzip_entry *e = &z.entries[i];
        size_t l = strlen(e->name);
        if (!l || e->name[l - 1] == '/' || e->name[l - 1] == '\\') continue;                    // folder entry
        if (!strncmp(e->name, "__MACOSX/", 9)) continue;
        if (only && !wild(only, e->name)) continue;
        char m[300], rel[600], chk[600];
        snprintf(rel, sizeof(rel), "%s%s", dst[0] ? dst : "", dst[0] ? "/" : "");
        struct stat st;
        if (normalize(e->name, m, sizeof(m)) || !m[0] || strlen(rel) + strlen(m) > 240 ||
            (strcat(rel, m), normalize(rel, chk, sizeof(chk)) != 0) || strcmp(rel, chk) || !writable(rel) || (e->flags & 1)) {
            if (bad++ == z.skipped) snprintf(bad_name, sizeof(bad_name), "%.75s", e->name);
            continue;
        }
        if (stat_rel(rel, &st) == 0) { exist++; continue; }
        take[i] = 1;
        files++;
        bytes += e->size;
        progs += is_program(m);
        size_t ll = strlen(list);
        if (files <= 5) snprintf(list + ll, sizeof(list) - ll, "%s%.60s", files > 1 ? ", " : "", m);
    }
    char *res = NULL;
    if (!take) { res = errf(is_error, "Out of memory"); goto done; }
    if (!files) {
        res = errf(is_error, "Nothing to unpack: %d files in the zip, %d already there, %d refused%s%s.", z.count + z.skipped, exist, bad,
                   bad ? ", e.g. " : "", bad_name);
        goto done;
    }
    char sz[24];
    fmt_size(bytes, sz, sizeof(sz));
    if (bytes > space_left()) { res = errf(is_error, "Not enough space on the SD card (%s needed).", sz); goto done; }
    char q[PLAT_CONFIRM_MAX], extra[200] = "";
    if (exist || bad) snprintf(extra, sizeof(extra), "\n(%d already there are kept, %d left out%s%s)", exist, bad, bad ? ", e.g. " : "", bad_name);
    snprintf(q, sizeof(q), "UNPACK ZIP\n/%s\n%d file%s, %s%s\ninto /%s\n%s%s%s", src, files, files == 1 ? "" : "s", sz,
             progs ? " (with programs)" : "", dst, list, files > 5 ? ", ..." : "", extra);
    if (!plat_confirm(q)) { res = errf(is_error, "The user declined on the DSi."); goto done; }

    plat_step("unpack: write files");
    int ok = 0;
    char last_dir[600] = "";
    for (int i = 0; i < z.count; i++) {
        if (!take[i]) continue;
        const unzip_entry *e = &z.entries[i];
        char m[300], rel[600], out[700];
        normalize(e->name, m, sizeof(m));
        snprintf(rel, sizeof(rel), "%s%s%s", dst, dst[0] ? "/" : "", m);
        char *slash = strrchr(rel, '/');
        if (slash) {
            *slash = '\0';
            if (strcmp(rel, last_dir)) { mkdirs(rel); snprintf(last_dir, sizeof(last_dir), "%s", rel); }
            *slash = '/';
        }
        char s[48];
        snprintf(s, sizeof(s), "Unpacking %d of %d...", ok + 1, files);
        plat_status(s);
        fullp(rel, out, sizeof(out));
        struct stat st;
        if (stat(out, &st) == 0) { snprintf(err, sizeof(err), "the zip holds '%.80s' twice", m); break; }
        if (plat_cancelled()) { snprintf(err, sizeof(err), "stopped by the user"); break; }
        if (unzip_extract(&z, e, out, FILE_MAX, err, sizeof(err)) != 0) break;
        ok++;
    }
    char log[400];
    snprintf(log, sizeof(log), "Unpacked %d file%s into /%s", ok, ok == 1 ? "" : "s", dst);
    plat_transcript('t', log);
    if (ok < files) { res = errf(is_error, "Stopped after %d of %d files: %s. The files already unpacked are in /%s.", ok, files, err, dst); goto done; }
    res = malloc(900);
    if (res) snprintf(res, 900, "Unpacked %d files (%s) into /%s: %s%s.%s The zip was kept.", ok, sz, dst, list, files > 5 ? ", ..." : "", extra);
done:
    free(take);
    unzip_close(&z);
    return res;
}

// ---------------------------------------------------------------- registry glue

int dl_handles(const char *name) { return !strcmp(name, "download_file") || !strcmp(name, "extract_zip"); }

char *dl_run_tool(const char *name, const cJSON *in, int *is_error,
                  int (*normalize)(const char *, char *, size_t), int (*writable)(const char *))
{
    if (!strcmp(name, "download_file")) return t_download_file(in, is_error, normalize, writable);
    return t_extract_zip(in, is_error, normalize, writable);
}
