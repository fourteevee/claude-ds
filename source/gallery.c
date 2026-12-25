#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "gallery.h"
#include "jpeg.h"
#include "photo.h"
#include "platform.h"

#define FILE_MAX   (6u * 1024 * 1024)       // read into memory at once
#define SEND_AS_IS (200u * 1024)            // up to 800 x 800 and this size a picture goes out unchanged
#define MAX_DEPTH  4

static const char *const FOLDERS[] = { "DCIM", "photo", "photos", "pictures", "images", "downloads" };

typedef struct { char *path; long long time; } entry;
static entry *s_e;
static int s_n;
static void (*s_tick)(void);

static void tick(void) { if (s_tick) s_tick(); }

static bool is_jpeg(const char *name)
{
    const char *dot = strrchr(name, '.');
    return name[0] != '.' && dot && (!strcasecmp(dot, ".jpg") || !strcasecmp(dot, ".jpeg"));
}

static int newest_first(const void *a, const void *b)
{
    const entry *x = a, *y = b;
    if (x->time != y->time) return x->time < y->time ? 1 : -1;
    return strcasecmp(y->path, x->path);
}

// When the list is full, a newer photo takes the place of the oldest one.
static void add(const char *path, long long time)
{
    entry new = { (char *)path, time }, *e = &s_e[s_n];
    if (s_n == GALLERY_MAX) {
        e = &s_e[0];
        for (int i = 1; i < s_n; i++) if (newest_first(&s_e[i], e) > 0) e = &s_e[i];
        if (newest_first(&new, e) >= 0) return;
    }
    if (!(new.path = strdup(path))) return;
    if (s_n == GALLERY_MAX) free(e->path);
    else s_n++;
    *e = new;
}

// path holds the full path of the folder and is used for its entries, too.
static void scan(char *path, size_t size, int depth)
{
    DIR *dir = opendir(path);
    if (!dir) return;
    size_t l = strlen(path);
    const struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        tick();
        if (de->d_name[0] == '.' || l + 1 + strlen(de->d_name) >= size) continue;
        snprintf(path + l, size - l, "/%s", de->d_name);
        struct stat st;
        if (stat(path, &st) == 0) {
            if (S_ISDIR(st.st_mode)) { if (depth < MAX_DEPTH) scan(path, size, depth + 1); }
            else if (is_jpeg(de->d_name) && st.st_size > 0) add(path + strlen(plat_sd_root()), (long long)st.st_mtime);
        }
        path[l] = '\0';
    }
    closedir(dir);
}

int gallery_scan(void (*t)(void))
{
    gallery_free();
    s_tick = t;
    s_e = malloc(GALLERY_MAX * sizeof(*s_e));
    if (!s_e) return 0;
    static char path[300];
    for (size_t i = 0; i < sizeof(FOLDERS) / sizeof(FOLDERS[0]); i++) {
        snprintf(path, sizeof(path), "%s%s", plat_sd_root(), FOLDERS[i]);
        scan(path, sizeof(path), 1);
    }
    qsort(s_e, (size_t)s_n, sizeof(*s_e), newest_first);
    return s_n;
}

void gallery_free(void)
{
    for (int i = 0; i < s_n; i++) free(s_e[i].path);
    free(s_e);
    s_e = NULL;
    s_n = 0;
}

const char *gallery_path(int i) { return i >= 0 && i < s_n ? s_e[i].path : NULL; }
const char *gallery_name(int i)
{
    const char *p = gallery_path(i), *slash = p ? strrchr(p, '/') : NULL;
    return slash ? slash + 1 : p ? p : "";
}

// The first max bytes of file i (or all of it); *whole says which.
static uint8_t *read_file(int i, size_t max, size_t *n, bool *whole)
{
    char fp[400];
    if (!gallery_path(i)) return NULL;
    snprintf(fp, sizeof(fp), "%s%s", plat_sd_root(), gallery_path(i));
    struct stat st;
    if (stat(fp, &st) != 0 || st.st_size <= 0) return NULL;
    size_t want = (unsigned long long)st.st_size > max ? max : (size_t)st.st_size;
    *whole = want == (size_t)st.st_size;
    FILE *f = fopen(fp, "rb");
    uint8_t *d = f ? malloc(want) : NULL;
    size_t got = 0;
    while (d && got < want) {
        size_t k = fread(d + got, 1, want - got < 65536 ? want - got : 65536, f);
        if (!k) break;
        got += k;
        tick();
    }
    if (f) fclose(f);
    if (d && got != want) { free(d); d = NULL; }
    *n = got;
    return d;
}

// Smallest reduction that brings the longer side down to max.
static int shift_for(int w, int h, int max)
{
    int s = 0, m = w > h ? w : h;
    while (s < 3 && (m >> s) > max) s++;
    return s;
}

bool gallery_thumb(int i, uint8_t *out, int w, int h)
{
    // Cameras store a small preview near the start of the file: much faster than the picture itself.
    size_t n = 0, off, len;
    bool whole;
    const char *err;
    uint8_t *d = read_file(i, 65536, &n, &whole), *rgb = NULL;
    int pw = 0, ph = 0;
    if (d && jpeg_exif_thumb(d, n, &off, &len)) rgb = jpeg_decode(d + off, len, 0, &pw, &ph, tick, &err);
    if (d && !rgb) {
        if (!whole) { free(d); d = read_file(i, FILE_MAX / 2, &n, &whole); }
        if (d && whole && jpeg_size(d, n, &pw, &ph, &err)) rgb = jpeg_decode(d, n, shift_for(pw, ph, 160), &pw, &ph, tick, &err);
    }
    if (rgb) rgb = photo_upright(rgb, &pw, &ph, jpeg_orientation(d, n));
    if (rgb) photo_thumb_cut(rgb, pw, ph, out, w, h);
    free(rgb);
    free(d);
    return rgb != NULL;
}

bool gallery_load(int i, uint8_t **jpg, size_t *len, uint8_t *thumb, int tw, int th, char *err, size_t errn)
{
    size_t n = 0;
    bool whole = true;
    int w, h;
    const char *why = NULL;
    uint8_t *d = read_file(i, FILE_MAX, &n, &whole), *rgb = NULL;
    *jpg = NULL;
    if (!d) why = "it could not be read";
    else if (!whole) why = "the file is too large";
    else if (jpeg_size(d, n, &w, &h, &why)) {
        int turn = jpeg_orientation(d, n);
        bool as_is = turn == 1 && w <= 800 && h <= 800 && n <= SEND_AS_IS;
        rgb = jpeg_decode(d, n, shift_for(w, h, as_is ? 320 : 640), &w, &h, tick, &why);
        if (rgb && !as_is) {
            free(d);                        // room for the smaller copy
            d = NULL;
            while ((w > 400 || h > 400) && w > 1 && h > 1) {                    // as large as a photo taken in the app
                photo_half(rgb, w, h, rgb);
                w /= 2;
                h /= 2;
                tick();
            }
            rgb = photo_upright(rgb, &w, &h, turn);
        }
        if (rgb) {
            photo_thumb_cut(rgb, w, h, thumb, tw, th);
            *jpg = as_is ? jpeg_strip(d, n, len) : photo_jpeg(rgb, w, h, 80, len);
        }
        if (!*jpg && !why) why = "there is not enough memory";
    }
    free(rgb);
    free(d);
    if (!*jpg) snprintf(err, errn, "%s", why ? why : "it could not be read");
    return *jpg != NULL;
}
