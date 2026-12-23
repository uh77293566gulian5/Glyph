#define _POSIX_C_SOURCE 200809L

#include "browser.h"
#include "front.h"
#include "internal.h"
#include "examples_embedded.h"
#include "browser_gfront.h"

#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <CoreText/CoreText.h>
#include <objc/message.h>
#include <objc/runtime.h>

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef void *Id;
typedef signed char GBool;
#define BSEL(name) sel_registerName(name)

typedef struct GColor { double r, g, b, a; } GColor;
typedef enum GPage { PAGE_WORK, PAGE_DOCS, PAGE_ABOUT, PAGE_ERROR } GPage;

#define BROWSER_MAX_KEYS 48
#define BROWSER_MAX_GROUPS 8
#define BROWSER_HISTORY 64

typedef struct BrowserApp {
    FrontResult ui;
    const char *keys[BROWSER_MAX_KEYS];
    int key_count;
    const char *group_heads[BROWSER_MAX_GROUPS];
    int group_starts[BROWSER_MAX_GROUPS];
    int group_count;
    const char *example_names[GLYPH_EXAMPLE_COUNT];
    char *source;
    size_t source_len;
    int example_index;
    int run_count;
    long elapsed_ms;
    char *tape;
    size_t tape_len;
    int tape_history;
    char *status;
    GPage page;
    char *url;
    char *address;
    int address_editing;
    char *command;
    char *edit_buffer;
    size_t edit_cursor;
    int editing_source;
    char *history[BROWSER_HISTORY];
    int history_len;
    int history_pos;
    int width, height;
    int quit;
} BrowserApp;

static const GlyphEmbeddedExample b_examples[] = GLYPH_EXAMPLES_INITIALIZER;

typedef struct BGeometry {
    int w, h;
    CGRect back, forward, refresh, address;
    int action_x[6], action_w[6];
    int action_y, action_h;
    CGRect content;
    CGRect command;
    CGRect status;
    int left_w, right_w, center_w, gap;
    int center_x;
    CGRect work_examples, work_grammar, work_editor, work_tape, work_symbol, work_example_rows;
    int example_rows_y[GLYPH_EXAMPLE_COUNT];
    int example_row_h;
} BGeometry;

static struct {
    Id application;
    Id window;
    Id view;
    Id image;
    Id delegate;
    BrowserApp *app;
    int width, height;
} g_win;

static GColor rgb(double r, double g, double b) { GColor c = {r, g, b, 1}; return c; }
static GColor rgba(double r, double g, double b, double a) { GColor c = {r, g, b, a}; return c; }

#define COL_BG_TOP rgb(0.070, 0.090, 0.107)
#define COL_BG_BOTTOM rgb(0.035, 0.046, 0.057)
#define COL_PANEL rgb(0.074, 0.090, 0.105)
#define COL_PANEL2 rgb(0.093, 0.112, 0.128)
#define COL_BORDER rgb(0.165, 0.196, 0.227)
#define COL_LINE rgb(0.125, 0.149, 0.173)
#define COL_TEXT rgb(0.840, 0.870, 0.895)
#define COL_DIM rgb(0.470, 0.520, 0.570)
#define COL_FAINT rgb(0.310, 0.350, 0.390)
#define COL_ACCENT rgb(0.225, 0.835, 0.905)
#define COL_GREEN rgb(0.360, 0.800, 0.610)
#define COL_YELLOW rgb(0.930, 0.760, 0.430)
#define COL_ORANGE rgb(0.910, 0.580, 0.380)
#define COL_RED rgb(0.965, 0.430, 0.430)
#define COL_FIELD rgb(0.050, 0.063, 0.075)
#define COL_BUTTON rgb(0.153, 0.190, 0.226)
#define COL_BUTTON_HOT rgb(0.100, 0.370, 0.420)

/* ------------------------------------------------------------------------- */
/* App state and small helpers                                                */
/* ------------------------------------------------------------------------- */

static char *b_strdup(const char *text)
{
    char *copy = strdup(text ? text : "");
    if (!copy) {
        fputs("glyph: out of memory\n", stderr);
        exit(1);
    }
    return copy;
}

static void b_replace(char **slot, const char *text)
{
    char *copy = b_strdup(text);
    free(*slot);
    *slot = copy;
}

static void b_status(BrowserApp *app, const char *fmt, ...)
{
    va_list ap, copy;
    va_start(ap, fmt);
    va_copy(copy, ap);
    int n = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    char *text = malloc((size_t)n + 1);
    if (!text) {
        va_end(ap);
        fputs("glyph: out of memory\n", stderr);
        exit(1);
    }
    vsnprintf(text, (size_t)n + 1, fmt, ap);
    va_end(ap);
    free(app->status);
    app->status = text;
}

static size_t source_lines(const BrowserApp *app)
{
    if (app->source_len == 0)
        return 1;
    size_t lines = 0;
    for (size_t i = 0; i < app->source_len; i++)
        if (app->source[i] == '\n')
            lines++;
    if (app->source_len && app->source[app->source_len - 1] != '\n')
        lines++;
    return lines ? lines : 1;
}

static void b_set_source(BrowserApp *app, const char *source, size_t len)
{
    char *copy = malloc(len + 1);
    if (!copy) {
        fputs("glyph: out of memory\n", stderr);
        exit(1);
    }
    memcpy(copy, source, len);
    copy[len] = '\0';
    free(app->source);
    app->source = copy;
    app->source_len = len;
}

static void b_set_tape(BrowserApp *app, const char *text)
{
    free(app->tape);
    app->tape = b_strdup(text);
    app->tape_len = strlen(app->tape);
    app->tape_history = 0;
}

static void b_initial_tape(BrowserApp *app)
{
    b_set_tape(app,
        "실행을 입력하면 결과가 여기에 쌓입니다.\n"
        "예 1 ... 예 5 로 내장 예제를 불러오세요.\n");
}

static int b_prefix(const char *text, const char *prefix)
{
    return strncmp(text, prefix, strlen(prefix)) == 0;
}

static void b_trim_copy(const char *source, char *out, size_t size)
{
    const char *start = source;
    while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n')
        start++;
    size_t len = strlen(start);
    while (len > 0 && (start[len - 1] == ' ' || start[len - 1] == '\t' ||
                       start[len - 1] == '\r' || start[len - 1] == '\n'))
        len--;
    if (len >= size)
        len = size - 1;
    memcpy(out, start, len);
    out[len] = '\0';
}

/* ------------------------------------------------------------------------- */
/* Mini CoreText drawing layer                                               */
/* ------------------------------------------------------------------------- */

typedef struct BCanvas {
    int w, h;
    unsigned char *pixels;
    CGContextRef ctx;
    CGColorSpaceRef space;
} BCanvas;

static int b_canvas_init(BCanvas *canvas, int width, int height)
{
    memset(canvas, 0, sizeof(*canvas));
    canvas->w = width;
    canvas->h = height;
    canvas->pixels = calloc((size_t)width * (size_t)height * 4, 1);
    if (!canvas->pixels)
        return 0;
    canvas->space = CGColorSpaceCreateDeviceRGB();
    canvas->ctx = CGBitmapContextCreate(canvas->pixels, (size_t)width,
                                        (size_t)height, 8, (size_t)width * 4,
                                        canvas->space,
                                        kCGImageAlphaPremultipliedLast |
                                            kCGBitmapByteOrder32Big);
    if (!canvas->ctx) {
        CGColorSpaceRelease(canvas->space);
        free(canvas->pixels);
        return 0;
    }
    CGContextSetShouldAntialias(canvas->ctx, true);
    CGContextSetAllowsAntialiasing(canvas->ctx, true);
    CGContextSetInterpolationQuality(canvas->ctx, kCGInterpolationHigh);
    return 1;
}

static void b_canvas_free(BCanvas *canvas)
{
    if (canvas->ctx)
        CGContextRelease(canvas->ctx);
    if (canvas->space)
        CGColorSpaceRelease(canvas->space);
    free(canvas->pixels);
    memset(canvas, 0, sizeof(*canvas));
}

static CGRect b_top_rect(const BCanvas *canvas, double x, double y, double w,
                         double h)
{
    return CGRectMake(x, canvas->h - y - h, w, h);
}

static void b_fill_rect(BCanvas *canvas, double x, double y, double w, double h,
                        GColor color)
{
    CGContextSetRGBFillColor(canvas->ctx, color.r, color.g, color.b, color.a);
    CGContextFillRect(canvas->ctx, b_top_rect(canvas, x, y, w, h));
}

static void b_fill_round(BCanvas *canvas, double x, double y, double w,
                         double h, double radius, GColor fill)
{
    CGPathRef path = CGPathCreateWithRoundedRect(
        b_top_rect(canvas, x, y, w, h), radius, radius, NULL);
    CGContextSetRGBFillColor(canvas->ctx, fill.r, fill.g, fill.b, fill.a);
    CGContextAddPath(canvas->ctx, path);
    CGContextFillPath(canvas->ctx);
    CGPathRelease(path);
}

static void b_stroke_round(BCanvas *canvas, double x, double y, double w,
                           double h, double radius, GColor stroke, double width)
{
    CGPathRef path = CGPathCreateWithRoundedRect(
        b_top_rect(canvas, x, y, w, h), radius, radius, NULL);
    CGContextSetRGBStrokeColor(canvas->ctx, stroke.r, stroke.g, stroke.b, stroke.a);
    CGContextSetLineWidth(canvas->ctx, width);
    CGContextAddPath(canvas->ctx, path);
    CGContextStrokePath(canvas->ctx);
    CGPathRelease(path);
}

static void b_panel(BCanvas *canvas, CGRect rect, GColor fill, GColor border,
                    double radius)
{
    /* CGRect here is in logical top-left coordinates, not bottom-left. */
    b_fill_round(canvas, rect.origin.x, rect.origin.y, rect.size.width,
                 rect.size.height, radius, fill);
    b_stroke_round(canvas, rect.origin.x, rect.origin.y, rect.size.width,
                   rect.size.height, radius, border, 1.0);
}

static CFStringRef b_cfstr(const char *text)
{
    return CFStringCreateWithCString(kCFAllocatorDefault, text ? text : "",
                                     kCFStringEncodingUTF8);
}

