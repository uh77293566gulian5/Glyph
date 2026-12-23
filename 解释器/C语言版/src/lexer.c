#define _POSIX_C_SOURCE 200809L

#include "internal.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Token storage                                                              */
/* ------------------------------------------------------------------------- */

static void tokenvec_push(TokenVec *tokens, Token token)
{
    if (tokens->len == tokens->cap) {
        size_t cap = tokens->cap ? tokens->cap * 2 : 64;
        Token *items = realloc(tokens->items, cap * sizeof(*items));
        if (!items) {
            fputs("glyph: out of memory\n", stderr);
            exit(1);
        }
        tokens->items = items;
        tokens->cap = cap;
    }
    tokens->items[tokens->len++] = token;
}

void glyph_tokens_free(TokenVec *tokens)
{
    for (size_t i = 0; i < tokens->len; i++)
        free(tokens->items[i].text);
    free(tokens->items);
    tokens->items = NULL;
    tokens->len = 0;
    tokens->cap = 0;
}

static char *copy_bytes(const char *data, size_t len)
{
    char *out = malloc(len + 1);
    if (!out) {
        fputs("glyph: out of memory\n", stderr);
        exit(1);
    }
    memcpy(out, data, len);
    out[len] = '\0';
    return out;
}

/* ------------------------------------------------------------------------- */
/* Token descriptions for diagnostics                                         */
/* ------------------------------------------------------------------------- */

void describe_token(const Token *token, GlyphBuf *out)
{
    switch (token->kind) {
    case TOK_NUM:
        buf_printf(out, "number ");
        format_number(out, token->number);
        break;
    case TOK_STR: {
        buf_puts(out, "string \"");
        for (size_t i = 0; i < token->text_len; i++) {
            char c = token->text[i];
            if (c == '"')
                buf_puts(out, "\\\"");
            else
                buf_putc(out, c);
        }
        buf_putc(out, '"');
        break;
    }
    case TOK_IDENT:
        buf_printf(out, "identifier '%.*s'", (int)token->text_len, token->text);
        break;
    case TOK_PLUS: buf_puts(out, "'+'"); break;
    case TOK_MINUS: buf_puts(out, "'-'"); break;
    case TOK_STAR: buf_puts(out, "'*'"); break;
    case TOK_SLASH: buf_puts(out, "'/'"); break;
    case TOK_PERCENT: buf_puts(out, "'%'"); break;
    case TOK_POW: buf_puts(out, "'**'"); break;
    case TOK_EQ: buf_puts(out, "'='"); break;
    case TOK_NE: buf_puts(out, "'<>'"); break;
    case TOK_LT: buf_puts(out, "'<'"); break;
    case TOK_GT: buf_puts(out, "'>'"); break;
    case TOK_LE: buf_puts(out, "'<='"); break;
    case TOK_GE: buf_puts(out, "'>='"); break;
    case TOK_COMMA: buf_puts(out, "','"); break;
    case TOK_AT: buf_puts(out, "'@'"); break;
    case TOK_REDUCE_ADD: buf_puts(out, "'+/'"); break;
    case TOK_REDUCE_MUL: buf_puts(out, "'*/'"); break;
    case TOK_REDUCE_MAX: buf_puts(out, "'최대/'"); break;
    case TOK_REDUCE_MIN: buf_puts(out, "'최소/'"); break;
    case TOK_SCAN_ADD: buf_puts(out, "'+\\'"); break;
    case TOK_ASSIGN: buf_puts(out, "'<-'"); break;
    case TOK_LBRACKET: buf_puts(out, "'['"); break;
    case TOK_RBRACKET: buf_puts(out, "']'"); break;
    case TOK_LPAREN: buf_puts(out, "'('"); break;
    case TOK_RPAREN: buf_puts(out, "')'"); break;
    case TOK_LBRACE: buf_puts(out, "'{'"); break;
    case TOK_RBRACE: buf_puts(out, "'}'"); break;
    case TOK_SHOW: buf_puts(out, "'보여'"); break;
    case TOK_IF: buf_puts(out, "'만약'"); break;
    case TOK_THEN: buf_puts(out, "'그러면'"); break;
    case TOK_ELSE: buf_puts(out, "'아니면'"); break;
    case TOK_WHILE: buf_puts(out, "'동안'"); break;
    case TOK_FUNCTION: buf_puts(out, "'함수'"); break;
    case TOK_RETURN: buf_puts(out, "'돌려'"); break;
    case TOK_TRUE: buf_puts(out, "'참'"); break;
    case TOK_FALSE: buf_puts(out, "'거짓'"); break;
    case TOK_NIL: buf_puts(out, "'없음'"); break;
    case TOK_NEWLINE: buf_puts(out, "newline"); break;
    case TOK_EOF: buf_puts(out, "end of input"); break;
    }
}

