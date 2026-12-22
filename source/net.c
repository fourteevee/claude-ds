// HTTPS client on Mbed TLS (BlocksDS port on the DSi, upstream build on a PC).
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/ssl.h>
#if defined(MBEDTLS_USE_PSA_CRYPTO) || defined(MBEDTLS_SSL_PROTO_TLS1_3)
#include <psa/crypto.h>
#endif

#include "cacerts.h"
#include "net.h"
#include "platform.h"

#define MAX_RESPONSE   (384 * 1024)
#define TIMEOUT_MS     90000

static mbedtls_entropy_context  s_entropy;
static mbedtls_ctr_drbg_context s_drbg;
static mbedtls_x509_crt         s_ca;
static int                      s_ready;

static void errstr(int ret, char *err, size_t errn, const char *what)
{
    char buf[100];
    mbedtls_strerror(ret, buf, sizeof(buf));
    snprintf(err, errn, "%s: %s (-0x%04x)", what, buf, (unsigned)(-ret));
}

int net_init(char *err, size_t errn)
{
    if (s_ready) return 0;
    int ret;
#if defined(MBEDTLS_USE_PSA_CRYPTO) || defined(MBEDTLS_SSL_PROTO_TLS1_3)
    if (psa_crypto_init() != PSA_SUCCESS) {
        snprintf(err, errn, "psa_crypto_init failed");
        return -1;
    }
#endif
    mbedtls_entropy_init(&s_entropy);
    mbedtls_ctr_drbg_init(&s_drbg);
    mbedtls_x509_crt_init(&s_ca);
    const char *pers = "claude-ds";
    ret = mbedtls_ctr_drbg_seed(&s_drbg, mbedtls_entropy_func, &s_entropy,
                                (const unsigned char *)pers, strlen(pers));
    if (ret != 0) { errstr(ret, err, errn, "RNG seed"); return -1; }
    ret = mbedtls_x509_crt_parse(&s_ca, (const unsigned char *)cacerts_pem, strlen(cacerts_pem) + 1);
    if (ret < 0) { errstr(ret, err, errn, "CA bundle"); return -1; }
    s_ready = 1;
    return 0;
}

static const char *find_hdr_end(const char *raw, size_t n)
{
    for (size_t i = 0; i + 3 < n; i++)
        if (raw[i] == '\r' && raw[i+1] == '\n' && raw[i+2] == '\r' && raw[i+3] == '\n')
            return raw + i + 4;
    return NULL;
}

// Case-insensitive search for a header value inside the header block.
static int header_value(const char *hdr, size_t hn, const char *name, char *val, size_t vn)
{
    size_t nl = strlen(name);
    const char *p = hdr, *end = hdr + hn;
    while (p < end) {
        const char *eol = memchr(p, '\n', (size_t)(end - p));
        if (!eol) eol = end;
        if ((size_t)(eol - p) > nl + 1 && strncasecmp(p, name, nl) == 0 && p[nl] == ':') {
            const char *v = p + nl + 1;
            while (v < eol && (*v == ' ' || *v == '\t')) v++;
            size_t l = (size_t)(eol - v);
            while (l > 0 && (v[l-1] == '\r' || v[l-1] == ' ')) l--;
            if (l >= vn) l = vn - 1;
            memcpy(val, v, l); val[l] = '\0';
            return 1;
        }
        p = eol + 1;
    }
    return 0;
}

int http_parse_response(const char *raw, size_t n, http_resp *out)
{
    memset(out, 0, sizeof(*out));
    if (n < 12 || strncmp(raw, "HTTP/1.", 7) != 0) return -1;
    out->status = atoi(raw + 9);
    const char *body = find_hdr_end(raw, n);
    if (!body) return -2;
    size_t hn = (size_t)(body - raw);
    size_t bn = n - hn;

    char val[64];
    int chunked = header_value(raw, hn, "Transfer-Encoding", val, sizeof(val)) &&
                  strstr(val, "chunked") != NULL;

    out->body = malloc(bn + 1);
    if (!out->body) return -3;

    if (!chunked) {
        size_t cl = bn;
        if (header_value(raw, hn, "Content-Length", val, sizeof(val))) {
            size_t c = (size_t)strtoul(val, NULL, 10);
            if (c < cl) cl = c;
        }
        memcpy(out->body, body, cl);
        out->len = cl;
    } else {
        const char *p = body, *end = raw + n;
        size_t o = 0;
        while (p < end) {
            char *e;
            unsigned long sz = strtoul(p, &e, 16);
            const char *crlf = strstr(p, "\r\n");
            if (!crlf || crlf >= end) break;
            p = crlf + 2;
            if (sz == 0) break;
            if (sz > (size_t)(end - p)) sz = (unsigned long)(end - p);
            memcpy(out->body + o, p, sz);
            o += sz;
            p += sz;
            if (p + 2 <= end && p[0] == '\r' && p[1] == '\n') p += 2;
        }
        out->len = o;
    }
    out->body[out->len] = '\0';
    return 0;
}