static double b_text_width(CGContextRef ctx, const char *text, double size,
                           int bold)
{
    if (!text || !*text)
        return 0;
    (void)ctx;
    CFStringRef string = b_cfstr(text);
    CFStringRef font_name = bold ? CFSTR("Menlo-Bold") : CFSTR("Menlo");
    CTFontRef font = CTFontCreateWithName(font_name, size, NULL);
    const void *keys[] = { kCTFontAttributeName };
    const void *values[] = { font };
    CFDictionaryRef attrs = CFDictionaryCreate(
        kCFAllocatorDefault, keys, values, 1,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFAttributedStringRef attributed = CFAttributedStringCreate(
        kCFAllocatorDefault, string, attrs);
    CTLineRef line = CTLineCreateWithAttributedString(attributed);
    double width = CTLineGetTypographicBounds(line, NULL, NULL, NULL);
    CFRelease(line);
    CFRelease(attributed);
    CFRelease(attrs);
    CFRelease(font);
    CFRelease(string);
    return width;
}

typedef enum BAlign { BA_LEFT, BA_CENTER, BA_RIGHT } BAlign;

/* x/y/w are logical top-left coordinates.  Returns the drawn text width. */
static double b_text(BCanvas *canvas, double x, double y, double w,
                     const char *text, double size, int bold, GColor color,
                     BAlign align)
{
    if (!text || !*text || w <= 0)
        return 0;
    CGContextRef ctx = canvas->ctx;
    CFStringRef string = b_cfstr(text);
    CFStringRef font_name = bold ? CFSTR("Menlo-Bold") : CFSTR("Menlo");
    CTFontRef font = CTFontCreateWithName(font_name, size, NULL);
    CGColorRef cgcolor = CGColorCreateGenericRGB(color.r, color.g, color.b,
                                                 color.a);
    const void *keys[] = { kCTFontAttributeName, kCTForegroundColorAttributeName };
    const void *values[] = { font, cgcolor };
    CFDictionaryRef attrs = CFDictionaryCreate(
        kCFAllocatorDefault, keys, values, 2,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFAttributedStringRef attributed = CFAttributedStringCreate(
        kCFAllocatorDefault, string, attrs);
    CTLineRef line = CTLineCreateWithAttributedString(attributed);
    CGFloat ascent = 0, descent = 0, leading = 0;
    double width = CTLineGetTypographicBounds(line, &ascent, &descent, &leading);
    double start = x;
    if (align == BA_CENTER)
        start = x + (w - width) / 2;
    else if (align == BA_RIGHT)
        start = x + w - width;
    if (start < x)
        start = x;
    CGContextSaveGState(ctx);
    CGContextClipToRect(ctx, b_top_rect(canvas, x, y, w, ascent + descent + 4));
    CGContextSetTextMatrix(ctx, CGAffineTransformIdentity);
    CGContextSetTextPosition(ctx, start, canvas->h - (y + ascent));
    CTLineDraw(line, ctx);
    CGContextRestoreGState(ctx);
    CFRelease(line);
    CFRelease(attributed);
    CFRelease(attrs);
    CFRelease(cgcolor);
    CFRelease(font);
    CFRelease(string);
    return width;
}

static void b_background(BCanvas *canvas)
{
    for (int y = 0; y < canvas->h; y++) {
        double t = canvas->h > 1 ? (double)y / (double)(canvas->h - 1) : 0;
        GColor c = rgba(COL_BG_TOP.r + (COL_BG_BOTTOM.r - COL_BG_TOP.r) * t,
                        COL_BG_TOP.g + (COL_BG_BOTTOM.g - COL_BG_TOP.g) * t,
                        COL_BG_TOP.b + (COL_BG_BOTTOM.b - COL_BG_TOP.b) * t, 1);
        b_fill_rect(canvas, 0, y, canvas->w, 1, c);
    }
}

/* ------------------------------------------------------------------------- */
/* Loading the UI data from Glyph Front                                       */
/* ------------------------------------------------------------------------- */

static void b_collect_tree(BrowserApp *app, const FrontTreeNode *node)
{
    const char *kind = front_tree_kind(node, NULL);
    const char *text = front_tree_text(node, NULL);
    if (strcmp(kind, "키") == 0 && app->key_count < BROWSER_MAX_KEYS)
        app->keys[app->key_count++] = text;
    if (strcmp(kind, "칩") == 0) {
        const char *action = front_tree_attr(node, "동작");
        int index = 0;
        if (action && b_prefix(action, "예제:"))
            index = atoi(action + strlen("예제:")) - 1;
        if (index >= 0 && index < GLYPH_EXAMPLE_COUNT)
            app->example_names[index] = text;
    }
    if (strcmp(kind, "라벨") == 0 && text && b_prefix(text, "▸") &&
        app->group_count < BROWSER_MAX_GROUPS) {
        app->group_heads[app->group_count] = text;
        app->group_starts[app->group_count] = app->key_count;
        app->group_count++;
    }
    for (size_t i = 0; i < front_tree_child_count(node); i++)
        b_collect_tree(app, front_tree_child(node, i));
}

static int b_example_index(const BrowserApp *app, const char *number_text)
{
    char *end = NULL;
    errno = 0;
    long value = strtol(number_text, &end, 10);
    (void)app;
    while (end && (*end == ' ' || *end == '\t'))
        end++;
    if (errno || end == number_text || (end && *end) || value < 1 ||
        value > GLYPH_EXAMPLE_COUNT)
        return -1;
    return (int)value - 1;
}

static void b_load_example(BrowserApp *app, int zero_based)
{
    if (zero_based < 0 || zero_based >= GLYPH_EXAMPLE_COUNT)
        return;
    app->example_index = zero_based;
    const char *source = b_examples[zero_based].source;
    b_set_source(app, source, strlen(source));
    app->run_count = 0;
    app->elapsed_ms = 0;
    b_initial_tape(app);
    b_status(app, "예제 %d · %s", zero_based + 1, b_examples[zero_based].name);
}


static GPage b_resolve_url(const char *input, char **canonical)
{
    char trimmed[2048];
    b_trim_copy(input ? input : "", trimmed, sizeof(trimmed));
    if (!strcmp(trimmed, "glyph://browse/작업.gph") ||
        !strcmp(trimmed, "glyph://browse/work.gph") ||
        !strcmp(trimmed, "browse/작업.gph") || !strcmp(trimmed, "작업.gph") ||
        !strcmp(trimmed, "작업") || !strcmp(trimmed, "work") ||
        !strcmp(trimmed, "home") || !strcmp(trimmed, "홈")) {
        *canonical = b_strdup("glyph://browse/작업.gph");
        return PAGE_WORK;
    }
    if (!strcmp(trimmed, "glyph://docs") || !strcmp(trimmed, "docs") ||
        !strcmp(trimmed, "도움말") || !strcmp(trimmed, "help")) {
        *canonical = b_strdup("glyph://docs");
        return PAGE_DOCS;
    }
    if (!strcmp(trimmed, "glyph://about") || !strcmp(trimmed, "about") ||
        !strcmp(trimmed, "정보")) {
        *canonical = b_strdup("glyph://about");
        return PAGE_ABOUT;
    }
    *canonical = b_strdup(trimmed[0] ? trimmed : "(빈 주소)");
    return PAGE_ERROR;
}

static void b_history_push(BrowserApp *app, const char *url)
{
    if (app->history_pos + 1 < app->history_len) {
        for (int i = app->history_pos + 1; i < app->history_len; i++)
            free(app->history[i]);
        app->history_len = app->history_pos + 1;
    }
    if (app->history_len >= BROWSER_HISTORY) {
        free(app->history[0]);
        for (int i = 1; i < app->history_len; i++)
            app->history[i - 1] = app->history[i];
        app->history_len--;
        app->history_pos--;
    }
    app->history[app->history_len++] = b_strdup(url);
    app->history_pos = app->history_len - 1;
}

static void b_navigate(BrowserApp *app, const char *input, int record)
{
    char *canonical = NULL;
    GPage page = b_resolve_url(input, &canonical);
    app->page = page;
    b_replace(&app->url, canonical);
    if (record) {
        b_history_push(app, canonical);
    }
    free(canonical);
}

static void b_go_back(BrowserApp *app)
{
    if (app->history_pos <= 0) {
        b_status(app, "뒤로 갈 기록이 없습니다");
        return;
    }
    app->history_pos--;
    char *resolved = NULL;
    app->page = b_resolve_url(app->history[app->history_pos], &resolved);
    free(app->url);
    app->url = resolved;
    b_status(app, "뒤로 · %s", app->page == PAGE_DOCS ? "도움말" :
                     app->page == PAGE_ABOUT ? "정보" : "작업");
}

static void b_go_forward(BrowserApp *app)
{
    if (app->history_pos + 1 >= app->history_len) {
        b_status(app, "앞으로 갈 기록이 없습니다");
        return;
    }
    app->history_pos++;
    char *resolved = NULL;
    app->page = b_resolve_url(app->history[app->history_pos], &resolved);
    free(app->url);
    app->url = resolved;
    b_status(app, "앞으로 · %s", app->page == PAGE_DOCS ? "도움말" :
                     app->page == PAGE_ABOUT ? "정보" : "작업");
}


/* ------------------------------------------------------------------------- */
/* Geometry and command/state handling                                        */
/* ------------------------------------------------------------------------- */

static const char *B_ACTIONS[6] = {"실행", "예제", "지우기", "도움말", "편집", "종료"};
static const char *B_HINTS[6] = {"Enter", "N", "D", "H", "E", "Q"};

static int b_clamp(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void b_geometry(const BrowserApp *app, BGeometry *g)
{
    memset(g, 0, sizeof(*g));
    int W = app->width, H = app->height;
    g->w = W; g->h = H;
    g->back = CGRectMake(16, 56, 32, 32);
    g->forward = CGRectMake(54, 56, 32, 32);
    g->refresh = CGRectMake(92, 56, 32, 32);
    g->address = CGRectMake(130, 56, W - 146, 32);
    g->action_y = 100;
    g->action_h = 34;
    static const int fixed_widths[6] = {94, 82, 82, 96, 72, 80};
    int x = 16;
    int scale = W >= 900 ? 1 : 0;
    for (int i = 0; i < 6; i++) {
        int w = fixed_widths[i];
        if (!scale)
            w = b_clamp(w * (W - 32) / 560, 48, w);
        g->action_x[i] = x;
        g->action_w[i] = w;
        x += w + 8;
    }
    int content_top = 146;
    int command_y = H - 74;
    g->command = CGRectMake(16, command_y, W - 32, 36);
    g->status = CGRectMake(0, H - 28, W, 28);
    g->content = CGRectMake(16, content_top, W - 32, command_y - 8 - content_top);
    g->gap = 10;
    g->left_w = b_clamp((int)(W * 0.197), 170, 210);
    g->right_w = b_clamp((int)(W * 0.293), 235, 300);
    g->center_w = W - 32 - g->left_w - g->right_w - 2 * g->gap;
    g->center_x = 16 + g->left_w + g->gap;
    int right_x = g->center_x + g->center_w + g->gap;
    int ctop = content_top;
    int ch = (int)g->content.size.height;
    g->work_symbol = CGRectMake(16, ctop, g->left_w, ch);
    int editor_h = (int)((ch - g->gap) * 0.56);
    g->work_editor = CGRectMake(g->center_x, ctop, g->center_w, editor_h);
    g->work_tape = CGRectMake(g->center_x, ctop + editor_h + g->gap,
                              g->center_w, ch - editor_h - g->gap);
    int examples_h = (int)((ch - g->gap) * 0.53);
    g->work_examples = CGRectMake(right_x, ctop, g->right_w, examples_h);
    g->work_grammar = CGRectMake(right_x, ctop + examples_h + g->gap,
                                 g->right_w, ch - examples_h - g->gap);
    g->example_row_h = (int)((g->work_examples.size.height - 48) /
                             GLYPH_EXAMPLE_COUNT);
    if (g->example_row_h < 20)
        g->example_row_h = 20;
    for (int i = 0; i < GLYPH_EXAMPLE_COUNT; i++)
        g->example_rows_y[i] = (int)g->work_examples.origin.y + 45 +
                               i * g->example_row_h;
}

static void b_append_bytes(char **buffer, const char *bytes, size_t len)
{
    size_t old = *buffer ? strlen(*buffer) : 0;
    char *grown = realloc(*buffer, old + len + 1);
    if (!grown) {
        fputs("glyph: out of memory\n", stderr);
        exit(1);
    }
    memcpy(grown + old, bytes, len);
    grown[old + len] = '\0';
    *buffer = grown;
}

static void b_pop_codepoint(char *buffer)
{
    if (!buffer || !*buffer)
        return;
    size_t len = strlen(buffer);
    size_t cut = len - 1;
    while (cut > 0 && ((unsigned char)buffer[cut] & 0xC0) == 0x80)
        cut--;
    buffer[cut] = '\0';
}

static size_t b_utf8_prev(const char *text, size_t pos)
{
    if (!pos)
        return 0;
    pos--;
    while (pos > 0 && ((unsigned char)text[pos] & 0xC0) == 0x80)
        pos--;
    return pos;
}

static size_t b_utf8_next(const char *text, size_t pos, size_t len)
{
    if (pos >= len)
        return len;
    pos++;
    while (pos < len && ((unsigned char)text[pos] & 0xC0) == 0x80)
        pos++;
    return pos;
}

static size_t b_text_line_start(const char *text, size_t pos)
{
    while (pos > 0 && text[pos - 1] != '\n')
        pos--;
    return pos;
}

static size_t b_text_line_end(const char *text, size_t pos)
{
    while (text[pos] && text[pos] != '\n')
        pos++;
    return pos;
}

static size_t b_line_column(const char *text, size_t pos)
{
    size_t start = b_text_line_start(text, pos);
    size_t column = 0;
    while (start < pos) {
        start = b_utf8_next(text, start, pos);
        column++;
    }
    return column;
}

static size_t b_offset_for_column(const char *text, size_t start, size_t column)
{
    size_t pos = start;
    while (column > 0 && text[pos] && text[pos] != '\n') {
        pos = b_utf8_next(text, pos, strlen(text));
        column--;
    }
    return pos;
}

static void b_edit_insert(char **buffer, size_t *cursor, const char *bytes,
                          size_t len)
{
    size_t old = strlen(*buffer);
    if (*cursor > old)
        *cursor = old;
    char *grown = realloc(*buffer, old + len + 1);
    if (!grown) {
        fputs("glyph: out of memory\n", stderr);
        exit(1);
    }
    memmove(grown + *cursor + len, grown + *cursor, old - *cursor + 1);
    memcpy(grown + *cursor, bytes, len);
    *cursor += len;
    *buffer = grown;
}

static void b_edit_delete_backward(char **buffer, size_t *cursor)
{
    if (*cursor == 0)
        return;
    size_t len = strlen(*buffer);
    size_t previous = b_utf8_prev(*buffer, *cursor);
    memmove(*buffer + previous, *buffer + *cursor, len - *cursor + 1);
    *cursor = previous;
}

static void b_edit_delete_forward(char **buffer, size_t *cursor)
{
    size_t len = strlen(*buffer);
    if (*cursor >= len)
        return;
    size_t next = b_utf8_next(*buffer, *cursor, len);
    memmove(*buffer + *cursor, *buffer + next, len - next + 1);
}

static size_t b_count_lines(const char *data, size_t len)
{
    if (len == 0)
        return 1;
    size_t lines = 0;
    for (size_t i = 0; i < len; i++)
        if (data[i] == '\n')
            lines++;
    if (len && data[len - 1] != '\n')
        lines++;
    return lines ? lines : 1;
}

static void b_address_start(BrowserApp *app)
{
    if (app->editing_source)
        return;
    app->address_editing = 1;
    if (app->address)
        app->address[0] = '\0';
}

static void b_source_edit_start(BrowserApp *app)
{
    free(app->edit_buffer);
    app->edit_buffer = b_strdup(app->source);
    app->edit_cursor = strlen(app->edit_buffer);
    app->editing_source = 1;
    app->address_editing = 0;
    b_status(app, "편집 중 · Esc 저장");
}

static void b_source_edit_finish(BrowserApp *app, int save)
{
    if (!app->editing_source)
        return;
    if (save) {
        size_t len = strlen(app->edit_buffer);
        b_set_source(app, app->edit_buffer, len);
        b_status(app, "편집 완료 · %zu줄", source_lines(app));
    } else {
        b_status(app, "편집 취소 · 코드 유지");
    }
    app->editing_source = 0;
    app->edit_cursor = 0;
    free(app->edit_buffer);
    app->edit_buffer = NULL;
}

static void b_tape_prepend(BrowserApp *app, const char *record, size_t len)
{
    char *line = malloc(len + 1);
    if (!line) {
        fputs("glyph: out of memory\n", stderr);
        exit(1);
    }
    memcpy(line, record, len);
    line[len] = '\0';
    if (app->tape_history && app->tape_len) {
        size_t total = len + 1 + app->tape_len;
        char *combined = malloc(total + 1);
        if (!combined) {
            fputs("glyph: out of memory\n", stderr);
            exit(1);
        }
        memcpy(combined, line, len);
        combined[len] = '\n';
        memcpy(combined + len + 1, app->tape, app->tape_len);
        combined[total] = '\0';
        free(app->tape);
        free(line);
        app->tape = combined;
        app->tape_len = total;
    } else {
        free(app->tape);
        app->tape = line;
        app->tape_len = len;
    }
    app->tape_history = 1;
}

static void b_execute(BrowserApp *app)
{
    struct timespec before, after;
    clock_gettime(CLOCK_MONOTONIC, &before);
    GlyphResult result = glyph_eval_once(app->source);
    clock_gettime(CLOCK_MONOTONIC, &after);
    app->run_count++;
    app->elapsed_ms = (after.tv_sec - before.tv_sec) * 1000L +
                      (after.tv_nsec - before.tv_nsec) / 1000000L;

    GlyphBuf record;
    buf_init(&record);
    buf_printf(&record, "실행 %03d · %s · %ldms\n", app->run_count,
               result.error.msg ? "오류" : "성공", app->elapsed_ms);
    if (result.output_len)
        buf_append(&record, result.output, result.output_len);
    if (result.error.msg) {
        buf_printf(&record, "Glyph error [line %lu]: %s\n",
                   result.error.line, result.error.msg);
        b_status(app, "마지막 실행 · 오류");
    } else {
        b_status(app, "마지막 실행 · 성공");
    }
    b_tape_prepend(app, record.data ? record.data : "", record.len);
    buf_free(&record);
    glyph_result_free(&result);
}

static void b_clear(BrowserApp *app)
{
    b_set_source(app, "# 새 슬레이트\n", strlen("# 새 슬레이트\n"));
    b_initial_tape(app);
    app->run_count = 0;
    app->elapsed_ms = 0;
    b_status(app, "지움 · 새 슬레이트");
}

static void b_navigate_status(BrowserApp *app)
{
    switch (app->page) {
    case PAGE_WORK: b_status(app, "작업 공간 · 로컬 파일"); break;
    case PAGE_DOCS: b_status(app, "도움말"); break;
    case PAGE_ABOUT: b_status(app, "브라우저 정보"); break;
    case PAGE_ERROR: b_status(app, "주소를 열 수 없음 · %s", app->url); break;
    }
}

static void b_submit_address(BrowserApp *app)
{
    char input[2048];
    b_trim_copy(app->address ? app->address : "", input, sizeof(input));
    if (!input[0])
        strcpy(input, "glyph://browse/작업.gph");
    b_navigate(app, input, 1);
    app->address_editing = 0;
    if (app->address)
        app->address[0] = '\0';
    if (app->page == PAGE_ERROR)
        b_status(app, "알 수 없는 주소: %s", input);
    else
        b_navigate_status(app);
}

static void b_execute_command(BrowserApp *app, const char *raw)
{
    char command[2048];
    b_trim_copy(raw, command, sizeof(command));
    if (!command[0])
        return;
    if (!strcmp(command, "실행") || !strcmp(command, "run")) {
        b_execute(app);
    } else if (!strcmp(command, "예제") || !strcmp(command, "next") ||
               !strcmp(command, "example")) {
        b_load_example(app, (app->example_index + 1) % GLYPH_EXAMPLE_COUNT);
    } else if (b_prefix(command, "예 ") || b_prefix(command, "예제 ")) {
        const char *number = command + (strncmp(command, "예 ", strlen("예 ")) == 0
                                           ? (int)strlen("예 ") : (int)strlen("예제 "));
        int index = b_example_index(app, number);
        if (index < 0)
            b_status(app, "예제 번호는 1..5 입니다");
        else
            b_load_example(app, index);
    } else if (!strcmp(command, "지우기") || !strcmp(command, "clear")) {
        b_clear(app);
    } else if (!strcmp(command, "도움말") || !strcmp(command, "help")) {
        b_navigate(app, "glyph://docs", 1);
        b_navigate_status(app);
    } else if (!strcmp(command, "편집") || !strcmp(command, "edit")) {
        b_source_edit_start(app);
    } else if (!strcmp(command, "주소") || !strcmp(command, "주소창") ||
               !strcmp(command, "address") || !strcmp(command, "url")) {
        b_address_start(app);
        b_status(app, "주소 입력 · Enter 이동 · Esc 취소");
    } else if (!strcmp(command, "뒤로") || !strcmp(command, "back")) {
        b_go_back(app);
    } else if (!strcmp(command, "앞으로") || !strcmp(command, "forward")) {
        b_go_forward(app);
    } else if (!strcmp(command, "새로고침") || !strcmp(command, "refresh")) {
        b_status(app, "새로고침 · %s", app->url);
    } else if (!strcmp(command, "홈") || !strcmp(command, "home")) {
        b_navigate(app, "glyph://browse/작업.gph", 1);
        b_navigate_status(app);
    } else if (!strcmp(command, "종료") || !strcmp(command, "quit")) {
        app->quit = 1;
        b_status(app, "종료");
    } else {
        b_status(app, "알 수 없는 명령: %s", command);
    }
}

static void b_feed_text(BrowserApp *app, const char *text)
{
    size_t i = 0, len = strlen(text);
    while (i < len) {
        uint32_t cp = 0;
        size_t n = glyph_utf8_sequence((const unsigned char *)text + i,
                                      len - i, &cp);
        if (n == 0) {
            n = 1;
            cp = '?';
        }
        const char *chunk = text + i;
        i += n;

        if (app->editing_source) {
            size_t len = strlen(app->edit_buffer);
            if (cp == 0x1b) {
                b_source_edit_finish(app, 1);
            } else if (cp == 0x7f || cp == 0x08) {
                b_edit_delete_backward(&app->edit_buffer, &app->edit_cursor);
            } else if (cp == 0xF728) {              /* forward delete */
                b_edit_delete_forward(&app->edit_buffer, &app->edit_cursor);
            } else if (cp == 0xF702) {              /* left */
                app->edit_cursor = b_utf8_prev(app->edit_buffer, app->edit_cursor);
            } else if (cp == 0xF703) {              /* right */
                app->edit_cursor = b_utf8_next(app->edit_buffer, app->edit_cursor, len);
            } else if (cp == 0xF729) {              /* home */
                app->edit_cursor = b_text_line_start(app->edit_buffer, app->edit_cursor);
            } else if (cp == 0xF72B) {              /* end */
                app->edit_cursor = b_text_line_end(app->edit_buffer, app->edit_cursor);
            } else if (cp == 0xF700 || cp == 0xF701) { /* up / down */
                size_t start = b_text_line_start(app->edit_buffer, app->edit_cursor);
                size_t column = b_line_column(app->edit_buffer, app->edit_cursor);
                if (cp == 0xF700) {
                    if (start > 0) {
                        size_t previous_end = start - 1;
                        size_t previous_start = b_text_line_start(app->edit_buffer,
                                                                   previous_end);
                        app->edit_cursor = b_offset_for_column(app->edit_buffer,
                                                               previous_start, column);
                    }
                } else {
                    size_t end = b_text_line_end(app->edit_buffer, app->edit_cursor);
                    if (end < len) {
                        size_t next_start = end + 1;
                        app->edit_cursor = b_offset_for_column(app->edit_buffer,
                                                               next_start, column);
                    }
                }
            } else if (cp == '\r' || cp == '\n') {
                b_edit_insert(&app->edit_buffer, &app->edit_cursor, "\n", 1);
            } else if (cp == '\t') {
                b_edit_insert(&app->edit_buffer, &app->edit_cursor, "  ", 2);
            } else if (cp >= 0x20 && cp < 0xF700) {
                b_edit_insert(&app->edit_buffer, &app->edit_cursor, chunk, n);
            }
            continue;
        }
        if (cp >= 0xF700 && cp <= 0xF8FF)
            continue; /* special keys (arrows/navigation) have no command meaning */
        if (cp == 0x0c) {
            b_address_start(app);
            b_status(app, "주소 입력 · Enter 이동 · Esc 취소");
            continue;
        }
        if (cp == 0x1b) {
            if (app->address_editing) {
                app->address_editing = 0;
                if (app->address) app->address[0] = '\0';
                b_status(app, "주소 편집 취소");
            } else if (app->command && app->command[0]) {
                app->command[0] = '\0';
                b_status(app, "입력 지움");
            } else {
                b_go_back(app);
            }
            continue;
        }
        if (app->address_editing) {
            if (cp == '\r' || cp == '\n') {
                b_submit_address(app);
            } else if (cp == 0x7f || cp == 0x08) {
                b_pop_codepoint(app->address);
            } else if (cp >= 0x20) {
                b_append_bytes(&app->address, chunk, n);
            }
            continue;
        }
        if (cp == '\r' || cp == '\n') {
            b_execute_command(app, app->command);
            if (app->command)
                app->command[0] = '\0';
            continue;
        }
        if (cp == 0x7f || cp == 0x08) {
            b_pop_codepoint(app->command);
            continue;
        }
        if (cp >= 0x20 && cp != 0x7f)
            b_append_bytes(&app->command, chunk, n);
    }
}

static void b_click(BrowserApp *app, int x, int y)
{
    BGeometry g;
    b_geometry(app, &g);
    if (CGRectContainsPoint(g.back, CGPointMake(x, y))) {
        b_go_back(app);
        return;
    }
    if (CGRectContainsPoint(g.forward, CGPointMake(x, y))) {
        b_go_forward(app);
        return;
    }
    if (CGRectContainsPoint(g.refresh, CGPointMake(x, y))) {
        b_status(app, "새로고침 · %s", app->url);
        return;
    }
    if (CGRectContainsPoint(g.address, CGPointMake(x, y))) {
        b_address_start(app);
        b_status(app, "주소 입력 · Enter 이동 · Esc 취소");
        return;
    }
    if (y >= g.action_y && y < g.action_y + g.action_h) {
        for (int i = 0; i < 6; i++) {
            if (x >= g.action_x[i] && x < g.action_x[i] + g.action_w[i]) {
                b_execute_command(app, B_ACTIONS[i]);
                return;
            }
        }
    }
    if (app->page == PAGE_WORK) {
        for (int i = 0; i < GLYPH_EXAMPLE_COUNT; i++) {
            if (x >= g.work_examples.origin.x + 10 &&
                x < g.work_examples.origin.x + g.work_examples.size.width - 10 &&
                y >= g.example_rows_y[i] &&
                y < g.example_rows_y[i] + g.example_row_h) {
                b_load_example(app, i);
                return;
            }
        }
    }
}


/* ------------------------------------------------------------------------- */
/* Drawing: chrome and pages                                                  */
/* ------------------------------------------------------------------------- */

static void b_panel_heading(BCanvas *canvas, CGRect rect, const char *title,
                            const char *description, GColor title_color)
{
    b_panel(canvas, rect, COL_PANEL, COL_BORDER, 10);
    double x = rect.origin.x + 14;
    double y = rect.origin.y + 11;
    double tw = rect.size.width - 28;
    if (description) {
        double dw = b_text_width(NULL, description, 10.5, 0);
        b_text(canvas, x, y + 1, tw - dw - 8, description, 10.5, 0,
               COL_FAINT, BA_RIGHT);
        tw -= dw + 12;
    }
    b_text(canvas, x, y, tw, title, 12.5, 1, title_color, BA_LEFT);
}


static void b_draw_chrome(BrowserApp *app, BCanvas *canvas, const BGeometry *g)
{
    int W = g->w;
    /* top brand bar and the toolbar share a slightly lighter band */
    b_fill_rect(canvas, 0, 0, W, 55, rgba(0.059, 0.077, 0.092, 1));
    b_fill_rect(canvas, 0, 54, W, 1, rgba(0.154, 0.197, 0.226, 1));
    b_fill_round(canvas, 18, 12, 32, 32, 9, COL_ACCENT);
    b_text(canvas, 18, 18, 32, "G", 20, 1, rgba(0.035, 0.075, 0.085, 1),
           BA_CENTER);
    b_text(canvas, 59, 8, 420, "글리프", 23, 1, COL_TEXT, BA_LEFT);
    b_text(canvas, 60, 35, 430, "소스로 그리는 배열 언어 브라우저", 11, 0,
           COL_DIM, BA_LEFT);
    b_text(canvas, W - 296, 25, 278, "자체 렌더 · 웹 기술 없음", 11.5, 0,
           COL_DIM, BA_RIGHT);

    b_fill_round(canvas, g->back.origin.x, g->back.origin.y, 32, 32, 8,
                 COL_BUTTON);
    b_stroke_round(canvas, g->back.origin.x, g->back.origin.y, 32, 32, 8,
                   COL_BORDER, 1);
    b_text(canvas, g->back.origin.x, g->back.origin.y + 4, 32, "←", 18.0, 0,
           COL_TEXT, BA_CENTER);
    b_fill_round(canvas, g->forward.origin.x, g->forward.origin.y, 32, 32, 8,
                 COL_BUTTON);
    b_stroke_round(canvas, g->forward.origin.x, g->forward.origin.y, 32, 32, 8,
                   COL_BORDER, 1);
    b_text(canvas, g->forward.origin.x, g->forward.origin.y + 4, 32, "→", 18.0, 0,
           COL_TEXT, BA_CENTER);
    b_fill_round(canvas, g->refresh.origin.x, g->refresh.origin.y, 32, 32, 8,
                 COL_BUTTON);
    b_stroke_round(canvas, g->refresh.origin.x, g->refresh.origin.y, 32, 32, 8,
                   COL_BORDER, 1);
    b_text(canvas, g->refresh.origin.x, g->refresh.origin.y + 5, 32, "↻", 17.0,
           0, COL_TEXT, BA_CENTER);

    b_fill_round(canvas, g->address.origin.x, g->address.origin.y,
                 g->address.size.width, g->address.size.height, 8,
                 COL_FIELD);
    b_stroke_round(canvas, g->address.origin.x, g->address.origin.y,
                   g->address.size.width, g->address.size.height, 8,
                   app->address_editing ? COL_ACCENT : COL_BORDER,
                   app->address_editing ? 1.5 : 1.0);
    b_fill_round(canvas, g->address.origin.x + 10,
                 g->address.origin.y + 12, 7, 7, 2, COL_ACCENT);
    char address_text[4096];
    if (app->address_editing)
        snprintf(address_text, sizeof(address_text), "%s▌",
                 app->address ? app->address : "");
    else
        snprintf(address_text, sizeof(address_text), "%s", app->url ? app->url : "");
    b_text(canvas, g->address.origin.x + 25, g->address.origin.y + 8,
           g->address.size.width - 70, address_text, 12.5, 0,
           app->address_editing ? COL_ACCENT : COL_TEXT, BA_LEFT);
    b_text(canvas, g->address.origin.x + g->address.size.width - 38,
           g->address.origin.y + 8, 28, "RTL", 10, 0, COL_FAINT, BA_RIGHT);

    for (int i = 0; i < 6; i++) {
        b_fill_round(canvas, g->action_x[i], g->action_y, g->action_w[i],
                     g->action_h, 7, COL_BUTTON);
        b_stroke_round(canvas, g->action_x[i], g->action_y, g->action_w[i],
                       g->action_h, 7,
                       i == 0 ? COL_ACCENT : COL_BORDER, i == 0 ? 1.4 : 1.0);
        b_text(canvas, g->action_x[i] + 10, g->action_y + 8,
               g->action_w[i] - 18, B_ACTIONS[i], 12.5, 1, COL_TEXT, BA_LEFT);
        b_text(canvas, g->action_x[i] + 10, g->action_y + 9,
               g->action_w[i] - 18, B_HINTS[i], 9.5, 0, COL_DIM, BA_RIGHT);
    }
    int after = g->action_x[5] + g->action_w[5] + 16;
    if (after + 170 < W)
        b_text(canvas, after, g->action_y + 11, W - after - 16,
               "명령줄에 그대로 입력해도 됩니다", 11.5, 0, COL_DIM, BA_LEFT);

    b_fill_round(canvas, g->command.origin.x, g->command.origin.y,
                 g->command.size.width, g->command.size.height, 8, COL_FIELD);
    b_stroke_round(canvas, g->command.origin.x, g->command.origin.y,
                   g->command.size.width, g->command.size.height, 8,
                   COL_BORDER, 1);
    b_text(canvas, g->command.origin.x + 12, g->command.origin.y + 10, 62,
           "명령>", 12.5, 1, COL_ACCENT, BA_LEFT);
    char command_text[4096];
    if (app->address_editing)
        snprintf(command_text, sizeof(command_text), "주소 입력 중 · Enter 이동 · Esc 취소");
    else if (app->editing_source)
        snprintf(command_text, sizeof(command_text), "편집 중 · Esc 저장");
    else if (app->command && app->command[0])
        snprintf(command_text, sizeof(command_text), "%s▌", app->command);
    else
        snprintf(command_text, sizeof(command_text),
                 "실행 · 예 N · 지우기 · 도움말 · 편집 · 종료");
    b_text(canvas, g->command.origin.x + 72, g->command.origin.y + 10,
           g->command.size.width - 88, command_text, 12, 0,
           (app->command && app->command[0]) || app->address_editing
               ? COL_ACCENT : COL_FAINT, BA_LEFT);

    b_fill_rect(canvas, 0, g->status.origin.y, W, g->status.size.height,
                rgba(0.055, 0.275, 0.310, 1));
    b_fill_rect(canvas, 0, g->status.origin.y, W, 1, rgba(0.105, 0.490, 0.550, 1));
    b_text(canvas, 16, g->status.origin.y + 7, 160, "글리프 · 스스로 그림",
           11, 1, rgba(0.93, 0.97, 0.98, 1), BA_LEFT);
    b_text(canvas, 166, g->status.origin.y + 7,
           W - 370, app->status, 11, 0, rgba(0.80, 0.88, 0.90, 1), BA_LEFT);
    char right[2048];
    snprintf(right, sizeof(right), "%s · %s",
             app->page == PAGE_WORK ? "이동" : app->page == PAGE_DOCS ? "도움말" :
             app->page == PAGE_ABOUT ? "정보" : "주소", app->url ? app->url : "");
    b_text(canvas, W - 336, g->status.origin.y + 7, 320, right, 11, 0,
           rgba(0.76, 0.86, 0.89, 1), BA_RIGHT);
}

static void b_draw_symbol_pad(BrowserApp *app, BCanvas *canvas, const BGeometry *g)
{
    CGRect rect = g->work_symbol;
    b_panel_heading(canvas, rect, "기호판", "삽입", COL_GREEN);
    double x = rect.origin.x + 12;
    double y = rect.origin.y + 42;
    double inner = rect.size.width - 24;
    for (int gi = 0; gi < app->group_count; gi++) {
        const char *heading = app->group_heads[gi];
        b_text(canvas, x + 1, y, inner, heading, 11.5, 1, COL_GREEN, BA_LEFT);
        y += 19;
        int start = app->group_starts[gi];
        int end = gi + 1 < app->group_count ? app->group_starts[gi + 1]
                                            : app->key_count;
        int count = end - start;
        double col_gap = 5;
        double col_w = (inner - 2 * col_gap) / 3.0;
        for (int k = 0; k < count; k++) {
            int col = k % 3;
            int row = k / 3;
            double bx = x + col * (col_w + col_gap);
            double by = y + row * 24;
            if (by + 21 > rect.origin.y + rect.size.height - 10)
                break;
            b_fill_round(canvas, bx, by, col_w, 20, 5, COL_BUTTON);
            b_stroke_round(canvas, bx, by, col_w, 20, 5, COL_BORDER, 1);
            b_text(canvas, bx + 3, by + 4, col_w - 6, app->keys[start + k],
                   11, 0, COL_TEXT, BA_CENTER);
        }
        int rows = (count + 2) / 3;
        y += rows * 24 + 9;
    }
}

static int b_code_break(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
           strchr("()[]{};,+-*/%=<>@\"", (int)c) != NULL;
}

static int b_code_keyword(const char *text, size_t len)
{
    static const char *words[] = {
        "보여", "만약", "그러면", "아니면", "동안", "함수", "돌려",
        "참", "거짓", "없음", "절대값", "제곱근", "바닥", "올림", "부정",
        "수열", "모양", "역순", "길이", "합", "읽기"
    };
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++)
        if (strlen(words[i]) == len && memcmp(words[i], text, len) == 0)
            return 1;
    return 0;
}

/* A very small scanner used only for the graphical editor's token colours. */
static double b_draw_code_line(BCanvas *canvas, double x, double y, double width,
                               char *text, size_t len)
{
    double cx = x;
    size_t i = 0;
    while (i < len && cx < x + width) {
        unsigned char c = (unsigned char)text[i];
        if (c == ' ') {
            i++;
            cx += 3.5;
            continue;
        }
        if (c == '#') {
            cx += b_text(canvas, cx, y, x + width - cx, text + i, 12.2, 0,
                         COL_DIM, BA_LEFT);
            break;
        }
        if (c == '"') {
            size_t j = i + 1;
            while (j < len) {
                if (text[j] == '\\' && j + 1 < len)
                    j += 2;
                else if (text[j] == '"') {
                    j++;
                    break;
                } else {
                    j++;
                }
            }
            char saved = text[j];
            text[j] = '\0';
            cx += b_text(canvas, cx, y, x + width - cx, text + i, 12.2, 0,
                         COL_YELLOW, BA_LEFT);
            text[j] = saved;
            i = j;
            continue;
        }
        if (c >= '0' && c <= '9') {
            size_t j = i + 1;
            while (j < len && (text[j] == '.' || (text[j] >= '0' && text[j] <= '9')))
                j++;
            char saved = text[j];
            text[j] = '\0';
            cx += b_text(canvas, cx, y, x + width - cx, text + i, 12.2, 0,
                         COL_GREEN, BA_LEFT);
            text[j] = saved;
            i = j;
            continue;
        }
        if (c == '-' || c == '!' || c == '=' || c == '<' || c == '>' ||
            c == '+' || c == '*' || c == '/' || c == '%' || c == '@' ||
            c == ',' || c == '(' || c == ')' || c == '[' || c == ']' ||
            c == '{' || c == '}') {
            char one[2] = {(char)c, '\0'};
            cx += b_text(canvas, cx, y, x + width - cx, one, 12.2, 0,
                         c == '=' || c == '<' || c == '>' || c == '+' ||
                         c == '-' || c == '*' || c == '/' ? COL_DIM : COL_TEXT,
                         BA_LEFT);
            i++;
            continue;
        }
        size_t j = i;
        while (j < len && !b_code_break((unsigned char)text[j]))
            j++;
        if (j == i)
            j++;
        char saved = text[j];
        text[j] = '\0';
        int keyword = b_code_keyword(text + i, j - i);
        cx += b_text(canvas, cx, y, x + width - cx, text + i, 12.2,
                     keyword, keyword ? COL_ACCENT : COL_TEXT, BA_LEFT);
        text[j] = saved;
        i = j;
    }
    return cx - x;
}

static void b_draw_editor(BrowserApp *app, BCanvas *canvas, const BGeometry *g)
{
    CGRect rect = g->work_editor;
    int editing = app->editing_source;
    const char *data = editing ? app->edit_buffer : app->source;
    size_t len = editing ? strlen(data) : app->source_len;
    size_t total = b_count_lines(data, len);
    char title[256];
    snprintf(title, sizeof(title), "편집기 · 작업.gph · %zu줄", total);
    b_panel_heading(canvas, rect, title, "오른쪽에서 왼쪽", COL_ACCENT);
    double x = rect.origin.x + 12;
    double y = rect.origin.y + 40;
    double max_height = rect.origin.y + rect.size.height - y - 8;
    double line_height = 18.0;
    int max_lines = (int)(max_height / line_height);
    if (max_lines < 1) max_lines = 1;
    size_t cursor = editing ? app->edit_cursor : len;

    /* Keep the cursor line visible by scrolling just enough. */
    size_t cursor_line = 0;
    for (size_t i = 0; i < cursor && i < len; i++)
        if (data[i] == '\n')
            cursor_line++;
    size_t first_line = cursor_line >= (size_t)max_lines && editing
                            ? cursor_line - (size_t)max_lines + 1 : 0;
    size_t pos = 0;
    for (size_t i = 0; i < first_line && pos < len; i++) {
        while (pos < len && data[pos] != '\n')
            pos++;
        if (pos < len)
            pos++;
    }

    int rendered = 0;
    size_t line = first_line;
    while (rendered < max_lines && line < total) {
        size_t end = pos;
        while (end < len && data[end] != '\n')
            end++;
        size_t content_len = end - pos;
        if (content_len && data[pos + content_len - 1] == '\r')
            content_len--;
        char number[32];
        snprintf(number, sizeof(number), "%3zu", line + 1);
        b_text(canvas, x, y + rendered * line_height, 30, number, 11, 0,
               COL_FAINT, BA_RIGHT);
        char line_text[4096];
        size_t copy_len = content_len < sizeof(line_text) - 1
                              ? content_len : sizeof(line_text) - 1;
        memcpy(line_text, data + pos, copy_len);
        line_text[copy_len] = '\0';
        double drawn = b_draw_code_line(canvas, x + 38,
                                             y + rendered * line_height,
                                             rect.size.width - 54, line_text,
                                             copy_len);
        int show_cursor = editing
                              ? (cursor >= pos && cursor <= end)
                              : (line + 1 == total);
        if (show_cursor) {
            size_t prefix = cursor > pos ? cursor - pos : 0;
            if (prefix > content_len)
                prefix = content_len;
            double offset = drawn;
            if (editing) {
                char prefix_text[4096];
                size_t pn = prefix < sizeof(prefix_text) - 1
                                ? prefix : sizeof(prefix_text) - 1;
                memcpy(prefix_text, data + pos, pn);
                prefix_text[pn] = '\0';
                offset = b_text_width(NULL, prefix_text, 12.2, 0);
            }
            if (x + 38 + offset + 10 < rect.origin.x + rect.size.width)
                b_text(canvas, x + 38 + offset + 1, y + rendered * line_height,
                       18, "▌", 12.2, 0, COL_ACCENT, BA_LEFT);
        }
        rendered++;
        line++;
        pos = end + 1;
        if (pos > len)
            break;
    }
    if (total == 0) {
        b_text(canvas, x, y, 30, "  1", 11, 0, COL_FAINT, BA_RIGHT);
        if (editing && cursor == 0)
            b_text(canvas, x + 39, y, 18, "▌", 12.2, 0, COL_ACCENT, BA_LEFT);
    }
}

static void b_draw_tape(BrowserApp *app, BCanvas *canvas, const BGeometry *g)
{
    CGRect rect = g->work_tape;
    char title[128];
    snprintf(title, sizeof(title), "실행 테이프 · %d", app->run_count);
    b_panel_heading(canvas, rect, title, "표준출력", COL_ACCENT);
    double x = rect.origin.x + 14;
    double y = rect.origin.y + 40;
    double line_height = 17.0;
    int max_lines = (int)((rect.origin.y + rect.size.height - y - 8) /
                          line_height);
    const char *data = app->tape ? app->tape : "";
    size_t len = app->tape_len, pos = 0;
    for (int line = 0; line < max_lines; line++) {
        size_t end = pos;
        while (end < len && data[end] != '\n')
            end++;
        size_t content_len = end - pos;
        if (content_len && data[pos + content_len - 1] == '\r')
            content_len--;
        char line_text[4096];
        size_t copy_len = content_len < sizeof(line_text) - 1
                              ? content_len : sizeof(line_text) - 1;
        memcpy(line_text, data + pos, copy_len);
        line_text[copy_len] = '\0';
        GColor color = COL_TEXT;
        if (b_prefix(line_text, "실행 "))
            color = COL_ACCENT;
        else if (b_prefix(line_text, "Glyph error"))
            color = COL_RED;
        else if (b_prefix(line_text, " ") || (line == 0 && b_prefix(line_text, "실행")))
            color = COL_DIM;
        b_text(canvas, x, y + line * line_height,
               rect.size.width - 28, line_text, 11.5, 0, color, BA_LEFT);
        if (end >= len)
            break;
        pos = end + 1;
    }
}

static void b_draw_examples(BrowserApp *app, BCanvas *canvas, const BGeometry *g)
{
    CGRect rect = g->work_examples;
    char title[80];
    snprintf(title, sizeof(title), "예제 · %d", GLYPH_EXAMPLE_COUNT);
    b_panel_heading(canvas, rect, title, "예 1..5", COL_ACCENT);
    for (int i = 0; i < GLYPH_EXAMPLE_COUNT; i++) {
        double rx = rect.origin.x + 10;
        double ry = g->example_rows_y[i];
        double rw = rect.size.width - 20;
        double rh = g->example_row_h - 3;
        if (i == app->example_index) {
            b_fill_round(canvas, rx, ry, rw, rh, 6, COL_PANEL2);
            b_stroke_round(canvas, rx, ry, rw, rh, 6, COL_BORDER, 1.0);
        }
        char number[8];
        snprintf(number, sizeof(number), "%d", i + 1);
        b_text(canvas, rx + 10, ry + 8, 22, number, 11.5, 1,
               i == app->example_index ? COL_ACCENT : COL_DIM, BA_LEFT);
        b_text(canvas, rx + 34, ry + 7, rw - 120,
               app->example_names[i] ? app->example_names[i] : "",
               12.5, 0, i == app->example_index ? COL_TEXT : COL_DIM, BA_LEFT);
        b_text(canvas, rx + rw - 76, ry + 9, 68, "불러오기", 10, 0,
               COL_FAINT, BA_RIGHT);
        if (i + 1 < GLYPH_EXAMPLE_COUNT)
            b_fill_rect(canvas, rx, ry + rh, rw, 1, COL_LINE);
    }
}

static void b_draw_grammar(BrowserApp *app, BCanvas *canvas, const BGeometry *g)
{
    (void)app;
    CGRect rect = g->work_grammar;
    b_panel_heading(canvas, rect, "문법 속기", "RTL", COL_ACCENT);
    static const char *lines[] = {
        "2 * 3 + 4", "  → 14", "[1 2 3] + 10", "  → 11 12 13",
        "+/ 수열 5", "  → 15", "+\\ 수열 5", "  → 1 3 6 10 15",
        "{ x * x } 4", "  → 16", "만약 x < 2", "  → 재귀 기저"
    };
    double x = rect.origin.x + 14;
    double y = rect.origin.y + 42;
    for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); i++) {
        if (y + 15 > rect.origin.y + rect.size.height - 8)
            break;
        int result = lines[i][0] == ' ';
        b_text(canvas, x + (result ? 8 : 0), y, rect.size.width - 28,
               lines[i] + (result ? 2 : 0), result ? 10.5 : 12.0, !result,
               result ? COL_GREEN : COL_TEXT, BA_LEFT);
        y += result ? 22 : 24;
    }
}

