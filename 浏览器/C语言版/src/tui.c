#define _XOPEN_SOURCE 700
#define _POSIX_C_SOURCE 200809L

#include "tui.h"
#include "front.h"
#include "internal.h"
#include "examples_embedded.h"
#include "browser_gfront.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>

static const GlyphEmbeddedExample tui_examples[] = GLYPH_EXAMPLES_INITIALIZER;

/* ------------------------------------------------------------------------- */
/* Character grid                                                             */
/* ------------------------------------------------------------------------- */

typedef struct TuiStyle {
    int fg;         /* 256-colour index, or -1 for the terminal default */
    int bg;
    unsigned char bold;
} TuiStyle;

typedef struct Cell {
    uint32_t cp;
    unsigned char continuation;
    TuiStyle style;
} Cell;

typedef struct Grid {
    int width, height;
    Cell *cells;
    TuiStyle style;  /* style applied by the next write */
} Grid;

static void grid_init(Grid *grid, int width, int height)
{
    if (width < 1) width = 1;
    if (height < 1) height = 1;
    grid->width = width;
    grid->height = height;
    grid->style.fg = -1;
    grid->style.bg = -1;
    grid->style.bold = 0;
    grid->cells = calloc((size_t)width * (size_t)height, sizeof(Cell));
    if (!grid->cells) {
        fputs("glyph: out of memory\n", stderr);
        exit(1);
    }
    for (size_t i = 0; i < (size_t)width * (size_t)height; i++) {
        grid->cells[i].cp = ' ';
        grid->cells[i].style = grid->style;
    }
}

static void grid_free(Grid *grid)
{
    free(grid->cells);
    grid->cells = NULL;
    grid->width = grid->height = 0;
}

static int cell_index(Grid *grid, int x, int y)
{
    return y * grid->width + x;
}

static int display_width_cp(uint32_t cp)
{
    if (cp == 0)
        return 0;
    int w = wcwidth((wchar_t)cp);
    if (w < 0)
        return 1;
    return w;
}

static void grid_clear_cell(Grid *grid, int x, int y)
{
    if (x < 0 || y < 0 || x >= grid->width || y >= grid->height)
        return;
    int at = cell_index(grid, x, y);
    if (grid->cells[at].continuation && x > 0) {
        /* We are erasing the trailing half of a wide glyph. */
        grid->cells[at - 1].cp = ' ';
        grid->cells[at - 1].continuation = 0;
        grid->cells[at - 1].style = grid->style;
    } else if (x + 1 < grid->width && grid->cells[at + 1].continuation) {
        /* Erasing the leading half of a wide glyph also erases its tail. */
        grid->cells[at + 1].cp = ' ';
        grid->cells[at + 1].continuation = 0;
        grid->cells[at + 1].style = grid->style;
    }
    grid->cells[at].cp = ' ';
    grid->cells[at].continuation = 0;
    grid->cells[at].style = grid->style;
}

static void grid_put_cp(Grid *grid, int x, int y, uint32_t cp)
{
    if (x < 0 || y < 0 || x >= grid->width || y >= grid->height)
        return;
    int w = display_width_cp(cp);
    if (w <= 0)
        return;
    if (w == 2 && x + 1 >= grid->width) {
        grid_clear_cell(grid, x, y);
        return;
    }
    grid_clear_cell(grid, x, y);
    int at = cell_index(grid, x, y);
    grid->cells[at].cp = cp;
    grid->cells[at].continuation = 0;
    grid->cells[at].style = grid->style;
    if (w == 2) {
        grid->cells[at + 1].cp = 0;
        grid->cells[at + 1].continuation = 1;
        grid->cells[at + 1].style = grid->style;
    }
}

static void grid_fill_style(Grid *grid, int x, int y, int width, int height,
                            TuiStyle style)
{
    TuiStyle saved = grid->style;
    grid->style = style;
    for (int yy = y; yy < y + height; yy++)
        for (int xx = x; xx < x + width; xx++) {
            grid_clear_cell(grid, xx, yy);
            if (xx >= 0 && yy >= 0 && xx < grid->width && yy < grid->height) {
                Cell *cell = &grid->cells[yy * grid->width + xx];
                cell->style = style;
            }
        }
    grid->style = saved;
}

static int utf8_decode_one(const char *data, size_t len, size_t *used)
{
    size_t n = glyph_utf8_sequence((const unsigned char *)data, len, NULL);
    uint32_t cp = 0;
    if (n == 0) {
        n = 1;
        cp = '?';
    } else {
        /* Decode without relying on locale-dependent multibyte conversions. */
        glyph_utf8_sequence((const unsigned char *)data, len, &cp);
    }
    *used = n;
    return (int)cp;
}

static int text_width(const char *text, size_t len)
{
    int width = 0;
    size_t i = 0;
    while (i < len) {
        size_t used = 0;
        int cp = utf8_decode_one(text + i, len - i, &used);
        width += display_width_cp((uint32_t)cp);
        i += used;
    }
    return width;
}

typedef enum Align { ALIGN_LEFT, ALIGN_CENTER, ALIGN_RIGHT } Align;