// ---------------------------------------------------------------- connection

typedef struct {
    mbedtls_net_context fd;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config  conf;
} tls_conn;

static void tls_free(tls_conn *c, int graceful)
{
    if (graceful) mbedtls_ssl_close_notify(&c->ssl);
    mbedtls_net_free(&c->fd);
    mbedtls_ssl_free(&c->ssl);
    mbedtls_ssl_config_free(&c->conf);
}

// Connects to host:443 and completes the TLS handshake (certificate verified
// against the bundled roots). On failure the connection is already freed.
static int tls_open(tls_conn *c, const char *host, char *err, size_t errn)
{
    int ret;
    mbedtls_net_init(&c->fd);
    mbedtls_ssl_init(&c->ssl);
    mbedtls_ssl_config_init(&c->conf);

    plat_status("Connecting...");
    ret = mbedtls_net_connect(&c->fd, host, "443", MBEDTLS_NET_PROTO_TCP);
    if (ret != 0) { errstr(ret, err, errn, "Connect"); goto fail; }
    // Keep the socket BLOCKING. lwIP's non-blocking write path (as built in
    // dswifi) can re-enter itself and crash in lwip_netconn_do_writemore when an
    // ACK arrives mid-write. Blocking calls still let the UI thread run (lwIP
    // waits by yielding), and reads use a timeout so Stop keeps working.
    mbedtls_net_set_block(&c->fd);

    ret = mbedtls_ssl_config_defaults(&c->conf, MBEDTLS_SSL_IS_CLIENT,
                                      MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    if (ret != 0) { errstr(ret, err, errn, "TLS config"); goto fail; }
    mbedtls_ssl_conf_authmode(&c->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&c->conf, &s_ca, NULL);
    mbedtls_ssl_conf_rng(&c->conf, mbedtls_ctr_drbg_random, &s_drbg);
    mbedtls_ssl_conf_read_timeout(&c->conf, 500);   // ms; reads return MBEDTLS_ERR_SSL_TIMEOUT
    if ((ret = mbedtls_ssl_setup(&c->ssl, &c->conf)) != 0) { errstr(ret, err, errn, "TLS setup"); goto fail; }
    if ((ret = mbedtls_ssl_set_hostname(&c->ssl, host)) != 0) { errstr(ret, err, errn, "TLS SNI"); goto fail; }
    mbedtls_ssl_set_bio(&c->ssl, &c->fd, mbedtls_net_send, NULL, mbedtls_net_recv_timeout);

    unsigned long t0 = plat_millis();
    plat_status("TLS handshake...");
    while ((ret = mbedtls_ssl_handshake(&c->ssl)) != 0) {
        if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE && ret != MBEDTLS_ERR_SSL_TIMEOUT) {
            errstr(ret, err, errn, "TLS handshake");
            uint32_t flags = mbedtls_ssl_get_verify_result(&c->ssl);
            if (flags != 0 && flags != (uint32_t)-1) {
                char vb[160];
                mbedtls_x509_crt_verify_info(vb, sizeof(vb), "", flags);
                strncat(err, "\n", errn - strlen(err) - 1);
                strncat(err, vb, errn - strlen(err) - 1);
            }
            goto fail;
        }
        if (plat_cancelled()) { snprintf(err, errn, "Cancelled"); goto fail; }
        if (plat_millis() - t0 > TIMEOUT_MS) { snprintf(err, errn, "Timed out (handshake)"); goto fail; }
        plat_yield();
    }
    return 0;
fail:
    tls_free(c, 0);
    return -1;
}