/* ------------------------------------------------------------------------- */
/* Tokenizer                                                                  */
/* ------------------------------------------------------------------------- */

typedef struct Keyword {
    const char *word;
    size_t len;
    TokKind kind;
} Keyword;

static int same_word(const char *word, size_t len, const char *text)
{
    size_t other = strlen(text);
    return len == other && memcmp(word, text, len) == 0;
}

static int keyword_kind(const char *word, size_t len, int next_is_slash,
                        TokKind *kind)
{
    static const Keyword table[] = {
        {"보여", 6, TOK_SHOW},
        {"만약", 6, TOK_IF},
        {"그러면", 9, TOK_THEN},
        {"아니면", 9, TOK_ELSE},
        {"동안", 6, TOK_WHILE},
        {"함수", 6, TOK_FUNCTION},
        {"돌려", 6, TOK_RETURN},
        {"참", 3, TOK_TRUE},
        {"거짓", 6, TOK_FALSE},
        {"없음", 6, TOK_NIL},
    };
    for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
        if (same_word(word, len, table[i].word)) {
            *kind = table[i].kind;
            return 1;
        }
    }
    if (next_is_slash && same_word(word, len, "최대")) {
        *kind = TOK_REDUCE_MAX;
        return 1;
    }
    if (next_is_slash && same_word(word, len, "최소")) {
        *kind = TOK_REDUCE_MIN;
        return 1;
    }
    return 0;
}

static int add_simple(TokenVec *tokens, TokKind kind, unsigned long line)
{
    Token token;
    memset(&token, 0, sizeof(token));
    token.kind = kind;
    token.line = line;
    tokenvec_push(tokens, token);
    return 1;
}

