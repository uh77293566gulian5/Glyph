#define _POSIX_C_SOURCE 200809L

#include "internal.h"

#include <errno.h>
#include <float.h>
#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

/* ------------------------------------------------------------------------- */
/* Buffer                                                                     */
/* ------------------------------------------------------------------------- */

void buf_init(GlyphBuf *buf)
{
    buf->data = NULL;
    buf->len = 0;
    buf->cap = 0;
}

void buf_free(GlyphBuf *buf)
{
    free(buf->data);
    buf->data = NULL;
    buf->len = 0;
    buf->cap = 0;
}

void buf_reserve(GlyphBuf *buf, size_t extra)
{
    if (extra > SIZE_MAX - buf->len - 1) {
        fputs("glyph: string too large\n", stderr);
        exit(1);
    }
    size_t need = buf->len + extra + 1;
    if (need <= buf->cap)
        return;
    size_t cap = buf->cap ? buf->cap : 64;
    while (cap < need) {
        if (cap > SIZE_MAX / 2) {
            cap = need;
            break;
        }
        cap *= 2;
    }
    char *data = realloc(buf->data, cap);
    if (!data) {
        fputs("glyph: out of memory\n", stderr);
        exit(1);
    }
    buf->data = data;
    buf->cap = cap;
}

void buf_append(GlyphBuf *buf, const char *data, size_t len)
{
    buf_reserve(buf, len);
    if (len)
        memcpy(buf->data + buf->len, data, len);
    buf->len += len;
    buf->data[buf->len] = '\0';
}

void buf_puts(GlyphBuf *buf, const char *text)
{
    buf_append(buf, text, strlen(text));
}

void buf_putc(GlyphBuf *buf, char c)
{
    buf_reserve(buf, 1);
    buf->data[buf->len++] = c;
    buf->data[buf->len] = '\0';
}

void buf_printf(GlyphBuf *buf, const char *fmt, ...)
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
    buf_reserve(buf, (size_t)n);
    vsnprintf(buf->data + buf->len, (size_t)n + 1, fmt, ap);
    va_end(ap);
    buf->len += (size_t)n;
}

char *buf_take(GlyphBuf *buf, size_t *len)
{
    if (!buf->data) {
        char *empty = malloc(1);
        if (!empty) {
            fputs("glyph: out of memory\n", stderr);
            exit(1);
        }
        empty[0] = '\0';
        if (len)
            *len = 0;
        return empty;
    }
    char *data = buf->data;
    if (len)
        *len = buf->len;
    buf->data = NULL;
    buf->len = 0;
    buf->cap = 0;
    return data;
}

char *fmt_alloc(const char *fmt, ...)
{
    va_list ap, copy;
    va_start(ap, fmt);
    va_copy(copy, ap);
    int n = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (n < 0) {
        va_end(ap);
        return NULL;
    }
    char *out = malloc((size_t)n + 1);
    if (!out) {
        va_end(ap);
        fputs("glyph: out of memory\n", stderr);
        exit(1);
    }
    vsnprintf(out, (size_t)n + 1, fmt, ap);
    va_end(ap);
    return out;
}

void set_error(GlyphError *error, unsigned long line, const char *fmt, ...)
{
    if (!error || error->msg)
        return;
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
    error->line = line;
    error->msg = message;
}

/* ------------------------------------------------------------------------- */
/* Arena                                                                      */
/* ------------------------------------------------------------------------- */

void *ast_alloc(GlyphInterp *interp, size_t size)
{
    const size_t alignment = sizeof(void *) > sizeof(double)
                                 ? sizeof(void *) : sizeof(double);
    size = (size + alignment - 1) & ~(alignment - 1);
    ArenaBlock *block = interp->arena;
    if (!block || block->used + size > block->capacity) {
        size_t capacity = 256 * 1024;
        if (size > capacity)
            capacity = size;
        block = malloc(sizeof(*block) + capacity);
        if (!block) {
            fputs("glyph: out of memory\n", stderr);
            exit(1);
        }
        block->next = interp->arena;
        block->used = 0;
        block->capacity = capacity;
        interp->arena = block;
    }
    void *memory = block->data + block->used;
    memset(memory, 0, size);
    block->used += size;
    return memory;
}

/* ------------------------------------------------------------------------- */
/* UTF-8 and Unicode classification                                           */
/* ------------------------------------------------------------------------- */

static int locale_ready;

void glyph_prepare_locale(void)
{
    if (locale_ready)
        return;
    /* Number parsing/printing never depends on the user's decimal separator. */
    setlocale(LC_NUMERIC, "C");
    /* Rust's char::is_alphabetic is locale independent.  glibc/macOS wide
     * character classes give us a close equivalent for source identifiers.
     * Try the usual UTF-8 names so that the result does not depend on LANG. */
    const char *names[] = {
        "en_US.UTF-8", "en_US.utf8", "UTF-8", "utf8", "C.UTF-8", NULL
    };
    for (int i = 0; names[i]; i++) {
        if (setlocale(LC_CTYPE, names[i])) {
            locale_ready = 1;
            return;
        }
    }
    setlocale(LC_CTYPE, "");
    locale_ready = 1;
}

