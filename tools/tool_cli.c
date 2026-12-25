// Runs one tool the way Claude would: tool_cli <sdroot/> <tool> '<json input>'
#include <stdio.h>
#include <stdlib.h>
#include "../source/cJSON.h"
#include "../source/config.h"
#include "../source/tools.h"
extern const char *g_host_sd_root; extern char g_last_confirm[];
int main(int c, char **v)
{
    if (c < 4) return 2;
    g_host_sd_root = v[1]; g_cfg.allow_file_changes = true;
    cJSON *in = cJSON_Parse(v[3]);
    if (!in) { puts("bad json"); return 2; }
    int e = 0; char *r = tools_run(v[2], in, &e);
    if (g_last_confirm[0]) printf("[confirm] %s\n", g_last_confirm);
    printf("%s%s\n", e ? "ERROR " : "", r ? r : "(null)");
    free(r); cJSON_Delete(in);
    return e;
}
