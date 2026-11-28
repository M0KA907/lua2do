#include "frontend.h"
#include <stdlib.h>
#include <string.h>

enum {
    T_END = 256, T_NAME, T_NUMBER, T_HEX, T_STRING, T_VARARG,
    T_LOCAL, T_RETURN, T_KEYWORD, T_OPERATOR
};
typedef struct { int kind; L2Span span; size_t end_line; } Token;
typedef struct {
    L2Frontend *out;
    size_t offset, line, column, depth, previous_line;
    Token token;
    int multiplication, captures;
} Parser;

static int failed(Parser *p) { return p->out->diagnostic_count != 0; }
static void error(Parser *p, L2Error family, L2Span span, const char *message)
{
    if (!failed(p)) {
        p->out->diagnostic_count = 1;
        p->out->diagnostic.family = family;
        p->out->diagnostic.span = span;
        p->out->diagnostic.message = message;
    }
}
static L2Span here(Parser *p)
{
    L2Span s;
    s.begin = s.end = p->offset;
    s.line = p->line; s.column = p->column;
    return s;
}
static int peek(Parser *p, size_t ahead)
{
    return p->offset + ahead < p->out->length ?
        (unsigned char)p->out->source[p->offset + ahead] : -1;
}
static int digit(int c) { return c >= '0' && c <= '9'; }
static int alpha(int c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}
static int hex(int c)
{
    return digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}
