// Friend rescues in Pokemon Mystery Dungeon: Explorers of Time, Darkness and Sky:
// finds saves whose team waits for a rescue and answers the SOS mail in the save.
#ifndef RESCUE_H
#define RESCUE_H

#include "cJSON.h"

int  rescue_handles(const char *name);
char *rescue_run_tool(const char *name, const cJSON *in, int *is_error,
                      int (*normalize)(const char *, char *, size_t), int (*writable)(const char *));

#endif
