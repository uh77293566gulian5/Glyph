/*
 * Glyph — a right-to-left array language.
 * Public C API for the interpreter, the command-line shell and the native app.
 */
#ifndef GLYPH_H
#define GLYPH_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GLYPH_VERSION "2.0.0"

typedef struct GlyphError {
    unsigned long line;
    char *msg;
} GlyphError;

typedef struct GlyphResult {
    char *output;      /* text produced by 보여, always NUL terminated */
    size_t output_len;
    char *echo;        /* formatted final expression for REPL echo, or NULL */
    GlyphError error;  /* error.msg == NULL when successful */
} GlyphResult;

/* Opaque interpreter state.  Evaluating several snippets with one state keeps
 * variables and functions between calls (the REPL and the GUI editor use it). */
typedef struct GlyphInterp GlyphInterp;

GlyphInterp *glyph_interp_new(void);
void glyph_interp_free(GlyphInterp *interp);

/*
 * Parse and execute UTF-8 Glyph source.
 * echo != 0 makes a successful final bare expression statement available in
 * result.echo; this is used by the interactive front ends only.  With echo == 0
 * the observable behaviour is identical to "glyph eval"/"glyph run".
 */
GlyphResult glyph_interp_eval(GlyphInterp *interp, const char *source, int echo);
void glyph_result_free(GlyphResult *result);

/* Execute one snippet with a fresh state, then release that state. */
GlyphResult glyph_eval_once(const char *source);

/* Stable spelling of a Glyph number (shared by the engine and by tools). */
void glyph_format_number(double value, char *out, size_t out_size);

/* Returns 1 when the source parses as a complete Glyph program. */
int glyph_check_source(const char *source, GlyphError *error);

#ifdef __cplusplus
}
#endif

#endif
