// Scripted replacement for https_post() used by the agent-loop test.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../source/net.h"

const char *g_mock_responses[32];
int g_mock_status[32];
int g_mock_calls;
char *g_mock_requests[32];
char g_mock_headers[1024];

int net_init(char *err, size_t errn) { (void)err; (void)errn; return 0; }
int net_random(void *b, size_t n) { for (size_t i = 0; i < n; i++) ((unsigned char *)b)[i] = (unsigned char)rand(); return 0; }

int https_post(const char *host, const char *path, const char *extra_headers,
               const char *body, size_t body_len, http_resp *out, char *err, size_t errn)
{
    (void)host; (void)path; (void)errn;
    snprintf(g_mock_headers, sizeof(g_mock_headers), "%s", extra_headers);
    int i = g_mock_calls++;
    g_mock_requests[i] = strndup(body, body_len);
    if (!g_mock_responses[i]) { snprintf(err, 64, "no mock response %d", i); return -1; }
    out->status = g_mock_status[i] ? g_mock_status[i] : 200;
    out->body = strdup(g_mock_responses[i]);
    out->len = strlen(out->body);
    return 0;
}

// Downloads: URL -> local fixture file. Redirect hosts are checked like the real client.
int g_mock_get_calls;
static const char *fixture_for(const char *url)
{
    if (!strcmp(url, "https://db.universal-team.net/data/full.json")) return FIXTURES "/udb-full.json";
    if (strstr(url, "/NitroSwan.zip")) return FIXTURES "/NitroSwan.zip";
    if (strstr(url, "/PixelDoodle.nds")) return FIXTURES "/PixelDoodle.nds";
    return NULL;
}

int https_get_file(const char *url, const char *dest_path, size_t max_bytes,
                   int (*host_allowed)(const char *host), const char *what,
                   size_t *out_len, char *err, size_t errn)
{
    (void)what;
    g_mock_get_calls++;
    char host[128], path[1024];
    if (url_split(url, host, sizeof host, path, sizeof path)) { snprintf(err, errn, "bad url"); return -1; }
    if (host_allowed && !host_allowed(host)) { snprintf(err, errn, "host refused"); return -1; }
    const char *fx = fixture_for(url);
    if (!strncmp(host, "redirect.", 9)) {       // pretends to be sent to another site
        if (host_allowed && !host_allowed("cdn.elsewhere.net")) { snprintf(err, errn, "host refused"); return -1; }
        fx = FIXTURES "/PixelDoodle.nds";
    }
    if (!fx) { snprintf(err, errn, "HTTP 404 (no fixture for %s)", url); return -1; }
    FILE *in = fopen(fx, "rb"), *out = fopen(dest_path, "wb");
    if (!in || !out) { if (in) fclose(in); if (out) fclose(out); snprintf(err, errn, "fixture io"); return -1; }
    char buf[8192]; size_t n, tot = 0;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) { fwrite(buf, 1, n, out); tot += n; }
    fclose(in); fclose(out);
    if (tot > max_bytes) { remove(dest_path); snprintf(err, errn, "too large"); return -1; }
    if (out_len) *out_len = tot;
    return 0;
}

int https_get_any(const char *url, const char *dest_path, size_t max_bytes, int (*ok)(const char *), const char *what,
                  size_t *out_len, char *err, size_t errn)
{ return https_get_file(url, dest_path, max_bytes, ok, what, out_len, err, errn); }

// Streaming: turns the scripted Messages API response (a full message JSON)
// into server-sent events, delivered in small pieces like a real connection.
#include "../source/cJSON.h"
static void emit(void (*cb)(const char *, size_t, void *), void *ctx, const char *ev, cJSON *data)
{
    char *d = cJSON_PrintUnformatted(data);
    size_t n = strlen(ev) + strlen(d) + 32;
    char *s = malloc(n);
    snprintf(s, n, "event: %s\r\ndata: %s\r\n\r\n", ev, d);
    size_t l = strlen(s);
    for (size_t i = 0; i < l; i += 5) cb(s + i, l - i < 5 ? l - i : 5, ctx);
    free(s); free(d);
    cJSON_Delete(data);
}

