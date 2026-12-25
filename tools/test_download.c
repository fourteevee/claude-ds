// Live download test on a PC: real HTTPS GETs through the DSi download code.
#include <stdio.h>
#include <string.h>
#include "../source/homebrew.h"
#include "../source/net.h"
int main(void)
{
    char err[256]; size_t n; int fails = 0;
    struct { const char *url, *out; } t[] = {
        { "https://github.com/ArmstrongThomas/PixelDoodle/releases/download/v0.24.0/PixelDoodle.nds", "dl_pixel.nds" },
        { "https://db.universal-team.net/data/full.json", "dl_full.json" },
        { "https://github.com/FluBBaOfWard/NitroSwan/releases/download/v0.7.8/NitroSwan.zip", "dl_ns.zip" },
    };
    for (int i = 0; i < 3; i++) {
        int r = https_get_file(t[i].url, t[i].out, 8u << 20, hb_host_allowed, "dl", &n, err, sizeof err);
        printf("%s: %s (%zu bytes)\n", t[i].out, r ? err : "ok", n); fails += r != 0;
    }
    int r = https_get_file("https://example.com/", "dl_x", 1 << 20, hb_host_allowed, "dl", &n, err, sizeof err);
    printf("example.com refused: %s\n", r ? err : "NOT REFUSED"); fails += r == 0;
    r = https_get_file(t[0].url, "dl_small", 1000, hb_host_allowed, "dl", &n, err, sizeof err);
    printf("size limit: %s\n", r ? err : "NOT ENFORCED"); fails += r == 0;
    // Any site, with the wider set of root certificates
    static const char *any[] = { "https://example.com/", "https://www.wikipedia.org/", "https://sourceforge.net/robots.txt", "https://archive.org/robots.txt",
                                 "https://www.nayuki.io/", "https://www.microsoft.com/robots.txt", "https://api.github.com/repos/devkitPro/libnds" };
    for (size_t i = 0; i < sizeof(any) / sizeof(any[0]); i++) {
        r = https_get_any(any[i], "dl_any", 4 << 20, NULL, "dl", &n, err, sizeof err);
        printf("%s: %s (%zu bytes)\n", any[i], r ? err : "ok", n); fails += r && !strstr(err, "HTTP ");
    }
    r = https_get_any("https://self-signed.badssl.com/", "dl_any", 1 << 20, NULL, "dl", &n, err, sizeof err);
    printf("self-signed refused: %s\n", r ? err : "NOT REFUSED"); fails += r == 0;
    return fails;
}
