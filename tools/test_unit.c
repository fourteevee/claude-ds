// Host unit tests: text handling, tool safety rules, agent loop (mock network).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../source/cJSON.h"
#include "../source/claude.h"
#include "../source/config.h"
#include "../source/textutil.h"
#include "../source/tools.h"
#include "../source/applog.h"
#include <glob.h>
#include "../source/homebrew.h"
#include "../source/net.h"
#include "../source/unzip.h"
#include "../source/photo.h"
#include "../source/palette.h"
#include "../source/platform.h"
#include "../source/program.h"
extern int g_mock_get_calls;

extern int g_confirm_answer, g_confirm_calls, g_cancel_after;
extern char g_last_confirm[], g_transcript[];
extern const char *g_mock_responses[];
extern int g_mock_status[], g_mock_calls;
extern char *g_mock_requests[];
extern char g_mock_headers[];

static int fails, passes;
#define CHECK(cond, ...) do { if (cond) passes++; else { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void wfile(const char *p, const char *s) { FILE *f = fopen(p, "w"); fputs(s, f); fclose(f); }

static char *run(const char *name, const char *json, int *err)
{
    cJSON *in = cJSON_Parse(json);
    char *r = tools_run(name, in, err);
    cJSON_Delete(in);
    return r;
}

static int collect_n; static char collect[20][64];
static void emit(const char *l, void *c) { (void)c; snprintf(collect[collect_n++], 64, "%s", l); }

static size_t s_ticked;
static void count_tick(size_t n) { s_ticked += n; }

// Raw DEFLATE: every kind of data comes back unchanged, within the promised size,
// and nothing is written past the end of a buffer that is too small (ASan watches).
static void test_deflate(void)
{
    void *work = malloc(DEFLATE_WORK);
    unsigned rs = 1, bad = 0;
    #define RND() ((rs = rs * 1103515245u + 12345u) >> 8)
    for (int t = 0; t < 1500; t++) {
        size_t n = t < 300 ? (size_t)t : t % 40 == 0 ? RND() % 100000 : t % 41 == 0 ? (RND() % 4 + 1) * 16384 + RND() % 3 - 1 : RND() % 3000;
        size_t cap = n + 5 * (n ? (n + 16383) / 16384 : 1), g = 0, back = 0, small = RND() % (cap + 1);
        uint8_t *in = malloc(n + 1), *z = malloc(cap), *u = malloc(n + 1), *y = malloc(small + 1);
        unsigned kind = RND() % 5;
        for (size_t i = 0; i < n; i++)
            in[i] = (uint8_t)(kind == 0 ? 0 : kind == 1 ? RND() : kind == 2 ? 'a' + RND() % 3 : kind == 3 && i > 40 && RND() % 9 ? in[i - 1 - RND() % 40] : i % ((unsigned)t % 300 + 1));
        if (deflate_raw(in, n, z, cap, &g, work, count_tick) || g > cap || inflate_raw(z, g, u, n, &back, count_tick) || back != n || memcmp(in, u, n)) bad++;
        y = realloc(y, small);
        if (small && deflate_raw(in, n, y, small, &g, work, NULL) == 0 && (g > small || inflate_raw(y, g, u, n, &back, NULL) || back != n || memcmp(in, u, n))) bad++;
        free(in); free(z); free(u); free(y);
    }
    CHECK(!bad && s_ticked > 1000000, "deflate round trips: %u wrong", bad);
    free(work);
}

static int run_c(const char *src, unsigned secs, prog_io *io, char *err, size_t errn)
{
    memset(io, 0, sizeof *io);
    io->max_seconds = secs;
    return prog_exec(src, io, err, errn);
}

// Stop and the time limit must also work while a program sits in built-in functions.
static void test_program_limits(void)
{
    static const char *const heavy[] = {
        "sha256(b, 400000, h)", "sha1(b, 400000, h)", "md5(b, 400000, h)", "crc32(0, b, 400000)", "aes_cbc(1, h, 256, h, b, b, 400000)",
        "aes_cbc(0, h, 128, h, b, b, 400000)", "memset(b, 1, 400000)", "memcpy(b, b + 400000, 400000)", "deflate(b, 400000, b + 400000, 400000)",
        "inflate(z, n, b, 800000)", "strlen(s)", "printf(\"%s\", s)", "memcmp(b, b, 400000)" };
    char src[600], err[200];
    prog_io io;
    for (size_t i = 0; i < sizeof heavy / sizeof heavy[0]; i++) {
        // 2000 loop steps never use up the loop's own fuel (0x40000 steps): only the built-in can notice Stop.
        snprintf(src, sizeof src, "char b[800000], h[64], z[2000], s[90000]; int main(void) { int n = deflate(b, 800000, z, 0); memset(s, 'x', 89999);"
                 " n = deflate(b, 200000, z, 2000); for (int i = 0; i < 2000; i++) %s; return n < 0; }", heavy[i]);
        g_cancel_after = 60;
        int r = run_c(src, 100, &io, err, sizeof err);
        CHECK(r != 0 && strstr(err, "stopped by the user"), "Stop works in %s: %d %s", heavy[i], r, err);
        free(io.text);
        g_cancel_after = -1;
    }
    unsigned long t0 = plat_millis();
    int r = run_c("char b[900000], h[32]; int main(void) { for (int i = 0; i < 20000; i++) sha256(b, 900000, h); return 0; }", 1, &io, err, sizeof err);
    CHECK(r != 0 && strstr(err, "more than 1 seconds") && plat_millis() - t0 < 4000, "time limit in sha256: %s", err);
    free(io.text);
    // More data than fits: an answer instead of a crash.
    r = run_c("char b[300000], d[300000]; int main(void) { for (int i = 0; i < 300000; i++) b[i] = random() >> 7; int n = deflate(b, 300000, d, 300000);"
              " int m = deflate(b, 1000, d, 1005); return n == -1 && m == 1005 && inflate(d, m, b + 5000, 1000) == 1000 && !memcmp(b, b + 5000, 1000); }", 60, &io, err, sizeof err);
    CHECK(r == 0 && io.exit_code == 1, "deflate of random data: %d %d %s", r, (int)io.exit_code, err);
    free(io.text);
    r = run_c("char b[1000]; int main(void) { return deflate(b, 600, b + 500, 500); }", 60, &io, err, sizeof err);
    CHECK(r != 0 && strstr(err, "overlap"), "deflate refuses overlapping buffers: %s", err);
    free(io.text);
}

