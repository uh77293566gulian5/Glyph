#ifndef GLYPH_INTERNAL_H
#define GLYPH_INTERNAL_H

#include "glyph.h"

#include <stdarg.h>
#include <stdint.h>

/* ------------------------------------------------------------------------- */
/* Growable byte buffer                                                       */
/* ------------------------------------------------------------------------- */

typedef struct GlyphBuf {
    char *data;
    size_t len;
    size_t cap;
} GlyphBuf;

void buf_init(GlyphBuf *buf);
void buf_free(GlyphBuf *buf);
void buf_reserve(GlyphBuf *buf, size_t extra);
void buf_append(GlyphBuf *buf, const char *data, size_t len);
void buf_puts(GlyphBuf *buf, const char *text);
void buf_putc(GlyphBuf *buf, char c);
void buf_printf(GlyphBuf *buf, const char *fmt, ...);
char *buf_take(GlyphBuf *buf, size_t *len);
char *fmt_alloc(const char *fmt, ...);
void set_error(GlyphError *error, unsigned long line, const char *fmt, ...);

/* ------------------------------------------------------------------------- */
/* Arena for syntax trees (lives as long as the interpreter state)            */
/* ------------------------------------------------------------------------- */

void *ast_alloc(GlyphInterp *interp, size_t size);

/* ------------------------------------------------------------------------- */
/* Locale, UTF-8 and identifier classification (util.c)                       */

void glyph_prepare_locale(void);
size_t glyph_utf8_sequence(const unsigned char *s, size_t len, uint32_t *cp);
int glyph_utf8_valid(const char *text, size_t len);
int glyph_is_ident_start(uint32_t cp);
int glyph_is_ident_continue(uint32_t cp);

/* Tokenizer                                                                  */
/* ------------------------------------------------------------------------- */

typedef enum TokKind {
    TOK_NUM,
    TOK_STR,
    TOK_IDENT,
    TOK_PLUS,
    TOK_MINUS,
    TOK_STAR,
    TOK_SLASH,
    TOK_PERCENT,
    TOK_POW,
    TOK_EQ,
    TOK_NE,
    TOK_LT,
    TOK_GT,
    TOK_LE,
    TOK_GE,
    TOK_COMMA,
    TOK_AT,
    TOK_REDUCE_ADD,
    TOK_REDUCE_MUL,
    TOK_REDUCE_MAX,
    TOK_REDUCE_MIN,
    TOK_SCAN_ADD,
    TOK_ASSIGN,
    TOK_LBRACKET,
    TOK_RBRACKET,
    TOK_LPAREN,
    TOK_RPAREN,
    TOK_LBRACE,
    TOK_RBRACE,
    TOK_SHOW,
    TOK_IF,
    TOK_THEN,
    TOK_ELSE,
    TOK_WHILE,
    TOK_FUNCTION,
    TOK_RETURN,
    TOK_TRUE,
    TOK_FALSE,
    TOK_NIL,
    TOK_NEWLINE,
    TOK_EOF
} TokKind;

typedef struct Token {
    TokKind kind;
    unsigned long line;
    double number;   /* TOK_NUM */
    char *text;      /* TOK_STR / TOK_IDENT, malloc-owned */
    size_t text_len;
} Token;

typedef struct TokenVec {
    Token *items;
    size_t len;
    size_t cap;
} TokenVec;

int glyph_tokenize(const char *source, TokenVec *out, GlyphError *error);
void glyph_tokens_free(TokenVec *tokens);
void describe_token(const Token *token, GlyphBuf *out);

/* ------------------------------------------------------------------------- */
/* Syntax tree                                                                */
/* ------------------------------------------------------------------------- */

typedef enum UnaryOp {
    U_ABS,
    U_SQRT,
    U_FLOOR,
    U_CEIL,
    U_NOT,
    U_IOTA,
    U_SHAPE,
    U_REVERSE,
    U_COUNT,
    U_SUM,
    U_READ
} UnaryOp;

typedef enum ReduceOp {
    R_ADD,
    R_MUL,
    R_MAX,
    R_MIN
} ReduceOp;

typedef enum BinOp {
    B_ADD,
    B_SUB,
    B_MUL,
    B_DIV,
    B_MOD,
    B_POW,
    B_EQ,
    B_NE,
    B_LT,
    B_GT,
    B_LE,
    B_GE,
    B_CAT,
    B_INDEX,
    B_MAX,
    B_MIN
} BinOp;

typedef enum ExprKind {
    E_NUM,
    E_STR,
    E_VAR,
    E_ARRAY,
    E_NEG,
    E_UNARY,
    E_REDUCE,
    E_SCAN,
    E_BIN,
    E_APPLY,
    E_IF,
    E_NIL,
    E_FUNC
} ExprKind;