int https_post_stream(const char *host, const char *path, const char *extra_headers,
                      const char *body, size_t body_len,
                      void (*on_data)(const char *, size_t, void *), void *ctx,
                      int *status, char **err_body, char *err, size_t errn)
{
    (void)host; (void)path;
    snprintf(g_mock_headers, sizeof(g_mock_headers), "%s", extra_headers);
    int i = g_mock_calls++;
    g_mock_requests[i] = strndup(body, body_len);
    if (!g_mock_responses[i]) { snprintf(err, errn, "no mock response %d", i); *status = 0; return -1; }
    *status = g_mock_status[i] ? g_mock_status[i] : 200;
    if (*status != 200) { *err_body = strdup(g_mock_responses[i]); return 0; }
    cJSON *msg = cJSON_Parse(g_mock_responses[i]);
    if (!msg) { // raw SSE text supplied by the test
        size_t l = strlen(g_mock_responses[i]);
        for (size_t k = 0; k < l; k += 3) on_data(g_mock_responses[i] + k, l - k < 3 ? l - k : 3, ctx);
        return 0;
    }
    cJSON *usage = cJSON_GetObjectItem(msg, "usage");
    cJSON *ms = cJSON_CreateObject();
    cJSON_AddStringToObject(ms, "type", "message_start");
    cJSON *m = cJSON_AddObjectToObject(ms, "message");
    cJSON_AddItemToObject(m, "content", cJSON_CreateArray());
    if (usage) cJSON_AddItemToObject(m, "usage", cJSON_Duplicate(usage, 1));
    emit(on_data, ctx, "message_start", ms);
    int idx = 0;
    cJSON *b;
    cJSON_ArrayForEach(b, cJSON_GetObjectItem(msg, "content")) {
        const char *t = cJSON_GetStringValue(cJSON_GetObjectItem(b, "type"));
        cJSON *start = cJSON_CreateObject();
        cJSON_AddStringToObject(start, "type", "content_block_start");
        cJSON_AddNumberToObject(start, "index", idx);
        cJSON *cb = cJSON_Duplicate(b, 1);
        char *deltas = NULL; const char *dkind = NULL, *dfield = NULL;
        if (!strcmp(t, "text")) { deltas = strdup(cJSON_GetStringValue(cJSON_GetObjectItem(b, "text"))); cJSON_ReplaceItemInObject(cb, "text", cJSON_CreateString("")); dkind = "text_delta"; dfield = "text"; }
        else if (!strcmp(t, "tool_use") || !strcmp(t, "server_tool_use")) { deltas = cJSON_PrintUnformatted(cJSON_GetObjectItem(b, "input")); cJSON_ReplaceItemInObject(cb, "input", cJSON_CreateObject()); dkind = "input_json_delta"; dfield = "partial_json"; }
        cJSON_AddItemToObject(start, "content_block", cb);
        emit(on_data, ctx, "content_block_start", start);
        if (deltas) {
            size_t l = strlen(deltas);
            for (size_t k = 0; k < l; k += 4) {
                char piece[8]; size_t pl = l - k < 4 ? l - k : 4;
                memcpy(piece, deltas + k, pl); piece[pl] = 0;
                cJSON *dd = cJSON_CreateObject();
                cJSON_AddStringToObject(dd, "type", "content_block_delta");
                cJSON_AddNumberToObject(dd, "index", idx);
                cJSON *delta = cJSON_AddObjectToObject(dd, "delta");
                cJSON_AddStringToObject(delta, "type", dkind);
                cJSON_AddStringToObject(delta, dfield, piece);
                emit(on_data, ctx, "content_block_delta", dd);
            }
            free(deltas);
        }
        cJSON *stop = cJSON_CreateObject();
        cJSON_AddStringToObject(stop, "type", "content_block_stop");
        cJSON_AddNumberToObject(stop, "index", idx++);
        emit(on_data, ctx, "content_block_stop", stop);
    }
    cJSON *md = cJSON_CreateObject();
    cJSON_AddStringToObject(md, "type", "message_delta");
    cJSON *dl = cJSON_AddObjectToObject(md, "delta");
    const char *sr = cJSON_GetStringValue(cJSON_GetObjectItem(msg, "stop_reason"));
    cJSON_AddStringToObject(dl, "stop_reason", sr ? sr : "end_turn");
    if (usage) cJSON_AddItemToObject(md, "usage", cJSON_Duplicate(usage, 1));
    emit(on_data, ctx, "message_delta", md);
    cJSON *mst = cJSON_CreateObject();
    cJSON_AddStringToObject(mst, "type", "message_stop");
    emit(on_data, ctx, "message_stop", mst);
    cJSON_Delete(msg);
    return 0;
}
