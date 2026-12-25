#ifndef CONFIG_H
#define CONFIG_H

#include <stdbool.h>

typedef struct {
    char api_key[256];
    char model[64];
    int  max_tokens;
    char extra_prompt[512];   // appended to the built-in system prompt
    bool allow_file_changes;  // move/copy/mkdir tools (always need on-screen approval)
    bool save_logs;
    char effort[12];          // "" = model default, or low / medium / high
    bool web_search;          // Anthropic web search server tool
    bool dark_theme;
    char music[32];           // track name, or off
    int  music_volume;        // 1 low, 2 medium, 3 high
    char stt_url[256];        // speech to text service (see voice.h), empty = none
    char stt_key[256];
    char stt_model[64];
    char stt_language[12];    // "" = detected by the service
} app_config;

extern app_config g_cfg;

// Path of the config file relative to the SD root.
#define CONFIG_REL_PATH "_nds/claude/config.ini"
#define CLAUDE_DIR_REL  "_nds/claude/"

// Loads the config. Returns false (and fills err) if the file is missing or has no key.
bool config_load(char *err, int errn);

// Rewrites the settings keys (model, max_tokens, effort, web_search, theme,
// save_logs, music, music_volume) in config.ini, keeping every other line (the API key, comments,
// extra_prompt) as it is. Writes a temp file first. Returns true on success.
bool config_save_settings(char *err, int errn);

// True for config.ini and its temp/backup copies (never readable by tools).
bool config_is_secret_path(const char *rel);

#endif