static int space(int c)
{
    return c == ' ' || c == '\t' || c == '\v' || c == '\f' || c == '\n' || c == '\r';
}
static void advance(Parser *p)
{
    int c = peek(p, 0);
    if (c == -1) return;
    ++p->offset;
    if (c == '\n' || c == '\r') {
        int next = peek(p, 0);
        if ((c == '\n' && next == '\r') || (c == '\r' && next == '\n'))
            ++p->offset;
        ++p->line;
        p->column = 1;
    } else ++p->column;
}
static int spelling(Parser *p, L2Span s, const char *word)
{
    return s.end - s.begin == strlen(word) &&
        memcmp(p->out->source + s.begin, word, s.end - s.begin) == 0;
}
/* Return the equal-sign count for a long delimiter, or -1. */
static int delimiter(Parser *p, int bracket)
{
    size_t n = 1;
    if (peek(p, 0) != bracket) return -1;
    while (peek(p, n) == '=') ++n;
    return peek(p, n) == bracket ? (int)n - 1 : -1;
}
static void long_text(Parser *p, int equals, L2Span start)
{
    int i;
    for (i = 0; i < equals + 2; ++i) advance(p);
    while (peek(p, 0) != -1) {
        if (delimiter(p, ']') == equals) {
            for (i = 0; i < equals + 2; ++i) advance(p);
            return;
        }
        advance(p);
    }
    start.end = p->offset;
    error(p, L2_LEXICAL, start, "unfinished long comment or string");
}
static void short_string(Parser *p, L2Span start)
{
    int quote = peek(p, 0);
    advance(p);
    while (peek(p, 0) != -1 && peek(p, 0) != quote) {
        int c = peek(p, 0);
        if (c == '\n' || c == '\r') break;
        advance(p);
        if (c == '\\' && peek(p, 0) != -1) {
            if (digit(peek(p, 0))) {
                int i, value = 0;
                for (i = 0; i < 3 && digit(peek(p, 0)); ++i) {
                    value = value * 10 + peek(p, 0) - '0';
                    advance(p);
                }
                if (value > 255) {
                    start.end = p->offset;
                    error(p, L2_LEXICAL, start, "string escape exceeds byte range");
                    return;
                }
            } else advance(p);
        }
    }
    if (peek(p, 0) == quote) advance(p);
    else {
        start.end = p->offset;
        error(p, L2_LEXICAL, start, "unfinished string");
    }
}
static void next(Parser *p)
{
    static const char *const keywords[] = {
        "and", "break", "do", "else", "elseif", "end", "false", "for",
        "function", "if", "in", "nil", "not", "or", "repeat", "then",
        "true", "until", "while"
    };
    L2Span start;
    int c, kind, eq;
    size_t i;
    if (failed(p)) return;
    p->previous_line = p->token.end_line;
    for (;;) {
        while (space(peek(p, 0))) advance(p);
        if (peek(p, 0) != '-' || peek(p, 1) != '-') break;
        start = here(p);
        advance(p); advance(p);
        eq = delimiter(p, '[');
        if (eq >= 0) long_text(p, eq, start);
        else while (peek(p, 0) != -1 && peek(p, 0) != '\n' && peek(p, 0) != '\r')
            advance(p);
        if (failed(p)) return;
    }
    start = here(p);
    c = peek(p, 0);
    kind = c;
    if (c == -1) kind = T_END;
    else if (alpha(c)) {
        do { advance(p); } while (alpha(peek(p, 0)) || digit(peek(p, 0)));
        kind = T_NAME;
        start.end = p->offset;
        if (spelling(p, start, "local")) kind = T_LOCAL;
        else if (spelling(p, start, "return")) kind = T_RETURN;
        else for (i = 0; i < sizeof keywords / sizeof keywords[0]; ++i)
            if (spelling(p, start, keywords[i])) { kind = T_KEYWORD; break; }
    } else if (digit(c) || (c == '.' && digit(peek(p, 1)))) {
        size_t digits = 0;
        kind = T_NUMBER;
        if (c == '0' && (peek(p, 1) == 'x' || peek(p, 1) == 'X')) {
            kind = T_HEX;
            advance(p); advance(p);
            while (hex(peek(p, 0))) { advance(p); ++digits; }
            if (!digits) error(p, L2_LEXICAL, here(p), "hexadecimal numeral needs digits");
        } else {
            while (digit(peek(p, 0))) advance(p);
            if (peek(p, 0) == '.') {
                advance(p);
                while (digit(peek(p, 0))) advance(p);
            }
            if (peek(p, 0) == 'e' || peek(p, 0) == 'E') {
                advance(p);
                if (peek(p, 0) == '+' || peek(p, 0) == '-') advance(p);
                while (digit(peek(p, 0))) { advance(p); ++digits; }
                if (!digits) {
                    start.end = p->offset;
                    error(p, L2_LEXICAL, start, "decimal exponent needs digits");
                }
            }
        }
        if (alpha(peek(p, 0)) || (kind == T_NUMBER && peek(p, 0) == '.')) {
            while (alpha(peek(p, 0)) || digit(peek(p, 0)) || peek(p, 0) == '.') advance(p);
            start.end = p->offset;
            error(p, L2_LEXICAL, start, "malformed numeral");
        }
        start.end = p->offset;
        if (start.end - start.begin > L2_NUMERAL_MAX)
            error(p, L2_RESOURCE_LIMIT, start, "numeric lexeme exceeds 128 bytes");
    } else if (c == '\'' || c == '"') {
        kind = T_STRING;
        short_string(p, start);
    } else if (c == '[' && (eq = delimiter(p, '[')) >= 0) {
        kind = T_STRING;
        long_text(p, eq, start);
    } else if (c == '[' && peek(p, 1) == '=') {
        advance(p);
        while (peek(p, 0) == '=') advance(p);
        start.end = p->offset;
        error(p, L2_LEXICAL, start, "invalid long string delimiter");
    } else {
        advance(p);
        if (c == '.' && peek(p, 0) == '.') {
            advance(p);
            if (peek(p, 0) == '.') { advance(p); kind = T_VARARG; }
            else kind = T_OPERATOR;
        } else if ((c == '=' || c == '<' || c == '>' || c == '~') && peek(p, 0) == '=') {
            advance(p); kind = T_OPERATOR;
        } else if (c < 0 || c == 0 || c >= 128 ||
                   strchr("+-*/%^#=<>~(){}[];:,.", c) == NULL) {
            start.end = p->offset;
            error(p, L2_LEXICAL, start, "invalid source byte");
        }
    }
    start.end = p->offset;
    p->token.kind = kind;
    p->token.span = start;
    p->token.end_line = p->line;
}
static int accept(Parser *p, int kind)
{
    if (failed(p) || p->token.kind != kind) return 0;
    next(p);
    return 1;
}
static void expect(Parser *p, int kind, const char *message)
{
    if (!accept(p, kind)) error(p, L2_SYNTAX, p->token.span, message);
}

/* Syntax-only rejection classifier. Written from the language grammar, not
 * from Lua implementation source. Reference: Lua 5.1 manual sections 2 and 8.
 * No values, bindings, numerical conversion or executable output are produced.
 * An explicit task stack avoids C recursion on adversarial excluded source.
 * Each consumed source token can leave at most six pending grammar tasks. */
