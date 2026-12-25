// run_program: compiles a small C program on the DSi (cc.c) and runs it in a
// memory sandbox. The program only sees the files named in the tool call.
#ifndef PROGRAM_H
#define PROGRAM_H

#include <stdint.h>
#include <stdio.h>

#include "cJSON.h"

#define PROG_MAX_FILES 8

typedef struct {
    FILE *in[PROG_MAX_FILES];  uint32_t in_size[PROG_MAX_FILES]; int nin;
    FILE *out[PROG_MAX_FILES]; uint32_t out_len[PROG_MAX_FILES]; int nout;
    const char *argv[PROG_MAX_FILES + 1]; int argc;      // argv[0] is added by prog_exec
    uint32_t mem_size;          // power of two, 256 KB - 8 MB; 0 = 1 MB
    unsigned max_seconds;       // 0 = 120
    // results
    int32_t exit_code;
    char *text;                 // what the program printed (malloc'd, never NULL on success)
    unsigned ms;
    int code_words;
} prog_io;

// Compiles and runs src. Returns 0 when the program ran to its end (exit_code is
// set), -1 on a compile error or crash (err filled, text may hold partial output).
int prog_exec(const char *src, prog_io *io, char *err, size_t errn);

int  prog_handles(const char *name);
char *prog_run_tool(const char *name, const cJSON *in, int *is_error,
                    int (*normalize)(const char *, char *, size_t), int (*writable)(const char *));

// Called by the generated code (and by the ARM emulator in the PC tests).
uint32_t prog_helper(uint32_t id, uint32_t a, uint32_t b);

#endif
