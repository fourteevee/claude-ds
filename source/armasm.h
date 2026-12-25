// ARM and Thumb assembler / disassembler for ARMv5TE (the DS's ARM9; ARM7 code is
// a subset). Used by the ROM patch tools. Both old and unified syntax are accepted.
#ifndef ARMASM_H
#define ARMASM_H

#include <stddef.h>
#include <stdint.h>

// Assembles src (one instruction, label or directive per line; comments start with
// @, // or ;) as if placed at addr. Returns 0 on success, else err says why.
int asm_assemble(const char *src, uint32_t addr, int thumb, uint8_t *out, size_t cap, size_t *len, char *err, size_t errn);

// Writes one instruction as text. Returns its size in bytes (2 or 4), 0 if fewer
// bytes are available. Unknown instructions come out as .word / .hword.
int asm_disasm(const uint8_t *p, size_t avail, uint32_t addr, int thumb, char *out, size_t n);

#endif