static void b_draw_docs(BrowserApp *app, BCanvas *canvas, const BGeometry *g)
{
    (void)app;
    CGRect rect = g->content;
    b_panel(canvas, rect, COL_PANEL, COL_BORDER, 12);
    double x = rect.origin.x + 22;
    double top = rect.origin.y + 22;
    b_text(canvas, x, top, 400, "도움말", 28, 1, COL_ACCENT, BA_LEFT);
    b_text(canvas, x, top + 41, rect.size.width - 44,
           "glyph://docs · 글리프 브라우저의 명령과 조작", 12, 0, COL_DIM,
           BA_LEFT);
    b_fill_rect(canvas, x, top + 66, rect.size.width - 44, 1, COL_BORDER);
    double left_w = (rect.size.width - 64) / 2;
    double rx = x + left_w + 26;
    double y = top + 84;
    b_text(canvas, x, y, left_w, "명령", 13, 1, COL_GREEN, BA_LEFT);
    static const char *commands[8][2] = {
        {"실행", "현재 코드를 실행하고 테이프에 기록"},
        {"예 N", "내장 예제 1–5 불러오기"},
        {"편집", "편집기 열기 · Esc 로 저장"},
        {"주소", "주소창 열기 · 주소 입력 입력"},
        {"뒤로 / 앞으로", "페이지 기록 이동"},
        {"새로고침", "현재 페이지 다시 표시"},
        {"도움말", "이 문서 페이지 열기"},
        {"종료", "브라우저 닫기"}
    };
    y += 28;
    for (int i = 0; i < 8; i++) {
        b_text(canvas, x, y, 104, commands[i][0], 11.5, 1, COL_TEXT, BA_LEFT);
        b_text(canvas, x + 104, y, left_w - 104, commands[i][1], 11, 0,
               COL_DIM, BA_LEFT);
        y += 31;
    }
    y = top + 84;
    b_text(canvas, rx, y, left_w, "브라우저 조작", 13, 1, COL_GREEN, BA_LEFT);
    y += 28;
    static const char *keys[6][2] = {
        {"⌘ L", "주소창 열기"}, {"⌘ [", "뒤로"}, {"⌘ ]", "앞으로"},
        {"⌘ R", "새로고침"}, {"Esc", "입력 지움 · 이전 페이지"}, {"⌘ Q", "종료"}
    };
    for (int i = 0; i < 6; i++) {
        b_fill_round(canvas, rx, y - 1, 54, 22, 5, COL_BUTTON);
        b_stroke_round(canvas, rx, y - 1, 54, 22, 5, COL_BORDER, 1);
        b_text(canvas, rx + 4, y + 3, 46, keys[i][0], 10.5, 0, COL_ACCENT,
               BA_CENTER);
        b_text(canvas, rx + 70, y + 3, left_w - 70, keys[i][1], 11, 0,
               COL_TEXT, BA_LEFT);
        y += 31;
    }
    y += 2;
    b_text(canvas, rx, y, left_w, "열 수 있는 주소", 13, 1, COL_GREEN, BA_LEFT);
    y += 28;
    static const char *addresses[3][2] = {
        {"glyph://browse/작업.gph", "작업 공간"},
        {"glyph://docs", "도움말"},
        {"glyph://about", "브라우저 정보"}
    };
    for (int i = 0; i < 3; i++) {
        b_text(canvas, rx, y, 238, addresses[i][0], 11.5, 0, COL_TEXT, BA_LEFT);
        b_text(canvas, rx + left_w - 100, y, 100, addresses[i][1], 11, 0,
               COL_DIM, BA_RIGHT);
        y += 24;
    }
    double tip_y = rect.origin.y + rect.size.height - 38;
    b_text(canvas, x, tip_y, rect.size.width - 44,
           "명령줄: 주소 [URL] · 뒤로 · 앞으로 · 새로고침 · 홈", 10.5, 0,
           COL_FAINT, BA_LEFT);
}