/* Return the length of a valid UTF-8 sequence at s, or 0 when invalid. */
size_t glyph_utf8_sequence(const unsigned char *s, size_t len, uint32_t *cp)
{
    if (len == 0)
        return 0;
    unsigned char c = s[0];
    if (c < 0x80) {
        if (cp)
            *cp = c;
        return 1;
    }
    if (c < 0xC2)
        return 0;
    if (c < 0xE0) {
        if (len < 2 || (s[1] & 0xC0) != 0x80)
            return 0;
        if (cp)
            *cp = ((uint32_t)(c & 0x1F) << 6) | (uint32_t)(s[1] & 0x3F);
        return 2;
    }
    if (c < 0xF0) {
        if (len < 3 || (s[1] & 0xC0) != 0x80 || (s[2] & 0xC0) != 0x80)
            return 0;
        uint32_t v = ((uint32_t)(c & 0x0F) << 12)
                   | ((uint32_t)(s[1] & 0x3F) << 6)
                   | (uint32_t)(s[2] & 0x3F);
        if (v < 0x800 || (v >= 0xD800 && v <= 0xDFFF))
            return 0;
        if (cp)
            *cp = v;
        return 3;
    }
    if (c <= 0xF4) {
        if (len < 4 || (s[1] & 0xC0) != 0x80 ||
            (s[2] & 0xC0) != 0x80 || (s[3] & 0xC0) != 0x80)
            return 0;
        uint32_t v = ((uint32_t)(c & 0x07) << 18)
                   | ((uint32_t)(s[1] & 0x3F) << 12)
                   | ((uint32_t)(s[2] & 0x3F) << 6)
                   | (uint32_t)(s[3] & 0x3F);
        if (v < 0x10000 || v > 0x10FFFF)
            return 0;
        if (cp)
            *cp = v;
        return 4;
    }
    return 0;
}

int glyph_utf8_valid(const char *text, size_t len)
{
    size_t i = 0;
    while (i < len) {
        size_t n = glyph_utf8_sequence((const unsigned char *)text + i,
                                      len - i, NULL);
        if (n == 0)
            return 0;
        i += n;
    }
    return 1;
}

int glyph_is_ident_start(uint32_t cp)
{
    if (cp == '_' || (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z'))
        return 1;
    if (cp < 0x80) {
        glyph_prepare_locale();
        return iswalpha((wint_t)cp) != 0;
    }
    glyph_prepare_locale();
    return iswalpha((wint_t)cp) != 0;
}

int glyph_is_ident_continue(uint32_t cp)
{
    if (glyph_is_ident_start(cp) || (cp >= '0' && cp <= '9'))
        return 1;
    if (cp < 0x80)
        return cp == '_';
    glyph_prepare_locale();
    return iswalnum((wint_t)cp) != 0;
}

/* ------------------------------------------------------------------------- */
/* Stable number formatting                                                   */
/* ------------------------------------------------------------------------- */

/*
 * Rust's Display for f64 prints the shortest decimal that round-trips, in
 * fixed notation (never scientific).  C's printf gives us correctly rounded
 * conversions; trying precisions 1..17 finds the shortest round-tripping
 * digit string, and the small expander below turns its e-notation into the
 * same fixed form.
 */
static void append_shortest_fixed(GlyphBuf *out, double value)
{
    double x = value < 0 ? -value : value;
    char ebuf[64];
    int precision = 17;
    for (int p = 1; p <= 17; p++) {
        snprintf(ebuf, sizeof ebuf, "%.*e", p - 1, x);
        errno = 0;
        double back = strtod(ebuf, NULL);
        if (back == x) {
            precision = p;
            break;
        }
    }
    snprintf(ebuf, sizeof ebuf, "%.*e", precision - 1, x);

    char mantissa[32];
    int exponent = 0;
    char *ep = strchr(ebuf, 'e');
    if (!ep)
        ep = strchr(ebuf, 'E');
    if (ep) {
        exponent = atoi(ep + 1);
        *ep = '\0';
    }
    size_t mi = 0;
    for (char *p = ebuf; *p && *p != 'e' && *p != 'E'; p++) {
        if (*p >= '0' && *p <= '9')
            mantissa[mi++] = *p;
    }
    while (mi > 1 && mantissa[mi - 1] == '0')
        mi--;
    mantissa[mi] = '\0';
    if (value < 0)
        buf_putc(out, '-');

    int point = exponent + 1;   /* digits before the decimal point */
    if (point >= (int)mi) {
        buf_append(out, mantissa, mi);
        for (int i = (int)mi; i < point; i++)
            buf_putc(out, '0');
    } else if (point > 0) {
        buf_append(out, mantissa, (size_t)point);
        buf_putc(out, '.');
        buf_append(out, mantissa + point, mi - (size_t)point);
    } else {
        buf_puts(out, "0.");
        for (int i = 0; i < -point; i++)
            buf_putc(out, '0');
        buf_append(out, mantissa, mi);
    }
}

void format_number(GlyphBuf *out, double n)
{
    if (n != n) {
        buf_puts(out, "nan");
        return;
    }
    if (isinf(n)) {
        buf_puts(out, n > 0 ? "inf" : "-inf");
        return;
    }
    if (n == 0) {             /* also normalises -0.0 to 0 */
        buf_putc(out, '0');
        return;
    }
    if (n == trunc(n) && fabs(n) < 1e15) {
        char buf[64];
        snprintf(buf, sizeof buf, "%.0f", n);
        buf_puts(out, buf);
        return;
    }
    if (fabs(n) < 1e-9) {
        append_shortest_fixed(out, n);
        return;
    }
    /* Collapse floating-point noise such as 0.30000000000000004 to 0.3.
     * Avoid turning a finite large value into infinity while doing so. */
    double rounded = n;
    if (fabs(n) <= DBL_MAX / 1e12) {
        rounded = round(n * 1e12) / 1e12;
        if (rounded == 0)
            rounded = 0;
    }
    append_shortest_fixed(out, rounded);
}

void glyph_format_number(double value, char *out, size_t out_size)
{
    GlyphBuf buf;
    buf_init(&buf);
    format_number(&buf, value);
    if (out_size) {
        size_t n = buf.len < out_size - 1 ? buf.len : out_size - 1;
        if (n)
            memcpy(out, buf.data, n);
        out[n] = '\0';
    }
    buf_free(&buf);
}
