#define _POSIX_C_SOURCE 200809L

#include "internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Small growable pointer lists used while parsing                            */
/* ------------------------------------------------------------------------- */

typedef struct ExprVec { Expr **items; size_t len, cap; } ExprVec;
typedef struct StmtVec { Stmt **items; size_t len, cap; } StmtVec;

static void exprvec_push(ExprVec *v, Expr *e)
{
    if (v->len == v->cap) {
        size_t cap = v->cap ? v->cap * 2 : 8;
        Expr **items = realloc(v->items, cap * sizeof(*items));
        if (!items) {
            fputs("glyph: out of memory\n", stderr);
            exit(1);
        }
        v->items = items;
        v->cap = cap;
    }
    v->items[v->len++] = e;
}

static void stmtvec_push(StmtVec *v, Stmt *s)
{
    if (v->len == v->cap) {
        size_t cap = v->cap ? v->cap * 2 : 8;
        Stmt **items = realloc(v->items, cap * sizeof(*items));
        if (!items) {
            fputs("glyph: out of memory\n", stderr);
            exit(1);
        }
        v->items = items;
        v->cap = cap;
    }
    v->items[v->len++] = s;
}

/* ------------------------------------------------------------------------- */
/* Parser state and syntax constructors                                       */
/* ------------------------------------------------------------------------- */

typedef struct Parser {
    GlyphInterp *interp;
    Token *tokens;
    size_t count;
    size_t pos;
    int group;       /* inside (), [] or {}: newlines are soft whitespace */
    int block_stop;  /* 동안 condition must not swallow its '{' as an argument */
    GlyphError *error;
} Parser;

static const Token *peek(const Parser *p)
{
    return &p->tokens[p->pos];
}

static unsigned long current_line(const Parser *p)
{
    return peek(p)->line;
}

static const Token *bump(Parser *p)
{
    const Token *token = &p->tokens[p->pos];
    if (p->pos + 1 < p->count)
        p->pos++;
    return token;
}

static void skip_hard(Parser *p)
{
    while (peek(p)->kind == TOK_NEWLINE)
        p->pos++;
}

static void skip_soft(Parser *p)
{
    while (p->group > 0 && peek(p)->kind == TOK_NEWLINE)
        p->pos++;
}

static char *ast_copy_text(GlyphInterp *interp, const char *text, size_t len)
{
    char *out = ast_alloc(interp, len + 1);
    if (len)
        memcpy(out, text, len);
    out[len] = '\0';
    return out;
}

static void parser_fail(Parser *p, unsigned long line, const char *fmt, ...)
{
    va_list ap, copy;
    va_start(ap, fmt);
    va_copy(copy, ap);
    int n = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (n < 0) {
        va_end(ap);
        return;
    }
    char *message = malloc((size_t)n + 1);
    if (!message) {
        va_end(ap);
        fputs("glyph: out of memory\n", stderr);
        exit(1);
    }
    vsnprintf(message, (size_t)n + 1, fmt, ap);
    va_end(ap);
    set_error(p->error, line, "%s", message);
    free(message);
}

static void parser_fail_token(Parser *p, unsigned long line,
                              const char *prefix, const Token *token)
{
    GlyphBuf buf;
    buf_init(&buf);
    buf_puts(&buf, prefix);
    describe_token(token, &buf);
    set_error(p->error, line, "%s", buf.data ? buf.data : "");
    buf_free(&buf);
}

static Expr *new_expr(Parser *p, ExprKind kind, unsigned long line)
{
    Expr *expr = ast_alloc(p->interp, sizeof(*expr));
    expr->kind = kind;
    expr->line = line;
    return expr;
}

static Stmt *new_stmt(Parser *p, StmtKind kind, unsigned long line)
{
    Stmt *stmt = ast_alloc(p->interp, sizeof(*stmt));
    stmt->kind = kind;
    stmt->line = line;
    return stmt;
}

static int unary_from_name(const char *name, UnaryOp *op)
{
    static const struct { const char *name; UnaryOp op; } table[] = {
        {"절대값", U_ABS}, {"제곱근", U_SQRT}, {"바닥", U_FLOOR},
        {"올림", U_CEIL}, {"부정", U_NOT}, {"수열", U_IOTA},
        {"모양", U_SHAPE}, {"역순", U_REVERSE}, {"길이", U_COUNT},
        {"합", U_SUM}, {"읽기", U_READ}
    };
    for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
        if (strcmp(name, table[i].name) == 0) {
            *op = table[i].op;
            return 1;
        }
    }
    return 0;
}

