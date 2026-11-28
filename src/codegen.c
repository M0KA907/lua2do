#include "codegen.h"
#include <string.h>

/* Lowering never evaluates a product. Constant identity, including signed
 * zeros and literal-only folding, comes exclusively from normalization. */
typedef struct {
    L2IR *out;
    const L2Frontend *f;
    const L2Normalized *n;
    int locals[L2_LOCAL_MAX];
} Lowerer;

static void lower_error(Lowerer *p, L2Span span, const char *message)
{
    if (p->out->diagnostic_count) return;
    p->out->diagnostic_count = 1;
    p->out->diagnostic.family = L2_INTERNAL;
    p->out->diagnostic.span = span;
    p->out->diagnostic.message = message;
}

static int lower_expression(Lowerer *p, int id)
{
    const L2Node *node = &p->f->nodes[id];
    const L2SourceValue *value = &p->n->values[id];
    L2Instruction op;
    int result;
    memset(&op, 0, sizeof op);
    op.span = node->span; op.left = op.right = -1;
    if (node->kind == L2_NAME) return p->locals[node->binding];
    if (value->kind == L2_VALUE_CONSTANT && value->materialized) {
        op.kind = L2_IR_CONSTANT; op.bits = value->bits;
    } else if (node->kind == L2_GROUP) {
        return lower_expression(p, node->left);
    } else if (node->kind == L2_VARARG) {
        op.kind = L2_IR_INPUT;
    } else if (node->kind == L2_MULTIPLY && value->kind == L2_VALUE_PRODUCT) {
        op.kind = L2_IR_MULTIPLY;
        op.left = lower_expression(p, node->left);
        op.right = lower_expression(p, node->right);
        if (op.left < 0 || op.right < 0) return -1;
    } else {
        lower_error(p, node->span, "expression lacks a usable normalized value");
        return -1;
    }
    if (p->out->count == L2_IR_MAX) {
        lower_error(p, node->span, "lowered instruction capacity exhausted");
        return -1;
    }
    result = (int)p->out->count;
    p->out->instructions[p->out->count++] = op;
    return result;
}

void l2_lower(L2IR *out, const L2Frontend *f, const L2Normalized *n)
{
    Lowerer p;
    L2Span empty;
    size_t i;
    memset(out, 0, sizeof *out); out->result = -1;
    memset(&empty, 0, sizeof empty); empty.line = empty.column = 1;
    p.out = out; p.f = f; p.n = n;
    if (!f || !n || !f->usable || !n->usable || n->result != f->result) {
        if (f && f->diagnostic_count) {
            out->diagnostic_count = f->diagnostic_count;
            out->diagnostic = f->diagnostic;
        } else if (n && n->diagnostic_count) {
            out->diagnostic_count = n->diagnostic_count;
            out->diagnostic = n->diagnostic;
        } else lower_error(&p, empty, "lowering requires matching usable frontend and normalization");
        return;
    }
    for (i = 0; i < f->local_count; ++i) {
        p.locals[i] = lower_expression(&p, f->locals[i].initializer);
        if (out->diagnostic_count) return;
    }
    out->result = lower_expression(&p, f->result);
    if (!out->diagnostic_count && out->result >= 0) {
        out->has_input = f->has_input; out->usable = 1;
    } else out->result = -1;
}

/* Validate all indices before any buffer write, including unused operations.
 * Internal IR is not a public serialization format. */
static int valid_ir(const L2IR *ir)
{
    size_t i;
    int inputs = 0, products = 0;
    if (!ir || !ir->usable || ir->diagnostic_count || !ir->count ||
        ir->count > L2_IR_MAX || ir->result < 0 ||
        (size_t)ir->result >= ir->count ||
        (ir->has_input != 0 && ir->has_input != 1)) return 0;
    for (i = 0; i < ir->count; ++i) {
        const L2Instruction *op = &ir->instructions[i];
        if (op->kind == L2_IR_CONSTANT) {
            /* Folded literal arithmetic may legitimately produce infinity. */
        } else if (op->kind == L2_IR_INPUT) {
            if (++inputs > 1) return 0;
        } else if (op->kind == L2_IR_MULTIPLY) {
            if (++products > 1 || op->left < 0 || op->right < 0 ||
                (size_t)op->left >= i || (size_t)op->right >= i) return 0;
        } else return 0;
    }
    return inputs == ir->has_input;
}