static int tls_write_all(tls_conn *c, const unsigned char *p, size_t n, char *err, size_t errn)
{
    unsigned long t0 = plat_millis();
    size_t off = 0;
    while (off < n) {
        int ret = mbedtls_ssl_write(&c->ssl, p + off, n - off);
        if (ret > 0) { off += (size_t)ret; continue; }
        if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE) {
            errstr(ret, err, errn, "Send"); return -1;
        }
        if (plat_cancelled()) { snprintf(err, errn, "Cancelled"); return -1; }
        if (plat_millis() - t0 > TIMEOUT_MS) { snprintf(err, errn, "Timed out (send)"); return -1; }
        plat_yield();
    }
    return 0;
}

// One read. Returns bytes (>0), 0 at end of stream, -1 on error (err filled).
// Waits (yielding to the UI) while no data has arrived yet.
static int tls_read(tls_conn *c, unsigned char *buf, size_t n, char *err, size_t errn)
{
    unsigned long t0 = plat_millis();
    for (;;) {
        int ret = mbedtls_ssl_read(&c->ssl, buf, n);
        if (ret > 0) return ret;
        if (ret == 0 || ret == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || ret == MBEDTLS_ERR_NET_CONN_RESET) return 0;
        if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE || ret == MBEDTLS_ERR_SSL_TIMEOUT
#ifdef MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET
            || ret == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET
#endif
            ) {
            if (plat_cancelled()) { snprintf(err, errn, "Cancelled"); return -1; }
            if (plat_millis() - t0 > TIMEOUT_MS) { snprintf(err, errn, "Timed out waiting for data"); return -1; }
            plat_yield();
            continue;
        }
        errstr(ret, err, errn, "Receive");
        return -1;
    }
}

// ---------------------------------------------------------------- POST (Claude API)

int https_post(const char *host, const char *path, const char *extra_headers,
               const char *body, size_t body_len, http_resp *out,
               char *err, size_t errn)
{
    memset(out, 0, sizeof(*out));
    if (net_init(err, errn) != 0) return -1;

    int result = -1;
    tls_conn c;
    char *raw = NULL;
    size_t raw_len = 0, raw_cap = 0;

    if (tls_open(&c, host, err, errn) != 0) return -1;

    char hdr[1024];
    int hl = snprintf(hdr, sizeof(hdr),
                      "POST %s HTTP/1.1\r\n"
                      "Host: %s\r\n"
                      "User-Agent: " APP_NAME "/" APP_VERSION " (Nintendo DSi)\r\n"
                      "Content-Type: application/json\r\n"
                      "Content-Length: %u\r\n"
                      "Accept-Encoding: identity\r\n"
                      "Connection: close\r\n"
                      "%s\r\n",
                      path, host, (unsigned)body_len, extra_headers ? extra_headers : "");
    if (hl <= 0 || hl >= (int)sizeof(hdr)) { snprintf(err, errn, "Header too long"); goto done; }

    plat_status("Sending...");
    if (tls_write_all(&c, (const unsigned char *)hdr, (size_t)hl, err, errn) != 0) goto done;
    if (tls_write_all(&c, (const unsigned char *)body, body_len, err, errn) != 0) goto done;

    plat_status("Waiting for Claude...");
    raw_cap = 16 * 1024;
    raw = malloc(raw_cap);
    if (!raw) { snprintf(err, errn, "Out of memory"); goto done; }
    for (;;) {
        if (raw_len + 4096 + 1 > raw_cap) {
            if (raw_cap >= MAX_RESPONSE) { snprintf(err, errn, "Response too large"); goto done; }
            size_t nc = raw_cap * 2;
            char *nr = realloc(raw, nc);
            if (!nr) { snprintf(err, errn, "Out of memory"); goto done; }
            raw = nr; raw_cap = nc;
        }
        int ret = tls_read(&c, (unsigned char *)raw + raw_len, raw_cap - raw_len - 1, err, errn);
        if (ret < 0) goto done;
        if (ret == 0) break;
        raw_len += (size_t)ret;
        // Stop early once a complete response is buffered.
        raw[raw_len] = '\0';
        const char *b = find_hdr_end(raw, raw_len);
        if (b) {
            char v[32]; size_t hn = (size_t)(b - raw);
            if (header_value(raw, hn, "Content-Length", v, sizeof(v)) &&
                raw_len - hn >= (size_t)strtoul(v, NULL, 10)) break;
            if (raw_len >= 7 && memcmp(raw + raw_len - 7, "\r\n0\r\n\r\n", 7) == 0) break;
        }
    }
    raw[raw_len] = '\0';
    if (http_parse_response(raw, raw_len, out) != 0) {
        snprintf(err, errn, "Bad HTTP response (%u bytes)", (unsigned)raw_len);
        goto done;
    }
    result = 0;

done:
    free(raw);
    tls_free(&c, result == 0);
    return result;
}