static int starts_term(const Parser *p)
{
    switch (peek(p)->kind) {
    case TOK_NUM:
    case TOK_STR:
    case TOK_TRUE:
    case TOK_FALSE:
    case TOK_NIL:
    case TOK_IDENT:
    case TOK_LBRACKET:
    case TOK_LPAREN:
    case TOK_LBRACE:
    case TOK_IF:
    case TOK_REDUCE_ADD:
    case TOK_REDUCE_MUL:
    case TOK_REDUCE_MAX:
    case TOK_REDUCE_MIN:
    case TOK_SCAN_ADD:
        return 1;
    default:
        return 0;
    }
}

static int peek_binary(const Parser *p, BinOp *op)
{
    switch (peek(p)->kind) {
    case TOK_PLUS: *op = B_ADD; return 1;
    case TOK_MINUS: *op = B_SUB; return 1;
    case TOK_STAR: *op = B_MUL; return 1;
    case TOK_SLASH: *op = B_DIV; return 1;
    case TOK_PERCENT: *op = B_MOD; return 1;
    case TOK_POW: *op = B_POW; return 1;
    case TOK_EQ: *op = B_EQ; return 1;
    case TOK_NE: *op = B_NE; return 1;
    case TOK_LT: *op = B_LT; return 1;
    case TOK_GT: *op = B_GT; return 1;
    case TOK_LE: *op = B_LE; return 1;
    case TOK_GE: *op = B_GE; return 1;
    case TOK_COMMA: *op = B_CAT; return 1;
    case TOK_AT: *op = B_INDEX; return 1;
    default: return 0;
    }
}

static int expect(Parser *p, TokKind want, const char *label)
{
    skip_soft(p);
    if (peek(p)->kind == want) {
        bump(p);
        return 1;
    }
    GlyphBuf buf;
    buf_init(&buf);
    buf_printf(&buf, "expected %s, found ", label);
    describe_token(peek(p), &buf);
    set_error(p->error, current_line(p), "%s", buf.data ? buf.data : "");
    buf_free(&buf);
    return 0;
}

static Expr *parse_expr(Parser *p);
static Expr *parse_element(Parser *p);
static Expr *parse_array_literal(Parser *p);
static Expr *parse_if(Parser *p);
static Stmt *parse_statement(Parser *p);
static int parse_block_into(Parser *p, StmtVec *out);

/* ------------------------------------------------------------------------- */
/* Expressions                                                                */
/* ------------------------------------------------------------------------- */