typedef struct { char *buffer; size_t length; } Writer;
static void append(Writer *w, const char *text)
{
    size_t n = strlen(text);
    if (w->buffer) memcpy(w->buffer + w->length, text, n);
    w->length += n;
}
static void decimal(Writer *w, size_t number)
{
    char digits[3 * sizeof(size_t) + 1];
    size_t count = 0;
    do { digits[count++] = (char)('0' + number % 10); number /= 10; } while (number);
    while (count) {
        char c[2]; c[0] = digits[--count]; c[1] = '\0'; append(w, c);
    }
}
static void variable(Writer *w, size_t id)
{
    append(w, "lua2do_v"); decimal(w, id);
}
static void hex_word(Writer *w, unsigned int bits)
{
    static const char hex[] = "0123456789abcdef";
    char text[12];
    int i;
    text[0] = '0'; text[1] = 'x';
    for (i = 0; i < 8; ++i) text[i + 2] = hex[(bits >> (28 - 4 * i)) & 15U];
    text[10] = 'U'; text[11] = '\0'; append(w, text);
}
static void render(Writer *w, const L2IR *ir)
{
    static const char *const multiply[] = {
#include "multiply.inc"
    };
    size_t i;
    int products = 0;
    for (i = 0; i < ir->count; ++i)
        if (ir->instructions[i].kind == L2_IR_MULTIPLY) products = 1;
    append(w, "/* Lua2DO generated C; source offsets are half-open bytes. */\n#include \"lua2do_runtime.h\"\n\n");
    if (products)
        for (i = 0; i < sizeof multiply / sizeof multiply[0]; ++i)
            append(w, multiply[i]);
    append(w, "int lua2do_chunk(const lua2do_num *input, lua2do_num *output)\n{\n");
    for (i = 0; i < ir->count; ++i) {
        append(w, "    lua2do_num "); variable(w, i); append(w, ";\n");
    }
    if (products) append(w, "    int lua2do_status;\n");
    append(w, "\n    if (!output || (input && input == output))\n        return LUA2DO_INVALID_POINTER;\n");
    if (ir->has_input)
        append(w, "    if (!input) return LUA2DO_INVALID_POINTER;\n    if ((input->hi & 0x7ff00000U) == 0x7ff00000U)\n        return LUA2DO_NONFINITE_INPUT;\n");
    else append(w, "    (void)input;\n");
    for (i = 0; i < ir->count; ++i) {
        const L2Instruction *op = &ir->instructions[i];
        append(w, "    /* source "); decimal(w, op->span.begin); append(w, ":");
        decimal(w, op->span.end); append(w, " line "); decimal(w, op->span.line);
        append(w, " column "); decimal(w, op->span.column); append(w, " */\n    ");
        if (op->kind == L2_IR_CONSTANT) {
            variable(w, i); append(w, ".hi = "); hex_word(w, op->bits.hi); append(w, ";\n    ");
            variable(w, i); append(w, ".lo = "); hex_word(w, op->bits.lo); append(w, ";\n");
        } else if (op->kind == L2_IR_INPUT) {
            variable(w, i); append(w, " = *input;\n");
        } else {
            append(w, "lua2do_status = lua2do_multiply(&"); variable(w, (size_t)op->left);
            append(w, ", &"); variable(w, (size_t)op->right); append(w, ", &");
            variable(w, i); append(w, ");\n    if (lua2do_status) return lua2do_status;\n");
        }
        /* Retain unused initializer evaluation without compiler warnings. */
        append(w, "    (void)"); variable(w, i); append(w, ";\n");
    }
    append(w, "    *output = "); variable(w, (size_t)ir->result);
    append(w, ";\n    return LUA2DO_OK;\n}\n");
}

int l2_emit_c(const L2IR *ir, char *buffer, size_t capacity, size_t *required)
{
    Writer w;
    if (required) *required = 0;
    if (!valid_ir(ir)) return 0;
    w.buffer = NULL; w.length = 0; render(&w, ir);
    if (required) *required = w.length + 1;
    if (!buffer) return 1;
    if (capacity <= w.length) return 0;
    w.buffer = buffer; w.length = 0; render(&w, ir); buffer[w.length] = '\0';
    return 1;
}
