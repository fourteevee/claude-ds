// Test program for jpeg.c and gallery.c, driven by test_gallery.py.
//   decode <file> <shift> <out.ppm>    strip <file> <out>
//   scan <sd root> <out dir>           lists, previews and loads every photo
//   fuzz <file> <rounds>               damaged copies must not crash (run with ASAN/UBSAN)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../source/gallery.h"
#include "../source/jpeg.h"
#include "../source/photo.h"

extern const char *g_host_sd_root;

static uint8_t *load(const char *p, size_t *n)
{
    FILE *f = fopen(p, "rb");
    if (!f) exit(2);
    fseek(f, 0, SEEK_END);
    *n = (size_t)ftell(f);
    rewind(f);
    uint8_t *d = malloc(*n ? *n : 1);
    if (fread(d, 1, *n, f) != *n) exit(2);
    fclose(f);
    return d;
}
static void save(const char *p, const char *head, const uint8_t *d, size_t n)
{
    FILE *f = fopen(p, "wb");
    if (!f) exit(2);
    fputs(head, f);
    fwrite(d, 1, n, f);
    fclose(f);
}

int main(int argc, char **argv)
{
    size_t n, m;
    int w, h;
    const char *err = NULL;
    if (argc < 4) return 2;
    if (!strcmp(argv[1], "decode")) {
        uint8_t *d = load(argv[2], &n), *rgb = jpeg_decode(d, n, atoi(argv[3]), &w, &h, NULL, &err);
        if (!rgb) { printf("ERROR %s\n", err); free(d); return 1; }
        char head[40];
        snprintf(head, sizeof(head), "P6 %d %d 255\n", w, h);
        save(argv[4], head, rgb, (size_t)w * (size_t)h * 3);
        free(rgb); free(d);
    } else if (!strcmp(argv[1], "strip")) {
        uint8_t *d = load(argv[2], &n), *s = jpeg_strip(d, n, &m);
        if (!s) return 1;
        save(argv[3], "", s, m);
        free(s); free(d);
    } else if (!strcmp(argv[1], "scan")) {
        g_host_sd_root = argv[2];
        int c = gallery_scan(NULL);
        for (int i = 0; i < c; i++) {
            static uint8_t t[72 * 54], t2[96 * 72];
            uint8_t *jpg;
            char e[100] = "", out[500];
            bool th = gallery_thumb(i, t, 72, 54), ld = gallery_load(i, &jpg, &m, t2, 96, 72, e, sizeof(e));
            printf("%s|%d|%d|%s\n", gallery_path(i), th, ld ? (int)m : 0, e);
            snprintf(out, sizeof(out), "%s/%d.thumb", argv[3], i);
            if (th) save(out, "", t, sizeof(t));
            snprintf(out, sizeof(out), "%s/%d.jpg", argv[3], i);
            if (ld) { save(out, "", jpg, m); free(jpg); }
        }
        gallery_free();
    } else if (!strcmp(argv[1], "fuzz")) {
        uint8_t *d = load(argv[2], &n);
        srand(1);
        for (int i = 0; i < atoi(argv[3]); i++) {
            size_t l = rand() % 3 ? n : (size_t)rand() % (n + 1), off, len;
            uint8_t *c = malloc(l ? l : 1);
            memcpy(c, d, l);
            size_t head = l < 700 ? l : 700;
            for (int k = rand() % 6; k >= 0 && l; k--) c[(size_t)rand() % (rand() % 2 ? head : l)] = (uint8_t)rand();
            uint8_t *rgb = jpeg_decode(c, l, rand() % 4, &w, &h, NULL, &err);
            if (rgb) { static uint8_t t[72 * 54]; photo_thumb_cut(rgb, w, h, t, 72, 54); }
            if (rgb) rgb = photo_upright(rgb, &w, &h, jpeg_orientation(c, l));
            free(rgb);
            if (jpeg_exif_thumb(c, l, &off, &len) && (off > l || len > l - off)) return 3;
            free(jpeg_strip(c, l, &m));
            free(c);
        }
        free(d);
    }
    return 0;
}
