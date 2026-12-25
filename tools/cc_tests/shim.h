// Lets GCC build the test programs, to compare with the on-device compiler.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
typedef uint8_t u8; typedef int8_t s8; typedef uint16_t u16; typedef int16_t s16; typedef uint32_t u32; typedef int32_t s32;
static inline uint32_t umulh(uint32_t a, uint32_t b) { return (uint32_t)((uint64_t)a * b >> 32); }
int user_main();
