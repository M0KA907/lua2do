#ifndef LUA2DO_RUNTIME_H
#define LUA2DO_RUNTIME_H

#include <limits.h>
#if UINT_MAX != 4294967295UL
#error Lua2DO requires exactly 32-bit unsigned int
#endif

/* Logical binary64 words, independent of byte order. No runtime arithmetic
 * implementation is supplied by this header. Owner-approved L2DO-8 binding. */
typedef struct { unsigned int hi, lo; } lua2do_num;
enum {
    LUA2DO_OK = 0,
    LUA2DO_INVALID_POINTER = 1,
    LUA2DO_NONFINITE_INPUT = 2
};
/* Distinct caller-owned objects. M1a ignores input (which may be null).
 * M1b requires finite input; output is unchanged on every failure.
 * Other nonzero private helper statuses pass through unchanged.
 * Caller invalidates its current-result flag before attempting invocation. */
int lua2do_chunk(const lua2do_num *input, lua2do_num *output);

#endif
