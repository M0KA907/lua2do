#include "numeric.h"
#include <limits.h>
#include <string.h>

#if UINT_MAX != 4294967295UL
#error Lua2DO host numeric prototype requires exactly 32-bit unsigned int
#endif

/* Original host arithmetic: 256 base-2^16 limbs = 4096 bits per integer.
 * Decimal undecided range: -451 <= q <= 308; D < 2^426, N < 2^1027,
 * Q < 2^1499. Scaling/remainder bounds are below 2575 bits. Every growing
 * operation checks capacity. No heap allocation; decimal power loops take
 * at most 451 steps even with a saturated written exponent. */
#define LIMBS 256
typedef struct { unsigned int d[LIMBS]; int n; } Big;

static void small(Big *a, unsigned int v)
{
    memset(a, 0, sizeof *a);
    a->d[0] = v & 65535U; a->d[1] = v >> 16;
    a->n = a->d[1] ? 2 : a->d[0] ? 1 : 0;
}
static void trim(Big *a)
{
    while (a->n && !a->d[a->n - 1]) --a->n;
}
static int compare(const Big *a, const Big *b)
{
    int i;
    if (a->n != b->n) return a->n > b->n ? 1 : -1;
    for (i = a->n; i-- > 0;)
        if (a->d[i] != b->d[i]) return a->d[i] > b->d[i] ? 1 : -1;
    return 0;
}
static int bit_length(const Big *a)
{
    unsigned int top;
    int n;
    if (!a->n) return 0;
    n = (a->n - 1) * 16; top = a->d[a->n - 1];
    while (top) { ++n; top >>= 1; }
    return n;
}
/* v<=10 for decimal reconstruction; carry<10, temporary<655360. */
static int times_small(Big *a, unsigned int v, unsigned int carry)
{
    int i;
    for (i = 0; i < a->n; ++i) {
        unsigned int x = a->d[i] * v + carry;
        a->d[i] = x & 65535U; carry = x >> 16;
    }
    if (carry) {
        if (a->n == LIMBS) return 0;
        a->d[a->n++] = carry;
    }
    return 1;
}
static int shift(Big *a, int count)
{
    int words = count / 16, bits = count % 16, i, n = a->n;
    unsigned int carry = 0;
    if (count < 0) return 0;
    if (!n) return 1;
    if (n + words + (bits != 0) > LIMBS) return 0;
    for (i = n; i-- > 0;) a->d[i + words] = a->d[i];
    for (i = 0; i < words; ++i) a->d[i] = 0;
    a->n += words;
    if (bits) {
        for (i = words; i < a->n; ++i) {
            unsigned int x = (a->d[i] << bits) | carry;
            a->d[i] = x & 65535U; carry = x >> 16;
        }
        if (carry) a->d[a->n++] = carry;
    }
    return 1;
}
static void subtract(Big *a, const Big *b)
{
    int i;
    unsigned int borrow = 0;
    for (i = 0; i < a->n; ++i) {
        unsigned int x = (i < b->n ? b->d[i] : 0) + borrow;
        borrow = a->d[i] < x;
        a->d[i] = (a->d[i] - x) & 65535U;
    }
    trim(a);
}
/* Original restoring division. Destination quotient is at most 54 bits.
 * a becomes the exact remainder; no truncated remainder/sticky estimate. */