/* Draw text clipped to cols [x, x+width).  East-Asian wide cells count as 2. */
static void grid_put_text(Grid *grid, int x, int y, int width, const char *text,
                          size_t len, Align align)
{
    if (!text || width <= 0 || y < 0 || y >= grid->height)
        return;
    int tw = text_width(text, len);
    int start = x;
    if (align == ALIGN_CENTER)
        start = x + (width - tw) / 2;
    else if (align == ALIGN_RIGHT)
        start = x + width - tw;
    if (start < x)
        start = x;
    int limit = x + width;
    if (limit > grid->width)
        limit = grid->width;
    int column = start;
    size_t i = 0;
    while (i < len && column < limit) {
        size_t used = 0;
        uint32_t cp = (uint32_t)utf8_decode_one(text + i, len - i, &used);
        int w = display_width_cp(cp);
        if (w == 0) {
            i += used;
            continue;
        }
        if (column + w > limit) {
            for (int k = column; k < limit; k++) {
                grid_clear_cell(grid, k, y);
            }
            break;
        }
        grid_put_cp(grid, column, y, cp);
        column += w;
        i += used;
    }
}

static void grid_put_cstr(Grid *grid, int x, int y, int width, const char *text,
                          Align align)
{
    if (!text)
        return;
    grid_put_text(grid, x, y, width, text, strlen(text), align);
}

/* ------------------------------------------------------------------------- */
/* Application state                                                          */
/* ------------------------------------------------------------------------- */

typedef struct TuiApp {
    FrontResult ui;
    const FrontTreeNode *root;
    char *source;
    size_t source_len;
    GlyphBuf tape;
    char *status;
    int example_index;
    int run_count;
    long elapsed_ms;
    int tape_history;
    int interactive;
    int ansi;
    int editing;
    int quitting;
} TuiApp;

static void tui_status(TuiApp *app, const char *text)
{
    free(app->status);
    app->status = strdup(text ? text : "");
    if (!app->status) {
        fputs("glyph: out of memory\n", stderr);
        exit(1);
    }
}

static void tui_status_format(TuiApp *app, const char *fmt, ...)
{
    va_list ap, copy;
    va_start(ap, fmt);
    va_copy(copy, ap);
    int n = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    char *out = malloc((size_t)n + 1);
    if (!out) {
        va_end(ap);
        fputs("glyph: out of memory\n", stderr);
        exit(1);
    }
    vsnprintf(out, (size_t)n + 1, fmt, ap);
    va_end(ap);
    free(app->status);
    app->status = out;
}

static size_t tui_source_lines(const TuiApp *app)
{
    if (app->source_len == 0)
        return 1;
    size_t lines = 0;
    const char *data = app->source;
    for (size_t i = 0; i < app->source_len; i++)
        if (data[i] == '\n')
            lines++;
    if (app->source_len && app->source[app->source_len - 1] != '\n')
        lines++;
    return lines ? lines : 1;
}

static void tui_set_source(TuiApp *app, const char *source, size_t len)
{
    char *copy = malloc(len + 1);
    if (!copy) {
        fputs("glyph: out of memory\n", stderr);
        exit(1);
    }
    if (len)
        memcpy(copy, source, len);
    copy[len] = '\0';
    free(app->source);
    app->source = copy;
    app->source_len = len;
}

static void tui_tape_reset_text(TuiApp *app, const char *text)
{
    app->tape.len = 0;
    if (app->tape.data)
        app->tape.data[0] = '\0';
    buf_puts(&app->tape, text);
}

static void tui_initial_tape(TuiApp *app)
{
    tui_tape_reset_text(app,
        " 아직 실행 기록이 없습니다.\n"
        "\n"
        " [▸ 실행]  또는  실행  입력\n"
        " 예 1..5  로 예제를 불러옵니다\n");
    app->tape_history = 0;
}

static const char *TUI_HELP =
    "글리프 터미널 명령\n"
    "\n"
    "  실행        현재 편집기 코드를 실행하고 테이프에 기록\n"
    "  예 N        내장 예제 1..5 불러오기 (인사·벡터·재귀·행렬·접기)\n"
    "  지우기      편집기와 실행 테이프를 비움\n"
    "  도움말      이 명령 목록 표시\n"
    "  편집        여러 줄 입력 시작, :끝 으로 종료\n"
    "  종료        터미널 브라우저 종료 (Ctrl-C 도 가능)\n"
    "\n"
    "파이프 사용: printf '도움말\\n종료\\n' | ./解释器/可执行程序/glyph ui\n"
    "한 프레임만: ./解释器/可执行程序/glyph ui --dump --width 100 --height 30\n";

/* ------------------------------------------------------------------------- */
/* Dynamic text linked into the front-end tree                                */
/* ------------------------------------------------------------------------- */

static const char *tui_linked(TuiApp *app, const char *key, char *buffer,
                              size_t size)
{
    if (strcmp(key, "줄수") == 0)
        snprintf(buffer, size, "%zu줄", tui_source_lines(app));
    else if (strcmp(key, "상태") == 0)
        snprintf(buffer, size, "%s", app->status);
    else if (strcmp(key, "실행수") == 0)
        snprintf(buffer, size, "실행 %d", app->run_count);
    else if (strcmp(key, "경과") == 0)
        snprintf(buffer, size, "%ldms", app->elapsed_ms);
    else if (strcmp(key, "커서") == 0)
        snprintf(buffer, size, "%zu줄", tui_source_lines(app));
    else if (strcmp(key, "예제") == 0)
        snprintf(buffer, size, "예 %d", app->example_index + 1);
    else
        snprintf(buffer, size, "%s", "");
    return buffer;
}

static const char *node_attr(const FrontTreeNode *node, const char *name)
{
    return front_tree_attr(node, name);
}