static Expr *parse_prefix(Parser *p)
{
    skip_soft(p);
    unsigned long line = current_line(p);
    const Token *token = peek(p);

    switch (token->kind) {
    case TOK_NUM: {
        bump(p);
        ExprVec items;
        memset(&items, 0, sizeof(items));
        Expr *first = new_expr(p, E_NUM, line);
        first->as.number = token->number;
        exprvec_push(&items, first);
        while (peek(p)->kind == TOK_NUM) {
            Expr *next = new_expr(p, E_NUM, peek(p)->line);
            next->as.number = peek(p)->number;
            bump(p);
            exprvec_push(&items, next);
        }
        if (items.len == 1) {
            Expr *single = items.items[0];
            free(items.items);
            return single;
        }
        Expr **array = ast_alloc(p->interp, items.len * sizeof(*array));
        memcpy(array, items.items, items.len * sizeof(*array));
        free(items.items);
        Expr *expr = new_expr(p, E_ARRAY, line);
        expr->as.array.items = array;
        expr->as.array.len = items.len;
        return expr;
    }
    case TOK_STR: {
        bump(p);
        Expr *expr = new_expr(p, E_STR, line);
        expr->as.string.text = ast_copy_text(p->interp, token->text,
                                            token->text_len);
        expr->as.string.len = token->text_len;
        return expr;
    }
    case TOK_TRUE:
    case TOK_FALSE: {
        bump(p);
        Expr *expr = new_expr(p, E_NUM, line);
        expr->as.number = token->kind == TOK_TRUE ? 1.0 : 0.0;
        return expr;
    }
    case TOK_NIL: {
        bump(p);
        return new_expr(p, E_NIL, line);
    }
    case TOK_IDENT: {
        bump(p);
        UnaryOp op;
        if (unary_from_name(token->text, &op)) {
            Expr *inner = parse_expr(p);
            if (!inner)
                return NULL;
            Expr *expr = new_expr(p, E_UNARY, line);
            expr->as.unary.op = op;
            expr->as.unary.inner = inner;
            return expr;
        }
        Expr *expr = new_expr(p, E_VAR, line);
        expr->as.var.name = ast_copy_text(p->interp, token->text,
                                          token->text_len);
        expr->as.var.len = token->text_len;
        return expr;
    }
    case TOK_MINUS: {
        bump(p);
        Expr *inner = parse_expr(p);
        if (!inner)
            return NULL;
        Expr *expr = new_expr(p, E_NEG, line);
        expr->as.neg.inner = inner;
        return expr;
    }
    case TOK_REDUCE_ADD:
    case TOK_REDUCE_MUL:
    case TOK_REDUCE_MAX:
    case TOK_REDUCE_MIN: {
        bump(p);
        ReduceOp op;
        if (token->kind == TOK_REDUCE_ADD) op = R_ADD;
        else if (token->kind == TOK_REDUCE_MUL) op = R_MUL;
        else if (token->kind == TOK_REDUCE_MAX) op = R_MAX;
        else op = R_MIN;
        Expr *inner = parse_expr(p);
        if (!inner)
            return NULL;
        Expr *expr = new_expr(p, E_REDUCE, line);
        expr->as.reduce.op = op;
        expr->as.reduce.inner = inner;
        return expr;
    }
    case TOK_SCAN_ADD: {
        bump(p);
        Expr *inner = parse_expr(p);
        if (!inner)
            return NULL;
        Expr *expr = new_expr(p, E_SCAN, line);
        expr->as.scan.inner = inner;
        return expr;
    }
    case TOK_LPAREN: {
        bump(p);
        p->group++;
        skip_soft(p);
        Expr *inner = parse_expr(p);
        if (!inner)
            return NULL;
        skip_soft(p);
        if (!expect(p, TOK_RPAREN, "')'"))
            return NULL;
        p->group--;
        return inner;
    }
    case TOK_LBRACKET:
        return parse_array_literal(p);
    case TOK_LBRACE: {
        bump(p);
        p->group++;
        skip_soft(p);
        Expr *body = parse_expr(p);
        if (!body)
            return NULL;
        skip_soft(p);
        if (!expect(p, TOK_RBRACE, "'}'"))
            return NULL;
        p->group--;
        Expr *expr = new_expr(p, E_FUNC, line);
        expr->as.lambda.body = body;
        return expr;
    }
    case TOK_IF:
        return parse_if(p);
    default: {
        GlyphBuf buf;
        buf_init(&buf);
        buf_puts(&buf, "unexpected ");
        describe_token(token, &buf);
        buf_puts(&buf, "; expected an expression");
        set_error(p->error, line, "%s", buf.data ? buf.data : "");
        buf_free(&buf);
        return NULL;
    }
    }
}

/*
 * Every binary verb shares one precedence level and folds right.
 * Function application and unary verbs consume the whole right expression.
 */
static Expr *parse_expr(Parser *p)
{
    skip_soft(p);
    Expr *left = parse_prefix(p);
    if (!left)
        return NULL;
    skip_soft(p);

    if (starts_term(p) && !(p->block_stop && peek(p)->kind == TOK_LBRACE)) {
        unsigned long line = current_line(p);
        Expr *argument = parse_expr(p);
        if (!argument)
            return NULL;
        Expr *apply = new_expr(p, E_APPLY, line);
        apply->as.apply.callee = left;
        apply->as.apply.argument = argument;
        left = apply;
    }

    skip_soft(p);
    BinOp op;
    if (peek_binary(p, &op)) {
        unsigned long line = current_line(p);
        bump(p);
        Expr *right = parse_expr(p);
        if (!right)
            return NULL;
        Expr *bin = new_expr(p, E_BIN, line);
        bin->as.bin.op = op;
        bin->as.bin.left = left;
        bin->as.bin.right = right;
        return bin;
    }
    return left;
}

static Expr *parse_if(Parser *p)
{
    unsigned long line = current_line(p);
    bump(p);
    Expr *condition = parse_expr(p);
    if (!condition)
        return NULL;
    if (!expect(p, TOK_THEN, "'그러면'"))
        return NULL;
    Expr *then_expr = parse_expr(p);
    if (!then_expr)
        return NULL;
    if (!expect(p, TOK_ELSE, "'아니면'"))
        return NULL;
    Expr *else_expr = parse_expr(p);
    if (!else_expr)
        return NULL;
    Expr *expr = new_expr(p, E_IF, line);
    expr->as.ifx.condition = condition;
    expr->as.ifx.then_expr = then_expr;
    expr->as.ifx.else_expr = else_expr;
    return expr;
}