static void b_draw_about(BrowserApp *app, BCanvas *canvas, const BGeometry *g)
{
    (void)app;
    CGRect rect = g->content;
    b_panel(canvas, rect, COL_PANEL, COL_BORDER, 12);
    double x = rect.origin.x + 32;
    double y = rect.origin.y + 24;
    b_text(canvas, x, y, 500, "Glyph", 44, 1, COL_ACCENT, BA_LEFT);
    b_text(canvas, x, y + 59, rect.size.width - 64,
           "글리프 — 스스로 그리는 배열 언어 브라우저", 16, 0, COL_TEXT, BA_LEFT);
    b_text(canvas, x, y + 88, rect.size.width - 64,
           "오른쪽에서 왼쪽으로 계산하는 배열 언어. 키워드와 내장 동작은 한국어입니다.",
           12, 0, COL_DIM, BA_LEFT);
    b_fill_rect(canvas, x, y + 112, rect.size.width - 64, 1, COL_BORDER);
    y += 132;
    static const char *paragraphs[] = {
        "이 창은 C11 소스와 macOS 시스템 프레임워크만으로 직접 그립니다.",
        "HTML · CSS · JavaScript · WebView · 외부 이미지 파일이 없습니다.",
        "RGBA 비트맵에 CoreGraphics 와 CoreText 로 모든 픽셀과 글자를 기록합니다.",
        "",
        "구성",
        "  Glyph 해석기     解释器/C语言版/src/interp.c · parser.c · lexer.c",
        "  Glyph Front      解释器/C语言版/src/front.c — 독립된 어휘/구문/실행기",
        "  인터페이스      浏览器/界面源码/browser.gfront → 노드 트리 → 렌더러",
        "  그래픽            浏览器/C语言版/src/browser.c — CoreGraphics · CoreText · AppKit",
        "  HTTP API         解释器/C语言版/src/http.c — 로컬 127.0.0.1 전용",
        "",
        "Glyph 2.0.0 · C11 · 단일 프로세스 · 자체 렌더"
    };
    for (size_t i = 0; i < sizeof(paragraphs) / sizeof(paragraphs[0]); i++) {
        int head = strcmp(paragraphs[i], "구성") == 0;
        b_text(canvas, x, y, rect.size.width - 64, paragraphs[i],
               head ? 13 : 12, head, head ? COL_GREEN : COL_DIM, BA_LEFT);
        y += head ? 27 : 25;
    }
}

