// asm_check dis <bin> <addr> <arm|thumb>   -> one line of assembly per instruction
// asm_check as  <txt> <addr> <arm|thumb> <out.bin>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../source/armasm.h"
int main(int c, char **v)
{
    static uint8_t b[1 << 22]; static char src[1 << 23];
    uint32_t addr = (uint32_t)strtoul(v[3], 0, 0); int th = v[4][0] == 't';
    FILE *f = fopen(v[2], "rb");
    if (v[1][0] == 'd') {
        size_t n = fread(b, 1, sizeof b, f), o = 0; char t[128]; int k;
        while ((k = asm_disasm(b + o, n - o, addr + (uint32_t)o, th, t, sizeof t)) > 0) { puts(t); o += (size_t)k; }
        return 0;
    }
    src[fread(src, 1, sizeof src - 1, f)] = 0;
    size_t len; char err[200];
    if (asm_assemble(src, addr, th, b, sizeof b, &len, err, sizeof err)) { puts(err); return 1; }
    f = fopen(v[c - 1], "wb"); fwrite(b, 1, len, f); fclose(f);
    return 0;
}