static int divide(Big *a, const Big *b, Big *quotient)
{
    Big trial;
    int i = bit_length(a) - bit_length(b);
    if (!b->n || i > 53) return 0;
    small(quotient, 0);
    for (; i >= 0; --i) {
        trial = *b;
        if (!shift(&trial, i)) return 0;
        if (compare(a, &trial) >= 0) {
            subtract(a, &trial);
            quotient->d[i / 16] |= 1U << (i % 16);
            if (quotient->n < i / 16 + 1) quotient->n = i / 16 + 1;
        }
    }
    return 1;
}
static int increment(Big *a)
{
    int i = 0;
    while (i < a->n && a->d[i] == 65535U) a->d[i++] = 0;
    if (i == LIMBS) return 0;
    if (i == a->n) a->d[a->n++] = 1;
    else ++a->d[i];
    return 1;
}
static void right_one(Big *a)
{
    int i;
    unsigned int carry = 0;
    for (i = a->n; i-- > 0;) {
        unsigned int next = a->d[i] & 1U;
        a->d[i] = (a->d[i] >> 1) | (carry << 15); carry = next;
    }
    trim(a);
}
/* Round the exact nonnegative N/Q * 2^scale directly onto binary64's final
 * lattice. Overflow is reported with infinity in the private temporary;
 * decimal callers reject it, literal arithmetic may materialize it. */
static L2DecimalStatus round_ratio(L2Bits *bits, const Big *n,
                                   const Big *q, int scale)
{
    Big a, b, u;
    int e, t, k, cmp;
    bits->hi = bits->lo = 0;
    if (!n->n) return L2_DECIMAL_OK;
    e = bit_length(n) - bit_length(q);
    a = *n; b = *q;
    if (!(e >= 0 ? shift(&b, e) : shift(&a, -e)))
        return L2_DECIMAL_INTERNAL;
    if (compare(&a, &b) < 0) --e;
    e += scale;
    if (e >= 1024) {
        bits->hi = 0x7ff00000U; return L2_DECIMAL_OVERFLOW;
    }
    t = e >= -1022 ? e - 52 : -1074;
    k = scale - t;
    a = *n; b = *q;
    if (!(k >= 0 ? shift(&a, k) : shift(&b, -k)))
        return L2_DECIMAL_INTERNAL;
    if (!divide(&a, &b, &u) || !shift(&a, 1)) return L2_DECIMAL_INTERNAL;
    cmp = compare(&a, &b);
    if ((cmp > 0 || (cmp == 0 && (u.d[0] & 1U))) && !increment(&u))
        return L2_DECIMAL_INTERNAL;
    if (bit_length(&u) > 53) { right_one(&u); ++e; }
    if (e >= 1024) {
        bits->hi = 0x7ff00000U; return L2_DECIMAL_OVERFLOW;
    }
    bits->lo = u.d[0] | (u.d[1] << 16);
    bits->hi = u.d[2] | (u.d[3] << 16);
    if (bit_length(&u) == 53) {
        if (e < -1022) e = -1022; /* rounded up from subnormal */
        bits->hi = (bits->hi & 0xfffffU) | ((unsigned int)(e + 1023) << 20);
    }
    return L2_DECIMAL_OK;
}
static int decimal_digit(char c) { return c >= '0' && c <= '9'; }

L2DecimalStatus l2_decimal(L2Bits *out, const char *s, size_t length)
{
    Big coefficient, denominator;
    L2Bits value;
    size_t i = 0;
    int digits = 0, significant = 0, fraction = 0, point = 0;
    int exponent = 0, negative = 0, q, a, j;
    L2DecimalStatus status;
    if (!out || !s || !length) return L2_DECIMAL_INVALID;
    if (length > L2_NUMERAL_MAX) return L2_DECIMAL_LIMIT;
    small(&coefficient, 0); small(&denominator, 1);
    while (i < length) {
        if (decimal_digit(s[i])) {
            unsigned int d = (unsigned int)(s[i] - '0');
            ++digits; fraction += point;
            if (d || significant) ++significant;
            if (!times_small(&coefficient, 10, d)) return L2_DECIMAL_INTERNAL;
        } else if (s[i] == '.' && !point) point = 1;
        else break;
        ++i;
    }
    if (!digits) return L2_DECIMAL_INVALID;
    if (i < length && (s[i] == 'e' || s[i] == 'E')) {
        ++i;
        if (i < length && (s[i] == '+' || s[i] == '-')) negative = s[i++] == '-';
        if (i == length || !decimal_digit(s[i])) return L2_DECIMAL_INVALID;
        while (i < length && decimal_digit(s[i])) {
            /* Saturation at 1025 is decisive for <=128 coefficient digits.
             * Keep scanning all bytes to reject trailing malformed input. */
            if (exponent <= 1024) {
                exponent = exponent * 10 + s[i] - '0';
                if (exponent > 1024) exponent = 1025;
            }
            ++i;
        }
    }
    if (i != length) return L2_DECIMAL_INVALID;
    value.hi = value.lo = 0;
    if (!coefficient.n) { *out = value; return L2_DECIMAL_OK; }
    q = (negative ? -exponent : exponent) - fraction;
    a = q + significant - 1;
    /* a>=309 implies magnitude>=10^309 (overflow); a<=-325 implies
     * magnitude<10^-324<2^-1075 (strictly below the zero/subnormal tie). */
    if (a >= 309) return L2_DECIMAL_OVERFLOW;
    if (a <= -325) { *out = value; return L2_DECIMAL_OK; }
    for (j = 0; j < (q < 0 ? -q : q); ++j)
        if (!times_small(q < 0 ? &denominator : &coefficient, 10, 0))
            return L2_DECIMAL_INTERNAL;
    status = round_ratio(&value, &coefficient, &denominator, 0);
    if (status == L2_DECIMAL_OK) *out = value;
    return status;
}