int main(void)
{
    test_deflate();
    test_program_limits();
    // ---- text
    char *a = text_to_ascii("**Hi** \xe2\x80\x9cPok\xc3\xa9mon\xe2\x80\x9d \xe2\x80\x94 ok\xe2\x80\xa6 \xf0\x9f\x98\x80\n## Title");
    CHECK(!strcmp(a, "Hi \"Pokemon\" - ok... \nTitle"), "ascii got [%s]", a);
    free(a);
    collect_n = 0;
    text_wrap("the quick brown fox jumps over the lazy dog again and again\n\nend", 16, emit, NULL);
    CHECK(collect_n == 6 && !strcmp(collect[0], "the quick brown") && !strcmp(collect[4], "") && !strcmp(collect[5], "end"),
          "wrap n=%d [%s]", collect_n, collect[0]);

    // ---- paths
    char out[256];
    CHECK(tools_normalize_path("sd:/roms//nds/", out, sizeof out) == 0 && !strcmp(out, "roms/nds"), "norm [%s]", out);
    CHECK(tools_normalize_path("/a/../title", out, sizeof out) == -1, "dotdot");
    CHECK(tools_normalize_path("fat:/x", out, sizeof out) == -1, "fat");
    CHECK(!tools_path_writable("title/00030004"), "title protected");
    CHECK(!tools_path_writable("Hiya.dsi"), "hiya protected");
    CHECK(!tools_path_writable("_nds/TWiLightMenu/settings.ini"), "_nds protected");
    CHECK(!tools_path_writable("_nds/claude/config.ini"), "config protected");
    CHECK(tools_path_writable("_nds/claude/notes/x.txt"), "claude dir writable");
    CHECK(tools_path_writable("PMD/saves/a.sav"), "PMD writable");
    CHECK(!tools_path_writable(""), "root not writable");

    // ---- fake SD card
    system("rm -rf sdroot && mkdir -p sdroot/_nds/claude sdroot/PMD/saves sdroot/title/00030004/4b434c45/content sdroot/roms/nds");
    wfile("sdroot/_nds/claude/config.ini", "# test\napi_key = \"sk-ant-test-123\"\nmodel=claude-haiku-5-5\nmax_tokens=500\n");
    wfile("sdroot/PMD/saves/game.sav", "SAVEDATA");
    wfile("sdroot/readme.txt", "hello from the sd card\n");
    FILE *bf = fopen("sdroot/roms/nds/bin.nds", "wb"); for (int i = 0; i < 256; i++) fputc(i, bf); fclose(bf);
    char err[300];
    CHECK(config_load(err, sizeof err), "config load: %s", err);
    CHECK(!strcmp(g_cfg.api_key, "sk-ant-test-123") && g_cfg.max_tokens == 500, "config values");

    int e;
    char *r = run("list_directory", "{\"path\":\"/\"}", &e);
    CHECK(!e && strstr(r, "[dir] PMD/") && strstr(r, "readme.txt"), "list: %s", r); free(r);
    r = run("read_text_file", "{\"path\":\"readme.txt\"}", &e);
    CHECK(!e && strstr(r, "hello from the sd card"), "read: %s", r); free(r);
    r = run("read_text_file", "{\"path\":\"/_nds/claude/config.ini\"}", &e);
    CHECK(e && !strstr(r, "sk-ant"), "config read blocked: %s", r); free(r);
    r = run("read_text_file", "{\"path\":\"roms/nds/bin.nds\"}", &e);
    CHECK(e && strstr(r, "binary"), "binary refused: %s", r); free(r);
    r = run("search_files", "{\"name_contains\":\"game\"}", &e);
    CHECK(!e && strstr(r, "/PMD/saves/game.sav"), "search: %s", r); free(r);
    r = run("get_system_status", "{}", &e);
    CHECK(!e && strstr(r, "Battery: ~75%"), "status: %s", r); free(r);
    r = run("write_note", "{\"filename\":\"todo/../x\",\"text\":\"buy milk\"}", &e);
    CHECK(!e && access("sdroot/_nds/claude/notes/todox.txt", F_OK) == 0, "note: %s", r); free(r);

    // changes
    g_confirm_answer = 0; g_confirm_calls = 0;
    r = run("copy_file", "{\"from\":\"PMD/saves/game.sav\",\"to\":\"PMD/saves/game-backup.sav\"}", &e);
    CHECK(e && g_confirm_calls == 1 && access("sdroot/PMD/saves/game-backup.sav", F_OK) != 0, "declined copy: %s", r); free(r);
    g_confirm_answer = 1;
    r = run("copy_file", "{\"from\":\"PMD/saves/game.sav\",\"to\":\"PMD/saves/game-backup.sav\"}", &e);
    CHECK(!e && access("sdroot/PMD/saves/game-backup.sav", F_OK) == 0, "approved copy: %s", r); free(r);
    r = run("copy_file", "{\"from\":\"PMD/saves/game.sav\",\"to\":\"PMD/saves/game-backup.sav\"}", &e);
    CHECK(e && strstr(r, "already exists"), "no overwrite: %s", r); free(r);
    g_confirm_calls = 0;
    r = run("move_file", "{\"from\":\"readme.txt\",\"to\":\"title/readme.txt\"}", &e);
    CHECK(e && g_confirm_calls == 0 && strstr(r, "Refused"), "protected move: %s", r); free(r);
    r = run("move_file", "{\"from\":\"readme.txt\",\"to\":\"PMD\"}", &e);
    CHECK(!e && access("sdroot/PMD/readme.txt", F_OK) == 0 && strstr(g_last_confirm, "/PMD/readme.txt"), "move into folder: %s", r); free(r);
    r = run("make_directory", "{\"path\":\"roms/snes\"}", &e);
    CHECK(!e && access("sdroot/roms/snes", F_OK) == 0, "mkdir: %s", r); free(r);

    // ---- agent loop with mock API
    claude_init();
    g_mock_responses[0] =
        "{\"id\":\"m1\",\"type\":\"message\",\"role\":\"assistant\",\"stop_reason\":\"tool_use\","
        "\"content\":[{\"type\":\"text\",\"text\":\"Let me look.\"},"
        "{\"type\":\"tool_use\",\"id\":\"toolu_1\",\"name\":\"list_directory\",\"input\":{\"path\":\"/PMD\"}}],"
        "\"usage\":{\"input_tokens\":100,\"output_tokens\":20}}";
    g_mock_responses[1] =
        "{\"id\":\"m2\",\"type\":\"message\",\"role\":\"assistant\",\"stop_reason\":\"end_turn\","
        "\"content\":[{\"type\":\"text\",\"text\":\"You have a saves folder and readme.txt in /PMD.\"}],"
        "\"usage\":{\"input_tokens\":150,\"output_tokens\":15,\"cache_read_input_tokens\":900,\"cache_creation_input_tokens\":40}}";
    g_mock_responses[2] = "{\"type\":\"error\",\"error\":{\"type\":\"authentication_error\",\"message\":\"invalid x-api-key\"}}";
    g_mock_status[2] = 401;
    bool ok = claude_send("what's in my PMD folder?", NULL, 0);
    CHECK(ok && g_mock_calls == 2, "loop ok=%d calls=%d", ok, g_mock_calls);
    CHECK(strstr(g_mock_headers, "x-api-key: sk-ant-test-123") && strstr(g_mock_headers, "anthropic-version: 2023-06-01"), "headers %s", g_mock_headers);
    cJSON *req2 = cJSON_Parse(g_mock_requests[1]);
    cJSON *msgs = cJSON_GetObjectItem(req2, "messages");
    CHECK(cJSON_GetArraySize(msgs) == 3, "req2 messages=%d", cJSON_GetArraySize(msgs));
    cJSON *last = cJSON_GetArrayItem(msgs, 2);
    cJSON *tr = cJSON_GetArrayItem(cJSON_GetObjectItem(last, "content"), 0);
    CHECK(!strcmp(cJSON_GetObjectItem(tr, "type")->valuestring, "tool_result") &&
          !strcmp(cJSON_GetObjectItem(tr, "tool_use_id")->valuestring, "toolu_1") &&
          strstr(cJSON_GetObjectItem(tr, "content")->valuestring, "readme.txt"), "tool_result content");
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(req2, "tools")) == 28, "26 tools + web search + page fetch (%d)", cJSON_GetArraySize(cJSON_GetObjectItem(req2, "tools")));
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(req2, "stream")), "streaming request");
    CHECK(cJSON_GetObjectItem(req2, "max_tokens")->valueint == 500, "max_tokens");
    // prompt caching: system is one block with a breakpoint, plus top-level automatic caching
    cJSON *sysa = cJSON_GetObjectItem(req2, "system");
    cJSON *sb0 = cJSON_GetArrayItem(sysa, 0);
    CHECK(cJSON_IsArray(sysa) && cJSON_GetArraySize(sysa) == 1 &&
          !strcmp(cJSON_GetObjectItem(cJSON_GetObjectItem(sb0, "cache_control"), "type")->valuestring, "ephemeral"),
          "system cache_control");
    CHECK(!strcmp(cJSON_GetObjectItem(cJSON_GetObjectItem(req2, "cache_control"), "type")->valuestring, "ephemeral"),
          "top-level cache_control");
    const char *u0 = cJSON_GetObjectItem(cJSON_GetArrayItem(msgs, 0), "content")->valuestring;
    CHECK(u0[0] == '[' && strstr(u0, "] what's in my PMD folder?"), "clock stamp on user message: %s", u0);
    cJSON_Delete(req2);
    CHECK(g_tokens_in == 290 && g_tokens_out == 35 && g_tokens_cached == 900, "tokens %lu/%lu/%lu", g_tokens_in, g_tokens_out, g_tokens_cached);
    CHECK(strstr(g_transcript, "[c] You have a saves folder"), "final text shown");

    ok = claude_send("second question", NULL, 0);
    CHECK(!ok && strstr(g_transcript, "API error 401 authentication_error: invalid x-api-key"), "401 shown");
    // failed turn must be rolled back: history stays at 4 messages (user, asst, tool_result, asst)
    g_mock_responses[3] = "{\"stop_reason\":\"end_turn\",\"content\":[{\"type\":\"text\",\"text\":\"ok\"}]}";
    ok = claude_send("third", NULL, 0);
    cJSON *req4 = cJSON_Parse(g_mock_requests[3]);
    CHECK(ok && cJSON_GetArraySize(cJSON_GetObjectItem(req4, "messages")) == 5, "rollback: %d msgs",
          cJSON_GetArraySize(cJSON_GetObjectItem(req4, "messages")));
    {
        cJSON *r1 = cJSON_Parse(g_mock_requests[0]);
        char *s1 = cJSON_PrintUnformatted(cJSON_GetObjectItem(r1, "system"));
        char *t1 = cJSON_PrintUnformatted(cJSON_GetObjectItem(r1, "tools"));
        char *s4 = cJSON_PrintUnformatted(cJSON_GetObjectItem(req4, "system"));
        char *t4 = cJSON_PrintUnformatted(cJSON_GetObjectItem(req4, "tools"));
        CHECK(!strcmp(s1, s4) && !strcmp(t1, t4), "tools+system identical across requests");
        free(s1); free(t1); free(s4); free(t4); cJSON_Delete(r1);
    }
    cJSON_Delete(req4);

    // drawing: user content = [image(base64 png), text]
    {
        static const uint8_t fakepng[5] = { 0x89, 'P', 'N', 'G', 0x0D };
        g_mock_responses[4] = "{\"stop_reason\":\"end_turn\",\"content\":[{\"type\":\"text\",\"text\":\"a cat\"}]}";
        claude_image im = { fakepng, sizeof fakepng, "image/png" };
        bool okimg = claude_send("", &im, 1);
        cJSON *r5 = cJSON_Parse(g_mock_requests[4]);
        cJSON *ms = cJSON_GetObjectItem(r5, "messages");
        cJSON *um = cJSON_GetArrayItem(ms, cJSON_GetArraySize(ms) - 1);
        cJSON *uc = cJSON_GetObjectItem(um, "content");
        cJSON *img = cJSON_GetArrayItem(uc, 0), *txt = cJSON_GetArrayItem(uc, 1);
        cJSON *src = cJSON_GetObjectItem(img, "source");
        CHECK(okimg && cJSON_IsArray(uc) && !strcmp(cJSON_GetObjectItem(img, "type")->valuestring, "image") &&
              !strcmp(cJSON_GetObjectItem(src, "media_type")->valuestring, "image/png") &&
              !strcmp(cJSON_GetObjectItem(src, "data")->valuestring, "iVBORw0=") &&
              strstr(cJSON_GetObjectItem(txt, "text")->valuestring, "image"), "image message");
        cJSON_Delete(r5);
    }

    // ---- streaming parser: thinking, citations, server tool blocks, usage, errors
    {
        const char *sse =
            "event: message_start\ndata: {\"type\":\"message_start\",\"message\":{\"content\":[],\"usage\":{\"input_tokens\":12,\"cache_read_input_tokens\":3000,\"output_tokens\":1}}}\n\n"
            "event: ping\ndata: {\"type\":\"ping\"}\n\n"
            ": comment line\n"
            "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"thinking\",\"thinking\":\"\",\"signature\":\"\"}}\n\n"
            "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"signature_delta\",\"signature\":\"SIG1\"}}\n\n"
            "data: {\"type\":\"content_block_stop\",\"index\":0}\n\n"
            "data: {\"type\":\"content_block_start\",\"index\":1,\"content_block\":{\"type\":\"server_tool_use\",\"id\":\"srvtoolu_1\",\"name\":\"web_search\",\"input\":{}}}\n\n"
            "data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"{\\\"query\\\": \\\"ds homebrew\"}}\n\n"
            "data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\" news\\\"}\"}}\n\n"
            "data: {\"type\":\"content_block_stop\",\"index\":1}\n\n"
            "data: {\"type\":\"content_block_start\",\"index\":2,\"content_block\":{\"type\":\"web_search_tool_result\",\"tool_use_id\":\"srvtoolu_1\",\"content\":[{\"type\":\"web_search_result\",\"url\":\"https://x\",\"title\":\"X\",\"encrypted_content\":\"ENC\"}]}}\n\n"
            "data: {\"type\":\"content_block_stop\",\"index\":2}\n\n"
            "data: {\"type\":\"content_block_start\",\"index\":3,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n"
            "data: {\"type\":\"content_block_delta\",\"index\":3,\"delta\":{\"type\":\"text_delta\",\"text\":\"Caf\\u00e9 news\"}}\r\n\r\n"
            "data: {\"type\":\"content_block_delta\",\"index\":3,\"delta\":{\"type\":\"citations_delta\",\"citation\":{\"type\":\"web_search_result_location\",\"url\":\"https://x\",\"cited_text\":\"c\",\"encrypted_index\":\"E\",\"title\":\"X\"}}}\n\n"
            "data: {\"type\":\"content_block_stop\",\"index\":3}\n\n"
            "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\"},\"usage\":{\"output_tokens\":42,\"server_tool_use\":{\"web_search_requests\":1}}}\n\n"
            "data: {\"type\":\"message_stop\"}\n\n";
        char perr[300];
        char *js = claude_test_parse_sse(sse, perr, sizeof perr);
        cJSON *m = cJSON_Parse(js);
        cJSON *c = cJSON_GetObjectItem(m, "content");
        cJSON *th = cJSON_GetArrayItem(c, 0), *st = cJSON_GetArrayItem(c, 1), *wr = cJSON_GetArrayItem(c, 2), *tx = cJSON_GetArrayItem(c, 3);
        CHECK(cJSON_GetArraySize(c) == 4 && !strcmp(cJSON_GetObjectItem(th, "signature")->valuestring, "SIG1") &&
              !strcmp(cJSON_GetObjectItem(cJSON_GetObjectItem(st, "input"), "query")->valuestring, "ds homebrew news") &&
              !strcmp(cJSON_GetObjectItem(cJSON_GetArrayItem(cJSON_GetObjectItem(wr, "content"), 0), "encrypted_content")->valuestring, "ENC") &&
              !strcmp(cJSON_GetObjectItem(tx, "text")->valuestring, "Caf\xc3\xa9 news") &&
              cJSON_GetArraySize(cJSON_GetObjectItem(tx, "citations")) == 1, "sse blocks: %s", js);
        cJSON *u = cJSON_GetObjectItem(m, "usage");
        CHECK(cJSON_IsTrue(cJSON_GetObjectItem(m, "complete")) && !strcmp(cJSON_GetObjectItem(m, "stop_reason")->valuestring, "end_turn") &&
              cJSON_GetObjectItem(u, "out")->valueint == 42 && cJSON_GetObjectItem(u, "searches")->valueint == 1 &&
              cJSON_GetObjectItem(u, "cache_read")->valueint == 3000 && !perr[0], "sse usage/stop");
        cJSON_Delete(m); free(js);
        js = claude_test_parse_sse("data: {\"type\":\"error\",\"error\":{\"type\":\"overloaded_error\",\"message\":\"Overloaded\"}}\n\n", perr, sizeof perr);
        CHECK(strstr(perr, "overloaded_error: Overloaded") != NULL, "sse error event: %s", perr);
        free(js);
    }

    // ---- quick replies
    {
        char o[3][24]; int n;
        size_t k = claude_split_options("Install it?\nOptions: Yes please | No |  Tell me more ", o, &n);
        CHECK(n == 3 && k == 11 && !strcmp(o[0], "Yes please") && !strcmp(o[2], "Tell me more"), "options parse n=%d k=%zu", n, k);
        k = claude_split_options("Options are fine.", o, &n);
        CHECK(n == 0 && k == 17, "no options line");
        extern char g_quick[3][24]; extern int g_quick_n;
        g_mock_responses[5] = "{\"stop_reason\":\"end_turn\",\"content\":[{\"type\":\"text\",\"text\":\"Want the puzzle one?\\nOptions: Yes | No\"}]}";
        claude_send("find me a game", NULL, 0);
        CHECK(g_quick_n == 2 && !strcmp(g_quick[0], "Yes") && !strcmp(g_quick[1], "No"), "quick replies offered (%d)", g_quick_n);
    }

    // ---- pause_turn continues without a new user message; effort is sent
    {
        snprintf(g_cfg.effort, sizeof g_cfg.effort, "low");
        g_mock_responses[6] = "{\"stop_reason\":\"pause_turn\",\"content\":[{\"type\":\"server_tool_use\",\"id\":\"srvtoolu_9\",\"name\":\"web_search\",\"input\":{\"query\":\"q\"}},"
                              "{\"type\":\"web_search_tool_result\",\"tool_use_id\":\"srvtoolu_9\",\"content\":[]}],\"usage\":{\"input_tokens\":5,\"output_tokens\":5,\"server_tool_use\":{\"web_search_requests\":1}}}";
        g_mock_responses[7] = "{\"stop_reason\":\"end_turn\",\"content\":[{\"type\":\"text\",\"text\":\"Found it.\"}]}";
        bool okp = claude_send("search something", NULL, 0);
        cJSON *rq = cJSON_Parse(g_mock_requests[7]);
        cJSON *ms = cJSON_GetObjectItem(rq, "messages");
        cJSON *lm = cJSON_GetArrayItem(ms, cJSON_GetArraySize(ms) - 1);
        CHECK(okp && g_mock_calls == 8 && !strcmp(cJSON_GetObjectItem(lm, "role")->valuestring, "assistant"), "pause_turn resend");
        cJSON *rq6 = cJSON_Parse(g_mock_requests[6]);
        CHECK(!strcmp(cJSON_GetObjectItem(cJSON_GetObjectItem(rq6, "output_config"), "effort")->valuestring, "low"), "effort sent");
        CHECK(g_usage_session.searches == 1 && g_usage_today.cost > 0, "search counted, cost %f", g_usage_today.cost);
        cJSON_Delete(rq); cJSON_Delete(rq6);
        g_cfg.effort[0] = 0;
    }
    // ---- dropped connection mid-reply: error, rollback, retry offered
    {
        g_mock_responses[8] = "data: {\"type\":\"message_start\",\"message\":{\"content\":[],\"usage\":{\"input_tokens\":1}}}\n\n"
                              "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n"
                              "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"Hal\"}}\n\n";
        bool okc = claude_send("cut me off", NULL, 0);
        CHECK(!okc && g_claude_net_failure && strstr(g_transcript, "cut off (connection dropped)"), "cut-off stream");
        g_mock_responses[9] = "{\"stop_reason\":\"end_turn\",\"content\":[{\"type\":\"text\",\"text\":\"fine\"}]}";
        claude_send("after", NULL, 0);
        cJSON *rq = cJSON_Parse(g_mock_requests[9]);
        cJSON *ms = cJSON_GetObjectItem(rq, "messages");
        const char *lt = cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetArrayItem(ms, cJSON_GetArraySize(ms) - 1), "content"));
        const char *pt = cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetArrayItem(ms, cJSON_GetArraySize(ms) - 3), "content"));
        CHECK(lt && strstr(lt, "] after") && !(pt && strstr(pt, "cut me off")), "cut-off turn rolled back");
        cJSON_Delete(rq);
    }

    // ---- saved chats: save, list, reload
    {
        claude_chat_info ci[10];
        CHECK(claude_list_chats(ci, 10) == 0 && !claude_chat_saved() && claude_has_messages(), "nothing saved without asking");
        CHECK(claude_save_chat() && claude_chat_saved(), "saved by hand");
        int nc = claude_list_chats(ci, 10);
        CHECK(nc == 1 && strstr(ci[0].title, "what's in my PMD folder") && strlen(ci[0].when) == 11, "chat listed: %d %s", nc, nc ? ci[0].title : "");
        char file[64];
        snprintf(file, sizeof file, "%s", nc ? ci[0].file : "x");
        claude_reset();
        g_transcript[0] = 0;
        CHECK(claude_load_chat(file) && strstr(g_transcript, "[U] what's in my PMD folder?") && strstr(g_transcript, "[C] Want the puzzle one?") &&
              !strstr(g_transcript, "Options:") && strstr(g_transcript, "[T] > list_directory"), "chat replay: %.300s", g_transcript);
        CHECK(!claude_load_chat("../config.ini") && !claude_load_chat("chat-missing.json"), "bad chat names refused");
        g_mock_responses[10] = "{\"stop_reason\":\"end_turn\",\"content\":[{\"type\":\"text\",\"text\":\"still here\"}]}";
        claude_send("continue", NULL, 0);
        cJSON *rq = cJSON_Parse(g_mock_requests[10]);
        CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(rq, "messages")) > 10, "reloaded history sent (%d)", cJSON_GetArraySize(cJSON_GetObjectItem(rq, "messages")));
        cJSON_Delete(rq);
        CHECK(claude_list_chats(ci, 10) == 1, "same chat file updated");
        claude_reset();
        CHECK(!claude_chat_saved() && !claude_has_messages(), "reset is unsaved");
        g_transcript[0] = 0;
        CHECK(claude_load_chat(file) && claude_chat_saved() && strstr(g_transcript, "[C] still here"), "a loaded session keeps saving");
        CHECK(!claude_delete_chat("../config.ini") && !claude_delete_chat("chat-x.json/../../config.ini") && !claude_delete_chat("chat-20000101-000000.json"), "bad deletes refused");
        CHECK(claude_delete_chat(file) && claude_list_chats(ci, 10) == 0 && !claude_chat_saved() && claude_has_messages(), "deleted; the open one is unsaved again");
    }

    // ---- memory file
    {
        int e2;
        char *r2 = run("remember", "{\"fact\":\"Robin's favourite game is PMD Explorers of Sky\"}", &e2);
        CHECK(!e2, "remember: %s", r2); free(r2);
        claude_reset();
        g_mock_responses[11] = "{\"stop_reason\":\"end_turn\",\"content\":[{\"type\":\"text\",\"text\":\"hi\"}]}";
        claude_send("hello", NULL, 0);
        CHECK(strstr(g_mock_requests[11], "favourite game is PMD Explorers of Sky") != NULL, "memory in system prompt");
        r2 = run("forget", "{\"text\":\"explorers of sky\"}", &e2);
        CHECK(!e2 && strstr(r2, "Removed 1"), "forget: %s", r2); free(r2);
        r2 = run("forget", "{\"text\":\"nothing like this\"}", &e2);
        CHECK(e2, "forget nothing"); free(r2);
    }

    // ---- summary of old messages (+ thinking blocks dropped)
    {
        claude_reset();
        char *big = malloc(60001);
        memset(big, 'a', 60000); big[60000] = 0;
        g_mock_responses[12] = "{\"stop_reason\":\"end_turn\",\"content\":[{\"type\":\"thinking\",\"thinking\":\"\",\"signature\":\"S\"},{\"type\":\"text\",\"text\":\"one\"}]}";
        g_mock_responses[13] = "{\"stop_reason\":\"end_turn\",\"content\":[{\"type\":\"thinking\",\"thinking\":\"\",\"signature\":\"S2\"},{\"type\":\"text\",\"text\":\"two\"}]}";
        g_mock_responses[14] = "{\"content\":[{\"type\":\"text\",\"text\":\"User sent long a-strings.\"}],\"usage\":{\"input_tokens\":10,\"output_tokens\":5}}";
        g_mock_responses[15] = "{\"stop_reason\":\"end_turn\",\"content\":[{\"type\":\"text\",\"text\":\"three\"}]}";
        claude_send(big, NULL, 0);
        claude_send(big, NULL, 0);
        claude_send("short one", NULL, 0);
        cJSON *rq = cJSON_Parse(g_mock_requests[15]);
        cJSON *ms = cJSON_GetObjectItem(rq, "messages");
        const char *m0 = cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetArrayItem(ms, 0), "content"));
        char *all = cJSON_PrintUnformatted(ms);
        CHECK(m0 && strstr(m0, "[Summary of our earlier conversation]\nUser sent long a-strings.") && cJSON_GetArraySize(ms) == 5 &&
              !strstr(all, "\"thinking\""), "summary: %d msgs, m0=%.60s", cJSON_GetArraySize(ms), m0 ? m0 : "(null)");
        CHECK(strstr(g_mock_requests[14], "a-strings") == NULL && strstr(g_mock_requests[14], "condense") != NULL, "summary request");
        free(all); cJSON_Delete(rq); free(big);
    }

    // ---- web search can be switched off; settings are saved without touching the key
    {
        g_cfg.web_search = false;
        claude_reconfigure();
        g_mock_responses[16] = "{\"stop_reason\":\"end_turn\",\"content\":[{\"type\":\"text\",\"text\":\"ok\"}]}";
        claude_send("no search", NULL, 0);
        CHECK(!strstr(g_mock_requests[16], "web_search_20260318"), "web search off");
        snprintf(g_cfg.model, sizeof g_cfg.model, "claude-sonnet-5-5");
        g_cfg.max_tokens = 4096; g_cfg.dark_theme = true; snprintf(g_cfg.effort, sizeof g_cfg.effort, "high");
        char serr[200] = "";
        CHECK(config_save_settings(serr, sizeof serr), "settings saved: %s", serr);
        FILE *cf = fopen("sdroot/_nds/claude/config.ini", "r");
        char cbuf[2048] = ""; size_t cn = fread(cbuf, 1, sizeof cbuf - 1, cf); cbuf[cn] = 0; fclose(cf);
        CHECK(strstr(cbuf, "api_key = \"sk-ant-test-123\"") && strstr(cbuf, "model = claude-sonnet-5-5") && strstr(cbuf, "# test") &&
              strstr(cbuf, "theme = dark") && strstr(cbuf, "web_search = 0") && !strstr(cbuf, "max_tokens=500") &&
              access("sdroot/_nds/claude/config.ini.tmp", F_OK) != 0 && access("sdroot/_nds/claude/config.ini.bak", F_OK) != 0, "config file: %s", cbuf);
        CHECK(config_load(serr, sizeof serr) && g_cfg.max_tokens == 4096 && g_cfg.dark_theme && !g_cfg.web_search &&
              !strcmp(g_cfg.effort, "high") && !strcmp(g_cfg.api_key, "sk-ant-test-123"), "config reload");
        wfile("sdroot/_nds/claude/config.ini.bak", "api_key = sk-ant-secret\n");
        int e3; char *r3 = run("read_text_file", "{\"path\":\"/_nds/claude/config.ini.bak\"}", &e3);
        CHECK(e3 && !strstr(r3, "sk-ant"), "config backup unreadable: %s", r3); free(r3);
        remove("sdroot/_nds/claude/config.ini.bak");
        r3 = run("copy_file", "{\"from\":\"_nds/claude/config.ini\",\"to\":\"PMD/k.txt\"}", &e3);
        CHECK(e3 && access("sdroot/PMD/k.txt", F_OK) != 0, "config copy refused: %s", r3); free(r3);
        CHECK(strstr(g_usage_today.cost > 0 ? "y" : "", "y") != NULL, "usage tracked");
        char ut[600]; claude_usage_text(ut, sizeof ut);
        CHECK(strstr(ut, "Session:") && strstr(ut, "Today:"), "usage text: %s", ut);
        CHECK(access("sdroot/_nds/claude/usage.txt", F_OK) == 0, "usage file");
    }

    // ---- play stats
    {
        system("mkdir -p sdroot/_nds/TWiLightMenu/extras");
        wfile("sdroot/_nds/TWiLightMenu/extras/timesplayed.ini", "[sd:/roms/nds/]\nPokemon.nds = 12\nTetris.nds = 3\n[sd:/]\nhiya.dsi = 1\n");
        wfile("sdroot/_nds/TWiLightMenu/extras/recentlyplayed.ini", "[RECENT]\nsd:/roms/nds/ = Tetris.nds:Pokemon.nds\n");
        int e4; char *r4 = run("get_play_stats", "{}", &e4);
        CHECK(!e4 && strstr(r4, "12 x /roms/nds/Pokemon.nds") && strstr(r4, "- /roms/nds/Tetris.nds") &&
              strstr(r4, "12 x") < strstr(r4, "3 x"), "play stats: %s", r4);
        free(r4);
    }

    // logs: every line is appended and closed immediately
    {
        applog_line("You", "log test 1");
        applog_line("Claude", "log test 2");
        static const uint8_t png4[4] = {1, 2, 3, 4};
        char name[64] = "";
        int prc = applog_save_png(png4, 4, name, sizeof name);
        glob_t g;
        int found = glob("sdroot/_nds/claude/logs/chat-*.txt", 0, NULL, &g) == 0 && g.gl_pathc == 1;
        char buf[512] = "";
        if (found) { FILE *f = fopen(g.gl_pathv[0], "r"); size_t n = fread(buf, 1, sizeof buf - 1, f); buf[n] = 0; fclose(f); globfree(&g); }
        CHECK(found && strstr(buf, "] You: log test 1\n") && strstr(buf, "] Claude: log test 2\n"), "chat log: %s", buf);
        char pp[128];
        snprintf(pp, sizeof pp, "sdroot/_nds/claude/logs/%s", name);
        CHECK(prc == 0 && strncmp(name, "drawing-", 8) == 0 && access(pp, F_OK) == 0, "drawing saved: %s", name);
    }


    // ---- homebrew: URLs, catalog, download, DSi Menu install
    {
        char h[128], pth[1024];
        CHECK(url_split("https://GitHub.com/a/b?x=1#frag", h, sizeof h, pth, sizeof pth) == 0 && !strcmp(h, "github.com") && !strcmp(pth, "/a/b?x=1"), "url %s %s", h, pth);
        CHECK(url_split("https://db.universal-team.net", h, sizeof h, pth, sizeof pth) == 0 && !strcmp(pth, "/"), "url root");
        CHECK(url_split("http://github.com/x", h, sizeof h, pth, sizeof pth) == -1, "http refused");
        CHECK(url_split("https://evil.com:8443/x", h, sizeof h, pth, sizeof pth) == -1, "port refused");
        CHECK(url_split("https://user@github.com/x", h, sizeof h, pth, sizeof pth) == -1, "userinfo refused");
        CHECK(hb_host_allowed("release-assets.githubusercontent.com") && !hb_host_allowed("github.com.evil.net") &&
              !hb_host_allowed("lolsnes.kuribo64.net"), "host allowlist");
        int cnt = 0;
        CHECK(hb_build_index(FIXTURES "/udb-full.json", "/tmp/claudeds-idx.json", &cnt) == 0 && cnt == 82, "index %d DS apps", cnt);

        int e;
        system("mkdir -p sdroot/title/00030005/484e4441 sdroot/title/00030015/484e4245");
        g_mock_get_calls = 0;
        char *r = run("search_homebrew", "{\"query\":\"wonderswan emulator\"}", &e);
        CHECK(!e && g_mock_get_calls == 1 && strstr(r, "slug: nitroswan") && strstr(r, "NitroSwan.zip") && strstr(r, "Universal-DB"),
              "search: %s", r);
        free(r);
        r = run("search_homebrew", "{\"category\":\"game\"}", &e);
        CHECK(!e && g_mock_get_calls == 1 && strstr(r, "in category game"), "list (cached catalog): %.200s", r); free(r);

        g_confirm_answer = 0; g_confirm_calls = 0;
        r = run("download_homebrew", "{\"app\":\"pixel-doodle\",\"file\":\"PixelDoodle.nds\"}", &e);
        CHECK(e && g_confirm_calls == 1 && strstr(g_last_confirm, "from github.com") && access("sdroot/roms/nds/Homebrew/PixelDoodle.nds", F_OK) != 0,
              "declined download: %s", r); free(r);
        g_confirm_answer = 1; g_confirm_calls = 0;
        r = run("download_homebrew", "{\"app\":\"pixel-doodle\",\"file\":\"PixelDoodle.cia\"}", &e);
        CHECK(e && g_confirm_calls == 0 && strstr(r, "only .nds"), "cia refused: %s", r); free(r);
        r = run("download_homebrew", "{\"app\":\"lolsnes\",\"file\":\"lolsnes.7z\"}", &e);
        CHECK(e && g_confirm_calls == 0, "7z/http refused: %s", r); free(r);
        r = run("download_homebrew", "{\"app\":\"pixel-doodle\",\"file\":\"other.nds\"}", &e);
        CHECK(e && strstr(r, "no file named"), "unknown file: %s", r); free(r);
        r = run("download_homebrew", "{\"app\":\"pixel-doodle\",\"file\":\"PixelDoodle.nds\"}", &e);
        CHECK(!e && access("sdroot/roms/nds/Homebrew/PixelDoodle.nds", F_OK) == 0, "nds download: %s", r); free(r);
        r = run("download_homebrew", "{\"app\":\"pixel-doodle\",\"file\":\"PixelDoodle.nds\"}", &e);
        CHECK(e && strstr(r, "Already downloaded"), "no re-download: %s", r); free(r);
        r = run("download_homebrew", "{\"app\":\"nitroswan\",\"file\":\"NitroSwan.zip\"}", &e);
        CHECK(!e && strstr(g_last_confirm, "the .nds in the zip"), "zip download: %s", r); free(r);
        {   // extracted file equals the zip member
            unzip_archive z; char ze[128];
            int same = 0;
            if (unzip_open(FIXTURES "/NitroSwan.zip", 1 << 24, &z, ze, sizeof ze) == 0) {
                for (int i = 0; i < z.count; i++) if (!strcmp(z.entries[i].name, "NitroSwan.nds"))
                    if (unzip_extract(&z, &z.entries[i], "/tmp/claudeds-ns.nds", 1 << 24, ze, sizeof ze) == 0) same = 1;
                unzip_close(&z);
            }
            CHECK(same && system("cmp -s /tmp/claudeds-ns.nds sdroot/roms/nds/Homebrew/NitroSwan.nds") == 0 &&
                  access("sdroot/roms/nds/Homebrew/.download.part", F_OK) != 0, "zip member extracted, temp removed");
        }

        // install as forwarder
        g_confirm_calls = 0;
        r = run("install_to_dsi_menu", "{\"path\":\"/title/00030004/4b434c45/content/00000000.app\"}", &e);
        CHECK(e && g_confirm_calls == 0, "system path refused: %s", r); free(r);
        r = run("install_to_dsi_menu", "{\"path\":\"/roms/nds/bin.nds\"}", &e);
        CHECK(e && strstr(r, "not a valid DS ROM"), "bad rom refused: %s", r); free(r);
        r = run("install_to_dsi_menu", "{\"path\":\"/roms/nds/Homebrew/PixelDoodle.nds\"}", &e);
        CHECK(!e && g_confirm_calls == 1 && strstr(g_last_confirm, "icon 4 of 39"), "install: %s / %s", r, g_last_confirm);
        free(r);
        glob_t g;
        int gr = glob("sdroot/title/00030004/*/content/title.tmd", 0, NULL, &g);
        int one = gr == 0 && g.gl_pathc == 1;  // the fake KCLE folder has no tmd
        char app[256] = "";
        for (size_t i = 0; one && i < g.gl_pathc; i++)
            if (!strstr(g.gl_pathv[i], "4b434c45")) { snprintf(app, sizeof app, "%s", g.gl_pathv[i]); strcpy(strstr(app, "title.tmd"), "00000000.app"); }
        if (gr == 0) globfree(&g);
        CHECK(one && app[0], "forwarder files written");
        FILE *af = fopen(app, "rb");
        uint8_t hdr[0x240], fld[64];
        int okf = af && fread(hdr, 1, 0x240, af) == 0x240 && fseek(af, 0x1DD70, SEEK_SET) == 0 && fread(fld, 1, sizeof fld, af) == sizeof fld;
        if (af) fclose(af);
        CHECK(okf && hb_crc16(hdr, 0x15E) == (hdr[0x15E] | hdr[0x15F] << 8) && hdr[0x234] == 4 && hdr[0x236] == 3 &&
              !strcmp((char *)fld, "sd://roms/nds/Homebrew/PixelDoodle.nds"), "forwarder header + path [%s]", fld);
        CHECK(access("sdroot/_nds/claude/installed.txt", F_OK) == 0, "install recorded");
        FILE *vf = fopen("/tmp/claudeds-last-forwarder.txt", "w"); if (vf) { fprintf(vf, "%s\n", app); fclose(vf); }
        r = run("install_to_dsi_menu", "{\"path\":\"/roms/nds/Homebrew/PixelDoodle.nds\"}", &e);
        CHECK(e && strstr(r, "Already on the DSi Menu"), "duplicate refused: %s", r); free(r);
        g_confirm_answer = 0;
        r = run("install_to_dsi_menu", "{\"path\":\"/roms/nds/Homebrew/NitroSwan.nds\"}", &e);
        CHECK(e && strstr(r, "declined"), "declined install: %s", r); free(r);
        g_confirm_answer = 1;
        for (int i = 0; i < 40; i++) { char d[80]; snprintf(d, sizeof d, "sdroot/title/00030004/5a5a%04x", i); mkdir(d, 0777); }
        g_confirm_calls = 0;
        r = run("install_to_dsi_menu", "{\"path\":\"/roms/nds/Homebrew/NitroSwan.nds\"}", &e);
        CHECK(e && g_confirm_calls == 0 && strstr(r, "39 icons"), "icon limit: %s", r); free(r);
        for (int i = 0; i < 40; i++) { char d[80]; snprintf(d, sizeof d, "sdroot/title/00030004/5a5a%04x", i); rmdir(d); }

        // update check: recorded versions vs the catalog
        r = run("check_homebrew_updates", "{}", &e);
        CHECK(!e && strstr(r, "PixelDoodle.nds: up to date") && strstr(r, "NitroSwan.nds: up to date"), "update check: %s", r); free(r);
        system("sed -i 's/\\tv0.24.0\\t/\\tv0.1\\t/' sdroot/_nds/claude/downloads.txt");
        r = run("check_homebrew_updates", "{}", &e);
        CHECK(!e && strstr(r, "UPDATE AVAILABLE v0.1 -> v0.24.0"), "update found: %s", r); free(r);
        wfile("sdroot/roms/nds/Homebrew/NitroSwan.nds.keep", "x");
        g_confirm_calls = 0;
        r = run("download_homebrew", "{\"app\":\"pixel-doodle\",\"file\":\"PixelDoodle.nds\",\"replace_existing\":true}", &e);
        glob_t rg;
        int rec = glob("sdroot/_nds/claude/recycle/*-PixelDoodle.nds", 0, NULL, &rg) == 0 && rg.gl_pathc == 1;
        if (rec) globfree(&rg);
        CHECK(!e && g_confirm_calls == 1 && strstr(g_last_confirm, "UPDATE") && rec &&
              access("sdroot/roms/nds/Homebrew/PixelDoodle.nds", F_OK) == 0, "replace: %s", r); free(r);

        // remove an icon Claude added (moved to recycle), but never others
        char tid[9] = "";
        const char *tp = strstr(app, "00030004/");
        if (tp) snprintf(tid, sizeof tid, "%.8s", tp + 9);
        char js[96];
        snprintf(js, sizeof js, "{\"title_id\":\"%s\"}", tid);
        g_confirm_calls = 0;
        r = run("remove_dsi_menu_icon", "{\"title_id\":\"4b434c45\"}", &e);
        CHECK(e && g_confirm_calls == 0 && strstr(r, "not added by Claude DS"), "foreign icon refused: %s", r); free(r);
        r = run("remove_dsi_menu_icon", js, &e);
        char tdir[80]; snprintf(tdir, sizeof tdir, "sdroot/title/00030004/%s", tid);
        CHECK(!e && g_confirm_calls == 1 && strstr(g_last_confirm, "PixelDoodle.nds") && access(tdir, F_OK) != 0 &&
              access("sdroot/roms/nds/Homebrew/PixelDoodle.nds", F_OK) == 0, "icon removed: %s | %s", r, g_last_confirm); free(r);
        r = run("remove_dsi_menu_icon", js, &e);
        CHECK(e, "second remove refused: %s", r); free(r);
    }

    // ---- camera photo pipeline: YUV -> RGB -> half size -> JPEG + palette thumbnail
    {
        static uint16_t yuv[64 * 48];
        uint8_t *b = (uint8_t *)yuv;
        for (int i = 0; i < 64 * 48 / 2; i++) { b[i * 4] = 200; b[i * 4 + 1] = 128; b[i * 4 + 2] = 200; b[i * 4 + 3] = 128; }
        static uint8_t rgb[64 * 48 * 3], half[32 * 24 * 3];
        photo_yuv422_to_rgb(yuv, rgb, 64, 48);
        CHECK(rgb[0] == 200 && rgb[1] == 200 && rgb[2] == 200, "grey YUV -> grey RGB (%d,%d,%d)", rgb[0], rgb[1], rgb[2]);
        photo_half(rgb, 64, 48, half);
        size_t jl = 0;
        uint8_t *jpg = photo_jpeg(half, 32, 24, 80, &jl);
        CHECK(jpg && jl > 100 && jpg[0] == 0xFF && jpg[1] == 0xD8 && jpg[jl - 2] == 0xFF && jpg[jl - 1] == 0xD9, "jpeg %zu bytes", jl);
        if (jpg) { FILE *f = fopen("/tmp/claudeds-test.jpg", "wb"); fwrite(jpg, 1, jl, f); fclose(f); }
        free(jpg);
        uint8_t th[16 * 12];
        photo_thumb(half, 32, 24, th, 16, 12);
        int okr = 1;
        for (int i = 0; i < 16 * 12; i++) if (th[i] < PHOTO_PAL_BASE) okr = 0;
        CHECK(okr, "thumbnail uses the photo palette");
    }

    // ---- fixes from the 1.3.0 review
    {
        extern char g_quick[3][24];
        extern int g_quick_n;
        int e;
        char *r;
        // FatFs drops trailing dots/spaces from path segments, so they must not get past the checks
        CHECK(tools_normalize_path("/_nds/claude./config.ini", out, sizeof out) != 0, "trailing dot segment rejected");
        CHECK(tools_normalize_path("/sys /HWINFO_S.dat", out, sizeof out) != 0, "trailing space segment rejected");
        CHECK(tools_normalize_path("/hiya.dsi.", out, sizeof out) != 0, "trailing dot file rejected");
        CHECK(tools_normalize_path("/roms/nds/a.b (v1.2).nds", out, sizeof out) == 0, "inner dots still fine");
        r = run("read_text_file", "{\"path\":\"/_nds/claude./config.ini\"}", &e);
        CHECK(e && !strstr(r, "sk-ant"), "key not readable through a dotted folder name: %s", r); free(r);
        // the app's own state files are not reachable by move/copy
        CHECK(!tools_path_writable("_nds/claude/installed.txt") && !tools_path_writable("_nds/claude/udb/index.json") &&
              !tools_path_writable("_nds/claude/memory.txt") && !tools_path_writable("_nds/claude/notes") &&
              !tools_path_writable("_nds/claude"), "state files protected");
        CHECK(tools_path_writable("_nds/claude/recycle/20260101-x.nds") && tools_path_writable("_nds/claude/logs/a.png"),
              "user folders in the app dir stay writable");
        // config.ini saved by a PC editor with a byte order mark
        {
            char serr2[200] = "";
            wfile("sdroot/_nds/claude/config.ini", "\xEF\xBB\xBF" "api_key=sk-ant-test-123\nmodel=claude-opus-5-5\n");
            g_cfg.max_tokens = 0;
            CHECK(config_load(serr2, sizeof serr2) && !strcmp(g_cfg.api_key, "sk-ant-test-123") && g_cfg.max_tokens == 8192,
                  "config with BOM, default max_tokens %d: %s", g_cfg.max_tokens, serr2);
            g_cfg.max_tokens = 16384;
            CHECK(config_save_settings(serr2, sizeof serr2) && config_load(serr2, sizeof serr2) && g_cfg.max_tokens == 16384 &&
                  !strcmp(g_cfg.api_key, "sk-ant-test-123"), "settings saved to a BOM file: %s", serr2);
        }
        // a folder cannot be moved into itself
        system("mkdir -p sdroot/Loop/sub");
        g_confirm_calls = 0;
        r = run("move_file", "{\"from\":\"/Loop\",\"to\":\"/Loop/sub\"}", &e);
        CHECK(e && g_confirm_calls == 0 && strstr(r, "into itself") && access("sdroot/Loop/sub", F_OK) == 0, "move into itself: %s", r); free(r);
        r = run("move_file", "{\"from\":\"/Loop\",\"to\":\"/Loop/sub/deeper\"}", &e);
        CHECK(e && g_confirm_calls == 0, "move into own subfolder: %s", r); free(r);
        // UTF-8 helpers
        char u[] = "ok \xc3\xa9 \xff \xe2\x82";
        text_utf8_clean(u);
        CHECK(!strcmp(u, "ok \xc3\xa9 ? ??"), "utf8 clean [%s]", u);
        CHECK(text_utf8_complete_len("ab\xe2\x82", 4) == 2 && text_utf8_complete_len("ab\xc3\xa9", 4) == 4 &&
              text_utf8_complete_len("abc", 3) == 3 && text_utf8_complete_len("\xf0\x9f\x98", 3) == 0, "utf8 complete len");
        // read_text_file does not cut a character in half
        wfile("sdroot/PMD/utf.txt", "aaa\xc3\xa9zz");
        r = run("read_text_file", "{\"path\":\"/PMD/utf.txt\",\"max_bytes\":4}", &e);
        CHECK(!e && strstr(r, "showing 0-3") && strstr(r, "next offset=3") && !strchr(r, '\xc3'), "utf8 cut: %s", r); free(r);
        // remember: a long fact is cut at a character boundary
        {
            char fact[400] = "{\"fact\":\"";
            size_t fl = strlen(fact);
            memset(fact + fl, 'x', 198); fl += 198;
            strcpy(fact + fl, "\xc3\xa9\xc3\xa9 tail\"}");
            r = run("remember", fact, &e); free(r);
            FILE *mf = fopen("sdroot/_nds/claude/memory.txt", "rb");
            char mb[4096]; size_t ml = mf ? fread(mb, 1, sizeof mb - 1, mf) : 0; if (mf) fclose(mf);
            int valid = 1;
            for (size_t i = 0; i < ml;) { int l = text_utf8_seq((unsigned char *)mb + i, ml - i); if (!l) { valid = 0; break; } i += (size_t)l; }
            CHECK(!e && ml > 0 && valid, "memory file stays valid UTF-8");
            r = run("forget", "{\"text\":\"xxxxxxxx\"}", &e); free(r);
        }
        // an icon record is only matched at the start of the line
        {
            FILE *lf = fopen("sdroot/_nds/claude/installed.txt", "a");
            fputs("2026-01-01 10:00  added title/00030004/41414141 (AAAA)  ->  /roms/nds/x.nds  [added title/00030004/4b434c45]\n", lf);
            fclose(lf);
            g_confirm_calls = 0;
            r = run("remove_dsi_menu_icon", "{\"title_id\":\"4b434c45\"}", &e);
            CHECK(e && g_confirm_calls == 0 && strstr(r, "not added by Claude DS"), "record text inside a title does not count: %s", r); free(r);
        }
        // zip entry whose compressed size would wrap a 32-bit bounds check
        {
            unsigned char z[200]; memset(z, 0, sizeof z); unsigned o = 0;
            #define W16(p, v) ((p)[0] = (unsigned char)(v), (p)[1] = (unsigned char)((v) >> 8))
            #define W32(p, v) (W16(p, v), (p)[2] = (unsigned char)((v) >> 16), (p)[3] = (unsigned char)((v) >> 24))
            W32(z + o, 0x04034b50u); W16(z + o + 8, 8); W16(z + o + 26, 5); memcpy(z + o + 30, "a.nds", 5); o += 35;
            z[o++] = 0x00; z[o++] = 0x00; z[o++] = 0x10; z[o++] = 0xff; z[o++] = 0xef;      // stored block claiming 4096 bytes
            unsigned cd = o;
            W32(z + o, 0x02014b50u); W16(z + o + 10, 8); W32(z + o + 20, 0xFFFFFFF0u); W32(z + o + 24, 4096); W16(z + o + 28, 5);
            memcpy(z + o + 46, "a.nds", 5); o += 51;
            unsigned eo = o;
            W32(z + o, 0x06054b50u); W16(z + o + 8, 1); W16(z + o + 10, 1); W32(z + o + 12, eo - cd); W32(z + o + 16, cd); o += 22;
            FILE *zf = fopen("sdroot/wrap.zip", "wb"); fwrite(z, 1, o, zf); fclose(zf);
            unzip_archive za; char ze[200] = "";
            int zo = unzip_open("sdroot/wrap.zip", 1 << 20, &za, ze, sizeof ze);
            int zx = zo == 0 && za.count == 1 ? unzip_extract(&za, &za.entries[0], "sdroot/wrap.out", 8 << 20, ze, sizeof ze) : 0;
            CHECK(zo == 0 && zx != 0 && strstr(ze, "Damaged"), "oversized zip entry rejected: %s", ze);
            if (zo == 0) unzip_close(&za);
        }
        // ---- agent loop
        for (int i = 0; i < 32; i++) { free(g_mock_requests[i]); g_mock_requests[i] = NULL; g_mock_responses[i] = NULL; g_mock_status[i] = 0; }
        g_mock_calls = 0;
        g_cfg.web_search = true;
        claude_reconfigure();
        claude_reset();
        // tools ran, then the network failed: the tool calls stay in the history
        g_mock_responses[0] = "{\"stop_reason\":\"tool_use\",\"content\":[{\"type\":\"tool_use\",\"id\":\"toolu_k1\",\"name\":\"get_system_status\",\"input\":{}}]}";
        g_mock_responses[2] = "{\"stop_reason\":\"end_turn\",\"content\":[{\"type\":\"text\",\"text\":\"done\"}]}";
        bool ok1 = claude_send("check the battery", NULL, 0);
        CHECK(!ok1 && g_claude_net_failure, "second request failed");
        CHECK(strstr(g_mock_requests[0], "\"allowed_callers\":[\"direct\"]") != NULL, "web search is called directly");
        bool ok2 = claude_send("check the battery", NULL, 0);
        cJSON *rq = cJSON_Parse(g_mock_requests[2]);
        cJSON *ms = cJSON_GetObjectItem(rq, "messages");
        CHECK(ok2 && cJSON_GetArraySize(ms) == 4 && strstr(g_mock_requests[2], "toolu_k1") && strstr(g_mock_requests[2], "tool_result"),
              "tool round kept after a failure: %d msgs", cJSON_GetArraySize(ms));
        cJSON_Delete(rq);
        // an empty reply never gets into the history
        g_mock_responses[3] = "{\"stop_reason\":\"end_turn\",\"content\":[{\"type\":\"text\",\"text\":\"\"}]}";
        g_mock_responses[4] = "{\"stop_reason\":\"end_turn\",\"content\":[{\"type\":\"text\",\"text\":\"ok\"}]}";
        bool ok3 = claude_send("say nothing", NULL, 0);
        bool ok4 = claude_send("now say ok", NULL, 0);
        CHECK(!ok3 && ok4 && !strstr(g_mock_requests[4], "\"content\":[]") && !strstr(g_mock_requests[4], "\"text\":\"\"") &&
              !strstr(g_mock_requests[4], "say nothing"), "empty reply not stored");
        // quick replies at the end of a long reply
        {
            static char longr[4200];
            int n = snprintf(longr, sizeof longr, "{\"stop_reason\":\"end_turn\",\"content\":[{\"type\":\"text\",\"text\":\"");
            memset(longr + n, 'w', 3000); n += 3000;
            snprintf(longr + n, sizeof longr - (size_t)n, "\\nShall I?\\nOptions: Yes | No\"}]}");
            g_mock_responses[5] = longr;
            g_quick_n = 0;
            bool ok5 = claude_send("long one", NULL, 0);
            CHECK(ok5 && g_quick_n == 2 && !strcmp(g_quick[0], "Yes") && !strcmp(g_quick[1], "No"), "options after a long reply (%d)", g_quick_n);
        }
        // Thinking blocks are only valid behind the prompt and tools they were made with
        {
            g_mock_responses[6] = "{\"stop_reason\":\"end_turn\",\"content\":[{\"type\":\"thinking\",\"thinking\":\"\",\"signature\":\"OLD1\"},{\"type\":\"text\",\"text\":\"six\"}]}";
            g_mock_responses[7] = "{\"stop_reason\":\"end_turn\",\"content\":[{\"type\":\"redacted_thinking\",\"data\":\"OLD2\"},{\"type\":\"text\",\"text\":\"seven\"}]}";
            for (int i = 8; i < 11; i++) g_mock_responses[i] = "{\"stop_reason\":\"end_turn\",\"content\":[{\"type\":\"text\",\"text\":\"fine\"}]}";
            claude_reset();
            claude_send("one", NULL, 0);
            claude_reconfigure();                   // nothing changed: the blocks stay (and the cache stays valid)
            claude_send("two", NULL, 0);
            CHECK(strstr(g_mock_requests[7], "OLD1") != NULL, "thinking kept while nothing changed");
            CHECK(claude_save_chat(), "session with thinking saved");
            claude_chat_info ci[10];
            int nc = claude_list_chats(ci, 10);
            CHECK(nc == 1 && claude_load_chat(ci[0].file), "session with thinking loaded (%d)", nc);
            claude_send("three", NULL, 0);
            CHECK(!strstr(g_mock_requests[8], "thinking\"") && strstr(g_mock_requests[8], "\"six\"") && strstr(g_mock_requests[8], "\"seven\""),
                  "a loaded session is sent without thinking");
            claude_delete_chat(ci[0].file);
            g_mock_responses[9] = g_mock_responses[6];
            claude_send("four", NULL, 0);
            g_cfg.web_search = false;
            claude_reconfigure();
            claude_send("five", NULL, 0);
            CHECK(!strstr(g_mock_requests[10], "thinking\"") && strstr(g_mock_requests[10], "four"), "web search switched off: sent without thinking");
            g_cfg.web_search = true;
            claude_reconfigure();
        }
        // A web call without a result: kept while the turn goes on, removed when a new message ends it
        {
            const char *both = "{\"stop_reason\":\"tool_use\",\"content\":[{\"type\":\"thinking\",\"thinking\":\"\",\"signature\":\"TH\"},"
                "{\"type\":\"server_tool_use\",\"id\":\"srvtoolu_x\",\"name\":\"web_fetch\",\"input\":{\"url\":\"https://example.org/\"}},"
                "{\"type\":\"tool_use\",\"id\":\"toolu_x\",\"name\":\"get_system_status\",\"input\":{}}]}";
            g_mock_responses[11] = g_mock_responses[14] = both;
            g_mock_responses[12] = "{\"stop_reason\":\"end_turn\",\"content\":[{\"type\":\"web_fetch_tool_result\",\"tool_use_id\":\"srvtoolu_x\",\"content\":{\"type\":\"web_fetch_tool_result_error\",\"error_code\":\"unavailable\"}},{\"type\":\"text\",\"text\":\"no page\"}]}";
            g_mock_responses[13] = g_mock_responses[15] = "{\"stop_reason\":\"end_turn\",\"content\":[{\"type\":\"text\",\"text\":\"fine\"}]}";
            claude_reset();
            claude_send("read example.org", NULL, 0);
            CHECK(strstr(g_mock_requests[12], "srvtoolu_x") && strstr(g_mock_requests[12], "\"TH\""), "the open web call goes back with our results");
            claude_send("thanks", NULL, 0);
            CHECK(strstr(g_mock_requests[13], "\"server_tool_use\"") && strstr(g_mock_requests[13], "\"TH\""), "a web call with its result stays");
            claude_reset();
            g_cancel_after = 1;                     // Stop while our own tool runs
            bool ok6 = claude_send("read example.org", NULL, 0);
            g_cancel_after = -1;
            CHECK(!ok6 && g_mock_calls == 15, "stopped after the tool (%d calls)", g_mock_calls);
            claude_send("something else", NULL, 0);
            CHECK(!strstr(g_mock_requests[15], "srvtoolu_x") && !strstr(g_mock_requests[15], "\"TH\"") && strstr(g_mock_requests[15], "\"tool_use_id\":\"toolu_x\"") &&
                  strstr(g_mock_requests[15], "something else"), "the web call without a result is gone, our tool stays");
        }
    }

    printf("%d passed, %d failed\n", passes, fails);
    return fails != 0;
}
