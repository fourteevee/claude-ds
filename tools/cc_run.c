// Runs one C file through the on-device compiler and the ARM emulator:
//   cc_run file.c [-i input]... [-o output]... [args]
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../source/program.h"
extern unsigned long long g_emu_steps; extern unsigned g_emu_max_stack;
int main(int argc, char **argv)
{
    FILE *f = fopen(argv[1], "rb");
    static char src[200000];
    src[fread(src, 1, sizeof src - 1, f)] = 0;
    fclose(f);
    prog_io io = {0};
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "-i")) { FILE *g = io.in[io.nin] = fopen(argv[++i], "rb"); fseek(g, 0, SEEK_END); io.in_size[io.nin++] = (uint32_t)ftell(g); rewind(g); }
        else if (!strcmp(argv[i], "-o")) io.out[io.nout++] = fopen(argv[++i], "wb");
        else io.argv[++io.argc] = argv[i];
    }
    io.argc++;
    if (getenv("MEMMB")) io.mem_size = (uint32_t)atoi(getenv("MEMMB")) << 20;
    if (getenv("MAXSEC")) io.max_seconds = (unsigned)atoi(getenv("MAXSEC"));
    char err[300];
    int r = prog_exec(src, &io, err, sizeof err);
    if (io.text) fputs(io.text, stdout);
    for (int i = 0; i < io.nin; i++) fclose(io.in[i]);
    for (int i = 0; i < io.nout; i++) fclose(io.out[i]);
    free(io.text);
    if (r) { printf("ERROR %s\n", err); return 99; }
    printf("exit %d\n", io.exit_code);
    if (getenv("STATS")) fprintf(stderr, "%d words, %llu steps, native stack %u\n", io.code_words, g_emu_steps, g_emu_max_stack);
    return 0;
}