static Expr *parse_array_literal(Parser *p)
{
    unsigned long start_line = current_line(p);
    bump(p); /* '[' */
    p->group++;
    ExprVec items;
    memset(&items, 0, sizeof(items));
    for (;;) {
        skip_soft(p);
        if (peek(p)->kind == TOK_RBRACKET) {
            bump(p);
            break;
        }
        if (peek(p)->kind == TOK_COMMA) {
            bump(p);
            continue;
        }
        if (peek(p)->kind == TOK_EOF) {
            parser_fail(p, start_line, "unterminated array literal");
            free(items.items);
            return NULL;
        }
        Expr *item = parse_element(p);
        if (!item) {
            free(items.items);
            return NULL;
        }
        exprvec_push(&items, item);
    }
    p->group--;
    Expr **array = NULL;
    if (items.len) {
        array = ast_alloc(p->interp, items.len * sizeof(*array));
        memcpy(array, items.items, items.len * sizeof(*array));
    }
    free(items.items);
    Expr *expr = new_expr(p, E_ARRAY, start_line);
    expr->as.array.items = array;
    expr->as.array.len = items.len;
    return expr;
}

/* Array-literal elements are atoms; compound expressions need parentheses. */
static Expr *parse_element(Parser *p)
{
    skip_soft(p);
    unsigned long line = current_line(p);
    const Token *token = peek(p);
    switch (token->kind) {
    case TOK_NUM:
        bump(p);
        {
            Expr *expr = new_expr(p, E_NUM, line);
            expr->as.number = token->number;
            return expr;
        }
    case TOK_STR:
        bump(p);
        {
            Expr *expr = new_expr(p, E_STR, line);
            expr->as.string.text = ast_copy_text(p->interp, token->text,
                                                token->text_len);
            expr->as.string.len = token->text_len;
            return expr;
        }
    case TOK_TRUE:
    case TOK_FALSE:
        bump(p);
        {
            Expr *expr = new_expr(p, E_NUM, line);
            expr->as.number = token->kind == TOK_TRUE ? 1.0 : 0.0;
            return expr;
        }
    case TOK_NIL:
        bump(p);
        return new_expr(p, E_NIL, line);
    case TOK_IDENT: {
        bump(p);
        UnaryOp op;
        if (unary_from_name(token->text, &op)) {
            Expr *inner = parse_element(p);
            if (!inner)
                return NULL;
            Expr *expr = new_expr(p, E_UNARY, line);
            expr->as.unary.op = op;
            expr->as.unary.inner = inner;
            return expr;
        }
        Expr *expr = new_expr(p, E_VAR, line);
        expr->as.var.name = ast_copy_text(p->interp, token->text,
                                          token->text_len);
        expr->as.var.len = token->text_len;
        return expr;
    }
    case TOK_MINUS: {
        bump(p);
        Expr *inner = parse_element(p);
        if (!inner)
            return NULL;
        Expr *expr = new_expr(p, E_NEG, line);
        expr->as.neg.inner = inner;
        return expr;
    }
    case TOK_LBRACKET:
        return parse_array_literal(p);
    case TOK_LPAREN: {
        bump(p);
        p->group++;
        skip_soft(p);
        Expr *expr = parse_expr(p);
        if (!expr)
            return NULL;
        skip_soft(p);
        if (!expect(p, TOK_RPAREN, "')'"))
            return NULL;
        p->group--;
        return expr;
    }
    default: {
        GlyphBuf buf;
        buf_init(&buf);
        buf_puts(&buf, "expected an array element, found ");
        describe_token(token, &buf);
        buf_puts(&buf, "; parenthesise compound elements");
        set_error(p->error, line, "%s", buf.data ? buf.data : "");
        buf_free(&buf);
        return NULL;
    }
    }
}

/* ------------------------------------------------------------------------- */
/* Statements                                                                 */
/* ------------------------------------------------------------------------- */