static int tui_fore_color(const char *name)
{
    if (!name) return -1;
    if (!strcmp(name, "흰색")) return 255;
    if (!strcmp(name, "흐림")) return 244;
    if (!strcmp(name, "하늘")) return 81;
    if (!strcmp(name, "파랑")) return 33;
    if (!strcmp(name, "초록")) return 78;
    if (!strcmp(name, "노랑")) return 220;
    if (!strcmp(name, "빨강")) return 203;
    if (!strcmp(name, "보라")) return 141;
    if (!strcmp(name, "회색")) return 244;
    if (!strcmp(name, "검정")) return 16;
    return -1;
}

static int tui_back_color(const char *name)
{
    if (!name) return -1;
    if (!strcmp(name, "바탕")) return 234;
    if (!strcmp(name, "막대")) return 236;
    if (!strcmp(name, "패널")) return 235;
    if (!strcmp(name, "테이프")) return 234;
    if (!strcmp(name, "선택")) return 24;
    if (!strcmp(name, "경고")) return 52;
    if (!strcmp(name, "깊이")) return 232;
    return -1;
}

static TuiStyle tui_style_for(const FrontTreeNode *node, TuiStyle parent)
{
    TuiStyle style = parent;
    const char *kind = front_tree_kind(node, NULL);
    const char *fg = node_attr(node, "글자색");
    if (fg)
        style.fg = tui_fore_color(fg);
    const char *bg = node_attr(node, "배경");
    if (bg)
        style.bg = tui_back_color(bg);
    if (strcmp(kind, "패널") == 0 && !bg)
        style.bg = 235;
    else if (strcmp(kind, "편집기") == 0 && !bg)
        style.bg = 234;
    else if (strcmp(kind, "테이프") == 0 && !bg)
        style.bg = 235;
    const char *bold = node_attr(node, "굵게");
    if (bold && *bold && strcmp(bold, "0") != 0)
        style.bold = 1;
    return style;
}

static double attr_number(const FrontTreeNode *node, const char *name, int *has)
{
    const char *text = node_attr(node, name);
    if (!text || !*text) {
        *has = 0;
        return 0;
    }
    char *end = NULL;
    errno = 0;
    double value = strtod(text, &end);
    if (errno || !end || end == text || (*end != '\0' && *end != '%')) {
        *has = 0;
        return 0;
    }
    *has = 1;
    return value;
}

static int attr_int_default(const FrontTreeNode *node, const char *name, int def)
{
    int has = 0;
    double number = attr_number(node, name, &has);
    return has ? (int)number : def;
}

static int is_container_kind(const char *kind)
{
    return strcmp(kind, "창") == 0 || strcmp(kind, "패널") == 0 ||
           strcmp(kind, "행") == 0 || strcmp(kind, "열") == 0;
}

static int natural_width(const FrontTreeNode *node)
{
    const char *kind = front_tree_kind(node, NULL);
    const char *text = front_tree_text(node, NULL);
    int width = text_width(text, strlen(text));
    if (strcmp(kind, "단추") == 0)
        return width + 2;
    if (strcmp(kind, "여백") == 0)
        return 0;
    return width;
}