static int zero(L2Bits b) { return !(b.hi & 0x7fffffffU) && !b.lo; }

/* Host-only literal folding needed by source constant materialization.
 * Decode two finite constants to <=53-bit integers, form the exact <=106-bit
 * product with base-2^16 row carries, then reuse the single rounding step.
 * This helper is private, never invoked for locals/input/products, and is
 * not an implementation of the deferred target/runtime arithmetic. */
static L2DecimalStatus fold_literals(L2Bits *out, L2Bits x, L2Bits y)
{
    Big a, b, product, one;
    L2Bits value;
    unsigned int sign = (x.hi ^ y.hi) & 0x80000000U;
    int ex = (int)((x.hi >> 20) & 2047U), ey = (int)((y.hi >> 20) & 2047U);
    int i, j;
    L2DecimalStatus status;
    small(&a, x.lo); small(&b, y.lo); small(&product, 0); small(&one, 1);
    a.d[2] = x.hi & 65535U; a.d[3] = (x.hi >> 16) & 15U;
    b.d[2] = y.hi & 65535U; b.d[3] = (y.hi >> 16) & 15U;
    if (ex) a.d[3] |= 16U;
    if (ey) b.d[3] |= 16U;
    a.n = b.n = 4; trim(&a); trim(&b);
    /* Each temporary <=(65535^2)+2*65535 = UINT_MAX. */
    for (i = 0; i < a.n; ++i) {
        unsigned int carry = 0;
        for (j = 0; j < b.n; ++j) {
            unsigned int v = a.d[i] * b.d[j] + product.d[i+j] + carry;
            product.d[i+j] = v & 65535U; carry = v >> 16;
        }
        product.d[i + b.n] = carry;
    }
    product.n = a.n + b.n; trim(&product);
    status = round_ratio(&value, &product, &one,
                         (ex ? ex - 1075 : -1074) + (ey ? ey - 1075 : -1074));
    if (status != L2_DECIMAL_OK && status != L2_DECIMAL_OVERFLOW) return status;
    value.hi |= sign; *out = value;
    return L2_DECIMAL_OK;
}

