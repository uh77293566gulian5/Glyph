#define _POSIX_C_SOURCE 200809L

#include "front.h"
#include "internal.h"

#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FRONT_STEP_LIMIT 2000000u
#define FRONT_RANGE_LIMIT 1000000.0
#define FRONT_CALL_DEPTH_LIMIT 512u

/* ------------------------------------------------------------------------- */
/* Arena                                                                      */
/* ------------------------------------------------------------------------- */

typedef struct FrontArenaBlock {
    struct FrontArenaBlock *next;
    size_t used, cap;
    unsigned char data[];
} FrontArenaBlock;

typedef struct FrontArena {
    FrontArenaBlock *blocks;
} FrontArena;

static void *front_alloc(FrontArena *arena, size_t size)
{
    const size_t align = sizeof(void *) > sizeof(double) ? sizeof(void *) : sizeof(double);
    size = (size + align - 1) & ~(align - 1);
    FrontArenaBlock *block = arena->blocks;
    if (!block || block->used + size > block->cap) {
        size_t cap = 128 * 1024;
        if (size > cap)
            cap = size;
        block = malloc(sizeof(*block) + cap);
        if (!block) {
            fputs("glyph front: out of memory\n", stderr);
            exit(1);
        }
        block->next = arena->blocks;
        block->used = 0;
        block->cap = cap;
        arena->blocks = block;
    }
    void *memory = block->data + block->used;
    memset(memory, 0, size);
    block->used += size;
    return memory;
}

static char *front_strndup(FrontArena *arena, const char *data, size_t len)
{
    char *out = front_alloc(arena, len + 1);
    if (len)
        memcpy(out, data, len);
    out[len] = '\0';
    return out;
}

static void front_arena_free(FrontArena *arena)
{
    FrontArenaBlock *block = arena->blocks;
    while (block) {
        FrontArenaBlock *next = block->next;
        free(block);
        block = next;
    }
    arena->blocks = NULL;
}

/* ------------------------------------------------------------------------- */
/* Tokens                                                                     */
/* ------------------------------------------------------------------------- */

typedef enum FTokKind {
    FT_EOF, FT_NUM, FT_STR, FT_IDENT,
    FT_LET, FT_IF, FT_ELSE, FT_WHILE, FT_FN, FT_RETURN, FT_BREAK, FT_CONTINUE,
    FT_TRUE, FT_FALSE, FT_NULL,
    FT_LPAREN, FT_RPAREN, FT_LBRACE, FT_RBRACE, FT_LBRACKET, FT_RBRACKET,
    FT_COMMA, FT_SEMI, FT_DOT,
    FT_PLUS, FT_MINUS, FT_STAR, FT_SLASH, FT_PERCENT,
    FT_ASSIGN, FT_EQ, FT_NE, FT_LT, FT_GT, FT_LE, FT_GE,
    FT_NOT, FT_AND, FT_OR
} FTokKind;

typedef struct FrontToken {
    FTokKind kind;
    unsigned long line;
    double number;
    char *text;      /* identifier, string, keyword? malloc-owned if non-NULL */
    size_t text_len;
} FrontToken;

typedef struct FrontTokenVec {
    FrontToken *items;
    size_t len, cap;
} FrontTokenVec;

static void front_token_push(FrontTokenVec *vec, FrontToken token)
{
    if (vec->len == vec->cap) {
        size_t cap = vec->cap ? vec->cap * 2 : 64;
        FrontToken *items = realloc(vec->items, cap * sizeof(*items));
        if (!items) {
            fputs("glyph front: out of memory\n", stderr);
            exit(1);
        }
        vec->items = items;
        vec->cap = cap;
    }
    vec->items[vec->len++] = token;
}

static void front_tokens_free(FrontTokenVec *vec)
{
    for (size_t i = 0; i < vec->len; i++)
        free(vec->items[i].text);
    free(vec->items);
    vec->items = NULL;
    vec->len = vec->cap = 0;
}

static FrontToken make_token(FTokKind kind, unsigned long line)
{
    FrontToken token;
    memset(&token, 0, sizeof(token));
    token.kind = kind;
    token.line = line;
    return token;
}

static void front_unknown_char(FrontTokenVec *out, GlyphError *error,
                               unsigned long line, const char *src, size_t n)
{
    if (!error->msg)
        set_error(error, line, "unexpected character '%.*s'", (int)n, src);
    front_tokens_free(out);
}