enum {
    S_BLOCK, S_SEMI, S_LAST, S_EXPR, S_TERM, S_EXPR_TAIL, S_LIST,
    S_LIST_TAIL, S_PREFIX, S_SUFFIX, S_ARGS, S_CLOSE, S_TABLE,
    S_FIELD, S_FIELD_END, S_FUNCTION, S_IF_TAIL, S_FOR_SECOND,
    S_FOR_STEP, S_ASSIGN, S_EXPECT, S_WORD
};
enum { K_DO, K_END, K_UNTIL, K_THEN, K_IN };
enum { C_VARARG = 1, C_LOOP = 2, P_VALUE = 0, P_VARIABLE = 1, P_CALL = 2 };
#define SYNTAX_TASK_MAX (6 * (L2_SOURCE_MAX + 1))
typedef struct { int operation, argument, context; } SyntaxTask;
typedef struct {
    Parser *p;
    SyntaxTask *tasks;
    size_t count;
    int prefix_kind;
} Syntax;
static int word(Parser *p, const char *text)
{
    return p->token.kind == T_KEYWORD && spelling(p, p->token.span, text);
}
static int block_end(Parser *p)
{
    return p->token.kind == T_END || word(p, "end") || word(p, "else") ||
           word(p, "elseif") || word(p, "until");
}
static void syntax_push(Syntax *s, int op, int arg, int context)
{
    SyntaxTask *t;
    if (failed(s->p)) return;
    if (s->count == SYNTAX_TASK_MAX) {
        error(s->p, L2_INTERNAL, s->p->token.span, "source-derived syntax task capacity exhausted");
        return;
    }
    t = &s->tasks[s->count++];
    t->operation = op; t->argument = arg; t->context = context;
}
static void syntax_word(Parser *p, int id)
{
    static const char *const words[] = {"do", "end", "until", "then", "in"};
    if (word(p, words[id])) next(p);
    else error(p, L2_SYNTAX, p->token.span, "expected block keyword");
}
static int syntax_binary(Parser *p)
{
    int k = p->token.kind;
    return k == '*' || k == '+' || k == '-' || k == '/' || k == '%' ||
           k == '^' || k == '<' || k == '>' || k == T_OPERATOR ||
           word(p, "and") || word(p, "or");
}
static void syntax_loop(Syntax *s, int context)
{
    syntax_push(s, S_WORD, K_END, context);
    syntax_push(s, S_BLOCK, 0, context | C_LOOP);
    syntax_push(s, S_WORD, K_DO, context);
}
static void syntax_statement(Syntax *s, int context)
{
    Parser *p = s->p;
    if (p->token.kind == T_LOCAL) {
        next(p);
        if (word(p, "function")) {
            next(p);
            expect(p, T_NAME, "expected local function name");
            syntax_push(s, S_FUNCTION, 0, context);
        } else {
            expect(p, T_NAME, "expected local name");
            while (accept(p, ',')) expect(p, T_NAME, "expected local name after comma");
            if (accept(p, '=')) syntax_push(s, S_LIST, 0, context);
        }
    } else if (word(p, "do")) {
        next(p);
        syntax_push(s, S_WORD, K_END, context);
        syntax_push(s, S_BLOCK, 0, context);
    } else if (word(p, "while")) {
        next(p);
        syntax_loop(s, context);
        syntax_push(s, S_EXPR, 0, context);
    } else if (word(p, "repeat")) {
        next(p);
        syntax_push(s, S_EXPR, 0, context);
        syntax_push(s, S_WORD, K_UNTIL, context);
        syntax_push(s, S_BLOCK, 0, context | C_LOOP);
    } else if (word(p, "if")) {
        next(p);
        syntax_push(s, S_IF_TAIL, 0, context);
        syntax_push(s, S_BLOCK, 0, context);
        syntax_push(s, S_WORD, K_THEN, context);
        syntax_push(s, S_EXPR, 0, context);
    } else if (word(p, "for")) {
        next(p);
        expect(p, T_NAME, "expected for variable");
        if (accept(p, '=')) {
            syntax_push(s, S_FOR_SECOND, 0, context);
            syntax_push(s, S_EXPR, 0, context);
        } else {
            while (accept(p, ',')) expect(p, T_NAME, "expected for variable after comma");
            syntax_word(p, K_IN);
            syntax_loop(s, context);
            syntax_push(s, S_LIST, 0, context);
        }
    } else if (word(p, "function")) {
        next(p);
        expect(p, T_NAME, "expected function name");
        while (accept(p, '.')) expect(p, T_NAME, "expected function field name");
        if (accept(p, ':')) expect(p, T_NAME, "expected method name");
        syntax_push(s, S_FUNCTION, 0, context);
    } else {
        syntax_push(s, S_ASSIGN, 0, context);
        syntax_push(s, S_PREFIX, 0, context);
    }
}
static void classify_syntax(Parser *p)
{
    Syntax s;
    s.p = p; s.count = 0; s.prefix_kind = P_VALUE;
    s.tasks = (SyntaxTask *)malloc(SYNTAX_TASK_MAX * sizeof *s.tasks);
    if (!s.tasks) {
        error(p, L2_INTERNAL, p->token.span, "unable to allocate bounded syntax workspace");
        return;
    }
    syntax_push(&s, S_EXPECT, T_END, C_VARARG);
    syntax_push(&s, S_BLOCK, 0, C_VARARG);
    while (s.count && !failed(p)) {
        SyntaxTask t = s.tasks[--s.count];
        int context = t.context, k = p->token.kind;
        switch (t.operation) {
        case S_BLOCK:
            if (block_end(p)) break;
            if (k == T_RETURN || word(p, "break")) {
                int is_break = k != T_RETURN;
                if (is_break && !(context & C_LOOP)) {
                    error(p, L2_SYNTAX, p->token.span, "break is outside a loop"); break;
                }
                next(p);
                syntax_push(&s, S_LAST, 0, context);
                if (!is_break && !block_end(p) && p->token.kind != ';')
                    syntax_push(&s, S_LIST, 0, context);
            } else {
                syntax_push(&s, S_BLOCK, 0, context);
                syntax_push(&s, S_SEMI, 0, context);
                syntax_statement(&s, context);
            }
            break;
        case S_SEMI: (void)accept(p, ';'); break;
        case S_LAST:
            (void)accept(p, ';');
            if (!block_end(p))
                error(p, L2_SYNTAX, p->token.span, "return or break must finish its block");
            break;
        case S_EXPECT: expect(p, t.argument, "unexpected token in Lua syntax"); break;
        case S_WORD: syntax_word(p, t.argument); break;
        case S_EXPR:
            syntax_push(&s, S_EXPR_TAIL, 0, context);
            syntax_push(&s, S_TERM, 0, context);
            break;
        case S_EXPR_TAIL:
            if (syntax_binary(p)) {
                next(p);
                syntax_push(&s, S_EXPR_TAIL, 0, context);
                syntax_push(&s, S_TERM, 0, context);
            }
            break;
        case S_TERM:
            while (!failed(p) && (p->token.kind == '-' || p->token.kind == '#' || word(p, "not")))
                next(p);
            k = p->token.kind;
            if (k == T_NUMBER || k == T_HEX || k == T_STRING || word(p, "nil") ||
                word(p, "true") || word(p, "false")) next(p);
            else if (k == T_VARARG) {
                if (!(context & C_VARARG))
                    error(p, L2_SYNTAX, p->token.span, "vararg is outside a vararg function");
                else next(p);
            } else if (word(p, "function")) {
                next(p); syntax_push(&s, S_FUNCTION, 0, context);
            } else if (k == '{') syntax_push(&s, S_TABLE, 0, context);
            else syntax_push(&s, S_PREFIX, 0, context);
            break;
        case S_LIST:
            syntax_push(&s, S_LIST_TAIL, 0, context);
            syntax_push(&s, S_EXPR, 0, context);
            break;
        case S_LIST_TAIL:
            if (accept(p, ',')) syntax_push(&s, S_LIST, 0, context);
            break;
        case S_PREFIX:
            if (accept(p, T_NAME)) syntax_push(&s, S_SUFFIX, P_VARIABLE, context);
            else if (k == '(') {
                if (++p->depth > L2_PAREN_MAX) {
                    error(p, L2_RESOURCE_LIMIT, p->token.span, "parentheses exceed 16 levels"); break;
                }
                next(p);
                syntax_push(&s, S_SUFFIX, P_VALUE, context);
                syntax_push(&s, S_CLOSE, ')', context);
                syntax_push(&s, S_EXPR, 0, context);
            } else error(p, L2_SYNTAX, p->token.span, "expected expression or prefix expression");
            break;
        case S_SUFFIX:
            if (accept(p, '.')) {
                expect(p, T_NAME, "expected field name");
                syntax_push(&s, S_SUFFIX, P_VARIABLE, context);
            } else if (accept(p, '[')) {
                syntax_push(&s, S_SUFFIX, P_VARIABLE, context);
                syntax_push(&s, S_EXPECT, ']', context);
                syntax_push(&s, S_EXPR, 0, context);
            } else if (k == '(' || k == '{' || k == T_STRING || k == ':') {
                if (accept(p, ':')) expect(p, T_NAME, "expected method name");
                syntax_push(&s, S_SUFFIX, P_CALL, context);
                syntax_push(&s, S_ARGS, 0, context);
            } else s.prefix_kind = t.argument;
            break;
        case S_ARGS:
            if (k == '(') {
                L2Span opening = p->token.span;
                if (opening.line != p->previous_line) {
                    error(p, L2_SYNTAX, opening, "ambiguous newline before call parenthesis"); break;
                }
                if (++p->depth > L2_PAREN_MAX) {
                    error(p, L2_RESOURCE_LIMIT, opening, "parentheses exceed 16 levels"); break;
                }
                next(p);
                syntax_push(&s, S_CLOSE, ')', context);
                if (p->token.kind != ')') syntax_push(&s, S_LIST, 0, context);
            } else if (k == '{') syntax_push(&s, S_TABLE, 0, context);
            else if (k == T_STRING) next(p);
            else error(p, L2_SYNTAX, p->token.span, "expected call arguments");
            break;
        case S_CLOSE:
            expect(p, t.argument, "expected closing parenthesis");
            --p->depth;
            break;
        case S_TABLE:
            expect(p, '{', "expected table constructor");
            syntax_push(&s, S_FIELD, 0, context);
            break;
        case S_FIELD:
            if (accept(p, '}')) break;
            syntax_push(&s, S_FIELD_END, 0, context);
            if (accept(p, '[')) {
                syntax_push(&s, S_EXPR, 0, context);
                syntax_push(&s, S_EXPECT, '=', context);
                syntax_push(&s, S_EXPECT, ']', context);
                syntax_push(&s, S_EXPR, 0, context);
            } else {
                if (k == T_NAME) {
                    Parser look = *p;
                    next(&look);
                    if (!failed(p) && look.token.kind == '=') {
                        next(p); expect(p, '=', "expected field initializer");
                    }
                }
                syntax_push(&s, S_EXPR, 0, context);
            }
            break;
        case S_FIELD_END:
            if (accept(p, ',') || accept(p, ';')) syntax_push(&s, S_FIELD, 0, context);
            else expect(p, '}', "expected field separator or closing brace");
            break;
        case S_FUNCTION: {
            int function_context = 0;
            expect(p, '(', "expected function parameters");
            if (p->token.kind != ')') {
                for (;;) {
                    if (accept(p, T_VARARG)) { function_context = C_VARARG; break; }
                    expect(p, T_NAME, "expected parameter name");
                    if (!accept(p, ',')) break;
                }
            }
            expect(p, ')', "expected closing parameter parenthesis");
            syntax_push(&s, S_WORD, K_END, function_context);
            syntax_push(&s, S_BLOCK, 0, function_context);
            break;
        }
        case S_IF_TAIL:
            if (word(p, "elseif")) {
                next(p);
                syntax_push(&s, S_IF_TAIL, 0, context);
                syntax_push(&s, S_BLOCK, 0, context);
                syntax_push(&s, S_WORD, K_THEN, context);
                syntax_push(&s, S_EXPR, 0, context);
            } else if (word(p, "else")) {
                next(p);
                syntax_push(&s, S_WORD, K_END, context);
                syntax_push(&s, S_BLOCK, 0, context);
            } else syntax_word(p, K_END);
            break;
        case S_FOR_SECOND:
            expect(p, ',', "expected numeric for limit");
            syntax_push(&s, S_FOR_STEP, 0, context);
            syntax_push(&s, S_EXPR, 0, context);
            break;
        case S_FOR_STEP:
            syntax_loop(&s, context);
            if (accept(p, ',')) syntax_push(&s, S_EXPR, 0, context);
            break;
        case S_ASSIGN:
            if (k == '=' || k == ',' || t.argument) {
                if (s.prefix_kind != P_VARIABLE) {
                    error(p, L2_SYNTAX, p->token.span, "assignment requires a variable"); break;
                }
                if (accept(p, ',')) {
                    syntax_push(&s, S_ASSIGN, 1, context);
                    syntax_push(&s, S_PREFIX, 0, context);
                } else {
                    expect(p, '=', "expected assignment");
                    syntax_push(&s, S_LIST, 0, context);
                }
            } else if (s.prefix_kind != P_CALL)
                error(p, L2_SYNTAX, p->token.span, "statement requires assignment or call");
            break;
        }
    }
    free(s.tasks);
}
static int node(Parser *p, L2Kind kind, L2Span span, L2Span token, int a, int b)
{
    L2Frontend *o = p->out;
    L2Node *n;
    int id;
    if (failed(p)) return -1;
    if (o->node_count == L2_NODE_MAX) {
        error(p, L2_INTERNAL, span, "source-derived node capacity exhausted");
        return -1;
    }
    id = (int)o->node_count++;
    n = &o->nodes[id];
    n->kind = kind; n->span = span; n->token = token;
    n->left = a; n->right = b; n->binding = -1;
    return id;
}
static int expression(Parser *p);
static int atom(Parser *p)
{
    Token t = p->token;
    int id = -1, child, prefix = t.kind == T_NAME || t.kind == '(';
    L2Span s;
    if (failed(p)) return -1;
    if (t.kind == T_NUMBER || t.kind == T_HEX || t.kind == T_STRING ||
        t.kind == T_NAME || t.kind == T_VARARG ||
        (t.kind == T_KEYWORD && (spelling(p, t.span, "true") ||
          spelling(p, t.span, "false") || spelling(p, t.span, "nil")))) {
        next(p);
        id = node(p, t.kind == T_NUMBER ? L2_NUMBER : t.kind == T_NAME ? L2_NAME :
                  t.kind == T_VARARG ? L2_VARARG : L2_EXCLUDED, t.span, t.span, -1, -1);
    } else if (t.kind == '(') {
        if (++p->depth > L2_PAREN_MAX) {
            error(p, L2_RESOURCE_LIMIT, t.span, "parentheses exceed 16 levels");
            return -1;
        }
        next(p);
        child = expression(p);
        s = t.span; s.end = p->token.span.end;
        expect(p, ')', "expected closing parenthesis");
        --p->depth;
        id = node(p, L2_GROUP, s, t.span, child, -1);
    } else {
        int incomplete = t.kind == T_KEYWORD || t.kind == '{';
        error(p, incomplete ? L2_UNSUPPORTED : L2_SYNTAX, t.span,
              incomplete ? "expression is outside M1" :
                           "expected expression");
        return -1;
    }
    /* Recognize field access and calls sufficiently to classify U06 by syntax,
     * not by availability of a host library. No call is admitted to M1. */
    while (!failed(p) && (p->token.kind == '(' || p->token.kind == '.')) {
        L2Span op = p->token.span;
        s = p->out->nodes[id].span;
        if (!prefix) {
            error(p, L2_SYNTAX, op, "field access or call requires a prefix expression");
            return -1;
        }
        if (accept(p, '.')) {
            s.end = p->token.span.end;
            expect(p, T_NAME, "expected field name");
        } else {
            if (++p->depth > L2_PAREN_MAX) {
                error(p, L2_RESOURCE_LIMIT, op, "parentheses exceed 16 levels");
                return -1;
            }
            next(p);
            if (p->token.kind != ')') {
                (void)expression(p);
                while (accept(p, ',')) (void)expression(p);
            }
            s.end = p->token.span.end;
            expect(p, ')', "expected closing call parenthesis");
            --p->depth;
        }
        id = node(p, L2_EXCLUDED, s, op, id, -1);
    }
    return id;
}
static int unary(Parser *p)
{
    size_t first = p->out->node_count, end;
    int id;
    while (!failed(p) && (p->token.kind == '-' || p->token.kind == '#' ||
           (p->token.kind == T_KEYWORD && spelling(p, p->token.span, "not")))) {
        (void)node(p, p->token.kind == '-' ? L2_MINUS : L2_EXCLUDED,
                   p->token.span, p->token.span, -1, -1);
        next(p);
    }
    end = p->out->node_count;
    id = atom(p);
    while (end > first && !failed(p)) {
        L2Node *n = &p->out->nodes[--end];
        n->span.end = p->out->nodes[id].span.end;
        n->left = id;
        id = (int)end;
    }
    return id;
}
static int binary(Parser *p)
{
    int k = p->token.kind;
    return k == '*' || k == '+' || k == '-' || k == '/' || k == '%' ||
        k == '^' || k == '<' || k == '>' || k == T_OPERATOR ||
        (k == T_KEYWORD && (spelling(p, p->token.span, "and") ||
                           spelling(p, p->token.span, "or")));
}
static int expression(Parser *p)
{
    int a = unary(p);
    /* Only multiplication survives structural validation. Precedence of other
     * operators is irrelevant to rejection; these nodes are never usable IR. */
    while (!failed(p) && binary(p)) {
        Token op = p->token;
        L2Span s = p->out->nodes[a].span;
        int b;
        next(p); b = unary(p);
        if (failed(p)) return -1;
        s.end = p->out->nodes[b].span.end;
        a = node(p, op.kind == '*' ? L2_MULTIPLY : L2_EXCLUDED, s, op.span, a, b);
    }
    return a;
}
static void validate(Parser *p, int id, size_t visible, int direct_capture)
{
    L2Node *n;
    size_t i;
    if (failed(p) || id < 0) return;
    n = &p->out->nodes[id];
    switch (n->kind) {
    case L2_NUMBER: return;
    case L2_NAME:
        for (i = visible; i > 0; --i) {
            L2Local *local = &p->out->locals[i - 1];
            if (local->name.end - local->name.begin == n->span.end - n->span.begin &&
                memcmp(p->out->source + local->name.begin,
                       p->out->source + n->span.begin, n->span.end - n->span.begin) == 0) {
                n->binding = (int)i - 1;
                n->depends_on_input = p->out->nodes[local->initializer].depends_on_input;
                return;
            }
        }
        error(p, L2_UNBOUND_LOCAL, n->span, "no earlier local with this name"); return;
    case L2_VARARG:
        if (!direct_capture || ++p->captures > 1)
            error(p, L2_UNSUPPORTED, n->span, "vararg requires one direct local capture");
        n->depends_on_input = 1; return;
    case L2_MINUS:
        if (p->out->nodes[n->left].kind != L2_NUMBER) {
            error(p, L2_UNSUPPORTED, n->token, "minus must apply directly to a decimal numeral");
            return;
        }
        break;
    case L2_MULTIPLY:
        if (++p->multiplication > 1) {
            error(p, L2_UNSUPPORTED, n->token, "M1 requires exactly one multiplication"); return;
        }
        break;
    case L2_GROUP: break;
    case L2_EXCLUDED:
        error(p, L2_UNSUPPORTED, n->token, "expression is outside M1"); return;
    }
    validate(p, n->left, visible, 0);
    validate(p, n->right, visible, 0);
    n->depends_on_input = (n->left >= 0 && p->out->nodes[n->left].depends_on_input) ||
                         (n->right >= 0 && p->out->nodes[n->right].depends_on_input);
}
static void inspect_m1(L2Frontend *out, const char *source, size_t length)
{
    Parser p;
    size_t i;
    int multiple = 0;
    L2Span multiple_span = {0, 0, 1, 1};
    memset(out, 0, sizeof *out);
    out->source = source; out->length = length; out->result = -1;
    memset(&p, 0, sizeof p);
    p.out = out; p.line = p.column = 1;
    if (!source) {
        error(&p, L2_INTERNAL, here(&p), "source pointer is null"); return;
    }
    if (length > L2_SOURCE_MAX) {
        while (p.offset < L2_SOURCE_MAX) advance(&p);
        error(&p, L2_RESOURCE_LIMIT, here(&p), "source exceeds 8192 bytes"); return;
    }
    next(&p);
    while (!failed(&p) && p.token.kind == T_LOCAL) {
        L2Local local;
        next(&p);
        local.name = p.token.span;
        if (p.token.kind == T_KEYWORD && spelling(&p, p.token.span, "function")) {
            error(&p, L2_UNSUPPORTED, p.token.span,
                  "local function is outside M1"); return;
        }
        expect(&p, T_NAME, "expected local name");
        while (accept(&p, ',')) {
            multiple = 1; multiple_span = local.name;
            expect(&p, T_NAME, "expected local name after comma");
        }
        if (!failed(&p) && (p.token.kind == T_RETURN || p.token.kind == T_LOCAL ||
            p.token.kind == ';' || p.token.kind == T_END)) {
            error(&p, L2_UNSUPPORTED, local.name,
                  "M1 requires initialized locals"); return;
        }
        expect(&p, '=', "expected initialized local");
        local.initializer = expression(&p);
        while (accept(&p, ',')) {
            multiple = 1; multiple_span = local.name;
            (void)expression(&p);
        }
        if (failed(&p)) return;
        if (out->local_count == L2_LOCAL_MAX) {
            error(&p, L2_RESOURCE_LIMIT, local.name, "locals exceed 64 declarations"); return;
        }
        out->locals[out->local_count++] = local;
        (void)accept(&p, ';');
    }
    if (!failed(&p) && (p.token.kind == T_KEYWORD || p.token.kind == T_NAME)) {
        error(&p, L2_UNSUPPORTED, p.token.span,
              "statement is outside M1"); return;
    }
    expect(&p, T_RETURN, "expected final return");
    if (!failed(&p) && (p.token.kind == T_END || p.token.kind == ';')) {
        L2Span s = p.token.span;
        (void)accept(&p, ';');
        expect(&p, T_END, "unexpected token after final return");
        error(&p, L2_UNSUPPORTED, s, "M1 requires one return expression"); return;
    }
    out->result = expression(&p);
    while (accept(&p, ',')) {
        multiple = 1; multiple_span = p.token.span;
        (void)expression(&p);
    }
    (void)accept(&p, ';');
    if (!failed(&p) && (p.token.kind == T_STRING || p.token.kind == '{' ||
        p.token.kind == '[' || p.token.kind == ':')) {
        error(&p, L2_UNSUPPORTED, p.token.span,
              "expression suffix is outside M1"); return;
    }
    expect(&p, T_END, "unexpected token after final return");
    if (failed(&p)) return;
    if (multiple) {
        error(&p, L2_UNSUPPORTED, multiple_span, "multiple declarations or values are outside M1"); return;
    }
    for (i = 0; i < out->local_count; ++i)
        validate(&p, out->locals[i].initializer, i, 1);
    validate(&p, out->result, out->local_count, 0);
    if (failed(&p)) return;
    if (p.multiplication != 1) {
        error(&p, L2_UNSUPPORTED, out->nodes[out->result].span,
              "M1 requires exactly one multiplication"); return;
    }
    if (p.captures) {
        for (i = 0; i < out->node_count; ++i)
            if (out->nodes[i].kind == L2_MULTIPLY && !out->nodes[i].depends_on_input) {
                error(&p, L2_UNSUPPORTED, out->nodes[i].token,
                      "M1b multiplication must depend on captured input"); return;
            }
    }
    out->has_input = p.captures != 0;
    out->usable = 1;
}

void l2_frontend_inspect(L2Frontend *out, const char *source, size_t length)
{
    Parser p;
    L2Diagnostic original;
    inspect_m1(out, source, length);
    if (out->usable) return;
    out->result = -1;
    if (out->diagnostic.family == L2_LEXICAL ||
        out->diagnostic.family == L2_RESOURCE_LIMIT || !source) return;
    /* A failed M1 parse is not evidence of malformed Lua. Validate the entire
     * chunk before classifying it as valid-but-unsupported. */
    original = out->diagnostic;
    out->diagnostic_count = 0;
    memset(&p, 0, sizeof p);
    p.out = out; p.line = p.column = 1;
    next(&p);
    classify_syntax(&p);
    if (!failed(&p))
        error(&p, original.family == L2_UNBOUND_LOCAL ? L2_UNBOUND_LOCAL : L2_UNSUPPORTED,
              original.span, original.family == L2_UNSUPPORTED || original.family == L2_UNBOUND_LOCAL ?
              original.message : "valid Lua syntax is outside M1");
}