// ---------------------------------------------------------------- GET to file (downloads)

// Streaming de-chunker / length tracker for the response body.
typedef struct {
    FILE *f;
    void (*cb)(const char *data, size_t n, void *ctx);   // used instead of f when set
    void *cb_ctx;
    int chunked;
    size_t remaining;       // bytes left in current chunk (chunked) or whole body (length known)
    int length_known;
    int state;              // chunked: 0 size line, 1 data, 2 CRLF after data, 3 done
    char line[32]; size_t line_len;
    size_t written, max;
    int too_big, io_error;
} body_sink;

static int sink_done(const body_sink *s)
{
    return s->chunked ? s->state == 3 : (s->length_known && s->remaining == 0);
}

static void sink_feed(body_sink *s, const unsigned char *p, size_t n)
{
    while (n > 0 && !sink_done(s) && !s->too_big && !s->io_error) {
        if (!s->chunked || s->state == 1) {
            size_t take = n;
            if ((s->chunked || s->length_known) && take > s->remaining) take = s->remaining;
            if (s->written + take > s->max) { s->too_big = 1; return; }
            if (s->cb) s->cb((const char *)p, take, s->cb_ctx);
            else if (fwrite(p, 1, take, s->f) != take) { s->io_error = 1; return; }
            s->written += take;
            if (s->chunked || s->length_known) s->remaining -= take;
            p += take; n -= take;
            if (s->chunked && s->remaining == 0) s->state = 2;
            continue;
        }
        char ch = (char)*p++; n--;
        if (s->state == 2) {          // skip CRLF after chunk data
            if (ch == '\n') { s->state = 0; s->line_len = 0; }
            continue;
        }
        // state 0: chunk-size line
        if (ch == '\n') {
            s->line[s->line_len] = '\0';
            unsigned long sz = strtoul(s->line, NULL, 16);
            s->line_len = 0;
            if (sz == 0) { s->state = 3; return; }
            s->remaining = sz;
            s->state = 1;
        } else if (s->line_len + 1 < sizeof(s->line)) {
            s->line[s->line_len++] = ch;
        }
    }
}