static void b_draw_error(BrowserApp *app, BCanvas *canvas, const BGeometry *g)
{
    CGRect rect = g->content;
    b_panel(canvas, rect, COL_PANEL, COL_BORDER, 12);
    double x = rect.origin.x + 32;
    double y = rect.origin.y + 45;
    b_text(canvas, x, y, 600, "찾을 수 없음", 34, 1, COL_ORANGE, BA_LEFT);
    b_text(canvas, x, y + 61, rect.size.width - 64,
           "요청한 주소를 열 수 없습니다.", 16, 0, COL_TEXT, BA_LEFT);
    char line[2048];
    snprintf(line, sizeof(line), "입력한 주소: %s", app->url ? app->url : "");
    b_text(canvas, x, y + 94, rect.size.width - 64, line, 12, 0, COL_DIM,
           BA_LEFT);
    b_fill_rect(canvas, x, y + 125, rect.size.width - 64, 1, COL_BORDER);
    b_text(canvas, x, y + 146, 600, "열 수 있는 주소", 14, 1, COL_GREEN, BA_LEFT);
    static const char *suggestions[] = {
        "glyph://browse/작업.gph    작업 공간",
        "glyph://docs                도움말",
        "glyph://about               브라우저 정보"
    };
    for (int i = 0; i < 3; i++) {
        b_text(canvas, x, y + 179 + i * 27, rect.size.width - 64,
               suggestions[i], 12, 0, COL_TEXT, BA_LEFT);
    }
    b_text(canvas, x, y + 285, rect.size.width - 64,
           "주소창을 클릭하거나 명령줄에 주소를 입력해 다시 이동할 수 있습니다.",
           11.5, 0, COL_FAINT, BA_LEFT);
}

