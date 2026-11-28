#ifndef LUA2DO_CODEGEN_H
#define LUA2DO_CODEGEN_H

#include "numeric.h"

#define L2_IR_MAX (L2_LOCAL_MAX + 3)
typedef enum { L2_IR_CONSTANT, L2_IR_INPUT, L2_IR_MULTIPLY } L2IRKind;
typedef struct {
    L2IRKind kind;
    L2Span span;
    L2Bits bits;
    int left, right;
} L2Instruction;
typedef struct {
    L2Instruction instructions[L2_IR_MAX];
    size_t count;
    int result, has_input, usable;
    size_t diagnostic_count;
    L2Diagnostic diagnostic;
} L2IR;
/* Internal host interfaces. Requires matching, unmodified usable frontend and
 * normalization results. Owns all lowered data, including source spans; no
 * borrowed source survives lowering. Unused initializers retain their order.
 * Failed IR is inspection-only with result=-1 and usable=0. */
void l2_lower(L2IR *out, const L2Frontend *frontend,
              const L2Normalized *normalized);

/* Deterministic ASCII C89/C90, numeric source-map comments, LF endings.
 * The caller supplies a distinct output buffer; no allocation or file I/O.
 * A null buffer measures required bytes INCLUDING the terminating NUL.
 * Invalid IR or insufficient capacity leaves buffer unchanged. *required is
 * zero on invalid IR; on capacity failure it holds the full required size.
 * A symbolic product emits the authored integer-only binary64 multiply helper
 * as a private static function in the SAME translation unit. No native
 * integration or target compiler/execution proof is implied. */
int l2_emit_c(const L2IR *ir, char *buffer, size_t capacity, size_t *required);

#endif
