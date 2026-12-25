#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "config.h"
#include "platform.h"

app_config g_cfg;

static void trim(char *s)
{
    char *p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1])) s[--n] = '\0';
}

static void copy_val(char *dst, size_t dn, const char *v)
{
    snprintf(dst, dn, "%s", v);
}

bool config_load(char *err, int errn)
{
    memset(&g_cfg, 0, sizeof(g_cfg));
    copy_val(g_cfg.model, sizeof(g_cfg.model), "claude-haiku-5-5");
    g_cfg.max_tokens = 8192;      // a cap, not a target: thinking counts toward it too
    g_cfg.allow_file_changes = true;
    g_cfg.save_logs = true;
    g_cfg.web_search = true;
    copy_val(g_cfg.music, sizeof(g_cfg.music), "Lobby");
    g_cfg.music_volume = 1;
    copy_val(g_cfg.stt_model, sizeof(g_cfg.stt_model), "whisper-large-v3-turbo");

    char path[256];
    snprintf(path, sizeof(path), "%s%s", plat_sd_root(), CONFIG_REL_PATH);
    FILE *f = fopen(path, "r");
    if (!f) {
        snprintf(err, errn, "Config not found:\n%s\nCreate it on your PC (see README).", path);
        return false;
    }

    char line[700];
    bool first = true;
    while (fgets(line, sizeof(line), f)) {
        // Some PC editors put a UTF-8 byte order mark at the start of the file.
        if (first && !strncmp(line, "\xEF\xBB\xBF", 3)) memmove(line, line + 3, strlen(line + 3) + 1);
        first = false;
        trim(line);
        if (line[0] == '#' || line[0] == ';' || line[0] == '[' || line[0] == '\0') continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = line, *v = eq + 1;
        trim(k); trim(v);
        // strip optional quotes
        size_t vl = strlen(v);
        if (vl >= 2 && v[0] == '"' && v[vl - 1] == '"') { v[vl - 1] = '\0'; v++; }

        if (!strcmp(k, "api_key")) copy_val(g_cfg.api_key, sizeof(g_cfg.api_key), v);
        else if (!strcmp(k, "model")) copy_val(g_cfg.model, sizeof(g_cfg.model), v);
        else if (!strcmp(k, "max_tokens")) { int m = atoi(v); if (m >= 64 && m <= 32768) g_cfg.max_tokens = m; }
        else if (!strcmp(k, "extra_prompt")) copy_val(g_cfg.extra_prompt, sizeof(g_cfg.extra_prompt), v);
        else if (!strcmp(k, "allow_file_changes")) g_cfg.allow_file_changes = atoi(v) != 0;
        else if (!strcmp(k, "save_logs")) g_cfg.save_logs = atoi(v) != 0;
        else if (!strcmp(k, "effort")) {
            if (!strcmp(v, "low") || !strcmp(v, "medium") || !strcmp(v, "high")) copy_val(g_cfg.effort, sizeof(g_cfg.effort), v);
            else g_cfg.effort[0] = '\0';
        }
        else if (!strcmp(k, "web_search")) g_cfg.web_search = atoi(v) != 0;
        else if (!strcmp(k, "theme")) g_cfg.dark_theme = !strcmp(v, "dark");
        else if (!strcmp(k, "music")) {
            bool ok = true;                 // it becomes a file name
            for (const char *p = v; *p; p++) if (!isalnum((unsigned char)*p) && *p != '-' && *p != '_') ok = false;
            copy_val(g_cfg.music, sizeof(g_cfg.music), ok && v[0] ? v : "off");
        }
        else if (!strcmp(k, "music_volume")) g_cfg.music_volume = !strcmp(v, "high") ? 3 : !strcmp(v, "medium") ? 2 : 1;
        else if (!strcmp(k, "stt_url")) copy_val(g_cfg.stt_url, sizeof(g_cfg.stt_url), v);
        else if (!strcmp(k, "stt_key")) copy_val(g_cfg.stt_key, sizeof(g_cfg.stt_key), v);
        else if (!strcmp(k, "stt_model")) copy_val(g_cfg.stt_model, sizeof(g_cfg.stt_model), v);
        else if (!strcmp(k, "stt_language")) copy_val(g_cfg.stt_language, sizeof(g_cfg.stt_language), v);
    }
    fclose(f);

    if (strncmp(g_cfg.api_key, "sk-ant-", 7) != 0) {
        snprintf(err, errn, "No API key in\n%s\n(api_key=sk-ant-...)", path);
        return false;
    }
    return true;
}