static void b_draw_work(BrowserApp *app, BCanvas *canvas, const BGeometry *g)
{
    b_draw_symbol_pad(app, canvas, g);
    b_draw_editor(app, canvas, g);
    b_draw_tape(app, canvas, g);
    b_draw_examples(app, canvas, g);
    b_draw_grammar(app, canvas, g);
}

static int b_paint(BrowserApp *app, BCanvas *canvas, int width, int height)
{
    if (!b_canvas_init(canvas, width, height)) {
        fputs("browser: cannot create RGBA framebuffer\n", stderr);
        return 0;
    }
    b_background(canvas);
    BGeometry g;
    b_geometry(app, &g);
    b_draw_chrome(app, canvas, &g);
    switch (app->page) {
    case PAGE_WORK: b_draw_work(app, canvas, &g); break;
    case PAGE_DOCS: b_draw_docs(app, canvas, &g); break;
    case PAGE_ABOUT: b_draw_about(app, canvas, &g); break;
    case PAGE_ERROR: b_draw_error(app, canvas, &g); break;
    }
    return 1;
}

static char *b_render_frame(BrowserApp *app, int width, int height)
{
    BCanvas canvas;
    if (!b_paint(app, &canvas, width, height))
        return NULL;
    char *ppm = malloc((size_t)width * (size_t)height * 3 + 64);
    if (!ppm) {
        b_canvas_free(&canvas);
        return NULL;
    }
    int header = snprintf(ppm, 64, "P6\n%d %d\n255\n", width, height);
    unsigned char *out = (unsigned char *)ppm + header;
    for (size_t i = 0; i < (size_t)width * (size_t)height; i++) {
        out[i * 3] = canvas.pixels[i * 4];
        out[i * 3 + 1] = canvas.pixels[i * 4 + 1];
        out[i * 3 + 2] = canvas.pixels[i * 4 + 2];
    }
    b_canvas_free(&canvas);
    return ppm;
}