int https_get_file(const char *url, const char *dest_path, size_t max_bytes,
                   int (*host_allowed)(const char *host), const char *what,
                   size_t *out_len, char *err, size_t errn)
{
    if (out_len) *out_len = 0;
    if (net_init(err, errn) != 0) return -1;
    char *cur = strdup(url);
    char *hdrbuf = malloc(8192);
    unsigned char *buf = malloc(8192);
    char host[128], *path = malloc(2048);
    int result = -1;
    if (!cur || !hdrbuf || !buf || !path) { snprintf(err, errn, "Out of memory"); goto out; }

    for (int hop = 0; hop < 6; hop++) {
        if (url_split(cur, host, sizeof(host), path, 2048) != 0) { snprintf(err, errn, "Unsupported URL (HTTPS only)"); goto out; }
        if (host_allowed && !host_allowed(host)) { snprintf(err, errn, "Refused: %s is not an allowed download host", host); goto out; }

        tls_conn c;
        if (tls_open(&c, host, err, errn) != 0) goto out;
        char req[2400];
        int rl = snprintf(req, sizeof(req),
                          "GET %s HTTP/1.1\r\nHost: %s\r\n"
                          "User-Agent: " APP_NAME "/" APP_VERSION " (Nintendo DSi)\r\n"
                          "Accept: */*\r\nAccept-Encoding: identity\r\nConnection: close\r\n\r\n", path, host);
        if (rl <= 0 || rl >= (int)sizeof(req)) { snprintf(err, errn, "URL too long"); tls_free(&c, 0); goto out; }
        plat_status("Requesting...");
        if (tls_write_all(&c, (const unsigned char *)req, (size_t)rl, err, errn) != 0) { tls_free(&c, 0); goto out; }

        // Read until the end of the headers.
        size_t hl = 0;
        const char *body = NULL;
        while (!body) {
            if (hl >= 8191) { snprintf(err, errn, "Response headers too large"); tls_free(&c, 0); goto out; }
            int r = tls_read(&c, (unsigned char *)hdrbuf + hl, 8191 - hl, err, errn);
            if (r < 0) { tls_free(&c, 0); goto out; }
            if (r == 0) { snprintf(err, errn, "Connection closed before the response"); tls_free(&c, 0); goto out; }
            hl += (size_t)r;
            hdrbuf[hl] = '\0';
            body = find_hdr_end(hdrbuf, hl);
        }
        size_t hn = (size_t)(body - hdrbuf);
        int status = (hl > 12 && !strncmp(hdrbuf, "HTTP/1.", 7)) ? atoi(hdrbuf + 9) : 0;

        if (status >= 300 && status < 400) {
            char *loc = malloc(2048);
            if (!loc || !header_value(hdrbuf, hn, "Location", loc, 2048)) {
                free(loc); snprintf(err, errn, "Redirect without a location"); tls_free(&c, 0); goto out;
            }
            tls_free(&c, 0);
            if (loc[0] == '/') {                      // relative redirect on the same host
                char *abs = malloc(strlen(loc) + strlen(host) + 10);
                if (!abs) { free(loc); snprintf(err, errn, "Out of memory"); goto out; }
                sprintf(abs, "https://%s%s", host, loc);
                free(loc); loc = abs;
            }
            free(cur); cur = loc;
            continue;
        }
        if (status != 200) {
            snprintf(err, errn, "HTTP %d from %s", status, host);
            tls_free(&c, 0); goto out;
        }

        body_sink s = {0};
        s.max = max_bytes;
        char v[64];
        s.chunked = header_value(hdrbuf, hn, "Transfer-Encoding", v, sizeof(v)) && strstr(v, "chunked");
        if (!s.chunked && header_value(hdrbuf, hn, "Content-Length", v, sizeof(v))) {
            s.length_known = 1;
            s.remaining = (size_t)strtoul(v, NULL, 10);
            if (s.remaining > max_bytes) {
                snprintf(err, errn, "File too large (%u bytes, limit %u)", (unsigned)s.remaining, (unsigned)max_bytes);
                tls_free(&c, 0); goto out;
            }
        }
        size_t total = s.length_known ? s.remaining : 0;
        s.f = fopen(dest_path, "wb");
        if (!s.f) { snprintf(err, errn, "Cannot create file on the SD card"); tls_free(&c, 0); goto out; }
        sink_feed(&s, (const unsigned char *)body, hl - hn);
        unsigned long last = 0;
        int ok = 1;
        while (!sink_done(&s) && !s.too_big && !s.io_error) {
            if (plat_cancelled()) { snprintf(err, errn, "Cancelled"); ok = 0; break; }
            int r = tls_read(&c, buf, 8192, err, errn);
            if (r < 0) { ok = 0; break; }
            if (r == 0) break;
            sink_feed(&s, buf, (size_t)r);
            if (plat_millis() - last > 300) {
                char st[64];
                if (total) snprintf(st, sizeof(st), "%s %u%%", what ? what : "Downloading",
                                    (unsigned)((unsigned long long)s.written * 100 / total));
                else snprintf(st, sizeof(st), "%s %u KB", what ? what : "Downloading", (unsigned)(s.written / 1024));
                plat_status(st);
                last = plat_millis();
            }
        }
        int closed_ok = fclose(s.f) == 0;
        tls_free(&c, ok && sink_done(&s));
        if (!ok) { remove(dest_path); goto out; }
        if (s.too_big) { snprintf(err, errn, "File too large (limit %u bytes)", (unsigned)max_bytes); remove(dest_path); goto out; }
        if (s.io_error || !closed_ok) { snprintf(err, errn, "Write error on the SD card (full?)"); remove(dest_path); goto out; }
        if ((s.chunked || s.length_known) && !sink_done(&s)) {
            snprintf(err, errn, "Download cut off (%u bytes)", (unsigned)s.written); remove(dest_path); goto out;
        }
        if (out_len) *out_len = s.written;
        result = 0;
        goto out;
    }
    snprintf(err, errn, "Too many redirects");
out:
    free(cur); free(hdrbuf); free(buf); free(path);
    return result;
}

// ---------------------------------------------------------------- streaming POST (server-sent events)

