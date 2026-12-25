#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "config.h"
#include "net.h"
#include "platform.h"
#include "voice.h"

bool voice_configured(const char **why)
{
    const char *w = NULL;
    if (!g_cfg.stt_url[0]) w = "No speech service is set up.";
    else if (!net_site_url_ok(g_cfg.stt_url)) w = "stt_url must start with https:// (http:// only for a computer in your own network, such as http://192.168.1.20:8080/inference).";
    else if (!g_cfg.stt_key[0] && !strncmp(g_cfg.stt_url, "https://", 8)) w = "stt_key is empty.";
    if (why) *why = w;
    return w == NULL;
}

static int block_rms(const int16_t *p, size_t n)
{
    if (!n) return 0;
    int64_t sum = 0, sq = 0;
    for (size_t i = 0; i < n; i++) { sum += p[i]; sq += (int32_t)p[i] * p[i]; }
    int64_t mean = sum / (int64_t)n, var = sq / (int64_t)n - mean * mean;
    return var > 0 ? (int)sqrtf((float)var) : 0;
}

int voice_level(const int16_t *pcm, size_t n)
{
    int r = block_rms(pcm, n), l = 0;
    for (float t = 16; r > t && l < 20; t *= 1.38f) l++;        // about 2.8 dB per step, full near 10000
    return l;
}

int voice_clean(int16_t *pcm, size_t n)
{
    if (!n) return 0;
    // The first tenth of a second holds the click of the microphone being switched on.
    size_t skip = VOICE_RATE / 10 < n ? VOICE_RATE / 10 : n;
    int64_t sum = 0;
    for (size_t i = skip; i < n; i++) sum += pcm[i];
    float dc = n > skip ? (float)sum / (float)(n - skip) : 0, x1 = 0, y1 = 0, x2 = 0, y2 = 0;
    const float a = 0.962f;                 // two one-pole high-passes at about 100 Hz
    for (size_t i = 0; i < n; i++) {
        float x = i < skip ? 0 : (float)pcm[i] - dc;
        float y = a * (y1 + x - x1); x1 = x; y1 = y;
        float z = a * (y2 + y - x2); x2 = y; y2 = z;
        pcm[i] = (int16_t)(z > 32767 ? 32767 : z < -32768 ? -32768 : z);
    }
    int loud = 0;
    for (size_t i = 0; i + 1024 <= n; i += 1024) { int r = block_rms(pcm + i, 1024); if (r > loud) loud = r; }
    if (loud < 1) return loud;
    // Bring the loudest part to a good speaking level; peaks above are rounded off.
    float g = 6000.0f / (float)loud;
    if (g > 40) g = 40;
    if (g < 1) g = 1;
    for (size_t i = 0; i < n; i++) {
        float v = (float)pcm[i] * g, m = v < 0 ? -v : v;
        if (m > 20000) { m = 20000 + 12000 * (1 - 12000 / (12000 + (m - 20000))); v = v < 0 ? -m : m; }
        pcm[i] = (int16_t)v;
    }
    return loud;
}

static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }

static size_t add_field(char *p, size_t room, const char *b, const char *name, const char *value)
{
    int l = snprintf(p, room, "--%s\r\nContent-Disposition: form-data; name=\"%s\"\r\n\r\n%s\r\n", b, name, value);
    return l > 0 && (size_t)l < room ? (size_t)l : 0;
}

bool voice_transcribe(const int16_t *pcm, size_t n, int rate, char **text, char *err, size_t errn)
{
    *text = NULL;
    uint8_t rnd[12];
    char bound[48] = "claudeds";
    if (net_random(rnd, sizeof(rnd)) != 0) { snprintf(err, errn, "No random numbers"); return false; }
    for (int i = 0; i < 12; i++) snprintf(bound + 8 + i * 2, 3, "%02x", rnd[i]);

    size_t data = n * 2, cap = data + 1536, len = 0;
    char *body = malloc(cap);
    if (!body) { snprintf(err, errn, "Out of memory"); return false; }
    if (g_cfg.stt_model[0]) len += add_field(body + len, 700, bound, "model", g_cfg.stt_model);
    if (g_cfg.stt_language[0]) len += add_field(body + len, 300, bound, "language", g_cfg.stt_language);
    len += add_field(body + len, 300, bound, "response_format", "json");
    len += (size_t)snprintf(body + len, 300, "--%s\r\nContent-Disposition: form-data; name=\"file\"; filename=\"speech.wav\"\r\n"
                            "Content-Type: audio/wav\r\n\r\n", bound);
    uint8_t *w = (uint8_t *)body + len;
    memcpy(w, "RIFF....WAVEfmt \x10\0\0\0\x01\0\x01\0", 24);
    put32(w + 4, (uint32_t)(36 + data));
    put32(w + 24, (uint32_t)rate);
    put32(w + 28, (uint32_t)rate * 2);
    memcpy(w + 32, "\x02\0\x10\0data", 8);
    put32(w + 40, (uint32_t)data);
    memcpy(w + 44, pcm, data);              // little endian on both the DSi and a PC
    len += 44 + data;
    len += (size_t)snprintf(body + len, cap - len, "\r\n--%s--\r\n", bound);

    char type[96], hdr[320] = "";
    snprintf(type, sizeof(type), "multipart/form-data; boundary=%s", bound);
    if (g_cfg.stt_key[0]) snprintf(hdr, sizeof(hdr), "Authorization: Bearer %s\r\n", g_cfg.stt_key);
    http_resp r;
    int ret = site_post(g_cfg.stt_url, type, hdr, body, len, &r, err, errn);
    memset(hdr, 0, sizeof(hdr));
    free(body);
    if (ret != 0) return false;

    cJSON *j = r.body ? cJSON_Parse(r.body) : NULL;
    const char *t = cJSON_GetStringValue(cJSON_GetObjectItem(j, "text"));
    bool ok = r.status == 200 && t;
    if (ok) {
        while (*t == ' ' || *t == '\n') t++;
        *text = strdup(t);
        if (!*text) { snprintf(err, errn, "Out of memory"); ok = false; }
    } else if (r.status == 401 || r.status == 403) {
        snprintf(err, errn, "The speech service did not accept stt_key (HTTP %d).", r.status);
    } else {
        cJSON *e = cJSON_GetObjectItem(j, "error");
        const char *m = cJSON_GetStringValue(cJSON_IsObject(e) ? cJSON_GetObjectItem(e, "message") : e);
        snprintf(err, errn, "The speech service answered HTTP %d%s%.160s", r.status, m ? ": " : "", m ? m : "");
    }
    cJSON_Delete(j);
    free(r.body);
    return ok;
}