static int b_write_ppm(const char *path, const char *ppm, int width, int height)
{
    FILE *file = fopen(path, "wb");
    if (!file)
        return 0;
    int header = snprintf(NULL, 0, "P6\n%d %d\n255\n", width, height);
    size_t ok = fwrite(ppm, 1, (size_t)header + (size_t)width * height * 3,
                       file) ==
                    (size_t)header + (size_t)width * height * 3;
    fclose(file);
    return ok;
}


/* ------------------------------------------------------------------------- */
/* Native window (AppKit through the C-callable Objective-C runtime)         */
/* ------------------------------------------------------------------------- */

static Id bmsg_class(const char *name)
{
    return (Id)objc_getClass(name);
}

static Id bmsg_id(Id receiver, const char *sel)
{
    return ((Id (*)(Id, SEL))objc_msgSend)(receiver, BSEL(sel));
}


static void bmsg_void(Id receiver, const char *sel)
{
    ((void (*)(Id, SEL))objc_msgSend)(receiver, BSEL(sel));
}

static void bmsg_void_id(Id receiver, const char *sel, Id argument)
{
    ((void (*)(Id, SEL, Id))objc_msgSend)(receiver, BSEL(sel), argument);
}


static void bmsg_void_long(Id receiver, const char *sel, long argument)
{
    ((void (*)(Id, SEL, long))objc_msgSend)(receiver, BSEL(sel), argument);
}

static void bmsg_void_bool(Id receiver, const char *sel, signed char argument)
{
    ((void (*)(Id, SEL, signed char))objc_msgSend)(receiver, BSEL(sel), argument);
}

static const char *bmsg_utf8(Id receiver, const char *sel)
{
    return ((const char *(*)(Id, SEL))objc_msgSend)(receiver, BSEL(sel));
}

static unsigned long bmsg_ulong(Id receiver, const char *sel)
{
    return ((unsigned long (*)(Id, SEL))objc_msgSend)(receiver, BSEL(sel));
}

static void b_window_present(BrowserApp *app)
{
    BCanvas canvas;
    if (!b_paint(app, &canvas, app->width, app->height))
        return;
    CGImageRef cg = CGBitmapContextCreateImage(canvas.ctx);
    if (!cg) {
        b_canvas_free(&canvas);
        return;
    }
    Id nsimage = ((Id (*)(Id, SEL, CGImageRef, CGSize))objc_msgSend)(
        bmsg_id(bmsg_class("NSImage"), "alloc"),
        BSEL("initWithCGImage:size:"), cg,
        CGSizeMake(app->width, app->height));
    CGImageRelease(cg);
    b_canvas_free(&canvas);
    if (!nsimage)
        return;
    bmsg_void_id(g_win.view, "setImage:", nsimage);
    bmsg_void(nsimage, "release");
}

static void b_terminate(void)
{
    if (g_win.application)
        bmsg_void_id(g_win.application, "terminate:", NULL);
}

static void b_present_after_action(BrowserApp *app)
{
    if (app->quit)
        b_terminate();
    else
        b_window_present(app);
}

static signed char b_view_accepts_first_responder(Id self, SEL cmd)
{
    (void)self; (void)cmd;
    return 1;
}

static void b_view_key_down(Id self, SEL cmd, Id event)
{
    (void)self; (void)cmd;
    BrowserApp *app = g_win.app;
    if (!app || !event)
        return;
    Id chars = bmsg_id(event, "charactersIgnoringModifiers");
    if (!chars)
        return;
    const char *utf8 = bmsg_utf8(chars, "UTF8String");
    if (!utf8)
        return;
    unsigned long flags = bmsg_ulong(event, "modifierFlags");
    unsigned long command = 1UL << 20;
    unsigned long control = 1UL << 18;
    if ((flags & command) && (utf8[0] == 'l' || utf8[0] == 'L')) {
        b_address_start(app);
        b_status(app, "주소 입력 · Enter 이동 · Esc 취소");
    } else if ((flags & command) && strcmp(utf8, "[") == 0) {
        b_go_back(app);
    } else if ((flags & command) && strcmp(utf8, "]") == 0) {
        b_go_forward(app);
    } else if ((flags & command) && (utf8[0] == 'r' || utf8[0] == 'R')) {
        b_status(app, "새로고침 · %s", app->url);
    } else if ((flags & command) && (utf8[0] == 'q' || utf8[0] == 'Q')) {
        app->quit = 1;
    } else if ((flags & control) && (utf8[0] == 'l' || utf8[0] == 'L')) {
        b_feed_text(app, "\x0c");
    } else if (!(flags & command)) {
        b_feed_text(app, utf8);
    }
    b_present_after_action(app);
}

static void b_view_mouse_down(Id self, SEL cmd, Id event)
{
    (void)self; (void)cmd;
    BrowserApp *app = g_win.app;
    if (!app || !event)
        return;
    CGPoint point = ((CGPoint (*)(Id, SEL))objc_msgSend)(
        event, BSEL("locationInWindow"));
    int top_y = app->height - (int)point.y;
    b_click(app, (int)point.x, top_y);
    b_present_after_action(app);
}

static signed char b_delegate_terminate_after_last_window(Id self, SEL cmd, Id sender)
{
    (void)self; (void)cmd; (void)sender;
    return 1;
}

