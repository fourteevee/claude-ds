// A small C compiler that runs on the DSi and produces native ARMv5 code for the
// ARM9. The code is confined to one block of memory (the "sandbox"): the compiler
// puts a bounds and alignment check in front of every computed memory access, all
// loops and calls spend "fuel" so a program can be stopped, and the only way out
// is a single helper function. There is no inline assembly and there are no
// function pointers, so a program cannot reach anything the helper does not offer.
//
// Register use in generated code:
//   r4-r8  expression slots 0-4 (deeper slots are spilled to the native stack)
//   r9     fuel        r10 sandbox base (native pointer)
//   r11    top of the current sandbox stack frame (native pointer)
//   r0-r3, r12 scratch
// The word at r10-4 holds the address of the helper function.
#ifndef CC_H
#define CC_H

#include <stddef.h>
#include <stdint.h>

#define CC_STACK_SIZE   0x10000u    // sandbox stack, at the top of the sandbox
#define CC_STACK_GUARD  0x100u      // room for outgoing arguments below the limit
#define CC_DATA_START   0x100u      // addresses below this are never handed out (NULL)
#define CC_FUEL         0x40000

// Helper ids. Built-in functions follow from CC_H_BUILTIN (see cc_builtins[]).
enum { CC_H_FUEL = 0, CC_H_TRAP_MEM, CC_H_TRAP_STACK, CC_H_UDIV, CC_H_UMOD, CC_H_SDIV, CC_H_SMOD, CC_H_FILL, CC_H_BUILTIN };

// ret: 'v' void, 'i' int, 'u' unsigned, 'p' void pointer. nargs: exact count, or
// -(minimum) - 1 for functions that take more (the count is passed along).
typedef struct { const char *name; char ret; int nargs; } cc_builtin;
extern const cc_builtin cc_builtins[];
enum {
    CC_B_PRINTF, CC_B_PUTS, CC_B_PUTCHAR, CC_B_MALLOC, CC_B_FREE, CC_B_MEMCPY, CC_B_MEMMOVE, CC_B_MEMSET, CC_B_MEMCMP,
    CC_B_STRLEN, CC_B_STRCMP, CC_B_STRCPY, CC_B_UMULH, CC_B_IN_SIZE, CC_B_IN_READ, CC_B_OUT_WRITE, CC_B_EXIT, CC_B_MILLIS,
    CC_B_RANDOM, CC_B_CRC32, CC_B_SHA256, CC_B_SHA1, CC_B_MD5, CC_B_AES_CBC, CC_B_DEFLATE, CC_B_INFLATE, CC_B_PROGRESS,
    CC_B_COUNT
};

typedef struct {
    uint32_t *code; int ncode;      // position independent; entry points are word indexes
    uint16_t *lines;                // source line of each word
    int main_at;                    // main()
    int main_args;                  // number of parameters main() takes (0 or 2)
    uint8_t *data; uint32_t data_len;   // initial contents from CC_DATA_START on
} cc_prog;

// mem_size: sandbox size, a power of two from 256 KB to 8 MB.
// Returns 0 on success; otherwise err holds "line N: ...".
int  cc_compile(const char *src, uint32_t mem_size, cc_prog *out, char *err, size_t errn);
void cc_free(cc_prog *p);

#endif