static int utf8_append_codepoint(GlyphBuf *buf, uint32_t cp)
{
    char bytes[4];
    size_t n;
    if (cp <= 0x7F) {
        bytes[0] = (char)cp;
        n = 1;
    } else if (cp <= 0x7FF) {
        bytes[0] = (char)(0xC0 | (cp >> 6));
        bytes[1] = (char)(0x80 | (cp & 0x3F));
        n = 2;
    } else if (cp <= 0xFFFF) {
        bytes[0] = (char)(0xE0 | (cp >> 12));
        bytes[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        bytes[2] = (char)(0x80 | (cp & 0x3F));
        n = 3;
    } else if (cp <= 0x10FFFF) {
        bytes[0] = (char)(0xF0 | (cp >> 18));
        bytes[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        bytes[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        bytes[3] = (char)(0x80 | (cp & 0x3F));
        n = 4;
    } else {
        return 0;
    }
    buf_append(buf, bytes, n);
    return 1;
}

static int hex_value(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* ------------------------------------------------------------------------- */
/* Front keywords                                                             */
/* ------------------------------------------------------------------------- */

static int front_keyword(const char *text, size_t len, FTokKind *kind)
{
    static const struct { const char *name; FTokKind kind; } table[] = {
        {"let", FT_LET}, {"if", FT_IF}, {"else", FT_ELSE},
        {"while", FT_WHILE}, {"fn", FT_FN}, {"return", FT_RETURN},
        {"break", FT_BREAK}, {"continue", FT_CONTINUE},
        {"true", FT_TRUE}, {"false", FT_FALSE}, {"null", FT_NULL}
    };
    for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
        if (len == strlen(table[i].name) &&
            memcmp(text, table[i].name, len) == 0) {
            *kind = table[i].kind;
            return 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Front lexer                                                                */
/* ------------------------------------------------------------------------- */

static int front_tokenize(const char *source, FrontTokenVec *out,
                          GlyphError *error)
{
    memset(out, 0, sizeof(*out));
    size_t total = strlen(source);
    size_t i = 0;
    unsigned long line = 1;

    size_t check = 0;
    unsigned long check_line = 1;
    while (check < total) {
        size_t n = glyph_utf8_sequence((const unsigned char *)source + check,
                                      total - check, NULL);
        if (n == 0) {
            set_error(error, check_line, "source is not valid UTF-8");
            return 0;
        }
        if (source[check] == '\n')
            check_line++;
        check += n;
    }

    while (i < total) {
        unsigned char c = (unsigned char)source[i];
        if (c == ' ' || c == '\t' || c == '\r') {
            i++;
            continue;
        }
        if (c == '\n') {
            line++;
            i++;
            continue;
        }
        if (c == '#') {
            while (i < total && source[i] != '\n')
                i++;
            continue;
        }

        if (c >= '0' && c <= '9') {
            size_t start = i;
            while (i + 1 < total && source[i + 1] >= '0' && source[i + 1] <= '9')
                i++;
            /* Include the first digit and an optional fractional part. */
            i++;
            if (i < total && source[i] == '.' && i + 1 < total &&
                source[i + 1] >= '0' && source[i + 1] <= '9') {
                i++;
                while (i < total && source[i] >= '0' && source[i] <= '9')
                    i++;
            }
            size_t len = i - start;
            char number_text[80];
            if (len >= sizeof(number_text)) {
                set_error(error, line, "number literal too long");
                front_tokens_free(out);
                return 0;
            }
            memcpy(number_text, source + start, len);
            number_text[len] = '\0';
            double number = strtod(number_text, NULL);
            FrontToken token = make_token(FT_NUM, line);
            token.number = number;
            front_token_push(out, token);
            continue;
        }

        if (c == '"') {
            unsigned long start_line = line;
            GlyphBuf value;
            buf_init(&value);
            i++;
            int closed = 0;
            while (i < total) {
                unsigned char ch = (unsigned char)source[i];
                if (ch == '"') {
                    i++;
                    closed = 1;
                    break;
                }
                if (ch == '\n') {
                    break;
                }
                if (ch == '\\') {
                    i++;
                    if (i >= total)
                        break;
                    char esc = source[i++];
                    switch (esc) {
                    case 'n': buf_putc(&value, '\n'); break;
                    case 't': buf_putc(&value, '\t'); break;
                    case 'r': buf_putc(&value, '\r'); break;
                    case '0': buf_putc(&value, '\0'); break;
                    case '\\': buf_putc(&value, '\\'); break;
                    case '"': buf_putc(&value, '"'); break;
                    case 'u': {
                        if (i >= total || source[i] != '{') {
                            set_error(error, start_line,
                                      "expected '{' after \\u in string");
                            buf_free(&value);
                            front_tokens_free(out);
                            return 0;
                        }
                        i++;
                        uint32_t cp = 0;
                        size_t digits = 0;
                        while (i < total && source[i] != '}') {
                            int digit = hex_value(source[i]);
                            if (digit < 0 || digits >= 8) {
                                set_error(error, start_line,
                                          "invalid unicode escape in string");
                                buf_free(&value);
                                front_tokens_free(out);
                                return 0;
                            }
                            cp = cp * 16 + (uint32_t)digit;
                            digits++;
                            i++;
                        }
                        if (i >= total || digits == 0 || source[i] != '}' ||
                            cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
                            set_error(error, start_line,
                                      "invalid unicode escape in string");
                            buf_free(&value);
                            front_tokens_free(out);
                            return 0;
                        }
                        i++;
                        if (!utf8_append_codepoint(&value, cp)) {
                            set_error(error, start_line,
                                      "invalid unicode escape in string");
                            buf_free(&value);
                            front_tokens_free(out);
                            return 0;
                        }
                        break;
                    }
                    default:
                        set_error(error, start_line,
                                  "unknown string escape '\\%c'", esc);
                        buf_free(&value);
                        front_tokens_free(out);
                        return 0;
                    }
                    continue;
                }
                size_t n = glyph_utf8_sequence(
                    (const unsigned char *)source + i, total - i, NULL);
                if (n == 0)
                    n = 1;
                buf_append(&value, source + i, n);
                i += n;
            }
            if (!closed) {
                set_error(error, start_line, "unterminated string literal");
                buf_free(&value);
                front_tokens_free(out);
                return 0;
            }
            FrontToken token = make_token(FT_STR, start_line);
            token.text_len = value.len;
            token.text = buf_take(&value, &token.text_len);
            front_token_push(out, token);
            continue;
        }

        uint32_t cp = 0;
        size_t n = glyph_utf8_sequence((const unsigned char *)source + i,
                                       total - i, &cp);
        if (n == 0) {
            front_unknown_char(out, error, line, source + i, 1);
            return 0;
        }
        if (glyph_is_ident_start(cp)) {
            size_t start = i;
            i += n;
            while (i < total) {
                n = glyph_utf8_sequence((const unsigned char *)source + i,
                                        total - i, &cp);
                if (n == 0 || !glyph_is_ident_continue(cp))
                    break;
                i += n;
            }
            size_t len = i - start;
            FTokKind kind;
            if (front_keyword(source + start, len, &kind)) {
                front_token_push(out, make_token(kind, line));
            } else {
                FrontToken token = make_token(FT_IDENT, line);
                token.text_len = len;
                token.text = malloc(len + 1);
                if (!token.text) {
                    fputs("glyph front: out of memory\n", stderr);
                    exit(1);
                }
                memcpy(token.text, source + start, len);
                token.text[len] = '\0';
                front_token_push(out, token);
            }
            continue;
        }

        switch (c) {
        case '(':
            front_token_push(out, make_token(FT_LPAREN, line));
            i++;
            break;
        case ')':
            front_token_push(out, make_token(FT_RPAREN, line));
            i++;
            break;
        case '{':
            front_token_push(out, make_token(FT_LBRACE, line));
            i++;
            break;
        case '}':
            front_token_push(out, make_token(FT_RBRACE, line));
            i++;
            break;
        case '[':
            front_token_push(out, make_token(FT_LBRACKET, line));
            i++;
            break;
        case ']':
            front_token_push(out, make_token(FT_RBRACKET, line));
            i++;
            break;
        case ',':
            front_token_push(out, make_token(FT_COMMA, line));
            i++;
            break;
        case ';':
            front_token_push(out, make_token(FT_SEMI, line));
            i++;
            break;
        case '.':
            front_token_push(out, make_token(FT_DOT, line));
            i++;
            break;
        case '+':
            front_token_push(out, make_token(FT_PLUS, line));
            i++;
            break;
        case '-':
            front_token_push(out, make_token(FT_MINUS, line));
            i++;
            break;
        case '*':
            front_token_push(out, make_token(FT_STAR, line));
            i++;
            break;
        case '/':
            front_token_push(out, make_token(FT_SLASH, line));
            i++;
            break;
        case '%':
            front_token_push(out, make_token(FT_PERCENT, line));
            i++;
            break;
        case '=':
            if (i + 1 < total && source[i + 1] == '=') {
                front_token_push(out, make_token(FT_EQ, line));
                i += 2;
            } else {
                front_token_push(out, make_token(FT_ASSIGN, line));
                i++;
            }
            break;
        case '!':
            if (i + 1 < total && source[i + 1] == '=') {
                front_token_push(out, make_token(FT_NE, line));
                i += 2;
            } else {
                front_token_push(out, make_token(FT_NOT, line));
                i++;
            }
            break;
        case '<':
            if (i + 1 < total && source[i + 1] == '=') {
                front_token_push(out, make_token(FT_LE, line));
                i += 2;
            } else {
                front_token_push(out, make_token(FT_LT, line));
                i++;
            }
            break;
        case '>':
            if (i + 1 < total && source[i + 1] == '=') {
                front_token_push(out, make_token(FT_GE, line));
                i += 2;
            } else {
                front_token_push(out, make_token(FT_GT, line));
                i++;
            }
            break;
        case '&':
            if (i + 1 < total && source[i + 1] == '&') {
                front_token_push(out, make_token(FT_AND, line));
                i += 2;
            } else {
                front_unknown_char(out, error, line, source + i, 1);
                return 0;
            }
            break;
        case '|':
            if (i + 1 < total && source[i + 1] == '|') {
                front_token_push(out, make_token(FT_OR, line));
                i += 2;
            } else {
                front_unknown_char(out, error, line, source + i, 1);
                return 0;
            }
            break;
        default:
            front_unknown_char(out, error, line, source + i, n);
            return 0;
        }
    }

    front_token_push(out, make_token(FT_EOF, line));
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Front syntax tree and values                                               */
/* ------------------------------------------------------------------------- */

typedef enum FExprKind {
    FE_NUM, FE_STR, FE_BOOL, FE_NULL, FE_VAR, FE_LIST,
    FE_UNARY, FE_BINARY, FE_CALL, FE_INDEX
} FExprKind;

typedef enum FBinOp {
    F_ADD, F_SUB, F_MUL, F_DIV, F_MOD,
    F_EQ, F_NE, F_LT, F_GT, F_LE, F_GE, F_AND, F_OR
} FBinOp;

typedef struct FExpr FExpr;
typedef struct FStmt FStmt;
typedef struct FBlock FBlock;
typedef struct FValue FValue;
typedef struct FNode FNode;
typedef struct FFunction FFunction;
typedef struct FEnv FEnv;

struct FExpr {
    FExprKind kind;
    unsigned long line;
    union {
        double number;
        struct { char *data; size_t len; } str;
        int boolean;
        struct { char *name; } var;
        struct { FExpr **items; size_t len; } list;
        struct { int negate; FExpr *inner; } unary;
        struct { FBinOp op; FExpr *left, *right; } binary;
        struct { FExpr *callee; FExpr **args; size_t argc; } call;
        struct { FExpr *target; FExpr *index; } index;
    } as;
};

typedef enum FStmtKind {
    FS_LET, FS_ASSIGN, FS_EXPR, FS_IF, FS_WHILE, FS_FN,
    FS_RETURN, FS_BREAK, FS_CONTINUE, FS_BLOCK
} FStmtKind;

struct FBlock { FStmt **items; size_t len; };

struct FStmt {
    FStmtKind kind;
    unsigned long line;
    union {
        struct { char *name; FExpr *value; } binding;
        struct { FExpr *value; } expression;
        struct { FExpr *condition; FBlock *then_block; FStmt *else_stmt; } ifx;
        struct { FExpr *condition; FBlock *body; } while_s;
        struct { char *name; char **params; size_t nparams; FBlock *body; } func;
        struct { FExpr *value; } ret;
        struct { FBlock *block; } block;
    } as;
};

typedef enum FValueKind {
    FV_NULL, FV_BOOL, FV_NUM, FV_STRING, FV_LIST, FV_FUNCTION, FV_NODE
} FValueKind;

struct FValue {
    FValueKind kind;
    union {
        int boolean;
        double number;
        struct { char *data; size_t len; } string;
        struct { FValue *items; size_t len; } list;
        FFunction *function;
        FNode *node;
    } as;
};

typedef struct FAttr {
    char *name;
    size_t name_len;
    char *value;
    size_t value_len;
} FAttr;

struct FNode {
    char *kind;
    size_t kind_len;
    char *text;
    size_t text_len;
    FAttr *attrs;
    size_t attrs_len;
    FNode **children;
    size_t children_len;
};

typedef struct FBinding {
    char *name;
    FValue value;
    struct FBinding *next;
} FBinding;

struct FEnv {
    FEnv *parent;
    FBinding *bindings;
};

typedef enum FNativeId {
    FN_LEN, FN_PUSH, FN_RANGE, FN_NODE, FN_STR, FN_TYPE, FN_MIN, FN_MAX
} FNativeId;

struct FFunction {
    int is_native;
    FNativeId native;
    char *name;       /* for native display */
    char **params;
    size_t nparams;
    FBlock *body;
    FEnv *env;
};

/* ------------------------------------------------------------------------- */
/* Front parser                                                               */
/* ------------------------------------------------------------------------- */

typedef struct FrontParser {
    FrontArena *arena;
    FrontToken *tokens;
    size_t count;
    size_t pos;
    GlyphError *error;
} FrontParser;

static const FrontToken *fpeek(FrontParser *p)
{
    return &p->tokens[p->pos];
}

static unsigned long fline(FrontParser *p)
{
    return fpeek(p)->line;
}

static const FrontToken *fbump(FrontParser *p)
{
    const FrontToken *token = &p->tokens[p->pos];
    if (p->pos + 1 < p->count)
        p->pos++;
    return token;
}

static void fdescribe(const FrontToken *token, GlyphBuf *out)
{
    switch (token->kind) {
    case FT_EOF: buf_puts(out, "end of input"); break;
    case FT_NUM: buf_puts(out, "number"); break;
    case FT_STR: buf_puts(out, "string"); break;
    case FT_IDENT: buf_printf(out, "identifier '%.*s'", (int)token->text_len, token->text); break;
    case FT_LET: buf_puts(out, "'let'"); break;
    case FT_IF: buf_puts(out, "'if'"); break;
    case FT_ELSE: buf_puts(out, "'else'"); break;
    case FT_WHILE: buf_puts(out, "'while'"); break;
    case FT_FN: buf_puts(out, "'fn'"); break;
    case FT_RETURN: buf_puts(out, "'return'"); break;
    case FT_BREAK: buf_puts(out, "'break'"); break;
    case FT_CONTINUE: buf_puts(out, "'continue'"); break;
    case FT_TRUE: buf_puts(out, "'true'"); break;
    case FT_FALSE: buf_puts(out, "'false'"); break;
    case FT_NULL: buf_puts(out, "'null'"); break;
    case FT_LPAREN: buf_puts(out, "'('"); break;
    case FT_RPAREN: buf_puts(out, "')'"); break;
    case FT_LBRACE: buf_puts(out, "'{'"); break;
    case FT_RBRACE: buf_puts(out, "'}'"); break;
    case FT_LBRACKET: buf_puts(out, "'['"); break;
    case FT_RBRACKET: buf_puts(out, "']'"); break;
    case FT_COMMA: buf_puts(out, "','"); break;
    case FT_SEMI: buf_puts(out, "';'"); break;
    case FT_DOT: buf_puts(out, "'.'"); break;
    case FT_PLUS: buf_puts(out, "'+'"); break;
    case FT_MINUS: buf_puts(out, "'-'"); break;
    case FT_STAR: buf_puts(out, "'*'"); break;
    case FT_SLASH: buf_puts(out, "'/'"); break;
    case FT_PERCENT: buf_puts(out, "'%'"); break;
    case FT_ASSIGN: buf_puts(out, "'='"); break;
    case FT_EQ: buf_puts(out, "'=='"); break;
    case FT_NE: buf_puts(out, "'!='"); break;
    case FT_LT: buf_puts(out, "'<'"); break;
    case FT_GT: buf_puts(out, "'>'"); break;
    case FT_LE: buf_puts(out, "'<='"); break;
    case FT_GE: buf_puts(out, "'>='"); break;
    case FT_NOT: buf_puts(out, "'!'"); break;
    case FT_AND: buf_puts(out, "'&&'"); break;
    case FT_OR: buf_puts(out, "'||'"); break;
    }
}

static void fparser_expected(FrontParser *p, const char *what)
{
    if (!p->error->msg)
        set_error(p->error, fline(p), "expected %s", what);
}

static int fexpect(FrontParser *p, FTokKind kind, const char *what)
{
    if (fpeek(p)->kind == kind) {
        fbump(p);
        return 1;
    }
    fparser_expected(p, what);
    return 0;
}

static FExpr *fnew_expr(FrontParser *p, FExprKind kind, unsigned long line)
{
    FExpr *expr = front_alloc(p->arena, sizeof(*expr));
    expr->kind = kind;
    expr->line = line;
    return expr;
}

static FStmt *fnew_stmt(FrontParser *p, FStmtKind kind, unsigned long line)
{
    FStmt *stmt = front_alloc(p->arena, sizeof(*stmt));
    stmt->kind = kind;
    stmt->line = line;
    return stmt;
}

static FBlock *fnew_block(FrontParser *p)
{
    return front_alloc(p->arena, sizeof(FBlock));
}

static char *fcopystr(FrontParser *p, const char *data, size_t len)
{
    return front_strndup(p->arena, data, len);
}

static FExpr *fparse_expr(FrontParser *p);
static FStmt *fparse_stmt(FrontParser *p);
static FBlock *fparse_block(FrontParser *p);
static FStmt *fparse_if(FrontParser *p);

static FExpr *fparse_primary(FrontParser *p)
{
    const FrontToken *token = fpeek(p);
    unsigned long line = token->line;
    switch (token->kind) {
    case FT_NUM: {
        fbump(p);
        FExpr *expr = fnew_expr(p, FE_NUM, line);
        expr->as.number = token->number;
        return expr;
    }
    case FT_STR: {
        fbump(p);
        FExpr *expr = fnew_expr(p, FE_STR, line);
        expr->as.str.data = fcopystr(p, token->text, token->text_len);
        expr->as.str.len = token->text_len;
        return expr;
    }
    case FT_TRUE:
    case FT_FALSE: {
        fbump(p);
        FExpr *expr = fnew_expr(p, FE_BOOL, line);
        expr->as.boolean = token->kind == FT_TRUE;
        return expr;
    }
    case FT_NULL:
        fbump(p);
        return fnew_expr(p, FE_NULL, line);
    case FT_IDENT: {
        fbump(p);
        FExpr *expr = fnew_expr(p, FE_VAR, line);
        expr->as.var.name = fcopystr(p, token->text, token->text_len);
        return expr;
    }
    case FT_LPAREN: {
        fbump(p);
        FExpr *expr = fparse_expr(p);
        if (!expr)
            return NULL;
        if (!fexpect(p, FT_RPAREN, "')'"))
            return NULL;
        return expr;
    }
    case FT_LBRACKET: {
        fbump(p);
        FExpr *expr = fnew_expr(p, FE_LIST, line);
        size_t len = 0, cap = 0;
        FExpr **items = NULL;
        for (;;) {
            if (fpeek(p)->kind == FT_RBRACKET) {
                fbump(p);
                break;
            }
            FExpr *item = fparse_expr(p);
            if (!item) {
                free(items);
                return NULL;
            }
            if (len == cap) {
                size_t new_cap = cap ? cap * 2 : 8;
                FExpr **grown = realloc(items, new_cap * sizeof(*grown));
                if (!grown) {
                    fputs("glyph front: out of memory\n", stderr);
                    exit(1);
                }
                items = grown;
                cap = new_cap;
            }
            items[len++] = item;
            if (fpeek(p)->kind == FT_COMMA) {
                fbump(p);
                continue;
            }
            if (fpeek(p)->kind != FT_RBRACKET) {
                fparser_expected(p, "']' or ','");
                free(items);
                return NULL;
            }
        }
        if (len) {
            expr->as.list.items = front_alloc(p->arena, len * sizeof(*items));
            memcpy(expr->as.list.items, items, len * sizeof(*items));
        }
        expr->as.list.len = len;
        free(items);
        return expr;
    }
    default:
        if (!p->error->msg) {
            GlyphBuf buf;
            buf_init(&buf);
            buf_puts(&buf, "expected expression, found ");
            fdescribe(token, &buf);
            set_error(p->error, line, "%s", buf.data ? buf.data : "expected expression");
            buf_free(&buf);
        }
        return NULL;
    }
}

static FExpr *fparse_postfix(FrontParser *p)
{
    FExpr *expr = fparse_primary(p);
    if (!expr)
        return NULL;
    for (;;) {
        if (fpeek(p)->kind == FT_LPAREN) {
            unsigned long line = fpeek(p)->line;
            fbump(p);
            size_t argc = 0, cap = 0;
            FExpr **args = NULL;
            for (;;) {
                if (fpeek(p)->kind == FT_RPAREN) {
                    fbump(p);
                    break;
                }
                FExpr *arg = fparse_expr(p);
                if (!arg) {
                    free(args);
                    return NULL;
                }
                if (argc == cap) {
                    size_t new_cap = cap ? cap * 2 : 4;
                    FExpr **grown = realloc(args, new_cap * sizeof(*grown));
                    if (!grown) {
                        fputs("glyph front: out of memory\n", stderr);
                        exit(1);
                    }
                    args = grown;
                    cap = new_cap;
                }
                args[argc++] = arg;
                if (fpeek(p)->kind == FT_COMMA) {
                    fbump(p);
                    continue;
                }
                if (fpeek(p)->kind != FT_RPAREN) {
                    fparser_expected(p, "')' or ','");
                    free(args);
                    return NULL;
                }
            }
            FExpr *call = fnew_expr(p, FE_CALL, line);
            call->as.call.callee = expr;
            if (argc) {
                call->as.call.args = front_alloc(p->arena, argc * sizeof(*args));
                memcpy(call->as.call.args, args, argc * sizeof(*args));
            }
            call->as.call.argc = argc;
            free(args);
            expr = call;
        } else if (fpeek(p)->kind == FT_LBRACKET) {
            unsigned long line = fpeek(p)->line;
            fbump(p);
            FExpr *index = fparse_expr(p);
            if (!index)
                return NULL;
            if (!fexpect(p, FT_RBRACKET, "']'"))
                return NULL;
            FExpr *node = fnew_expr(p, FE_INDEX, line);
            node->as.index.target = expr;
            node->as.index.index = index;
            expr = node;
        } else {
            break;
        }
    }
    return expr;
}

static FExpr *fparse_unary(FrontParser *p)
{
    if (fpeek(p)->kind == FT_MINUS || fpeek(p)->kind == FT_NOT) {
        unsigned long line = fpeek(p)->line;
        FTokKind op = fbump(p)->kind;
        FExpr *inner = fparse_unary(p);
        if (!inner)
            return NULL;
        FExpr *expr = fnew_expr(p, FE_UNARY, line);
        expr->as.unary.negate = op == FT_MINUS;
        expr->as.unary.inner = inner;
        return expr;
    }
    return fparse_postfix(p);
}

static FExpr *fparse_mul(FrontParser *p)
{
    FExpr *left = fparse_unary(p);
    if (!left)
        return NULL;
    while (fpeek(p)->kind == FT_STAR || fpeek(p)->kind == FT_SLASH ||
           fpeek(p)->kind == FT_PERCENT) {
        const FrontToken *op = fbump(p);
        FExpr *right = fparse_unary(p);
        if (!right)
            return NULL;
        FExpr *expr = fnew_expr(p, FE_BINARY, op->line);
        expr->as.binary.op = op->kind == FT_STAR ? F_MUL :
                             op->kind == FT_SLASH ? F_DIV : F_MOD;
        expr->as.binary.left = left;
        expr->as.binary.right = right;
        left = expr;
    }
    return left;
}

static FExpr *fparse_add(FrontParser *p)
{
    FExpr *left = fparse_mul(p);
    if (!left)
        return NULL;
    while (fpeek(p)->kind == FT_PLUS || fpeek(p)->kind == FT_MINUS) {
        const FrontToken *op = fbump(p);
        FExpr *right = fparse_mul(p);
        if (!right)
            return NULL;
        FExpr *expr = fnew_expr(p, FE_BINARY, op->line);
        expr->as.binary.op = op->kind == FT_PLUS ? F_ADD : F_SUB;
        expr->as.binary.left = left;
        expr->as.binary.right = right;
        left = expr;
    }
    return left;
}

static FExpr *fparse_compare(FrontParser *p)
{
    FExpr *left = fparse_add(p);
    if (!left)
        return NULL;
    while (fpeek(p)->kind == FT_LT || fpeek(p)->kind == FT_GT ||
           fpeek(p)->kind == FT_LE || fpeek(p)->kind == FT_GE) {
        const FrontToken *op = fbump(p);
        FExpr *right = fparse_add(p);
        if (!right)
            return NULL;
        FExpr *expr = fnew_expr(p, FE_BINARY, op->line);
        expr->as.binary.op = op->kind == FT_LT ? F_LT :
                             op->kind == FT_GT ? F_GT :
                             op->kind == FT_LE ? F_LE : F_GE;
        expr->as.binary.left = left;
        expr->as.binary.right = right;
        left = expr;
    }
    return left;
}

static FExpr *fparse_equality(FrontParser *p)
{
    FExpr *left = fparse_compare(p);
    if (!left)
        return NULL;
    while (fpeek(p)->kind == FT_EQ || fpeek(p)->kind == FT_NE) {
        const FrontToken *op = fbump(p);
        FExpr *right = fparse_compare(p);
        if (!right)
            return NULL;
        FExpr *expr = fnew_expr(p, FE_BINARY, op->line);
        expr->as.binary.op = op->kind == FT_EQ ? F_EQ : F_NE;
        expr->as.binary.left = left;
        expr->as.binary.right = right;
        left = expr;
    }
    return left;
}

static FExpr *fparse_and(FrontParser *p)
{
    FExpr *left = fparse_equality(p);
    if (!left)
        return NULL;
    while (fpeek(p)->kind == FT_AND) {
        const FrontToken *op = fbump(p);
        FExpr *right = fparse_equality(p);
        if (!right)
            return NULL;
        FExpr *expr = fnew_expr(p, FE_BINARY, op->line);
        expr->as.binary.op = F_AND;
        expr->as.binary.left = left;
        expr->as.binary.right = right;
        left = expr;
    }
    return left;
}

static FExpr *fparse_expr(FrontParser *p)
{
    FExpr *left = fparse_and(p);
    if (!left)
        return NULL;
    while (fpeek(p)->kind == FT_OR) {
        const FrontToken *op = fbump(p);
        FExpr *right = fparse_and(p);
        if (!right)
            return NULL;
        FExpr *expr = fnew_expr(p, FE_BINARY, op->line);
        expr->as.binary.op = F_OR;
        expr->as.binary.left = left;
        expr->as.binary.right = right;
        left = expr;
    }
    return left;
}

static void fpush_stmt(FrontArena *arena, FStmt ***items, size_t *len,
                       size_t *cap, FStmt *stmt)
{
    (void)arena;
    if (*len == *cap) {
        size_t new_cap = *cap ? *cap * 2 : 8;
        FStmt **grown = realloc(*items, new_cap * sizeof(**items));
        if (!grown) {
            fputs("glyph front: out of memory\n", stderr);
            exit(1);
        }
        *items = grown;
        *cap = new_cap;
    }
    (*items)[(*len)++] = stmt;
}

static FBlock *fparse_block(FrontParser *p)
{
    if (!fexpect(p, FT_LBRACE, "'{'"))
        return NULL;
    FStmt **items = NULL;
    size_t len = 0, cap = 0;
    for (;;) {
        while (fpeek(p)->kind == FT_SEMI)
            fbump(p);
        if (fpeek(p)->kind == FT_RBRACE) {
            fbump(p);
            break;
        }
        if (fpeek(p)->kind == FT_EOF) {
            set_error(p->error, fline(p), "unterminated block");
            free(items);
            return NULL;
        }
        FStmt *stmt = fparse_stmt(p);
        if (!stmt) {
            free(items);
            return NULL;
        }
        fpush_stmt(p->arena, &items, &len, &cap, stmt);
    }
    FBlock *block = fnew_block(p);
    if (len) {
        block->items = front_alloc(p->arena, len * sizeof(*items));
        memcpy(block->items, items, len * sizeof(*items));
    }
    block->len = len;
    free(items);
    return block;
}

static FStmt *fparse_if(FrontParser *p)
{
    unsigned long line = fline(p);
    fbump(p); /* if */
    if (!fexpect(p, FT_LPAREN, "'('"))
        return NULL;
    FExpr *condition = fparse_expr(p);
    if (!condition)
        return NULL;
    if (!fexpect(p, FT_RPAREN, "')'"))
        return NULL;
    FBlock *then_block = fparse_block(p);
    if (!then_block)
        return NULL;
    FStmt *stmt = fnew_stmt(p, FS_IF, line);
    stmt->as.ifx.condition = condition;
    stmt->as.ifx.then_block = then_block;
    if (fpeek(p)->kind == FT_ELSE) {
        fbump(p);
        if (fpeek(p)->kind == FT_IF) {
            stmt->as.ifx.else_stmt = fparse_if(p);
            if (!stmt->as.ifx.else_stmt)
                return NULL;
        } else {
            FBlock *else_block = fparse_block(p);
            if (!else_block)
                return NULL;
            FStmt *wrapped = fnew_stmt(p, FS_BLOCK, line);
            wrapped->as.block.block = else_block;
            stmt->as.ifx.else_stmt = wrapped;
        }
    }
    return stmt;
}

static FStmt *fparse_stmt(FrontParser *p)
{
    const FrontToken *token = fpeek(p);
    unsigned long line = token->line;
    switch (token->kind) {
    case FT_LET: {
        fbump(p);
        const FrontToken *name = fpeek(p);
        if (name->kind != FT_IDENT) {
            fparser_expected(p, "variable name");
            return NULL;
        }
        fbump(p);
        if (!fexpect(p, FT_ASSIGN, "'='"))
            return NULL;
        FExpr *value = fparse_expr(p);
        if (!value)
            return NULL;
        if (!fexpect(p, FT_SEMI, "';'"))
            return NULL;
        FStmt *stmt = fnew_stmt(p, FS_LET, line);
        stmt->as.binding.name = fcopystr(p, name->text, name->text_len);
        stmt->as.binding.value = value;
        return stmt;
    }
    case FT_IF:
        return fparse_if(p);
    case FT_WHILE: {
        fbump(p);
        if (!fexpect(p, FT_LPAREN, "'('"))
            return NULL;
        FExpr *condition = fparse_expr(p);
        if (!condition)
            return NULL;
        if (!fexpect(p, FT_RPAREN, "')'"))
            return NULL;
        FBlock *body = fparse_block(p);
        if (!body)
            return NULL;
        FStmt *stmt = fnew_stmt(p, FS_WHILE, line);
        stmt->as.while_s.condition = condition;
        stmt->as.while_s.body = body;
        return stmt;
    }
    case FT_FN: {
        fbump(p);
        const FrontToken *name = fpeek(p);
        if (name->kind != FT_IDENT) {
            fparser_expected(p, "function name");
            return NULL;
        }
        fbump(p);
        if (!fexpect(p, FT_LPAREN, "'('"))
            return NULL;
        char **params = NULL;
        size_t nparams = 0, cap = 0;
        if (fpeek(p)->kind != FT_RPAREN) {
            for (;;) {
                const FrontToken *param = fpeek(p);
                if (param->kind != FT_IDENT) {
                    fparser_expected(p, "parameter name");
                    free(params);
                    return NULL;
                }
                fbump(p);
                if (nparams == cap) {
                    size_t new_cap = cap ? cap * 2 : 4;
                    char **grown = realloc(params, new_cap * sizeof(*grown));
                    if (!grown) {
                        fputs("glyph front: out of memory\n", stderr);
                        exit(1);
                    }
                    params = grown;
                    cap = new_cap;
                }
                params[nparams++] = fcopystr(p, param->text, param->text_len);
                if (fpeek(p)->kind == FT_COMMA) {
                    fbump(p);
                    if (fpeek(p)->kind == FT_RPAREN)
                        break;
                    continue;
                }
                break;
            }
        }
        if (!fexpect(p, FT_RPAREN, "')'")) {
            free(params);
            return NULL;
        }
        FBlock *body = fparse_block(p);
        if (!body) {
            free(params);
            return NULL;
        }
        FStmt *stmt = fnew_stmt(p, FS_FN, line);
        stmt->as.func.name = fcopystr(p, name->text, name->text_len);
        if (nparams) {
            stmt->as.func.params = front_alloc(p->arena, nparams * sizeof(*params));
            memcpy(stmt->as.func.params, params, nparams * sizeof(*params));
        }
        stmt->as.func.nparams = nparams;
        stmt->as.func.body = body;
        free(params);
        return stmt;
    }
    case FT_RETURN: {
        fbump(p);
        FExpr *value = fparse_expr(p);
        if (!value)
            return NULL;
        if (!fexpect(p, FT_SEMI, "';'"))
            return NULL;
        FStmt *stmt = fnew_stmt(p, FS_RETURN, line);
        stmt->as.ret.value = value;
        return stmt;
    }
    case FT_BREAK:
    case FT_CONTINUE: {
        FTokKind kind = fbump(p)->kind;
        if (!fexpect(p, FT_SEMI, "';'"))
            return NULL;
        return fnew_stmt(p, kind == FT_BREAK ? FS_BREAK : FS_CONTINUE, line);
    }
    default: {
        /* assignment (identifier '=' expr ';') or expression statement */
        if (token->kind == FT_IDENT &&
            p->pos + 1 < p->count &&
            p->tokens[p->pos + 1].kind == FT_ASSIGN) {
            fbump(p);
            fbump(p);
            FExpr *value = fparse_expr(p);
            if (!value)
                return NULL;
            if (!fexpect(p, FT_SEMI, "';'"))
                return NULL;
            FStmt *stmt = fnew_stmt(p, FS_ASSIGN, line);
            stmt->as.binding.name = fcopystr(p, token->text, token->text_len);
            stmt->as.binding.value = value;
            return stmt;
        }
        FExpr *value = fparse_expr(p);
        if (!value)
            return NULL;
        if (!fexpect(p, FT_SEMI, "';'"))
            return NULL;
        FStmt *stmt = fnew_stmt(p, FS_EXPR, line);
        stmt->as.expression.value = value;
        return stmt;
    }
    }
}

static FBlock *fparse_program(FrontParser *p)
{
    FStmt **items = NULL;
    size_t len = 0, cap = 0;
    for (;;) {
        while (fpeek(p)->kind == FT_SEMI)
            fbump(p);
        if (fpeek(p)->kind == FT_EOF)
            break;
        FStmt *stmt = fparse_stmt(p);
        if (!stmt) {
            free(items);
            return NULL;
        }
        fpush_stmt(p->arena, &items, &len, &cap, stmt);
    }
    FBlock *block = fnew_block(p);
    if (len) {
        block->items = front_alloc(p->arena, len * sizeof(*items));
        memcpy(block->items, items, len * sizeof(*items));
    }
    block->len = len;
    free(items);
    return block;
}

/* ------------------------------------------------------------------------- */
/* Front evaluator                                                            */
/* ------------------------------------------------------------------------- */

typedef enum FFlowKind { FF_NORMAL, FF_RETURN, FF_BREAK, FF_CONTINUE } FFlowKind;
typedef struct FFlow { FFlowKind kind; FValue value; } FFlow;

typedef struct FrontRun {
    FrontArena arena;
    GlyphError *error;
    FEnv *builtin_env;
    unsigned steps;
    unsigned loop_depth;
    unsigned call_depth;
} FrontRun;

static FValue fv_null(void)
{
    FValue value;
    memset(&value, 0, sizeof(value));
    value.kind = FV_NULL;
    return value;
}

static FValue fv_bool(int b)
{
    FValue value;
    memset(&value, 0, sizeof(value));
    value.kind = FV_BOOL;
    value.as.boolean = b != 0;
    return value;
}

static FValue fv_num(double n)
{
    FValue value;
    memset(&value, 0, sizeof(value));
    value.kind = FV_NUM;
    value.as.number = n;
    return value;
}

static FValue fv_str(FrontRun *run, const char *data, size_t len);
static FValue fv_list(FrontRun *run, FValue *items, size_t len)
{
    (void)run;
    FValue value;
    memset(&value, 0, sizeof(value));
    value.kind = FV_LIST;
    if (len) {
        value.as.list.items = front_alloc(&run->arena, len * sizeof(*items));
        memcpy(value.as.list.items, items, len * sizeof(*items));
    }
    value.as.list.len = len;
    return value;
}

static FValue fv_str(FrontRun *run, const char *data, size_t len)
{
    FValue value;
    memset(&value, 0, sizeof(value));
    value.kind = FV_STRING;
    value.as.string.data = front_strndup(&run->arena, data, len);
    value.as.string.len = len;
    return value;
}

static const char *fvalue_type(FValue value)
{
    switch (value.kind) {
    case FV_NULL: return "null";
    case FV_BOOL: return "boolean";
    case FV_NUM: return "number";
    case FV_STRING: return "string";
    case FV_LIST: return "list";
    case FV_FUNCTION: return "function";
    case FV_NODE: return "node";
    }
    return "value";
}

static void frt_error(FrontRun *run, unsigned long line, const char *fmt, ...)
{
    if (run->error->msg)
        return;
    va_list ap, copy;
    va_start(ap, fmt);
    va_copy(copy, ap);
    int n = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    char *message = malloc((size_t)n + 1);
    if (!message) {
        va_end(ap);
        fputs("glyph front: out of memory\n", stderr);
        exit(1);
    }
    vsnprintf(message, (size_t)n + 1, fmt, ap);
    va_end(ap);
    run->error->line = line;
    run->error->msg = message;
}

static void ftick(FrontRun *run, unsigned long line)
{
    run->steps++;
    if (run->steps > FRONT_STEP_LIMIT && !run->error->msg)
        frt_error(run, line, "evaluation limit exceeded (2000000 steps)");
}

static FEnv *fenv_new(FrontRun *run, FEnv *parent)
{
    FEnv *env = front_alloc(&run->arena, sizeof(*env));
    env->parent = parent;
    return env;
}

static int fenv_lookup(FEnv *env, const char *name, FValue *out)
{
    for (FEnv *scope = env; scope; scope = scope->parent) {
        for (FBinding *b = scope->bindings; b; b = b->next) {
            if (strcmp(b->name, name) == 0) {
                *out = b->value;
                return 1;
            }
        }
    }
    return 0;
}

static void fenv_define(FrontRun *run, FEnv *env, const char *name, FValue value)
{
    for (FBinding *b = env->bindings; b; b = b->next) {
        if (strcmp(b->name, name) == 0) {
            b->value = value;
            return;
        }
    }
    FBinding *binding = front_alloc(&run->arena, sizeof(*binding));
    binding->name = front_strndup(&run->arena, name, strlen(name));
    binding->value = value;
    binding->next = env->bindings;
    env->bindings = binding;
}

static int fenv_assign(FrontRun *run, FEnv *env, const char *name, FValue value)
{
    for (FEnv *scope = env; scope; scope = scope->parent) {
        for (FBinding *b = scope->bindings; b; b = b->next) {
            if (strcmp(b->name, name) == 0) {
                b->value = value;
                (void)run;
                return 1;
            }
        }
    }
    return 0;
}

static FValue fvalue_from_string(const char *data, size_t len)
{
    FValue value;
    memset(&value, 0, sizeof(value));
    value.kind = FV_STRING;
    value.as.string.data = (char *)data;
    value.as.string.len = len;
    return value;
}

/* ------------------------------------------------------------------------- */
/* Front value operations                                                     */
/* ------------------------------------------------------------------------- */

static void fvalue_display(GlyphBuf *out, FValue value, int nested);
static int fvalue_equal(FValue a, FValue b);
static int fnode_equal(FNode *a, FNode *b);

static void fappend_quoted(GlyphBuf *out, const char *data, size_t len)
{
    buf_putc(out, '"');
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)data[i];
        switch (c) {
        case '\\': buf_puts(out, "\\\\"); break;
        case '"': buf_puts(out, "\\\""); break;
        case '\n': buf_puts(out, "\\n"); break;
        case '\t': buf_puts(out, "\\t"); break;
        case '\r': buf_puts(out, "\\r"); break;
        case '\0': buf_puts(out, "\\0"); break;
        default: buf_putc(out, (char)c); break;
        }
    }
    buf_putc(out, '"');
}

static void fvalue_display(GlyphBuf *out, FValue value, int nested)
{
    (void)nested;
    switch (value.kind) {
    case FV_NULL: buf_puts(out, "null"); break;
    case FV_BOOL: buf_puts(out, value.as.boolean ? "true" : "false"); break;
    case FV_NUM: format_number(out, value.as.number); break;
    case FV_STRING: buf_append(out, value.as.string.data, value.as.string.len); break;
    case FV_LIST:
        buf_putc(out, '[');
        for (size_t i = 0; i < value.as.list.len; i++) {
            if (i)
                buf_puts(out, ", ");
            fvalue_display(out, value.as.list.items[i], 1);
        }
        buf_putc(out, ']');
        break;
    case FV_FUNCTION:
        if (value.as.function->is_native) {
            buf_puts(out, "<native ");
            buf_puts(out, value.as.function->name);
            buf_putc(out, '>');
        } else {
            buf_puts(out, "<function>");
        }
        break;
    case FV_NODE:
        buf_putc(out, '<');
        buf_append(out, value.as.node->kind, value.as.node->kind_len);
        buf_putc(out, '>');
        break;
    }
}

static int fnode_equal(FNode *a, FNode *b)
{
    if (a == b)
        return 1;
    if (!a || !b || a->kind_len != b->kind_len ||
        memcmp(a->kind, b->kind, a->kind_len) != 0 ||
        a->text_len != b->text_len ||
        memcmp(a->text, b->text, a->text_len) != 0 ||
        a->attrs_len != b->attrs_len || a->children_len != b->children_len)
        return 0;
    for (size_t i = 0; i < a->attrs_len; i++) {
        if (a->attrs[i].name_len != b->attrs[i].name_len ||
            memcmp(a->attrs[i].name, b->attrs[i].name, a->attrs[i].name_len) != 0 ||
            a->attrs[i].value_len != b->attrs[i].value_len ||
            memcmp(a->attrs[i].value, b->attrs[i].value, a->attrs[i].value_len) != 0)
            return 0;
    }
    for (size_t i = 0; i < a->children_len; i++)
        if (!fnode_equal(a->children[i], b->children[i]))
            return 0;
    return 1;
}

static int fvalue_equal(FValue a, FValue b)
{
    if (a.kind != b.kind)
        return 0;
    switch (a.kind) {
    case FV_NULL: return 1;
    case FV_BOOL: return a.as.boolean == b.as.boolean;
    case FV_NUM: return a.as.number == b.as.number;
    case FV_STRING:
        return a.as.string.len == b.as.string.len &&
               memcmp(a.as.string.data, b.as.string.data, a.as.string.len) == 0;
    case FV_LIST:
        if (a.as.list.len != b.as.list.len) return 0;
        for (size_t i = 0; i < a.as.list.len; i++)
            if (!fvalue_equal(a.as.list.items[i], b.as.list.items[i])) return 0;
        return 1;
    case FV_FUNCTION: return a.as.function == b.as.function;
    case FV_NODE: return fnode_equal(a.as.node, b.as.node);
    }
    return 0;
}

static int ftruthy(FValue value)
{
    switch (value.kind) {
    case FV_NULL: return 0;
    case FV_BOOL: return value.as.boolean;
    case FV_NUM: return value.as.number != 0.0;
    case FV_STRING: return value.as.string.len != 0;
    case FV_LIST: return value.as.list.len != 0;
    case FV_FUNCTION:
    case FV_NODE:
        return 1;
    }
    return 0;
}

/* string scalar length/index helpers: indexes count Unicode code points */
static size_t fstring_char_count(const char *data, size_t len)
{
    size_t count = 0, i = 0;
    while (i < len) {
        size_t n = glyph_utf8_sequence((const unsigned char *)data + i, len - i, NULL);
        if (n == 0) n = 1;
        i += n;
        count++;
    }
    return count;
}

static int fstring_char_at(const char *data, size_t len, size_t index,
                           const char **start, size_t *char_len)
{
    size_t count = 0, i = 0;
    while (i < len) {
        size_t n = glyph_utf8_sequence((const unsigned char *)data + i, len - i, NULL);
        if (n == 0) n = 1;
        if (count == index) {
            *start = data + i;
            *char_len = n;
            return 1;
        }
        i += n;
        count++;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Front builtins                                                             */
/* ------------------------------------------------------------------------- */

static FValue fnative_value(FrontRun *run, const char *name, FNativeId id)
{
    FFunction *function = front_alloc(&run->arena, sizeof(*function));
    function->is_native = 1;
    function->native = id;
    function->name = front_strndup(&run->arena, name, strlen(name));
    FValue value;
    memset(&value, 0, sizeof(value));
    value.kind = FV_FUNCTION;
    value.as.function = function;
    return value;
}

static void finstall_builtin(FrontRun *run, const char *name, FNativeId id)
{
    fenv_define(run, run->builtin_env, name, fnative_value(run, name, id));
}

static int fcheck_arity(FrontRun *run, const char *name, size_t got, size_t want,
                        unsigned long line)
{
    if (got != want) {
        frt_error(run, line, "%s() expects %zu argument(s), received %zu",
               name, want, got);
        return 0;
    }
    return 1;
}

static FValue fcall_native(FrontRun *run, FFunction *function,
                           FValue *args, size_t argc, unsigned long line)
{
    const char *name = function->name;
    switch (function->native) {
    case FN_LEN: {
        if (!fcheck_arity(run, name, argc, 1, line)) return fv_null();
        FValue arg = args[0];
        if (arg.kind == FV_LIST)
            return fv_num((double)arg.as.list.len);
        if (arg.kind == FV_STRING)
            return fv_num((double)fstring_char_count(arg.as.string.data,
                                                      arg.as.string.len));
        frt_error(run, line, "len() cannot measure %s", fvalue_type(arg));
        return fv_null();
    }
    case FN_PUSH: {
        if (!fcheck_arity(run, name, argc, 2, line)) return fv_null();
        if (args[0].kind != FV_LIST) {
            frt_error(run, line, "push() needs a list, found %s",
                   fvalue_type(args[0]));
            return fv_null();
        }
        size_t len = args[0].as.list.len;
        FValue *items = front_alloc(&run->arena, (len + 1) * sizeof(*items));
        if (len)
            memcpy(items, args[0].as.list.items, len * sizeof(*items));
        items[len] = args[1];
        FValue value;
        memset(&value, 0, sizeof(value));
        value.kind = FV_LIST;
        value.as.list.items = items;
        value.as.list.len = len + 1;
        return value;
    }
    case FN_RANGE: {
        if (!fcheck_arity(run, name, argc, 1, line)) return fv_null();
        FValue arg = args[0];
        if (arg.kind != FV_NUM || !isfinite(arg.as.number) ||
            trunc(arg.as.number) != arg.as.number || arg.as.number < 0.0) {
            frt_error(run, line, "range() needs a non-negative integer");
            return fv_null();
        }
        if (arg.as.number > FRONT_RANGE_LIMIT) {
            frt_error(run, line, "range() is limited to 1000000 items");
            return fv_null();
        }
        size_t len = (size_t)arg.as.number;
        FValue *items = len ? front_alloc(&run->arena, len * sizeof(*items)) : NULL;
        for (size_t i = 0; i < len; i++)
            items[i] = fv_num((double)i);
        FValue value;
        memset(&value, 0, sizeof(value));
        value.kind = FV_LIST;
        value.as.list.items = items;
        value.as.list.len = len;
        return value;
    }
    case FN_NODE: {
        if (!fcheck_arity(run, name, argc, 4, line)) return fv_null();
        if (args[0].kind != FV_STRING) {
            frt_error(run, line, "node kind must be a string, found %s",
                   fvalue_type(args[0]));
            return fv_null();
        }
        if (args[1].kind != FV_STRING) {
            frt_error(run, line, "node text must be a string, found %s",
                   fvalue_type(args[1]));
            return fv_null();
        }
        if (args[2].kind != FV_LIST) {
            frt_error(run, line, "node attrs must be a list, found %s",
                   fvalue_type(args[2]));
            return fv_null();
        }
        if (args[3].kind != FV_LIST) {
            frt_error(run, line, "node children must be a list, found %s",
                   fvalue_type(args[3]));
            return fv_null();
        }
        FNode *node = front_alloc(&run->arena, sizeof(*node));
        node->kind = front_strndup(&run->arena, args[0].as.string.data,
                                   args[0].as.string.len);
        node->kind_len = args[0].as.string.len;
        node->text = front_strndup(&run->arena, args[1].as.string.data,
                                   args[1].as.string.len);
        node->text_len = args[1].as.string.len;

        size_t attr_count = args[2].as.list.len;
        if (attr_count) {
            node->attrs = front_alloc(&run->arena, attr_count * sizeof(FAttr));
            for (size_t i = 0; i < attr_count; i++) {
                FValue pair = args[2].as.list.items[i];
                if (pair.kind != FV_LIST || pair.as.list.len != 2) {
                    frt_error(run, line, "node attr must be a two-item list");
                    return fv_null();
                }
                FValue key = pair.as.list.items[0];
                if (key.kind != FV_STRING) {
                    frt_error(run, line, "attr name must be a string, found %s",
                           fvalue_type(key));
                    return fv_null();
                }
                GlyphBuf value_buf;
                buf_init(&value_buf);
                fvalue_display(&value_buf, pair.as.list.items[1], 0);
                node->attrs[i].name = front_strndup(&run->arena, key.as.string.data,
                                                    key.as.string.len);
                node->attrs[i].name_len = key.as.string.len;
                node->attrs[i].value_len = value_buf.len;
                node->attrs[i].value = front_strndup(&run->arena,
                                                      value_buf.data ? value_buf.data : "",
                                                      value_buf.len);
                buf_free(&value_buf);
            }
            node->attrs_len = attr_count;
        }

        size_t child_count = args[3].as.list.len;
        if (child_count) {
            node->children = front_alloc(&run->arena,
                                         child_count * sizeof(FNode *));
            for (size_t i = 0; i < child_count; i++) {
                FValue child = args[3].as.list.items[i];
                if (child.kind != FV_NODE) {
                    frt_error(run, line, "node children must be nodes, found %s",
                           fvalue_type(child));
                    return fv_null();
                }
                node->children[i] = child.as.node;
            }
            node->children_len = child_count;
        }
        FValue value;
        memset(&value, 0, sizeof(value));
        value.kind = FV_NODE;
        value.as.node = node;
        return value;
    }
    case FN_STR: {
        if (!fcheck_arity(run, name, argc, 1, line)) return fv_null();
        if (args[0].kind == FV_NODE) {
            GlyphBuf buf;
            buf_init(&buf);
            buf_putc(&buf, '<');
            buf_append(&buf, args[0].as.node->kind, args[0].as.node->kind_len);
            buf_putc(&buf, '>');
            FValue value = fv_str(run, buf.data ? buf.data : "", buf.len);
            buf_free(&buf);
            return value;
        }
        GlyphBuf buf;
        buf_init(&buf);
        fvalue_display(&buf, args[0], 0);
        FValue value = fv_str(run, buf.data ? buf.data : "", buf.len);
        buf_free(&buf);
        return value;
    }
    case FN_TYPE: {
        if (!fcheck_arity(run, name, argc, 1, line)) return fv_null();
        const char *type = fvalue_type(args[0]);
        return fv_str(run, type, strlen(type));
    }
    case FN_MIN:
    case FN_MAX: {
        if (!fcheck_arity(run, name, argc, 2, line)) return fv_null();
        if (args[0].kind != FV_NUM || args[1].kind != FV_NUM) {
            frt_error(run, line, "%s() needs two numbers", name);
            return fv_null();
        }
        double a = args[0].as.number, b = args[1].as.number;
        if (function->native == FN_MIN)
            return fv_num(a <= b ? a : b);
        return fv_num(a >= b ? a : b);
    }
    }
    frt_error(run, line, "unknown builtin");
    return fv_null();
}

/* ------------------------------------------------------------------------- */
/* Front evaluator                                                            */
/* ------------------------------------------------------------------------- */

static int feval(FrontRun *run, FExpr *expr, FEnv *env, FValue *out);
static int fexec_stmt(FrontRun *run, FStmt *stmt, FEnv *env, FFlow *out);
static int fexec_block(FrontRun *run, FBlock *block, FEnv *env, int create_scope,
                       FFlow *out);
static FValue fcall_function(FrontRun *run, FFunction *function,
                             FValue *args, size_t argc, unsigned long line);

static FValue fcall_function(FrontRun *run, FFunction *function,
                             FValue *args, size_t argc, unsigned long line)
{
    if (function->is_native)
        return fcall_native(run, function, args, argc, line);
    if (argc != function->nparams) {
        frt_error(run, line, "function expects %zu argument(s), received %zu",
                  function->nparams, argc);
        return fv_null();
    }
    if (run->call_depth >= FRONT_CALL_DEPTH_LIMIT) {
        frt_error(run, line,
                  "call depth limit exceeded (512); possible runaway recursion");
        return fv_null();
    }
    run->call_depth++;
    FEnv *call_env = fenv_new(run, function->env);
    for (size_t i = 0; i < function->nparams; i++)
        fenv_define(run, call_env, function->params[i], args[i]);
    unsigned saved_loop_depth = run->loop_depth;
    run->loop_depth = 0;
    FFlow flow;
    if (!fexec_block(run, function->body, call_env, 0, &flow)) {
        run->loop_depth = saved_loop_depth;
        run->call_depth--;
        return fv_null();
    }
    run->loop_depth = saved_loop_depth;
    run->call_depth--;
    return flow.kind == FF_RETURN || flow.kind == FF_NORMAL
               ? flow.value : fv_null();
}

static int feval(FrontRun *run, FExpr *expr, FEnv *env, FValue *out)
{
    ftick(run, expr->line);
    if (run->error->msg)
        return 0;
    switch (expr->kind) {
    case FE_NUM:
        *out = fv_num(expr->as.number);
        return 1;
    case FE_STR:
        *out = fv_str(run, expr->as.str.data, expr->as.str.len);
        return 1;
    case FE_BOOL:
        *out = fv_bool(expr->as.boolean);
        return 1;
    case FE_NULL:
        *out = fv_null();
        return 1;
    case FE_VAR: {
        if (!fenv_lookup(env, expr->as.var.name, out)) {
            frt_error(run, expr->line, "undefined variable '%s'",
                   expr->as.var.name);
            return 0;
        }
        return 1;
    }
    case FE_LIST: {
        size_t len = expr->as.list.len;
        FValue *items = len ? front_alloc(&run->arena, len * sizeof(*items)) : NULL;
        for (size_t i = 0; i < len; i++) {
            if (!feval(run, expr->as.list.items[i], env, &items[i]))
                return 0;
        }
        FValue value;
        memset(&value, 0, sizeof(value));
        value.kind = FV_LIST;
        value.as.list.items = items;
        value.as.list.len = len;
        *out = value;
        return 1;
    }
    case FE_UNARY: {
        FValue inner;
        if (!feval(run, expr->as.unary.inner, env, &inner))
            return 0;
        if (expr->as.unary.negate) {
            if (inner.kind != FV_NUM) {
                frt_error(run, expr->line, "operator '-' cannot apply to %s",
                       fvalue_type(inner));
                return 0;
            }
            *out = fv_num(-inner.as.number);
            return 1;
        }
        *out = fv_bool(!ftruthy(inner));
        return 1;
    }
    case FE_BINARY: {
        FBinOp op = expr->as.binary.op;
        FValue left;
        if (!feval(run, expr->as.binary.left, env, &left))
            return 0;
        if (op == F_AND) {
            if (!ftruthy(left)) {
                *out = fv_bool(0);
                return 1;
            }
            FValue right;
            if (!feval(run, expr->as.binary.right, env, &right))
                return 0;
            *out = fv_bool(ftruthy(right));
            return 1;
        }
        if (op == F_OR) {
            if (ftruthy(left)) {
                *out = fv_bool(1);
                return 1;
            }
            FValue right;
            if (!feval(run, expr->as.binary.right, env, &right))
                return 0;
            *out = fv_bool(ftruthy(right));
            return 1;
        }
        FValue right;
        if (!feval(run, expr->as.binary.right, env, &right))
            return 0;
        if (op == F_EQ) {
            *out = fv_bool(fvalue_equal(left, right));
            return 1;
        }
        if (op == F_NE) {
            *out = fv_bool(!fvalue_equal(left, right));
            return 1;
        }
        if (op == F_ADD) {
            if (left.kind == FV_NUM && right.kind == FV_NUM) {
                *out = fv_num(left.as.number + right.as.number);
                return 1;
            }
            if (left.kind == FV_STRING && right.kind == FV_STRING) {
                size_t len = left.as.string.len + right.as.string.len;
                char *data = front_alloc(&run->arena, len + 1);
                memcpy(data, left.as.string.data, left.as.string.len);
                memcpy(data + left.as.string.len, right.as.string.data,
                       right.as.string.len);
                data[len] = '\0';
                *out = fvalue_from_string(data, len);
                return 1;
            }
            if (left.kind == FV_LIST && right.kind == FV_LIST) {
                size_t len = left.as.list.len + right.as.list.len;
                FValue *items = len ? front_alloc(&run->arena, len * sizeof(*items)) : NULL;
                if (left.as.list.len)
                    memcpy(items, left.as.list.items,
                           left.as.list.len * sizeof(*items));
                if (right.as.list.len)
                    memcpy(items + left.as.list.len, right.as.list.items,
                           right.as.list.len * sizeof(*items));
                *out = fv_list(run, items, len);
                return 1;
            }
            frt_error(run, expr->line, "operator '+' cannot combine %s and %s",
                   fvalue_type(left), fvalue_type(right));
            return 0;
        }
        if (op == F_SUB || op == F_MUL || op == F_DIV || op == F_MOD) {
            if (left.kind != FV_NUM || right.kind != FV_NUM) {
                const char *s = op == F_SUB ? "-" : op == F_MUL ? "*" :
                                op == F_DIV ? "/" : "%";
                frt_error(run, expr->line,
                       "operator '%s' needs two numbers, found %s and %s",
                       s, fvalue_type(left), fvalue_type(right));
                return 0;
            }
            double a = left.as.number, b = right.as.number;
            double result;
            if (op == F_SUB) result = a - b;
            else if (op == F_MUL) result = a * b;
            else {
                if (b == 0.0) {
                    frt_error(run, expr->line, "division by zero");
                    return 0;
                }
                result = op == F_DIV ? a / b : fmod(a, b);
            }
            *out = fv_num(result);
            return 1;
        }
        if (op == F_LT || op == F_GT || op == F_LE || op == F_GE) {
            int order = 0;
            int valid = 1;
            if (left.kind == FV_NUM && right.kind == FV_NUM) {
                if (left.as.number < right.as.number) order = -1;
                else if (left.as.number > right.as.number) order = 1;
            } else if (left.kind == FV_STRING && right.kind == FV_STRING) {
                size_t common = left.as.string.len < right.as.string.len
                                    ? left.as.string.len : right.as.string.len;
                int cmp = memcmp(left.as.string.data, right.as.string.data, common);
                if (cmp == 0)
                    cmp = left.as.string.len < right.as.string.len ? -1 :
                          left.as.string.len > right.as.string.len ? 1 : 0;
                order = cmp < 0 ? -1 : cmp > 0 ? 1 : 0;
            } else {
                valid = 0;
            }
            if (!valid) {
                const char *s = op == F_LT ? "<" : op == F_GT ? ">" :
                                op == F_LE ? "<=" : ">=";
                frt_error(run, expr->line, "operator '%s' cannot compare %s and %s",
                       s, fvalue_type(left), fvalue_type(right));
                return 0;
            }
            int truth = 0;
            if (op == F_LT) truth = order < 0;
            else if (op == F_GT) truth = order > 0;
            else if (op == F_LE) truth = order <= 0;
            else truth = order >= 0;
            *out = fv_bool(truth);
            return 1;
        }
        frt_error(run, expr->line, "destroyed binary operator");
        return 0;
    }
    case FE_CALL: {
        FValue callee;
        if (!feval(run, expr->as.call.callee, env, &callee))
            return 0;
        if (callee.kind != FV_FUNCTION) {
            frt_error(run, expr->line, "%s is not callable", fvalue_type(callee));
            return 0;
        }
        size_t argc = expr->as.call.argc;
        FValue *args = argc ? front_alloc(&run->arena, argc * sizeof(*args)) : NULL;
        for (size_t i = 0; i < argc; i++) {
            if (!feval(run, expr->as.call.args[i], env, &args[i]))
                return 0;
        }
        *out = fcall_function(run, callee.as.function, args, argc, expr->line);
        return !run->error->msg;
    }
    case FE_INDEX: {
        FValue target, index;
        if (!feval(run, expr->as.index.target, env, &target))
            return 0;
        if (!feval(run, expr->as.index.index, env, &index))
            return 0;
        if (index.kind != FV_NUM) {
            frt_error(run, expr->line, "index must be a number, found %s",
                   fvalue_type(index));
            return 0;
        }
        double number = index.as.number;
        if (!isfinite(number) || trunc(number) != number || number < 0.0) {
            frt_error(run, expr->line, "index must be a non-negative integer");
            return 0;
        }
        unsigned long long shown_index =
            number >= (double)ULLONG_MAX ? ULLONG_MAX : (unsigned long long)number;
        if (target.kind == FV_LIST) {
            if (number >= (double)target.as.list.len) {
                frt_error(run, expr->line, "list index %llu out of range (length %zu)",
                          shown_index, target.as.list.len);
                return 0;
            }
            *out = target.as.list.items[(size_t)number];
            return 1;
        }
        if (target.kind == FV_STRING) {
            const char *start = NULL;
            size_t char_len = 0;
            if (number >= (double)SIZE_MAX ||
                !fstring_char_at(target.as.string.data, target.as.string.len,
                                 (size_t)number, &start, &char_len)) {
                frt_error(run, expr->line, "string index %llu out of range", shown_index);
                return 0;
            }
            *out = fv_str(run, start, char_len);
            return 1;
        }
        frt_error(run, expr->line, "%s cannot be indexed", fvalue_type(target));
        return 0;
    }
    }
    frt_error(run, expr->line, "destroyed expression");
    return 0;
}

static int fexec_stmt(FrontRun *run, FStmt *stmt, FEnv *env, FFlow *out)
{
    ftick(run, stmt->line);
    if (run->error->msg)
        return 0;
    out->kind = FF_NORMAL;
    out->value = fv_null();
    switch (stmt->kind) {
    case FS_LET: {
        FValue value;
        if (!feval(run, stmt->as.binding.value, env, &value))
            return 0;
        fenv_define(run, env, stmt->as.binding.name, value);
        return 1;
    }
    case FS_ASSIGN: {
        FValue value;
        if (!feval(run, stmt->as.binding.value, env, &value))
            return 0;
        if (!fenv_assign(run, env, stmt->as.binding.name, value)) {
            frt_error(run, stmt->line, "assignment to undefined variable '%s'",
                   stmt->as.binding.name);
            return 0;
        }
        return 1;
    }
    case FS_EXPR:
        if (!feval(run, stmt->as.expression.value, env, &out->value))
            return 0;
        return 1;
    case FS_RETURN: {
        FValue value;
        if (!feval(run, stmt->as.ret.value, env, &value))
            return 0;
        out->kind = FF_RETURN;
        out->value = value;
        return 1;
    }
    case FS_BREAK:
        if (run->loop_depth == 0) {
            frt_error(run, stmt->line, "'break' outside a loop");
            return 0;
        }
        out->kind = FF_BREAK;
        return 1;
    case FS_CONTINUE:
        if (run->loop_depth == 0) {
            frt_error(run, stmt->line, "'continue' outside a loop");
            return 0;
        }
        out->kind = FF_CONTINUE;
        return 1;
    case FS_BLOCK:
        return fexec_block(run, stmt->as.block.block, env, 1, out);
    case FS_IF: {
        FValue condition;
        if (!feval(run, stmt->as.ifx.condition, env, &condition))
            return 0;
        if (ftruthy(condition))
            return fexec_block(run, stmt->as.ifx.then_block, env, 1, out);
        if (stmt->as.ifx.else_stmt)
            return fexec_stmt(run, stmt->as.ifx.else_stmt, env, out);
        return 1;
    }
    case FS_WHILE: {
        run->loop_depth++;
        for (;;) {
            FValue condition;
            if (!feval(run, stmt->as.while_s.condition, env, &condition)) {
                run->loop_depth--;
                return 0;
            }
            if (!ftruthy(condition))
                break;
            FFlow flow;
            if (!fexec_block(run, stmt->as.while_s.body, env, 1, &flow)) {
                run->loop_depth--;
                return 0;
            }
            if (flow.kind == FF_RETURN) {
                run->loop_depth--;
                *out = flow;
                return 1;
            }
            if (flow.kind == FF_BREAK)
                break;
            if (flow.kind == FF_CONTINUE)
                continue;
        }
        run->loop_depth--;
        return 1;
    }
    case FS_FN: {
        FFunction *function = front_alloc(&run->arena, sizeof(*function));
        function->is_native = 0;
        function->name = stmt->as.func.name;
        function->nparams = stmt->as.func.nparams;
        if (function->nparams) {
            function->params = front_alloc(&run->arena,
                                           function->nparams * sizeof(char *));
            memcpy(function->params, stmt->as.func.params,
                   function->nparams * sizeof(char *));
        }
        function->body = stmt->as.func.body;
        function->env = env;
        FValue value;
        memset(&value, 0, sizeof(value));
        value.kind = FV_FUNCTION;
        value.as.function = function;
        fenv_define(run, env, stmt->as.func.name, value);
        return 1;
    }
    }
    frt_error(run, stmt->line, "destroyed statement");
    return 0;
}

static int fexec_block(FrontRun *run, FBlock *block, FEnv *env, int create_scope,
                       FFlow *out)
{
    FEnv *scope = create_scope ? fenv_new(run, env) : env;
    out->kind = FF_NORMAL;
    out->value = fv_null();
    for (size_t i = 0; i < block->len; i++) {
        FFlow flow;
        if (!fexec_stmt(run, block->items[i], scope, &flow))
            return 0;
        if (flow.kind != FF_NORMAL) {
            *out = flow;
            return 1;
        }
        out->value = flow.value;
    }
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Tree rendering                                                             */
/* ------------------------------------------------------------------------- */

static size_t fnode_count(FNode *node)
{
    size_t count = 1;
    for (size_t i = 0; i < node->children_len; i++)
        count += fnode_count(node->children[i]);
    return count;
}

static void append_indent(GlyphBuf *out, size_t depth)
{
    for (size_t i = 0; i < depth; i++)
        buf_puts(out, "  ");
}

static void render_node(GlyphBuf *out, FNode *node, size_t depth)
{
    append_indent(out, depth);
    buf_putc(out, '<');
    buf_append(out, node->kind, node->kind_len);
    buf_putc(out, '>');
    if (node->text_len) {
        buf_putc(out, ' ');
        fappend_quoted(out, node->text, node->text_len);
    }
    if (node->attrs_len) {
        buf_puts(out, " {");
        for (size_t i = 0; i < node->attrs_len; i++) {
            if (i)
                buf_puts(out, ", ");
            buf_append(out, node->attrs[i].name, node->attrs[i].name_len);
            buf_putc(out, '=');
            fappend_quoted(out, node->attrs[i].value, node->attrs[i].value_len);
        }
        buf_putc(out, '}');
    }
    buf_putc(out, '\n');
    for (size_t i = 0; i < node->children_len; i++)
        render_node(out, node->children[i], depth + 1);
}

/* ------------------------------------------------------------------------- */
/* Public entry                                                               */
/* ------------------------------------------------------------------------- */

FrontResult front_run_source(const char *source)
{
    FrontResult result;
    memset(&result, 0, sizeof(result));
    glyph_prepare_locale();

    GlyphError error;
    memset(&error, 0, sizeof(error));
    FrontTokenVec tokens;
    if (!front_tokenize(source, &tokens, &error)) {
        result.error = error;
        return result;
    }

    FrontRun run;
    memset(&run, 0, sizeof(run));
    run.error = &error;
    FrontParser parser;
    memset(&parser, 0, sizeof(parser));
    parser.arena = &run.arena;
    parser.tokens = tokens.items;
    parser.count = tokens.len;
    parser.error = &error;
    FBlock *program = fparse_program(&parser);
    front_tokens_free(&tokens);
    if (!program) {
        result.error = error;
        front_arena_free(&run.arena);
        return result;
    }

    run.builtin_env = fenv_new(&run, NULL);
    finstall_builtin(&run, "len", FN_LEN);
    finstall_builtin(&run, "push", FN_PUSH);
    finstall_builtin(&run, "range", FN_RANGE);
    finstall_builtin(&run, "node", FN_NODE);
    finstall_builtin(&run, "str", FN_STR);
    finstall_builtin(&run, "type", FN_TYPE);
    finstall_builtin(&run, "min", FN_MIN);
    finstall_builtin(&run, "max", FN_MAX);

    FEnv *program_env = fenv_new(&run, run.builtin_env);
    FFlow flow;
    if (!fexec_block(&run, program, program_env, 0, &flow)) {
        result.error = error;
        front_arena_free(&run.arena);
        return result;
    }
    if (run.error->msg) {
        result.error = error;
        front_arena_free(&run.arena);
        return result;
    }
    FValue root = flow.value;
    if (root.kind != FV_NODE) {
        set_error(&error, flow.kind == FF_NORMAL ? 1 : 1,
                  "program result must be a node, found %s",
                  fvalue_type(root));
        result.error = error;
        front_arena_free(&run.arena);
        return result;
    }

    GlyphBuf tree;
    buf_init(&tree);
    render_node(&tree, root.as.node, 0);
    result.nodes = fnode_count(root.as.node);
    result.tree = buf_take(&tree, NULL);
    result.root = root.as.node;
    result.arena = malloc(sizeof(FrontArena));
    if (!result.arena) {
        fputs("glyph front: out of memory\n", stderr);
        exit(1);
    }
    *(FrontArena *)result.arena = run.arena;
    run.arena.blocks = NULL;
    return result;
}

void front_result_free(FrontResult *result)
{
    if (!result)
        return;
    free(result->tree);
    free(result->error.msg);
    if (result->arena) {
        front_arena_free((FrontArena *)result->arena);
        free(result->arena);
    }
    memset(result, 0, sizeof(*result));
}

const FrontTreeNode *front_tree_root(const FrontResult *result)
{
    return result ? result->root : NULL;
}

const char *front_tree_kind(const FrontTreeNode *node, size_t *len)
{
    if (len) *len = node->kind_len;
    return node->kind;
}

const char *front_tree_text(const FrontTreeNode *node, size_t *len)
{
    if (len) *len = node->text_len;
    return node->text;
}

size_t front_tree_child_count(const FrontTreeNode *node)
{
    return node->children_len;
}

const FrontTreeNode *front_tree_child(const FrontTreeNode *node, size_t index)
{
    return index < node->children_len ? node->children[index] : NULL;
}

size_t front_tree_attr_count(const FrontTreeNode *node)
{
    return node->attrs_len;
}

const char *front_tree_attr_name(const FrontTreeNode *node, size_t index, size_t *len)
{
    if (index >= node->attrs_len) return NULL;
    if (len) *len = node->attrs[index].name_len;
    return node->attrs[index].name;
}

const char *front_tree_attr_value(const FrontTreeNode *node, size_t index, size_t *len)
{
    if (index >= node->attrs_len) return NULL;
    if (len) *len = node->attrs[index].value_len;
    return node->attrs[index].value;
}

const char *front_tree_attr(const FrontTreeNode *node, const char *name)
{
    for (size_t i = 0; i < node->attrs_len; i++) {
        if (strcmp(node->attrs[i].name, name) == 0)
            return node->attrs[i].value;
    }
    return NULL;
}