typedef struct { char *buf; size_t len, cap, max; } errbuf;
static void err_collect(const char *d, size_t n, void *ctx)
{
    errbuf *e = ctx;
    if (e->len + n + 1 > e->max) n = e->max > e->len + 1 ? e->max - e->len - 1 : 0;
    if (!n) return;
    if (e->len + n + 1 > e->cap) {
        size_t nc = e->cap ? e->cap * 2 : 1024;
        while (nc < e->len + n + 1) nc *= 2;
        char *nb = realloc(e->buf, nc);
        if (!nb) return;
        e->buf = nb; e->cap = nc;
    }
    memcpy(e->buf + e->len, d, n);
    e->len += n;
    e->buf[e->len] = '\0';
}

int https_post_stream(const char *host, const char *path, const char *extra_headers,
                      const char *body, size_t body_len,
                      void (*on_data)(const char *data, size_t n, void *ctx), void *ctx,
                      int *status, char **err_body, char *err, size_t errn)
{
    *status = 0;
    if (err_body) *err_body = NULL;
    if (net_init(err, errn) != 0) return -1;
    int result = -1;
    tls_conn c;
    if (tls_open(&c, host, err, errn) != 0) return -1;
    char *hdrbuf = malloc(8192);
    unsigned char *buf = malloc(4096);
    if (!hdrbuf || !buf) { snprintf(err, errn, "Out of memory"); goto done; }

    char hdr[1024];
    int hl = snprintf(hdr, sizeof(hdr),
                      "POST %s HTTP/1.1\r\nHost: %s\r\n"
                      "User-Agent: " APP_NAME "/" APP_VERSION " (Nintendo DSi)\r\n"
                      "Content-Type: application/json\r\nAccept: text/event-stream\r\n"
                      "Content-Length: %u\r\nAccept-Encoding: identity\r\nConnection: close\r\n%s\r\n",
                      path, host, (unsigned)body_len, extra_headers ? extra_headers : "");
    if (hl <= 0 || hl >= (int)sizeof(hdr)) { snprintf(err, errn, "Header too long"); goto done; }
    plat_status("Sending...");
    if (tls_write_all(&c, (const unsigned char *)hdr, (size_t)hl, err, errn) != 0) goto done;
    if (tls_write_all(&c, (const unsigned char *)body, body_len, err, errn) != 0) goto done;
    plat_status("Waiting for Claude...");

    size_t got = 0;
    const char *bstart = NULL;
    while (!bstart) {
        if (got >= 8191) { snprintf(err, errn, "Response headers too large"); goto done; }
        int r = tls_read(&c, (unsigned char *)hdrbuf + got, 8191 - got, err, errn);
        if (r < 0) goto done;
        if (r == 0) { snprintf(err, errn, "Connection closed before the response"); goto done; }
        got += (size_t)r;
        hdrbuf[got] = '\0';
        bstart = find_hdr_end(hdrbuf, got);
    }
    size_t hn = (size_t)(bstart - hdrbuf);
    *status = (got > 12 && !strncmp(hdrbuf, "HTTP/1.", 7)) ? atoi(hdrbuf + 9) : 0;

    errbuf eb = { .max = 64 * 1024 };
    body_sink s = {0};
    s.max = (size_t)-1;
    if (*status == 200) { s.cb = on_data; s.cb_ctx = ctx; }
    else { s.cb = err_collect; s.cb_ctx = &eb; }
    char v[64];
    s.chunked = header_value(hdrbuf, hn, "Transfer-Encoding", v, sizeof(v)) && strstr(v, "chunked");
    if (!s.chunked && header_value(hdrbuf, hn, "Content-Length", v, sizeof(v))) {
        s.length_known = 1;
        s.remaining = (size_t)strtoul(v, NULL, 10);
    }
    sink_feed(&s, (const unsigned char *)bstart, got - hn);
    int ok = 1;
    while (!sink_done(&s)) {
        if (plat_cancelled()) { snprintf(err, errn, "Cancelled"); ok = 0; break; }
        int r = tls_read(&c, buf, 4096, err, errn);
        if (r < 0) { ok = 0; break; }
        if (r == 0) break;
        sink_feed(&s, buf, (size_t)r);
    }
    if (*status != 200 && err_body) *err_body = eb.buf ? eb.buf : strdup("");
    else free(eb.buf);
    if (!ok) goto done;
    if ((s.chunked || s.length_known) && !sink_done(&s) && *status == 200) {
        snprintf(err, errn, "Connection dropped mid-reply"); goto done;
    }
    result = 0;
done:
    free(hdrbuf); free(buf);
    tls_free(&c, result == 0);
    return result;
}