typedef struct Expr Expr;
struct Expr {
    ExprKind kind;
    unsigned long line;
    void *cache; /* literal-string cache owned by the garbage collector */
    union {
        double number;
        struct { char *text; size_t len; } string;
        struct { char *name; size_t len; } var;
        struct { Expr **items; size_t len; } array;
        struct { Expr *inner; } neg;
        struct { UnaryOp op; Expr *inner; } unary;
        struct { ReduceOp op; Expr *inner; } reduce;
        struct { Expr *inner; } scan;
        struct { BinOp op; Expr *left; Expr *right; } bin;
        struct { Expr *callee; Expr *argument; } apply;
        struct { Expr *condition; Expr *then_expr; Expr *else_expr; } ifx;
        struct { Expr *body; } lambda;
    } as;
};

typedef enum StmtKind {
    S_ASSIGN,
    S_SHOW,
    S_EXPR,
    S_WHILE,
    S_FUNCDEF,
    S_RETURN
} StmtKind;

typedef struct Stmt Stmt;
struct Stmt {
    StmtKind kind;
    unsigned long line;
    union {
        struct { char *name; Expr *value; } assign;
        struct { Expr *value; } show;
        struct { Expr *value; } expr;
        struct { Expr *condition; Stmt **body; size_t body_len; } while_s;
        struct {
            char *name;
            char **params;
            size_t nparams;
            Stmt **body;
            size_t body_len;
        } funcdef;
        struct { Expr *value; } ret;
    } as;
};

int glyph_parse(GlyphInterp *interp, const char *source,
                Stmt ***statements, size_t *count, GlyphError *error);

/* ------------------------------------------------------------------------- */
/* Runtime state                                                              */
/* ------------------------------------------------------------------------- */

typedef enum ObjKind {
    OBJ_STRING,
    OBJ_ARRAY,
    OBJ_FUNCTION,
    OBJ_ENV
} ObjKind;

typedef struct GcObj {
    struct GcObj *next;
    ObjKind kind;
    unsigned char marked;
    unsigned char immortal;
} GcObj;

typedef struct GcString {
    GcObj header;
    char *data;
    size_t len;
} GcString;

typedef enum ValueKind {
    V_NUM,
    V_STR,
    V_ARRAY,
    V_FUNC
} ValueKind;

typedef struct Value Value;
typedef struct GcArray GcArray;
typedef struct GcFunction GcFunction;
typedef struct GcEnv GcEnv;

struct Value {
    ValueKind kind;
    union {
        double num;
        GcString *string;
        GcArray *array;
        GcFunction *function;
    } as;
};

struct GcArray {
    GcObj header;
    Value *items;
    size_t len;
};

typedef struct Binding {
    char *name;
    Value value;
    struct Binding *next;
} Binding;

struct GcEnv {
    GcObj header;
    GcEnv *parent;
    Binding *bindings;
};

struct GcFunction {
    GcObj header;
    char **params;
    size_t nparams;
    int has_block;
    union {
        Expr *expression;
        struct { Stmt **items; size_t len; } block;
    } body;
    GcEnv *env;
};

typedef struct ArenaBlock {
    struct ArenaBlock *next;
    size_t used;
    size_t capacity;
    unsigned char data[];
} ArenaBlock;

struct GlyphInterp {
    GcObj *objects;
    GcEnv *env;
    GcArray *empty_array;
    ArenaBlock *arena;
    GlyphBuf output;
    char *echo;
    size_t echo_len;
    unsigned long call_depth;
    GlyphError error;
};

/* Allocate a GC object; the object list is swept after every top-level eval. */
void *gc_new(GlyphInterp *interp, ObjKind kind, size_t size);
GcString *gc_string(GlyphInterp *interp, const char *data, size_t len);
GcArray *gc_array(GlyphInterp *interp, size_t len);
GcArray *gc_array_take(GlyphInterp *interp, Value *items, size_t len);
GcArray *gc_empty(GlyphInterp *interp);
GcFunction *gc_function(GlyphInterp *interp);
GcEnv *gc_env(GlyphInterp *interp, GcEnv *parent);
void gc_collect(GlyphInterp *interp);

int env_lookup(GcEnv *env, const char *name, Value *out);
void env_set(GlyphInterp *interp, GcEnv *env, const char *name, Value value);

int glyph_eval_program(GlyphInterp *interp, Stmt **statements, size_t count,
                       int echo);
void glyph_runtime_error(GlyphInterp *interp, unsigned long line,
                         const char *fmt, ...);

/* Number and value formatting. */
void format_number(GlyphBuf *out, double value);
void format_value(GlyphBuf *out, Value value);
const char *value_type_name(Value value);
const char *bin_symbol(BinOp op);

#endif