static int b_window_run(BrowserApp *app)
{
    memset(&g_win, 0, sizeof(g_win));
    g_win.app = app;
    g_win.width = app->width;
    g_win.height = app->height;
    g_win.application = bmsg_id(bmsg_class("NSApplication"), "sharedApplication");
    bmsg_void_long(g_win.application, "setActivationPolicy:", 0);

    Class view_class = objc_allocateClassPair(
        (Class)bmsg_class("NSImageView"), "GlyphBrowserView", 0);
    class_addMethod(view_class, BSEL("acceptsFirstResponder"),
                    (IMP)b_view_accepts_first_responder, "c@:");
    class_addMethod(view_class, BSEL("keyDown:"), (IMP)b_view_key_down, "v@:@");
    class_addMethod(view_class, BSEL("mouseDown:"), (IMP)b_view_mouse_down, "v@:@");
    objc_registerClassPair(view_class);

    Class delegate_class = objc_allocateClassPair(
        (Class)bmsg_class("NSObject"), "GlyphBrowserDelegate", 0);
    class_addMethod(delegate_class,
                    BSEL("applicationShouldTerminateAfterLastWindowClosed:"),
                    (IMP)b_delegate_terminate_after_last_window, "c@:@");
    objc_registerClassPair(delegate_class);
    g_win.delegate = bmsg_id((Id)delegate_class, "new");
    bmsg_void_id(g_win.application, "setDelegate:", g_win.delegate);

    unsigned long style = (1UL << 0) | (1UL << 1) | (1UL << 2);
    g_win.window = ((Id (*)(Id, SEL, CGRect, unsigned long, unsigned long,
                             signed char))objc_msgSend)(
        bmsg_id(bmsg_class("NSWindow"), "alloc"),
        BSEL("initWithContentRect:styleMask:backing:defer:"),
        CGRectMake(0, 0, app->width, app->height), style, 2, 0);
    if (!g_win.window) {
        fputs("browser: cannot create window\n", stderr);
        return 1;
    }
    Id title = ((Id (*)(Id, SEL, const char *))objc_msgSend)(
        bmsg_class("NSString"), BSEL("stringWithUTF8String:"), "Glyph — 브라우저");
    bmsg_void_id(g_win.window, "setTitle:", title);
    bmsg_void_id(g_win.window, "setDelegate:", g_win.delegate);

    g_win.view = ((Id (*)(Id, SEL, CGRect))objc_msgSend)(
        bmsg_id((Id)view_class, "alloc"), BSEL("initWithFrame:"),
        CGRectMake(0, 0, app->width, app->height));
    bmsg_void_id(g_win.window, "setContentView:", g_win.view);
    bmsg_void_bool(g_win.view, "setImageScaling:", 3);
    bmsg_void_id(g_win.window, "makeFirstResponder:", g_win.view);
    b_window_present(app);
    bmsg_void(g_win.window, "center");
    bmsg_void_id(g_win.window, "makeKeyAndOrderFront:", NULL);
    bmsg_void_bool(g_win.application, "activateIgnoringOtherApps:", 1);
    bmsg_void(g_win.application, "run");
    g_win.app = NULL;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Browser initialization, argument parsing and developer actions             */
/* ------------------------------------------------------------------------- */

static void b_app_init(BrowserApp *app, int width, int height)
{
    memset(app, 0, sizeof(*app));
    app->width = width;
    app->height = height;
    app->ui = front_run_source(GLYPH_BROWSER_SOURCE);
    if (app->ui.error.msg) {
        fprintf(stderr, "%s: Glyph Front error [line %lu]: %s\n",
                GLYPH_BROWSER_SOURCE_FILE, app->ui.error.line,
                app->ui.error.msg);
        exit(1);
    }
    b_collect_tree(app, front_tree_root(&app->ui));
    for (int i = 0; i < GLYPH_EXAMPLE_COUNT; i++)
        if (!app->example_names[i])
            app->example_names[i] = b_examples[i].name;
    app->status = b_strdup("준비 · 예제 1 인사");
    app->url = b_strdup("glyph://browse/작업.gph");
    app->address = b_strdup("");
    app->command = b_strdup("");
    b_load_example(app, 0);
    b_status(app, "준비 · 예제 1 인사");
    b_history_push(app, app->url);
}

static void b_app_free(BrowserApp *app)
{
    if (!app)
        return;
    free(app->source);
    free(app->tape);
    free(app->status);
    free(app->url);
    free(app->address);
    free(app->command);
    free(app->edit_buffer);
    for (int i = 0; i < app->history_len; i++)
        free(app->history[i]);
    front_result_free(&app->ui);
}

static int parse_positive_int(const char *text, int min, int max, int *out)
{
    if (!text || !*text)
        return 0;
    char *end = NULL;
    errno = 0;
    long value = strtol(text, &end, 10);
    if (errno || !end || *end != '\0' || value < min || value > max)
        return 0;
    *out = (int)value;
    return 1;
}

static char *b_unescape(const char *raw)
{
    GlyphBuf out;
    buf_init(&out);
    size_t i = 0, len = strlen(raw);
    while (i < len) {
        unsigned char c = (unsigned char)raw[i];
        if (c == '\\' && i + 1 < len) {
            unsigned char next = (unsigned char)raw[i + 1];
            if (next == 'n') { buf_putc(&out, '\n'); i += 2; continue; }
            if (next == 'r') { buf_putc(&out, '\r'); i += 2; continue; }
            if (next == 't') { buf_putc(&out, '\t'); i += 2; continue; }
            if (next == '\\') { buf_putc(&out, '\\'); i += 2; continue; }
            if (next == '"') { buf_putc(&out, '"'); i += 2; continue; }
            if (next == 'u' && i + 5 < len &&
                isxdigit((unsigned char)raw[i + 2]) &&
                isxdigit((unsigned char)raw[i + 3]) &&
                isxdigit((unsigned char)raw[i + 4]) &&
                isxdigit((unsigned char)raw[i + 5])) {
                unsigned cp = 0;
                for (int k = 2; k <= 5; k++) {
                    char d = raw[i + k];
                    cp = cp * 16 + (unsigned)(d >= '0' && d <= '9' ? d - '0' :
                                             d >= 'a' && d <= 'f' ? d - 'a' + 10 :
                                             d - 'A' + 10);
                }
                i += 6;
                if (cp >= 0xD800 && cp <= 0xDBFF && i + 5 < len &&
                    raw[i] == '\\' && raw[i + 1] == 'u') {
                    unsigned low = 0;
                    int ok = 1;
                    for (int k = 2; k <= 5; k++) {
                        char d = raw[i + k];
                        if (!isxdigit((unsigned char)d)) { ok = 0; break; }
                        low = low * 16 + (unsigned)(d >= '0' && d <= '9' ? d - '0' :
                                                    d >= 'a' && d <= 'f' ? d - 'a' + 10 :
                                                    d - 'A' + 10);
                    }
                    if (ok && low >= 0xDC00 && low <= 0xDFFF) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                        i += 6;
                    }
                }
                char bytes[4];
                size_t n = 0;
                if (cp <= 0x7F) { bytes[n++] = (char)cp; }
                else if (cp <= 0x7FF) {
                    bytes[n++] = (char)(0xC0 | (cp >> 6));
                    bytes[n++] = (char)(0x80 | (cp & 0x3F));
                } else if (cp <= 0xFFFF) {
                    bytes[n++] = (char)(0xE0 | (cp >> 12));
                    bytes[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                    bytes[n++] = (char)(0x80 | (cp & 0x3F));
                } else {
                    bytes[n++] = (char)(0xF0 | (cp >> 18));
                    bytes[n++] = (char)(0x80 | ((cp >> 12) & 0x3F));
                    bytes[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                    bytes[n++] = (char)(0x80 | (cp & 0x3F));
                }
                buf_append(&out, bytes, n);
                continue;
            }
        }
        buf_putc(&out, (char)c);
        i++;
    }
    char *result = buf_take(&out, NULL);
    buf_free(&out);
    return result;
}

typedef struct BrainAction {
    int is_click;
    char *text;
    int x, y;
} BrainAction;

static const char *BROWSER_USAGE =
    "usage: glyph browser [--width N --height N] [--example N] [--url URL]\n"
    "       glyph render --out frame.ppm [--width N --height N] [--example N] [--url URL]\n"
    "                    [--keys TEXT] [--click X,Y]\n"
    "       glyph://browse/작업.gph · glyph://docs · glyph://about\n";

static int b_parse_ints(const char *text, int *x, int *y)
{
    char extra = 0;
    if (!text)
        return 0;
    return sscanf(text, "%d,%d%c", x, y, &extra) == 2;
}

int browser_command(int argc, char **argv, int render_only)
{
    int width = 1020, height = 700;
    int example = -1;
    const char *url = NULL;
    const char *out = NULL;
    BrainAction *actions = NULL;
    int action_count = 0, action_cap = 0;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            fputs(BROWSER_USAGE, stdout);
            return 0;
        } else if (!strcmp(argv[i], "--width") || !strcmp(argv[i], "--height")) {
            int is_width = !strcmp(argv[i], "--width");
            if (i + 1 >= argc) {
                fprintf(stderr, "browser: '%s' needs a number\n", argv[i]);
                return 2;
            }
            int value = 0;
            if (!parse_positive_int(argv[++i], 320, 5000, &value)) {
                fprintf(stderr, "browser: invalid %s '%s'\n",
                        is_width ? "width" : "height", argv[i]);
                return 2;
            }
            if (is_width) width = value;
            else height = value;
        } else if (!strcmp(argv[i], "--example")) {
            if (i + 1 >= argc) {
                fputs("browser: '--example' needs a number\n", stderr);
                return 2;
            }
            int value = 0;
            if (!parse_positive_int(argv[++i], 1, GLYPH_EXAMPLE_COUNT, &value)) {
                fprintf(stderr, "browser: invalid example '%s'\n", argv[i]);
                return 2;
            }
            example = value - 1;
        } else if (!strcmp(argv[i], "--url")) {
            if (i + 1 >= argc) {
                fputs("browser: '--url' needs an address\n", stderr);
                return 2;
            }
            url = argv[++i];
        } else if (!strcmp(argv[i], "--out") && render_only) {
            if (i + 1 >= argc) {
                fputs("browser: '--out' needs a path\n", stderr);
                return 2;
            }
            out = argv[++i];
        } else if (!strcmp(argv[i], "--keys") || !strcmp(argv[i], "--click")) {
            int is_keys = !strcmp(argv[i], "--keys");
            if (i + 1 >= argc) {
                fprintf(stderr, "browser: '%s' needs a value\n", argv[i]);
                return 2;
            }
            if (action_count == action_cap) {
                action_cap = action_cap ? action_cap * 2 : 8;
                BrainAction *grown = realloc(actions,
                                              (size_t)action_cap * sizeof(*grown));
                if (!grown) {
                    fputs("browser: out of memory\n", stderr);
                    exit(1);
                }
                actions = grown;
            }
            BrainAction *action = &actions[action_count++];
            memset(action, 0, sizeof(*action));
            action->is_click = !is_keys;
            if (is_keys) {
                action->text = b_unescape(argv[++i]);
            } else {
                if (!b_parse_ints(argv[++i], &action->x, &action->y)) {
                    fprintf(stderr, "browser: invalid click '%s'\n", argv[i]);
                    return 2;
                }
                action->text = b_strdup("");
            }
        } else {
            fprintf(stderr, "browser: unknown option '%s'\n", argv[i]);
            return 2;
        }
    }
    if (render_only && !out) {
        fputs("browser: render 에는 --out 경로가 필요합니다\n", stderr);
        return 2;
    }

    BrowserApp app;
    b_app_init(&app, width, height);
    if (example >= 0)
        b_load_example(&app, example);
    if (url) {
        b_navigate(&app, url, 1);
        b_navigate_status(&app);
    }
    for (int i = 0; i < action_count; i++) {
        if (actions[i].is_click)
            b_click(&app, actions[i].x, actions[i].y);
        else
            b_feed_text(&app, actions[i].text);
        free(actions[i].text);
    }
    free(actions);

    int code = 0;
    if (render_only) {
        char *frame = b_render_frame(&app, width, height);
        if (!frame) {
            code = 1;
        } else if (!b_write_ppm(out, frame, width, height)) {
            fprintf(stderr, "browser: cannot write '%s': %s\n", out,
                    strerror(errno));
            code = 1;
        } else {
            printf("wrote %s (%dx%d)\n", out, width, height);
        }
        free(frame);
    } else if (!app.quit) {
        code = b_window_run(&app);
    }
    b_app_free(&app);
    return code;
}
