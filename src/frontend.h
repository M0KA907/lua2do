#ifndef LUA2DO_FRONTEND_H
#define LUA2DO_FRONTEND_H

#include <stddef.h>

/* Internal inspection prototype, not the deferred public compiler API.
 * Offsets are half-open byte ranges; lines/columns are one-based.
 * Source is borrowed and must outlive inspection. Numbers remain raw text.
 * On failure usable is false and result is -1; partial nodes are evidence only.
 * Structural success does not certify the numeric domain or produce code. */
#define L2_SOURCE_MAX 8192
#define L2_NUMERAL_MAX 128
#define L2_LOCAL_MAX 64
#define L2_PAREN_MAX 16
#define L2_NODE_MAX (L2_SOURCE_MAX + 1)

typedef struct { size_t begin, end, line, column; } L2Span;
typedef enum {
    L2_NUMBER, L2_NAME, L2_VARARG, L2_MINUS, L2_GROUP,
    L2_MULTIPLY, L2_EXCLUDED
} L2Kind;
typedef struct {
    L2Kind kind;
    L2Span span, token;
    int left, right, binding, depends_on_input;
} L2Node;
typedef struct { L2Span name; int initializer; } L2Local;
typedef enum {
    L2_LEXICAL, L2_SYNTAX, L2_UNSUPPORTED, L2_RESOURCE_LIMIT,
    L2_UNBOUND_LOCAL, L2_INTERNAL, L2_NUMERIC_OVERFLOW
} L2Error;
typedef struct { L2Error family; L2Span span; const char *message; } L2Diagnostic;
typedef struct {
    const char *source;
    size_t length;
    L2Node nodes[L2_NODE_MAX];
    L2Local locals[L2_LOCAL_MAX];
    size_t node_count, local_count;
    int result, usable, has_input;
    /* Fail-fast: one diagnostic is within the accepted cap of 32. */
    size_t diagnostic_count;
    L2Diagnostic diagnostic;
} L2Frontend;

void l2_frontend_inspect(L2Frontend *out, const char *source, size_t length);

#endif
