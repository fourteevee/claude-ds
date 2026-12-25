// Tools for files from anywhere on the web: download_file (any HTTPS address,
// behind the red warning dialog) and extract_zip. See download.c for the rules.
#ifndef DOWNLOAD_H
#define DOWNLOAD_H

#include <stddef.h>

#include "cJSON.h"

int dl_handles(const char *name);
char *dl_run_tool(const char *name, const cJSON *in, int *is_error,
                  int (*normalize)(const char *, char *, size_t), int (*writable)(const char *));

// Exposed for tests: picks a file name from a URL path ("" if there is none).
void dl_name_from_path(const char *url_path, char *out, size_t n);

#endif
