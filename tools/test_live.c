// Host test of the real HTTPS stack: HTTP parser + TLS 1.3 to api.anthropic.com
// with the bundled CA list. Uses a deliberately invalid key (expects HTTP 401).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../source/cJSON.h"
#include "../source/claude.h"
#include "../source/net.h"

static int fails, passes;
#define CHECK(cond, ...) do { if (cond) passes++; else { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void)
{
    http_resp r;
    const char *chunked = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nX: y\r\n\r\n5\r\nhello\r\n7\r\n, world\r\n0\r\n\r\n";
    CHECK(http_parse_response(chunked, strlen(chunked), &r) == 0 && r.status == 200 && !strcmp(r.body, "hello, world"),
          "chunked [%s]", r.body);
    free(r.body);
    const char *cl = "HTTP/1.1 401 Unauthorized\r\ncontent-length: 4\r\n\r\nabcdEXTRA";
    CHECK(http_parse_response(cl, strlen(cl), &r) == 0 && r.status == 401 && !strcmp(r.body, "abcd"), "content-length");
    free(r.body);

    char err[300] = "";
    const char *body = "{\"model\":\"claude-haiku-5-5\",\"max_tokens\":16,\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}]}";
    int rc = https_post(API_HOST, API_PATH,
                        "x-api-key: sk-ant-invalid-key-for-tls-test\r\nanthropic-version: " API_VERSION "\r\n",
                        body, strlen(body), &r, err, sizeof err);
    CHECK(rc == 0, "https_post failed: %s", err);
    if (rc == 0) {
        printf("  live status %d body %s\n", r.status, r.body);
        cJSON *j = cJSON_Parse(r.body);
        cJSON *e = cJSON_GetObjectItem(j, "error");
        CHECK(r.status == 401 && e && !strcmp(cJSON_GetObjectItem(e, "type")->valuestring, "authentication_error"),
              "expected 401 authentication_error");
        cJSON_Delete(j);
        free(r.body);
    }
    // Streaming request (same invalid key): the error body must come back intact.
    {
        int status = 0; char *eb = NULL;
        const char *sbody = "{\"model\":\"claude-haiku-5-5\",\"max_tokens\":16,\"stream\":true,\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}]}";
        int rs = https_post_stream(API_HOST, API_PATH,
                                   "x-api-key: sk-ant-invalid-key-for-tls-test\r\nanthropic-version: " API_VERSION "\r\n",
                                   sbody, strlen(sbody), NULL, NULL, &status, &eb, err, sizeof err);
        CHECK(rs == 0 && status == 401 && eb && strstr(eb, "authentication_error"), "stream 401: rc=%d status=%d %s %s", rs, status, err, eb ? eb : "");
        free(eb);
    }
    printf("%d passed, %d failed\n", passes, fails);
    return fails != 0;
}
