#ifndef CLAUDE_H
#define CLAUDE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define API_HOST "api.anthropic.com"
#define API_PATH "/v1/messages"
#define API_VERSION "2023-06-01"

typedef struct {
    const uint8_t *data;
    size_t len;
    const char *media_type;     // "image/png" or "image/jpeg"
} claude_image;

typedef struct {
    unsigned long in, out, cache_read, cache_write, searches;
    double cost;                // estimated US dollars (list prices)
} claude_usage;

void claude_init(void);                  // after config_load()
void claude_reconfigure(void);           // settings changed (model, web search...)
void claude_reset(void);                 // start a new conversation

// Sends one user message (text and/or images) and runs the tool loop until
// Claude is done. Output goes to the platform layer. Returns true on success.
bool claude_send(const char *user_text, const claude_image *images, int n_images);

// True if the last failed claude_send() failed on the network (worth retrying).
extern bool g_claude_net_failure;

// Saved sessions in /_nds/claude/chats/. A session is only written after the user
// saved it (claude_save_chat) or loaded it from there; then after every reply.
bool claude_save_chat(void);               // false: the file could not be written
bool claude_chat_saved(void);
bool claude_has_messages(void);
bool claude_delete_chat(const char *file);
// Fills up to max entries, newest first.
typedef struct { char file[64]; char title[48]; char when[20]; } claude_chat_info;
int  claude_list_chats(claude_chat_info *out, int max);
bool claude_load_chat(const char *file);   // replaces the current conversation

// Usage text for the Usage screen.
void claude_usage_text(char *buf, size_t n);
extern claude_usage g_usage_session, g_usage_today;

// Quick-reply parsing: if the text's last line is "Options: a | b | c", returns
// the length of the text before that line and fills opts (up to 3). Otherwise
// returns strlen(text) and *n = 0. Exposed for the UI and tests.
size_t claude_split_options(const char *text, char opts[3][24], int *n);

// Kept for older callers/tests: running totals for this session.
extern unsigned long g_tokens_in, g_tokens_out, g_tokens_cached;

// Test hooks: override host - NULL = default.
extern const char *g_api_host_override;

// Exposed for tests: feeds raw server-sent-event bytes through the parser used
// for streaming replies and returns the assembled message (content, stop_reason,
// usage) as JSON, or NULL. *err gets an error message for "error" events.
char *claude_test_parse_sse(const char *raw, char *err, size_t errn);

#endif