static struct Stmt **copy_stmt_list(GlyphInterp *interp, StmtVec *vec,
                                    size_t *len)
{
    if (vec->len == 0) {
        *len = 0;
        return NULL;
    }
    Stmt **out = ast_alloc(interp, vec->len * sizeof(*out));
    memcpy(out, vec->items, vec->len * sizeof(*out));
    *len = vec->len;
    return out;
}

static int parse_funcdef(Parser *p, Stmt **out)
{
    unsigned long line = current_line(p);
    bump(p); /* 함수 */
    const Token *name_token = bump(p);
    if (name_token->kind != TOK_IDENT) {
        parser_fail_token(
            p, line, "expected a function name after '함수', found ",
            name_token);
        return 0;
    }
    UnaryOp unused;
    if (unary_from_name(name_token->text, &unused)) {
        parser_fail(p, line, "cannot redefine builtin verb '%s'",
                    name_token->text);
        return 0;
    }
    char *name = ast_copy_text(p->interp, name_token->text,
                               name_token->text_len);

    if (!expect(p, TOK_LPAREN, "'('"))
        return 0;

    char **params = NULL;
    size_t nparams = 0, cap = 0;
    for (;;) {
        skip_soft(p);
        if (peek(p)->kind == TOK_RPAREN) {
            bump(p);
            break;
        }
        const Token *param = peek(p);
        if (param->kind != TOK_IDENT) {
            parser_fail_token(p, current_line(p),
                              "expected a parameter name, found ", param);
            free(params);
            return 0;
        }
        bump(p);
        for (size_t i = 0; i < nparams; i++) {
            if (strcmp(params[i], param->text) == 0) {
                parser_fail(p, line, "duplicate parameter '%s'",
                            param->text);
                free(params);
                return 0;
            }
        }
        if (unary_from_name(param->text, &unused)) {
            parser_fail(p, line,
                        "cannot use builtin verb '%s' as a parameter",
                        param->text);
            free(params);
            return 0;
        }
        if (nparams == cap) {
            size_t new_cap = cap ? cap * 2 : 4;
            char **grown = realloc(params, new_cap * sizeof(*grown));
            if (!grown) {
                fputs("glyph: out of memory\n", stderr);
                exit(1);
            }
            params = grown;
            cap = new_cap;
        }
        params[nparams++] = ast_copy_text(p->interp, param->text,
                                          param->text_len);
        skip_soft(p);
        if (peek(p)->kind == TOK_COMMA) {
            bump(p);
        } else if (peek(p)->kind == TOK_RPAREN ||
                   peek(p)->kind == TOK_IDENT) {
            /* comma is optional between parameters */
        } else {
            parser_fail_token(
                p, current_line(p),
                "expected a parameter name, ',' or ')' in parameter list, found ",
                peek(p));
            free(params);
            return 0;
        }
    }

    char **arena_params = NULL;
    if (nparams) {
        arena_params = ast_alloc(p->interp, nparams * sizeof(*arena_params));
        memcpy(arena_params, params, nparams * sizeof(*arena_params));
    }
    free(params);

    StmtVec body;
    memset(&body, 0, sizeof(body));
    if (!parse_block_into(p, &body)) {
        free(body.items);
        return 0;
    }
    size_t body_len = 0;
    Stmt **body_items = copy_stmt_list(p->interp, &body, &body_len);
    free(body.items);

    Stmt *stmt = new_stmt(p, S_FUNCDEF, line);
    stmt->as.funcdef.name = name;
    stmt->as.funcdef.params = arena_params;
    stmt->as.funcdef.nparams = nparams;
    stmt->as.funcdef.body = body_items;
    stmt->as.funcdef.body_len = body_len;
    *out = stmt;
    return 1;
}

static int parse_block_into(Parser *p, StmtVec *out)
{
    skip_soft(p);
    if (peek(p)->kind != TOK_LBRACE) {
        parser_fail_token(p, current_line(p), "expected '{', found ",
                          peek(p));
        return 0;
    }
    bump(p);
    for (;;) {
        skip_hard(p);
        if (peek(p)->kind == TOK_RBRACE) {
            bump(p);
            break;
        }
        if (peek(p)->kind == TOK_EOF) {
            parser_fail(p, current_line(p), "unterminated block");
            return 0;
        }
        Stmt *stmt = parse_statement(p);
        if (!stmt)
            return 0;
        stmtvec_push(out, stmt);
        switch (peek(p)->kind) {
        case TOK_NEWLINE:
            skip_hard(p);
            break;
        case TOK_RBRACE:
            break;
        case TOK_EOF:
            parser_fail(p, current_line(p), "unterminated block");
            return 0;
        default:
            parser_fail_token(
                p, current_line(p),
                "expected newline or '}' after statement, found ", peek(p));
            return 0;
        }
    }
    return 1;
}

