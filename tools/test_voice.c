// Voice input on a PC: recording clean-up, the request (checked by test_voice.py's server) and address rules.
//   test_voice <url> <pcm16 file>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../source/config.h"
#include "../source/net.h"
#include "../source/voice.h"
extern int g_cancel_after;
static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)
int main(int argc, char **argv)
{
    static const char *good[] = { "https://api.groq.com/openai/v1/audio/transcriptions", "https://x.org:8443/a", "http://192.168.1.20:8080/inference", "http://10.0.0.1/x", "http://172.31.0.1/x" };
    static const char *bad[] = { "", "http://example.com/x", "http://8.8.8.8/x", "http://172.32.0.1/x", "http://192.168.1.20.evil.com/x", "http://192.168.1.1@evil.com/", "ftp://10.0.0.1/x",
        "https://", "https://x.org", "https://x.org:/a", "https://x.org:999999/a", "https://a@b/x", "https://x.org/a\r\nX: y", "http://010.0.0.1/x", "http://10.0.0.1.5/x", "http://10.1/x" };
    for (size_t i = 0; i < sizeof good / sizeof *good; i++) CHECK(net_site_url_ok(good[i]), "refused %s", good[i]);
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) CHECK(!net_site_url_ok(bad[i]), "allowed %s", bad[i]);
    // quiet speech-like signal on a large offset with hum
    static int16_t p[VOICE_RATE * 3];
    size_t n = VOICE_RATE * 3;
    for (size_t i = 0; i < n; i++) {
        double t = i / (double)VOICE_RATE;
        p[i] = (int16_t)(9000 + 300 * sin(2 * M_PI * 30 * t) + (t > 1 && t < 2 ? 400 * sin(2 * M_PI * 500 * t) : 0));
    }
    int loud = voice_clean(p, n);
    CHECK(loud > 200 && loud < 330, "loud %d", loud);
    double in = 0, out = 0, mean = 0;
    for (size_t i = 0; i < n; i++) { mean += p[i]; double e = (double)p[i] * p[i]; if (i > VOICE_RATE * 1.1 && i < VOICE_RATE * 1.9) in += e; if (i > VOICE_RATE * 2.2) out += e; }
    CHECK(fabs(mean / n) < 20, "offset left %f", mean / n);
    CHECK(sqrt(in / (.8 * VOICE_RATE)) > 5000, "speech level %f", sqrt(in / (.8 * VOICE_RATE)));
    CHECK(sqrt(out / (.8 * VOICE_RATE)) < 600, "hum left %f", sqrt(out / (.8 * VOICE_RATE)));
    memset(p, 0, sizeof p); CHECK(voice_clean(p, n) < VOICE_SILENCE, "silence"); CHECK(voice_clean(p, 0) == 0, "empty");
    for (size_t i = 0; i < n; i++) p[i] = i & 1 ? 32767 : -32768;
    voice_clean(p, n); CHECK(voice_level(p + 4000, 1024) > 15, "meter %d", voice_level(p + 4000, 1024)); voice_level(p, 0);
    CHECK(!voice_configured(NULL), "not configured");
    if (argc > 2) {
        snprintf(g_cfg.stt_url, sizeof g_cfg.stt_url, "%s", argv[1]); strcpy(g_cfg.stt_key, "k-123"); strcpy(g_cfg.stt_model, "m-1"); strcpy(g_cfg.stt_language, "en");
        FILE *f = fopen(argv[2], "rb"); size_t cnt = fread(p, 2, n, f); fclose(f);
        char *t = NULL, err[200] = "";
        if (argc > 3) g_cancel_after = atoi(argv[3]);       // Cancel is pressed during the upload
        bool ok = voice_transcribe(p, cnt, 16000, &t, err, sizeof err);
        printf("reply: %s\n", ok ? t : err); free(t);
    }
    printf("voice: %d failures\n", fails);
    return fails != 0;
}
