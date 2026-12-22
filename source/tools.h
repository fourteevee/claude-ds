#ifndef TOOLS_H
#define TOOLS_H

#include "cJSON.h"

// Returns a new cJSON array with the tool definitions for the Messages API.
cJSON *tools_definitions(void);

// Runs a tool. Returns a malloc'd result string; *is_error set on failure.
char *tools_run(const char *name, const cJSON *input, int *is_error);

// Normalises a user/model supplied path to "relative/to/sd/root" (no leading
// slash). Returns 0 on success, -1 if the path is invalid (e.g. contains "..").
// Exposed for tests.
int tools_normalize_path(const char *in, char *out, size_t outn);

// 1 if a path (normalised) may be modified by move/copy/mkdir. Exposed for tests.
int tools_path_writable(const char *rel);

#endif