static Stmt *parse_statement(Parser *p)
{
    unsigned long line = current_line(p);
    if (peek(p)->kind == TOK_FUNCTION) {
        Stmt *stmt = NULL;
        if (!parse_funcdef(p, &stmt))
            return NULL;
        return stmt;
    }
    if (peek(p)->kind == TOK_WHILE) {
        bump(p);
        int saved = p->block_stop;
        p->block_stop = 1;
        Expr *condition = parse_expr(p);
        p->block_stop = saved;
        if (!condition)
            return NULL;
        StmtVec body;
        memset(&body, 0, sizeof(body));
        if (!parse_block_into(p, &body)) {
            free(body.items);
            return NULL;
        }
        size_t body_len = 0;
        Stmt **body_items = copy_stmt_list(p->interp, &body, &body_len);
        free(body.items);
        Stmt *stmt = new_stmt(p, S_WHILE, line);
        stmt->as.while_s.condition = condition;
        stmt->as.while_s.body = body_items;
        stmt->as.while_s.body_len = body_len;
        return stmt;
    }
    if (peek(p)->kind == TOK_RETURN) {
        bump(p);
        Expr *value = parse_expr(p);
        if (!value)
            return NULL;
        Stmt *stmt = new_stmt(p, S_RETURN, line);
        stmt->as.ret.value = value;
        return stmt;
    }
    if (peek(p)->kind == TOK_SHOW) {
        bump(p);
        Expr *value = parse_expr(p);
        if (!value)
            return NULL;
        Stmt *stmt = new_stmt(p, S_SHOW, line);
        stmt->as.show.value = value;
        return stmt;
    }
    if (peek(p)->kind == TOK_IDENT && p->pos + 1 < p->count &&
        p->tokens[p->pos + 1].kind == TOK_ASSIGN) {
        const Token *name_token = peek(p);
        UnaryOp unused;
        if (unary_from_name(name_token->text, &unused)) {
            parser_fail(p, line, "cannot assign to builtin verb '%s'",
                        name_token->text);
            return NULL;
        }
        bump(p);
        bump(p);
        Expr *value = parse_expr(p);
        if (!value)
            return NULL;
        Stmt *stmt = new_stmt(p, S_ASSIGN, line);
        stmt->as.assign.name = ast_copy_text(p->interp, name_token->text,
                                             name_token->text_len);
        stmt->as.assign.value = value;
        return stmt;
    }
    Expr *value = parse_expr(p);
    if (!value)
        return NULL;
    Stmt *stmt = new_stmt(p, S_EXPR, line);
    stmt->as.expr.value = value;
    return stmt;
}

/* ------------------------------------------------------------------------- */
/* Program entry                                                              */
/* ------------------------------------------------------------------------- */

int glyph_parse(GlyphInterp *interp, const char *source,
                Stmt ***statements, size_t *count, GlyphError *error)
{
    *statements = NULL;
    *count = 0;
    TokenVec tokens;
    memset(&tokens, 0, sizeof(tokens));
    if (!glyph_tokenize(source, &tokens, error))
        return 0;

    Parser parser;
    memset(&parser, 0, sizeof(parser));
    parser.interp = interp;
    parser.tokens = tokens.items;
    parser.count = tokens.len;
    parser.error = error;

    StmtVec program;
    memset(&program, 0, sizeof(program));
    for (;;) {
        skip_hard(&parser);
        if (peek(&parser)->kind == TOK_EOF)
            break;
        Stmt *stmt = parse_statement(&parser);
        if (!stmt)
            goto fail;
        stmtvec_push(&program, stmt);
        switch (peek(&parser)->kind) {
        case TOK_NEWLINE:
            skip_hard(&parser);
            break;
        case TOK_EOF:
            break;
        default:
            parser_fail_token(
                &parser, current_line(&parser),
                "expected newline or ';' after statement, found ", peek(&parser));
            goto fail;
        }
    }

    size_t len = 0;
    Stmt **items = copy_stmt_list(interp, &program, &len);
    free(program.items);
    glyph_tokens_free(&tokens);
    *statements = items;
    *count = len;
    return 1;

fail:
    free(program.items);
    glyph_tokens_free(&tokens);
    return 0;
}