typedef struct { L2Normalized *out; const L2Frontend *f; } Normalizer;
static void numeric_error(Normalizer *p, L2Error family, L2Span span,
                          const char *message)
{
    if (p->out->diagnostic_count) return;
    p->out->diagnostic_count = 1;
    p->out->diagnostic.family = family;
    p->out->diagnostic.span = span; p->out->diagnostic.message = message;
}
static void materialize(Normalizer *p, int id)
{
    L2SourceValue *v = &p->out->values[id];
    size_t i;
    if (!v->literal || v->materialized) return;
    v->bits = v->raw;
    for (i = 0; i < p->out->constant_count; ++i) {
        L2Bits b = p->out->constants[i];
        if ((b.hi == v->raw.hi && b.lo == v->raw.lo) || (zero(b) && zero(v->raw))) {
            v->bits = b; v->materialized = 1; return;
        }
    }
    /* <=64 initializer constants plus two multiplication operands and return.
     * Literal folding replaces its operands; names never create constants. */
    if (i == L2_LOCAL_MAX + 3) {
        numeric_error(p, L2_INTERNAL, p->f->nodes[id].span, "numeric pool capacity exhausted");
        return;
    }
    p->out->constants[p->out->constant_count++] = v->bits;
    v->materialized = 1;
}
static void normalize_expression(Normalizer *p, int id)
{
    const L2Node *n = &p->f->nodes[id];
    L2SourceValue *v = &p->out->values[id];
    L2DecimalStatus status;
    switch (n->kind) {
    case L2_NUMBER:
        status = l2_decimal(&v->raw, p->f->source + n->token.begin,
                            n->token.end - n->token.begin);
        if (status != L2_DECIMAL_OK) {
            numeric_error(p, status == L2_DECIMAL_OVERFLOW ? L2_NUMERIC_OVERFLOW : L2_INTERNAL,
                          n->token, status == L2_DECIMAL_OVERFLOW ?
                          "decimal source numeral rounds to infinity" : "validated decimal conversion failed");
            return;
        }
        v->has_raw = v->literal = 1; v->bits = v->raw;
        break;
    case L2_MINUS: case L2_GROUP:
        normalize_expression(p, n->left);
        *v = p->out->values[n->left];
        if (n->kind == L2_MINUS) { v->raw.hi ^= 0x80000000U; v->bits = v->raw; }
        break;
    case L2_NAME:
        *v = p->out->values[p->f->locals[n->binding].initializer];
        v->literal = v->has_raw = 0;
        break;
    case L2_VARARG: v->kind = L2_VALUE_INPUT; break;
    case L2_MULTIPLY:
        normalize_expression(p, n->left); normalize_expression(p, n->right);
        if (p->out->diagnostic_count) return;
        if (p->out->values[n->left].literal && p->out->values[n->right].literal) {
            status = fold_literals(&v->raw, p->out->values[n->left].raw,
                                    p->out->values[n->right].raw);
            if (status != L2_DECIMAL_OK) {
                numeric_error(p, L2_INTERNAL, n->token, "literal normalization failed"); return;
            }
            v->has_raw = v->literal = 1; v->bits = v->raw;
        } else {
            /* Admitted atoms have no materialization side effects until
             * discharge. Lua discharges the right operand before the left
             * when folding fails. Local operands are already registers. */
            materialize(p, n->right); materialize(p, n->left);
            v->kind = L2_VALUE_PRODUCT;
        }
        break;
    default: numeric_error(p, L2_INTERNAL, n->span, "invalid normalized AST kind"); break;
    }
}

void l2_normalize(L2Normalized *out, const L2Frontend *f)
{
    Normalizer p;
    L2Span empty;
    size_t i;
    memset(out, 0, sizeof *out); out->result = -1;
    p.out = out; p.f = f;
    memset(&empty, 0, sizeof empty); empty.line = empty.column = 1;
    if (!f || !f->usable) {
        if (f && f->diagnostic_count) {
            out->diagnostic_count = f->diagnostic_count; out->diagnostic = f->diagnostic;
        } else numeric_error(&p, L2_INTERNAL, empty, "normalization requires a usable frontend");
        return;
    }
    for (i = 0; i < f->local_count && !out->diagnostic_count; ++i) {
        int id = f->locals[i].initializer;
        normalize_expression(&p, id);
        if (!out->diagnostic_count) materialize(&p, id);
    }
    if (!out->diagnostic_count) {
        normalize_expression(&p, f->result);
        if (!out->diagnostic_count) materialize(&p, f->result);
    }
    if (!out->diagnostic_count) { out->usable = 1; out->result = f->result; }
}