bool config_is_secret_path(const char *rel)
{
    // config.ini, config.ini.tmp, config.ini.bak ... (case-insensitive)
    return strncasecmp(rel, CONFIG_REL_PATH, strlen(CONFIG_REL_PATH)) == 0;
}

static const char *SETTING_KEYS[] = { "model", "max_tokens", "effort", "web_search", "theme", "save_logs", "music", "music_volume" };
#define N_SETTING_KEYS (sizeof(SETTING_KEYS) / sizeof(SETTING_KEYS[0]))

static void setting_line(size_t i, char *out, size_t n)
{
    switch (i) {
        case 0: snprintf(out, n, "model = %s\n", g_cfg.model); break;
        case 1: snprintf(out, n, "max_tokens = %d\n", g_cfg.max_tokens); break;
        case 2: snprintf(out, n, "effort = %s\n", g_cfg.effort[0] ? g_cfg.effort : "default"); break;
        case 3: snprintf(out, n, "web_search = %d\n", g_cfg.web_search ? 1 : 0); break;
        case 4: snprintf(out, n, "theme = %s\n", g_cfg.dark_theme ? "dark" : "light"); break;
        case 5: snprintf(out, n, "save_logs = %d\n", g_cfg.save_logs ? 1 : 0); break;
        case 6: snprintf(out, n, "music = %s\n", g_cfg.music); break;
        default: snprintf(out, n, "music_volume = %s\n", g_cfg.music_volume == 3 ? "high" : g_cfg.music_volume == 2 ? "medium" : "low"); break;
    }
}

bool config_save_settings(char *err, int errn)
{
    char path[256], tmp[270], bak[270];
    snprintf(path, sizeof(path), "%s%s", plat_sd_root(), CONFIG_REL_PATH);
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    snprintf(bak, sizeof(bak), "%s.bak", path);
    FILE *in = fopen(path, "r");
    if (!in) { snprintf(err, errn, "config.ini not found"); return false; }
    FILE *out = fopen(tmp, "w");
    if (!out) { fclose(in); snprintf(err, errn, "Cannot write config.ini.tmp"); return false; }
    bool done[N_SETTING_KEYS] = {0};
    char line[700], key[64], nl[200];
    bool ok = true, saw_key = false;
    while (fgets(line, sizeof(line), in)) {
        // key of this line, if it is "key = value"
        const char *p = line;
        if (!strncmp(p, "\xEF\xBB\xBF", 3)) p += 3;      // byte order mark from a PC editor
        while (*p == ' ' || *p == '\t') p++;
        size_t kl = 0;
        while (p[kl] && (isalnum((unsigned char)p[kl]) || p[kl] == '_') && kl + 1 < sizeof(key)) { key[kl] = p[kl]; kl++; }
        key[kl] = '\0';
        const char *q = p + kl;
        while (*q == ' ' || *q == '\t') q++;
        bool is_kv = kl > 0 && *q == '=' && *p != '#' && *p != ';';
        if (is_kv && !strcmp(key, "api_key")) saw_key = true;
        size_t hit = N_SETTING_KEYS;
        if (is_kv) for (size_t i = 0; i < N_SETTING_KEYS; i++) if (!strcmp(key, SETTING_KEYS[i])) hit = i;
        if (hit < N_SETTING_KEYS) {
            if (!done[hit]) { setting_line(hit, nl, sizeof(nl)); if (fputs(nl, out) < 0) ok = false; done[hit] = true; }
            continue;   // drop duplicates of the same key
        }
        size_t ll = strlen(line);
        if (fputs(line, out) < 0) ok = false;
        if (ll && line[ll - 1] != '\n' && fputs("\n", out) < 0) ok = false;
    }
    fclose(in);
    for (size_t i = 0; i < N_SETTING_KEYS; i++)
        if (!done[i]) { setting_line(i, nl, sizeof(nl)); if (fputs(nl, out) < 0) ok = false; }
    if (fclose(out) != 0) ok = false;
    if (!ok || !saw_key) {
        remove(tmp);
        snprintf(err, errn, ok ? "config.ini has no api_key line; not changed" : "Write error; config.ini not changed");
        return false;
    }
    // Swap in the new file, keeping the old one as .bak until the rename worked.
    remove(bak);
    if (rename(path, bak) != 0) { remove(tmp); snprintf(err, errn, "Could not replace config.ini"); return false; }
    if (rename(tmp, path) != 0) { rename(bak, path); snprintf(err, errn, "Could not replace config.ini"); return false; }
    remove(bak);
    return true;
}
