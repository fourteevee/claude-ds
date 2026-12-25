#ifndef NET_H
#define NET_H

#include <stddef.h>

typedef struct {
    int status;     // HTTP status code, 0 if no response
    char *body;     // malloc'd, NUL-terminated (free with free())
    size_t len;
} http_resp;

// One-time init of the TLS RNG and CA bundle. Returns 0 on success.
int net_init(char *err, size_t errn);

// Cryptographically strong random bytes. Returns 0 on success.
int net_random(void *buf, size_t n);

// HTTPS POST to host:443. extra_headers is a block of "Name: value\r\n" lines.
// Returns 0 on success (any HTTP status), negative on transport errors (err filled).
int https_post(const char *host, const char *path, const char *extra_headers,
               const char *body, size_t body_len, http_resp *out,
               char *err, size_t errn);

// HTTPS GET of url, streamed into dest_path. Follows up to 5 redirects; every
// host (including redirect targets) must pass host_allowed (if given). Fails if
// the body is larger than max_bytes. what = status label ("Downloading").
// Returns 0 on success (HTTP 200 and the whole body written), -1 otherwise.
int https_get_file(const char *url, const char *dest_path, size_t max_bytes,
                   int (*host_allowed)(const char *host), const char *what,
                   size_t *out_len, char *err, size_t errn);

// The same for a site the user approved: accepts all the common certificate
// authorities instead of the short list used for the fixed hosts.
int https_get_any(const char *url, const char *dest_path, size_t max_bytes,
                  int (*host_allowed)(const char *host), const char *what,
                  size_t *out_len, char *err, size_t errn);

// Streaming HTTPS POST (server-sent events). With HTTP 200 every body byte is
// passed to on_data as it arrives (de-chunked); otherwise the body (up to 64 KB)
// is returned in *err_body (malloc'd). Returns 0 when the response completed,
// -1 on transport errors / cancel (err filled; *status may already be set).
int https_post_stream(const char *host, const char *path, const char *extra_headers,
                      const char *body, size_t body_len,
                      void (*on_data)(const char *data, size_t n, void *ctx), void *ctx,
                      int *status, char **err_body, char *err, size_t errn);

// POST to a site from config.ini: https://host[:port]/path with the common certificate
// authorities, or plain http://a.b.c.d[:port]/path for a private address only.
// Returns 0 on success (any HTTP status), negative on transport errors (err filled).
int site_post(const char *url, const char *content_type, const char *extra_headers,
              const char *body, size_t body_len, http_resp *out, char *err, size_t errn);
int net_site_url_ok(const char *url);

// Splits "https://host/path?q" (no port, no userinfo). Exposed for tests.
int url_split(const char *url, char *host, size_t hn, char *path, size_t pn);

// Decodes an HTTP response held in raw[0..n): fills out (status + de-chunked body).
// Exposed for tests. Returns 0 on success.
int http_parse_response(const char *raw, size_t n, http_resp *out);

#endif