static int natural_height(const FrontTreeNode *node)
{
    (void)node;
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Layout and rendering                                                       */
/* ------------------------------------------------------------------------- */

typedef struct Rect { int x, y, w, h; } Rect;

typedef struct RenderCtx {
    TuiApp *app;
    Grid *grid;
} RenderCtx;

static void render_node(RenderCtx *ctx, const FrontTreeNode *node, Rect area);
static void render_node_inner(RenderCtx *ctx, const FrontTreeNode *node, Rect area);

static int inset(Rect *rect)
{
    rect->x++;
    rect->y++;
    rect->w -= 2;
    rect->h -= 2;
    return rect->w > 0 && rect->h > 0;
}

static void draw_box(RenderCtx *ctx, Rect area, const char *title,
                     const char *description, int double_line)
{
    Grid *grid = ctx->grid;
    if (area.w <= 0 || area.h <= 0)
        return;
    const char *horizontal = double_line ? "═" : "─";
    const char *vertical = double_line ? "║" : "│";
    grid_put_cstr(grid, area.x, area.y, 1, double_line ? "╔" : "┌", ALIGN_LEFT);
    grid_put_cstr(grid, area.x + area.w - 1, area.y, 1, double_line ? "╗" : "┐", ALIGN_LEFT);
    grid_put_cstr(grid, area.x, area.y + area.h - 1, 1, double_line ? "╚" : "└", ALIGN_LEFT);
    grid_put_cstr(grid, area.x + area.w - 1, area.y + area.h - 1, 1,
                  double_line ? "╝" : "┘", ALIGN_LEFT);
    for (int x = area.x + 1; x < area.x + area.w - 1; x++) {
        grid_put_cstr(grid, x, area.y, 1, horizontal, ALIGN_LEFT);
        grid_put_cstr(grid, x, area.y + area.h - 1, 1, horizontal, ALIGN_LEFT);
    }
    for (int y = area.y + 1; y < area.y + area.h - 1; y++) {
        grid_put_cstr(grid, area.x, y, 1, vertical, ALIGN_LEFT);
        grid_put_cstr(grid, area.x + area.w - 1, y, 1, vertical, ALIGN_LEFT);
    }
    if (area.w < 5 || area.h < 1)
        return;

    int title_width = title ? text_width(title, strlen(title)) : 0;
    int desc_width = description ? text_width(description, strlen(description)) : 0;
    int desc_start = area.x + area.w - 3 - desc_width;
    if (title_width > 0) {
        int available = area.w - 5;
        if (title_width > available)
            title_width = available;
        grid_put_cp(grid, area.x + 2, area.y, ' ');
        grid_put_text(grid, area.x + 3, area.y, title_width, title,
                      strlen(title), ALIGN_LEFT);
        int after = area.x + 3 + title_width;
        if (after < area.x + area.w - 1 &&
            (desc_width == 0 || after <= desc_start - 1))
            grid_put_cp(grid, after, area.y, ' ');
    }
    if (desc_width > 0 && desc_start > area.x + 1 &&
        desc_start + desc_width < area.x + area.w - 1) {
        grid_put_cp(grid, desc_start - 1, area.y, ' ');
        grid_put_text(grid, desc_start, area.y, desc_width, description,
                      strlen(description), ALIGN_LEFT);
        grid_put_cp(grid, desc_start + desc_width, area.y, ' ');
    }
}

typedef struct SizeSpec {
    int fixed;
    double percent;
    int flex;
    double weight;
} SizeSpec;

static SizeSpec size_spec(const FrontTreeNode *node, const char *size_attr,
                          int total, int is_row)
{
    SizeSpec spec;
    memset(&spec, 0, sizeof(spec));
    int has = 0;
    double number = attr_number(node, size_attr, &has);
    const char *raw = node_attr(node, size_attr);
    if (has) {
        if (raw && strchr(raw, '%'))
            spec.percent = number;
        else
            spec.fixed = (int)number;
        if (spec.fixed < 0)
            spec.fixed = 0;
        return spec;
    }
    const char *kind = front_tree_kind(node, NULL);
    const char *grow = node_attr(node, "늘림");
    if (grow && *grow) {
        spec.flex = 1;
        spec.weight = atof(grow);
        if (spec.weight == 0)
            spec.weight = 1;
        return spec;
    }
    if (strcmp(kind, "여백") == 0) {
        spec.flex = 1;
        spec.weight = 1;
        return spec;
    }
    if (is_container_kind(kind)) {
        spec.flex = 1;
        spec.weight = 1;
        return spec;
    }
    (void)is_row;
    (void)total;
    spec.fixed = is_row ? natural_width(node) : natural_height(node);
    return spec;
}

static void render_horizontal(RenderCtx *ctx, const FrontTreeNode *parent,
                              Rect area, const FrontTreeNode *children, int count)
{
    int gap = attr_int_default(parent, "간격", 0);
    if (gap < 0) gap = 0;
    if (area.w <= 0 || area.h <= 0)
        return;
    if (count <= 0)
        return;
    SizeSpec *specs = calloc((size_t)count, sizeof(*specs));
    if (!specs) {
        fputs("glyph: out of memory\n", stderr);
        exit(1);
    }
    int fixed_total = 0;
    double weight_total = 0;
    for (int i = 0; i < count; i++) {
        specs[i] = size_spec(front_tree_child(children, (size_t)i), "너비",
                             area.w, 1);
        if (specs[i].flex) {
            weight_total += specs[i].weight;
        } else if (specs[i].percent > 0) {
            specs[i].fixed = (int)(area.w * specs[i].percent / 100.0);
            fixed_total += specs[i].fixed;
        } else {
            fixed_total += specs[i].fixed;
        }
    }
    int remaining = area.w - fixed_total - gap * (count - 1);
    if (remaining < 0)
        remaining = 0;
    int column = area.x;
    for (int i = 0; i < count; i++) {
        /* Before the first child there is no gap; each later child consumes one. */
        if (i > 0 && gap > 0)
            column += gap;
        int child_width;
        if (specs[i].flex) {
            child_width = weight_total > 0
                              ? (int)(remaining * specs[i].weight / weight_total)
                              : 0;
            remaining -= child_width;
            weight_total -= specs[i].weight;
        } else {
            child_width = specs[i].fixed;
        }
        /* Keep room for the gaps to all still-unplaced siblings.  This is
         * what makes narrow windows truncate the final wide label cleanly. */
        int room = area.x + area.w - column - gap * (count - i - 1);
        if (room < 0)
            room = 0;
        int visible_width = child_width < room ? child_width : room;
        Rect child_area = {column, area.y, visible_width, area.h};
        if (visible_width > 0)
            render_node(ctx, front_tree_child(children, (size_t)i), child_area);
        column += child_width;
    }
    free(specs);
}

static void render_vertical(RenderCtx *ctx, const FrontTreeNode *parent,
                            Rect area, const FrontTreeNode *children, int count)
{
    int gap = attr_int_default(parent, "간격", 0);
    if (gap < 0) gap = 0;
    if (area.h <= 0 || area.w <= 0)
        return;
    if (count <= 0)
        return;
    SizeSpec *specs = calloc((size_t)count, sizeof(*specs));
    if (!specs) {
        fputs("glyph: out of memory\n", stderr);
        exit(1);
    }
    int fixed_total = 0;
    double weight_total = 0;
    for (int i = 0; i < count; i++) {
        specs[i] = size_spec(front_tree_child(children, (size_t)i), "높이",
                             area.h, 0);
        if (specs[i].flex) {
            weight_total += specs[i].weight;
        } else if (specs[i].percent > 0) {
            specs[i].fixed = (int)(area.h * specs[i].percent / 100.0);
            fixed_total += specs[i].fixed;
        } else {
            fixed_total += specs[i].fixed;
        }
    }
    int remaining = area.h - fixed_total - gap * (count - 1);
    if (remaining < 0)
        remaining = 0;
    int row = area.y;
    for (int i = 0; i < count; i++) {
        if (i > 0 && gap > 0)
            row += gap;
        int child_height;
        if (specs[i].flex) {
            child_height = weight_total > 0
                               ? (int)(remaining * specs[i].weight / weight_total)
                               : 0;
            remaining -= child_height;
            weight_total -= specs[i].weight;
        } else {
            child_height = specs[i].fixed;
        }
        int room = area.y + area.h - row - gap * (count - i - 1);
        if (room < 0)
            room = 0;
        int visible_height = child_height < room ? child_height : room;
        Rect child_area = {area.x, row, area.w, visible_height};
        if (visible_height > 0)
            render_node(ctx, front_tree_child(children, (size_t)i), child_area);
        row += child_height;
    }
    free(specs);
}

static void render_label(RenderCtx *ctx, const FrontTreeNode *node, Rect area)
{
    const char *text = front_tree_text(node, NULL);
    char linked[512];
    if (!text || !*text) {
        const char *key = node_attr(node, "연동");
        if (key) {
            text = tui_linked(ctx->app, key, linked, sizeof(linked));
        } else {
            text = "";
        }
    }
    const char *align = node_attr(node, "정렬");
    const char *kind = front_tree_kind(node, NULL);
    Align alignment;
    if (align && strcmp(align, "오른쪽") == 0)
        alignment = ALIGN_RIGHT;
    else if (align && strcmp(align, "가운데") == 0)
        alignment = ALIGN_CENTER;
    else if (strcmp(kind, "키") == 0)
        alignment = ALIGN_CENTER;
    else
        alignment = ALIGN_LEFT;
    grid_put_cstr(ctx->grid, area.x, area.y, area.w, text, alignment);
}

static void render_editor(RenderCtx *ctx, Rect area)
{
    TuiApp *app = ctx->app;
    if (area.w <= 0 || area.h <= 0)
        return;
    const char *data = app->source;
    size_t len = app->source_len;
    size_t line = 0;
    size_t pos = 0;
    size_t digits = 1;
    size_t total = tui_source_lines(app);
    for (size_t n = total; n >= 10; n /= 10)
        digits++;
    if (digits < 2)
        digits = 2; /* the gutter has a stable two-column number field */
    while (line < (size_t)area.h && pos <= len) {
        size_t end = pos;
        while (end < len && data[end] != '\n')
            end++;
        size_t content_len = end - pos;
        /* Strip trailing CR so CRLF sources display like LF sources. */
        if (content_len && data[pos + content_len - 1] == '\r')
            content_len--;
        char number[32];
        snprintf(number, sizeof(number), "%*zu ", (int)digits, line + 1);
        grid_put_cstr(ctx->grid, area.x, area.y + (int)line, area.w,
                      number, ALIGN_LEFT);
        int number_width = text_width(number, strlen(number));
        int text_start = area.x + number_width;
        int text_width_available = area.x + area.w - text_start;
        if (text_width_available > 0)
            grid_put_text(ctx->grid, text_start, area.y + (int)line,
                          text_width_available, data + pos, content_len,
                          ALIGN_LEFT);
        if (line + 1 == total) {
            int cursor_x = text_start +
                text_width(data + pos, content_len);
            if (cursor_x < area.x + area.w)
                grid_put_cstr(ctx->grid, cursor_x, area.y + (int)line, 1, "▌",
                              ALIGN_LEFT);
        }
        line++;
        pos = end + 1;
        if (pos >= len)
            break;
    }
    /* The editor always has at least one cursor line, even when empty. */
    if (line == 0) {
        grid_put_cstr(ctx->grid, area.x, area.y, area.w, " 1 ", ALIGN_LEFT);
        if (area.x + 3 < area.x + area.w)
            grid_put_cstr(ctx->grid, area.x + 3, area.y, 1, "▌", ALIGN_LEFT);
    }
}

static void render_tape(RenderCtx *ctx, Rect area)
{
    if (area.w <= 0 || area.h <= 0)
        return;
    const char *data = ctx->app->tape.data ? ctx->app->tape.data : "";
    size_t len = ctx->app->tape.len;
    size_t pos = 0, line = 0;
    while (line < (size_t)area.h && pos < len) {
        size_t end = pos;
        while (end < len && data[end] != '\n')
            end++;
        size_t content_len = end - pos;
        if (content_len && data[pos + content_len - 1] == '\r')
            content_len--;
        grid_put_text(ctx->grid, area.x, area.y + (int)line, area.w,
                      data + pos, content_len, ALIGN_LEFT);
        line++;
        pos = end + 1;
        if (end >= len)
            break;
    }
}

static void render_node(RenderCtx *ctx, const FrontTreeNode *node, Rect area)
{
    if (!node || area.w <= 0 || area.h <= 0)
        return;
    TuiStyle saved = ctx->grid->style;
    TuiStyle style = tui_style_for(node, saved);
    ctx->grid->style = style;
    const char *kind = front_tree_kind(node, NULL);
    const char *background = node_attr(node, "배경");
    if (background || strcmp(kind, "패널") == 0 ||
        strcmp(kind, "편집기") == 0 || strcmp(kind, "테이프") == 0)
        grid_fill_style(ctx->grid, area.x, area.y, area.w, area.h, style);
    render_node_inner(ctx, node, area);
    ctx->grid->style = saved;
}

static void render_node_inner(RenderCtx *ctx, const FrontTreeNode *node, Rect area)
{
    const char *kind = front_tree_kind(node, NULL);
    size_t child_count = front_tree_child_count(node);
    if (strcmp(kind, "창") == 0) {
        char desc[256];
        const char *status = tui_linked(ctx->app, "상태", desc, sizeof(desc));
        (void)status;
        draw_box(ctx, area, node_attr(node, "제목"), NULL, 1);
        Rect inside = area;
        if (inset(&inside))
            render_vertical(ctx, node, inside, node, child_count);
        return;
    }
    if (strcmp(kind, "패널") == 0) {
        const char *desc = node_attr(node, "설명");
        char linked[256];
        if (!desc || !*desc) {
            const char *key = node_attr(node, "설명연동");
            desc = key ? tui_linked(ctx->app, key, linked, sizeof(linked)) : NULL;
        }
        draw_box(ctx, area, node_attr(node, "제목"), desc, 0);
        Rect inside = area;
        if (inset(&inside))
            render_vertical(ctx, node, inside, node, child_count);
        return;
    }
    if (strcmp(kind, "행") == 0) {
        render_horizontal(ctx, node, area, node, (int)child_count);
        return;
    }
    if (strcmp(kind, "열") == 0) {
        render_vertical(ctx, node, area, node, (int)child_count);
        return;
    }
    if (strcmp(kind, "라벨") == 0 || strcmp(kind, "키") == 0) {
        render_label(ctx, node, area);
        return;
    }
    if (strcmp(kind, "칩") == 0) {
        const char *action = node_attr(node, "동작");
        const char *text = front_tree_text(node, NULL);
        if (action && strncmp(action, "예제:", strlen("예제:")) == 0) {
            char label[256];
            snprintf(label, sizeof(label), "%s %s", action + strlen("예제:"), text);
            grid_put_cstr(ctx->grid, area.x, area.y, area.w, label, ALIGN_LEFT);
        } else {
            render_label(ctx, node, area);
        }
        return;
    }
    if (strcmp(kind, "단추") == 0) {
        const char *text = front_tree_text(node, NULL);
        char *wrapped = malloc(strlen(text) + 3);
        if (!wrapped) {
            fputs("glyph: out of memory\n", stderr);
            exit(1);
        }
        wrapped[0] = '[';
        strcpy(wrapped + 1, text);
        strcat(wrapped, "]");
        grid_put_cstr(ctx->grid, area.x, area.y, area.w, wrapped, ALIGN_CENTER);
        free(wrapped);
        return;
    }
    if (strcmp(kind, "주소") == 0) {
        char line[512];
        snprintf(line, sizeof(line), " glyph://tui/작업.gph  ·  %zu줄  ·  %s",
                 tui_source_lines(ctx->app), ctx->app->status);
        grid_put_cstr(ctx->grid, area.x, area.y, area.w, line, ALIGN_LEFT);
        return;
    }
    if (strcmp(kind, "편집기") == 0) {
        render_editor(ctx, area);
        return;
    }
    if (strcmp(kind, "테이프") == 0) {
        render_tape(ctx, area);
        return;
    }
    if (strcmp(kind, "여백") == 0)
        return;
    /* Unknown leaf: expose its text if it has any. */
    const char *text = front_tree_text(node, NULL);
    if (text && *text)
        grid_put_cstr(ctx->grid, area.x, area.y, area.w, text, ALIGN_LEFT);
}

static int tui_style_equal(TuiStyle a, TuiStyle b)
{
    return a.fg == b.fg && a.bg == b.bg && a.bold == b.bold;
}

static void tui_append_sgr(GlyphBuf *out, TuiStyle style)
{
    buf_puts(out, "\x1b[0");
    if (style.bold)
        buf_puts(out, ";1");
    if (style.fg >= 0)
        buf_printf(out, ";38;5;%d", style.fg);
    if (style.bg >= 0)
        buf_printf(out, ";48;5;%d", style.bg);
    buf_putc(out, 'm');
}

static char *grid_render(const Grid *grid, int ansi)
{
    GlyphBuf out;
    buf_init(&out);
    for (int y = 0; y < grid->height; y++) {
        TuiStyle last = {-1, -1, 0};
        int have_last = 0;
        for (int x = 0; x < grid->width; x++) {
            const Cell *cell = &grid->cells[y * grid->width + x];
            if (cell->continuation)
                continue;
            if (ansi && (!have_last || !tui_style_equal(last, cell->style))) {
                tui_append_sgr(&out, cell->style);
                last = cell->style;
                have_last = 1;
            }
            uint32_t cp = cell->cp;
            if (cp == 0)
                cp = ' ';
            char bytes[4];
            size_t len = 0;
            if (cp <= 0x7F) {
                bytes[len++] = (char)cp;
            } else if (cp <= 0x7FF) {
                bytes[len++] = (char)(0xC0 | (cp >> 6));
                bytes[len++] = (char)(0x80 | (cp & 0x3F));
            } else if (cp <= 0xFFFF) {
                bytes[len++] = (char)(0xE0 | (cp >> 12));
                bytes[len++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                bytes[len++] = (char)(0x80 | (cp & 0x3F));
            } else {
                bytes[len++] = (char)(0xF0 | (cp >> 18));
                bytes[len++] = (char)(0x80 | ((cp >> 12) & 0x3F));
                bytes[len++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                bytes[len++] = (char)(0x80 | (cp & 0x3F));
            }
            buf_append(&out, bytes, len);
        }
        if (ansi && have_last)
            buf_puts(&out, "\x1b[0m");
        buf_putc(&out, '\n');
    }
    return buf_take(&out, NULL);
}

static char *tui_frame(TuiApp *app, int width, int height, int ansi)
{
    Grid grid;
    grid_init(&grid, width, height);
    RenderCtx ctx = {app, &grid};
    Rect area = {0, 0, width, height};
    render_node(&ctx, app->root, area);
    char *frame = grid_render(&grid, ansi);
    grid_free(&grid);
    return frame;
}

/* ------------------------------------------------------------------------- */
/* Commands                                                                   */
/* ------------------------------------------------------------------------- */

static const char *TUI_USAGE =
    "Glyph 터미널 브라우저\n"
    "\n"
    "usage:\n"
    "  glyph                  대화형 터미널 브라우저 시작\n"
    "  glyph ui               대화형 터미널 브라우저 시작\n"
    "  glyph ui --dump        한 프레임을 순수 텍스트로 출력\n"
    "  glyph ui --width N --height N\n"
    "\n"
    "명령: 실행 · 예 N · 지우기 · 도움말 · 편집(:끝) · 종료\n";

static void tui_execute(TuiApp *app)
{
    struct timespec started, finished;
    clock_gettime(CLOCK_MONOTONIC, &started);
    GlyphResult result = glyph_eval_once(app->source);
    clock_gettime(CLOCK_MONOTONIC, &finished);
    app->run_count++;
    app->elapsed_ms = (finished.tv_sec - started.tv_sec) * 1000L +
                       (finished.tv_nsec - started.tv_nsec) / 1000000L;

    GlyphBuf previous;
    buf_init(&previous);
    if (app->tape_history && app->tape.len)
        buf_append(&previous, app->tape.data, app->tape.len);

    app->tape.len = 0;
    if (app->tape.data)
        app->tape.data[0] = '\0';
    buf_printf(&app->tape, "실행 %03d · %s · %ldms\n", app->run_count,
               result.error.msg ? "오류" : "성공", app->elapsed_ms);
    if (result.output_len)
        buf_append(&app->tape, result.output, result.output_len);
    if (result.error.msg) {
        buf_printf(&app->tape, "Glyph error [line %lu]: %s\n",
                   result.error.line, result.error.msg);
        tui_status(app, "마지막 실행 · 오류");
    } else {
        tui_status(app, "마지막 실행 · 성공");
    }
    if (previous.len) {
        buf_putc(&app->tape, '\n');
        buf_append(&app->tape, previous.data, previous.len);
    }
    buf_free(&previous);
    app->tape_history = 1;
    glyph_result_free(&result);
}

static int tui_process_command(TuiApp *app, const char *line)
{
    /* line is already trimmed of surrounding whitespace */
    if (strcmp(line, "종료") == 0 || strcmp(line, "quit") == 0) {
        app->quitting = 1;
        return 0;
    }
    if (strcmp(line, "도움말") == 0 || strcmp(line, "help") == 0) {
        tui_tape_reset_text(app, TUI_HELP);
        app->tape_history = 0;
        tui_status(app, "도움말");
        return 0;
    }
    if (strcmp(line, "실행") == 0 || strcmp(line, "run") == 0) {
        tui_execute(app);
        return 0;
    }
    if (strcmp(line, "지우기") == 0 || strcmp(line, "clear") == 0) {
        tui_set_source(app, "# 새 슬레이트\n", strlen("# 새 슬레이트\n"));
        tui_initial_tape(app);
        app->run_count = 0;
        app->elapsed_ms = 0;
        tui_status(app, "지움 · 새 슬레이트");
        return 0;
    }
    if (strncmp(line, "예 ", strlen("예 ")) == 0 ||
        strncmp(line, "예제 ", strlen("예제 ")) == 0) {
        const char *number_text = line +
            (strncmp(line, "예 ", strlen("예 ")) == 0 ? (int)strlen("예 ") : (int)strlen("예제 "));
        char *end = NULL;
        errno = 0;
        long number = strtol(number_text, &end, 10);
        if (errno || end == number_text || *end != '\0' || number < 1 ||
            number > GLYPH_EXAMPLE_COUNT) {
            tui_status(app, "예제 번호는 1..5 입니다");
            return 0;
        }
        app->example_index = (int)number - 1;
        const GlyphEmbeddedExample *example = &tui_examples[app->example_index];
        tui_set_source(app, example->source, strlen(example->source));
        tui_initial_tape(app);
        app->run_count = 0;
        app->elapsed_ms = 0;
        tui_status_format(app, "예제 %ld · %s", number, example->name);
        return 0;
    }
    if (strcmp(line, "편집") == 0 || strcmp(line, "edit") == 0) {
        /* Enter a nested reader.  In piped mode lines are consumed until
         * :끝; at a TTY the terminal's own echo shows the typed source. */
        GlyphBuf edited;
        buf_init(&edited);
        char *raw = NULL;
        size_t cap = 0;
        ssize_t got;
        int submitted = 0;
        size_t prompt_line = 1;
        printf("편집 모드 — 여러 줄을 입력하고 :끝 으로 끝냅니다.\n");
        printf("현재 코드 %zu줄. 빈 입력은 빈 줄로 남습니다.\n\n",
               tui_source_lines(app));
        fflush(stdout);
        for (;;) {
            printf("%3zu │ ", prompt_line++);
            fflush(stdout);
            got = getline(&raw, &cap, stdin);
            if (got < 0)
                break;
            char *copy = malloc((size_t)got + 1);
            if (!copy) {
                fputs("glyph: out of memory\n", stderr);
                exit(1);
            }
            memcpy(copy, raw, (size_t)got);
            copy[got] = '\0';
            char *trim = copy;
            while (*trim == ' ' || *trim == '\t' || *trim == '\r' || *trim == '\n')
                trim++;
            size_t length = strlen(trim);
            while (length &&
                   (trim[length - 1] == ' ' || trim[length - 1] == '\t' ||
                    trim[length - 1] == '\r' || trim[length - 1] == '\n'))
                trim[--length] = '\0';
            if (strcmp(trim, ":끝") == 0) {
                free(copy);
                submitted = 1;
                break;
            }
            if (strcmp(trim, ":취소") == 0) {
                free(copy);
                submitted = 0;
                break;
            }
            buf_append(&edited, raw, (size_t)got);
            if (got == 0 || raw[got - 1] != '\n')
                buf_putc(&edited, '\n');
            free(copy);
        }
        free(raw);
        if (edited.len > 0) {
            tui_set_source(app, edited.data, edited.len);
            tui_status_format(app, "편집 완료 · %zu줄", tui_source_lines(app));
        } else if (submitted) {
            tui_status(app, "편집 취소 · 코드 유지");
        } else {
            tui_status(app, "편집 취소 · 코드 유지");
        }
        buf_free(&edited);
        return 0;
    }
    tui_status_format(app, "알 수 없는 명령: %s", line);
    return 0;
}

static int terminal_size(int *width, int *height)
{
    struct winsize size;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) == 0 &&
        size.ws_col > 0 && size.ws_row > 0) {
        *width = size.ws_col;
        *height = size.ws_row;
        return 1;
    }
    const char *cols = getenv("COLUMNS");
    const char *rows = getenv("LINES");
    if (cols && rows && atoi(cols) > 0 && atoi(rows) > 0) {
        *width = atoi(cols);
        *height = atoi(rows);
        return 1;
    }
    return 0;
}

static int parse_positive(const char *text, int *out)
{
    if (!text || !*text)
        return 0;
    char *end = NULL;
    errno = 0;
    long value = strtol(text, &end, 10);
    if (errno || !end || *end != '\0' || value <= 0 || value > 10000)
        return 0;
    *out = (int)value;
    return 1;
}

static int tui_interactive(TuiApp *app, int width, int height)
{
    app->interactive = isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);
    int exit_code = 0;
    for (;;) {
        if (app->interactive)
            fputs("\033[2J\033[H", stdout);
        char *frame = tui_frame(app, width, height, app->interactive || app->ansi);
        fputs(frame, stdout);
        fflush(stdout);
        free(frame);
        if (app->interactive)
            fputs("명령> ", stdout);
        char *line = NULL;
        size_t cap = 0;
        ssize_t got = getline(&line, &cap, stdin);
        if (got < 0) {
            free(line);
            break;
        }
        char *trim = line;
        while (*trim == ' ' || *trim == '\t' || *trim == '\r' || *trim == '\n')
            trim++;
        size_t length = strlen(trim);
        while (length &&
               (trim[length - 1] == ' ' || trim[length - 1] == '\t' ||
                trim[length - 1] == '\r' || trim[length - 1] == '\n'))
            trim[--length] = '\0';
        if (*trim)
            tui_process_command(app, trim);
        free(line);
        if (app->quitting)
            break;
    }
    if (!app->interactive || app->quitting)
        fputs("글리프를 종료합니다.\n", stdout);
    fflush(stdout);
    return exit_code;
}

