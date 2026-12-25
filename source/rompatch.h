// ROM hacking tools: look at the code of a DS game, search it, and make a patched
// copy (assembly or raw bytes). The original file is never changed.
#ifndef ROMPATCH_H
#define ROMPATCH_H

#include "cJSON.h"

int  rom_handles(const char *name);
char *rom_run_tool(const char *name, const cJSON *in, int *is_error,
                   int (*normalize)(const char *, char *, size_t), int (*writable)(const char *));

#endif