int glyph_tokenize(const char *source, TokenVec *out, GlyphError *error)
{
    memset(out, 0, sizeof(*out));
    unsigned long line = 1;
    size_t total = strlen(source);

    /* Reject malformed UTF-8 up front, as the source contract is UTF-8. */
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

    size_t i = 0;
    while (i < total) {
        unsigned char c = (unsigned char)source[i];
        if (c == ' ' || c == '\t' || c == '\r') {
            i++;
            continue;
        }
        if (c == '\n') {
            add_simple(out, TOK_NEWLINE, line);
            line++;
            i++;
            continue;
        }
        if (c == '#') {
            while (i < total && source[i] != '\n')
                i++;
            continue;
        }
        if (c == ';') {
            add_simple(out, TOK_NEWLINE, line);
            i++;
            continue;
        }
        if (c >= '0' && c <= '9') {
            size_t start = i;
            while (i < total && source[i] >= '0' && source[i] <= '9')
                i++;
            if (i + 1 < total && source[i] == '.' &&
                source[i + 1] >= '0' && source[i + 1] <= '9') {
                i++;
                while (i < total && source[i] >= '0' && source[i] <= '9')
                    i++;
            }
            size_t len = i - start;
            char *text = copy_bytes(source + start, len);
            errno = 0;
            char *end = NULL;
            double number = strtod(text, &end);
            if (!end || *end != '\0') {
                set_error(error, line, "invalid number literal '%.*s'",
                          (int)len, text);
                free(text);
                glyph_tokens_free(out);
                return 0;
            }
            free(text);
            Token token;
            memset(&token, 0, sizeof(token));
            token.kind = TOK_NUM;
            token.line = line;
            token.number = number;
            tokenvec_push(out, token);
            continue;
        }
        if (c == '.' && i + 1 < total && source[i + 1] >= '0' &&
            source[i + 1] <= '9') {
            size_t start = i;
            i++;
            while (i < total && source[i] >= '0' && source[i] <= '9')
                i++;
            size_t len = i - start;
            char *text = copy_bytes(source + start, len);
            errno = 0;
            double number = strtod(text, NULL);
            free(text);
            Token token;
            memset(&token, 0, sizeof(token));
            token.kind = TOK_NUM;
            token.line = line;
            token.number = number;
            tokenvec_push(out, token);
            continue;
        }
        if (c == '"') {
            unsigned long start_line = line;
            GlyphBuf value;
            buf_init(&value);
            i++;
            int closed = 0;
            while (i < total) {
                if (source[i] == '"') {
                    i++;
                    closed = 1;
                    break;
                }
                if (source[i] == '\n')
                    break;
                if (source[i] == '\\') {
                    i++;
                    if (i >= total)
                        break;
                    size_t n = glyph_utf8_sequence(
                        (const unsigned char *)source + i, total - i, NULL);
                    char esc[5] = {0};
                    if (n == 0)
                        n = 1;
                    memcpy(esc, source + i, n);
                    switch (n == 1 ? esc[0] : '\0') {
                    case 'n': buf_putc(&value, '\n'); break;
                    case 't': buf_putc(&value, '\t'); break;
                    case 'r': buf_putc(&value, '\r'); break;
                    case '0': buf_putc(&value, '\0'); break;
                    case '\\': buf_putc(&value, '\\'); break;
                    case '"': buf_putc(&value, '"'); break;
                    default:
                        set_error(error, start_line,
                                  "unknown string escape '\\%.*s'",
                                  (int)n, esc);
                        buf_free(&value);
                        glyph_tokens_free(out);
                        return 0;
                    }
                    i += n;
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
                glyph_tokens_free(out);
                return 0;
            }
            size_t len = value.len;
            char *text = buf_take(&value, &len);
            Token token;
            memset(&token, 0, sizeof(token));
            token.kind = TOK_STR;
            token.line = start_line;
            token.text = text;
            token.text_len = len;
            tokenvec_push(out, token);
            continue;
        }

        uint32_t cp = 0;
        size_t n = glyph_utf8_sequence((const unsigned char *)source + i,
                                      total - i, &cp);
        if (n == 0) {
            set_error(error, line, "source is not valid UTF-8");
            glyph_tokens_free(out);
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
            int next_slash = i < total && source[i] == '/';
            TokKind kind;
            if (keyword_kind(source + start, len, next_slash, &kind)) {
                if (kind == TOK_REDUCE_MAX || kind == TOK_REDUCE_MIN)
                    i++;
                add_simple(out, kind, line);
            } else {
                Token token;
                memset(&token, 0, sizeof(token));
                token.kind = TOK_IDENT;
                token.line = line;
                token.text = copy_bytes(source + start, len);
                token.text_len = len;
                tokenvec_push(out, token);
            }
            continue;
        }

        switch (c) {
        case '+':
            if (i + 1 < total && source[i + 1] == '/') {
                add_simple(out, TOK_REDUCE_ADD, line);
                i += 2;
            } else if (i + 1 < total && source[i + 1] == '\\') {
                add_simple(out, TOK_SCAN_ADD, line);
                i += 2;
            } else {
                add_simple(out, TOK_PLUS, line);
                i++;
            }
            break;
        case '*':
            if (i + 1 < total && source[i + 1] == '*') {
                add_simple(out, TOK_POW, line);
                i += 2;
            } else if (i + 1 < total && source[i + 1] == '/') {
                add_simple(out, TOK_REDUCE_MUL, line);
                i += 2;
            } else {
                add_simple(out, TOK_STAR, line);
                i++;
            }
            break;
        case '-': add_simple(out, TOK_MINUS, line); i++; break;
        case '/': add_simple(out, TOK_SLASH, line); i++; break;
        case '%': add_simple(out, TOK_PERCENT, line); i++; break;
        case '=': add_simple(out, TOK_EQ, line); i++; break;
        case '<':
            if (i + 1 < total && source[i + 1] == '-') {
                add_simple(out, TOK_ASSIGN, line);
                i += 2;
            } else if (i + 1 < total && source[i + 1] == '>') {
                add_simple(out, TOK_NE, line);
                i += 2;
            } else if (i + 1 < total && source[i + 1] == '=') {
                add_simple(out, TOK_LE, line);
                i += 2;
            } else {
                add_simple(out, TOK_LT, line);
                i++;
            }
            break;
        case '>':
            if (i + 1 < total && source[i + 1] == '=') {
                add_simple(out, TOK_GE, line);
                i += 2;
            } else {
                add_simple(out, TOK_GT, line);
                i++;
            }
            break;
        case ',': add_simple(out, TOK_COMMA, line); i++; break;
        case '@': add_simple(out, TOK_AT, line); i++; break;
        case '[': add_simple(out, TOK_LBRACKET, line); i++; break;
        case ']': add_simple(out, TOK_RBRACKET, line); i++; break;
        case '(': add_simple(out, TOK_LPAREN, line); i++; break;
        case ')': add_simple(out, TOK_RPAREN, line); i++; break;
        case '{': add_simple(out, TOK_LBRACE, line); i++; break;
        case '}': add_simple(out, TOK_RBRACE, line); i++; break;
        default:
            set_error(error, line, "unexpected character '%.*s'",
                      (int)n, source + i);
            glyph_tokens_free(out);
            return 0;
        }
    }

    add_simple(out, TOK_EOF, line);
    return 1;
}