static void tui_app_init(TuiApp *app)
{
    memset(app, 0, sizeof(*app));
    buf_init(&app->tape);
    app->ui = front_run_source(GLYPH_BROWSER_SOURCE);
    if (app->ui.error.msg) {
        fprintf(stderr, "%s: Glyph Front error [line %lu]: %s\n",
                GLYPH_BROWSER_SOURCE_FILE, app->ui.error.line,
                app->ui.error.msg);
        exit(1);
    }
    app->root = front_tree_root(&app->ui);
    app->status = strdup("준비 · 예제 1 인사");
    if (!app->status) {
        fputs("glyph: out of memory\n", stderr);
        exit(1);
    }
    tui_set_source(app, tui_examples[0].source, strlen(tui_examples[0].source));
    tui_initial_tape(app);
}

static void tui_app_free(TuiApp *app)
{
    free(app->source);
    free(app->status);
    buf_free(&app->tape);
    front_result_free(&app->ui);
}

int tui_command(int argc, char **argv)
{
    int width = 0, height = 0;
    int dump = 0, force_ansi = 0;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--dump") == 0) {
            dump = 1;
        } else if (strcmp(argv[i], "--ansi") == 0) {
            force_ansi = 1;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            fputs(TUI_USAGE, stdout);
            return 0;
        } else if (strcmp(argv[i], "--width") == 0 ||
                   strcmp(argv[i], "--height") == 0) {
            int is_width = strcmp(argv[i], "--width") == 0;
            if (i + 1 >= argc) {
                fprintf(stderr, "glyph: '%s' 값이 필요합니다\n", argv[i]);
                return 2;
            }
            int value = 0;
            if (!parse_positive(argv[i + 1], &value)) {
                fprintf(stderr, "glyph: 잘못된 %s '%s'\n",
                        is_width ? "너비" : "높이", argv[i + 1]);
                return 2;
            }
            if (is_width) width = value;
            else height = value;
            i++;
        } else {
            fprintf(stderr, "glyph: 알 수 없는 ui 옵션 '%s'\n", argv[i]);
            fputs(TUI_USAGE, stdout);
            return 2;
        }
    }
    if (!width || !height) {
        int detected_width = 0, detected_height = 0;
        if (terminal_size(&detected_width, &detected_height)) {
            if (!width) width = detected_width;
            if (!height) height = detected_height;
        }
        if (!width) width = 100;
        if (!height) height = 30;
    }

    TuiApp app;
    tui_app_init(&app);
    app.ansi = force_ansi;
    int exit_code;
    if (dump) {
        char *frame = tui_frame(&app, width, height, app.ansi);
        fputs(frame, stdout);
        free(frame);
        exit_code = 0;
    } else {
        exit_code = tui_interactive(&app, width, height);
    }
    tui_app_free(&app);
    return exit_code;
}
