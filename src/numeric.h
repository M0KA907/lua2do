#ifndef LUA2DO_NUMERIC_H
#define LUA2DO_NUMERIC_H

#include "frontend.h"

/* Internal host prototype only; no public compiler or target ABI selection.
 * Words are logical IEEE754 bits, independent of host byte order. */
typedef struct { unsigned int hi, lo; } L2Bits;
typedef enum {
    L2_DECIMAL_OK, L2_DECIMAL_INVALID, L2_DECIMAL_LIMIT,
    L2_DECIMAL_OVERFLOW, L2_DECIMAL_INTERNAL
} L2DecimalStatus;

/* Unsigned numeral bytes only (minus is an AST operation). Failure leaves
 * *out untouched. No floating point, locale or external converter is used. */
L2DecimalStatus l2_decimal(L2Bits *out, const char *text, size_t length);

typedef enum { L2_VALUE_CONSTANT, L2_VALUE_INPUT, L2_VALUE_PRODUCT } L2ValueKind;
/* raw is valid only with has_raw. Effective bits are valid only for a
 * materialized CONSTANT; INPUT/PRODUCT remain symbolic. Materialization
 * belongs to the expression root used at that site, not all its children. */
typedef struct {
    L2ValueKind kind;
    int has_raw, literal, materialized;
    L2Bits raw, bits;
} L2SourceValue;
typedef struct {
    L2SourceValue values[L2_NODE_MAX];
    /* Numeric pool in materialization order, including unused initializers.
     * Runtime inputs and nonliteral products never enter this pool. */
    L2Bits constants[L2_LOCAL_MAX + 3];
    size_t constant_count;
    int usable, result;
    size_t diagnostic_count;
    L2Diagnostic diagnostic;
} L2Normalized;

/* Requires an unmodified usable l2_frontend_inspect result. The borrowed AST
 * and raw lexemes are preserved. Failed output has usable=0, result=-1;
 * partial values/pool are inspection-only. No nonliteral multiplication is
 * evaluated. Literal-only folding exists solely for Lua constant identity. */
void l2_normalize(L2Normalized *out, const L2Frontend *frontend);

#endif
