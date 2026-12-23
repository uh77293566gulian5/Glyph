/*
 * Glyph for macOS — a native, double-clickable AppKit shell around the
 * pure C interpreter.  This file contains C only: Objective-C objects are
 * reached through the system's C-callable objc runtime (no .m/.mm source, no
 * WebView, no HTML/JavaScript, no helper script).
 */
#define _POSIX_C_SOURCE 200809L

#include "internal.h"
#include "examples_embedded.h"

#include <objc/message.h>
#include <objc/runtime.h>
#include <dlfcn.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef void *Id;
typedef signed char ObjcBool;

typedef struct NsPoint { double x, y; } NsPoint;
typedef struct NsSize { double width, height; } NsSize;
typedef struct NsRect { NsPoint origin; NsSize size; } NsRect;
typedef struct NsRange { unsigned long location, length; } NsRange;

#define SEL(name) sel_registerName(name)

static Id class_named(const char *name)
{
    return (Id)objc_getClass(name);
}

static Id send_id(Id receiver, const char *name)
{
    return ((Id (*)(Id, SEL))objc_msgSend)(receiver, SEL(name));
}

static Id send_id_id(Id receiver, const char *name, Id argument)
{
    return ((Id (*)(Id, SEL, Id))objc_msgSend)(receiver, SEL(name), argument);
}

static Id send_id_utf8(Id receiver, const char *name, const char *argument)
{
    return ((Id (*)(Id, SEL, const char *))objc_msgSend)(receiver, SEL(name),
                                                         argument);
}


static Id send_id_double_double(Id receiver, const char *name, double a,
                                double b)
{
    return ((Id (*)(Id, SEL, double, double))objc_msgSend)(receiver, SEL(name),
                                                           a, b);
}

static Id send_id_rect(Id receiver, const char *name, NsRect rect)
{
    return ((Id (*)(Id, SEL, NsRect))objc_msgSend)(receiver, SEL(name), rect);
}

static Id send_id_rect_ulong_ulong_bool(Id receiver, const char *name,
                                        NsRect rect, unsigned long a,
                                        unsigned long b, ObjcBool c)
{
    return ((Id (*)(Id, SEL, NsRect, unsigned long, unsigned long, signed char))
            objc_msgSend)(receiver, SEL(name), rect, a, b, c);
}

static void send_void(Id receiver, const char *name)
{
    ((void (*)(Id, SEL))objc_msgSend)(receiver, SEL(name));
}

static void send_void_id(Id receiver, const char *name, Id argument)
{
    ((void (*)(Id, SEL, Id))objc_msgSend)(receiver, SEL(name), argument);
}


static void send_void_sel(Id receiver, const char *name, SEL argument)
{
    ((void (*)(Id, SEL, SEL))objc_msgSend)(receiver, SEL(name), argument);
}

static void send_void_ulong(Id receiver, const char *name, unsigned long argument)
{
    ((void (*)(Id, SEL, unsigned long))objc_msgSend)(receiver, SEL(name),
                                                     argument);
}

static void send_void_long(Id receiver, const char *name, long argument)
{
    ((void (*)(Id, SEL, long))objc_msgSend)(receiver, SEL(name), argument);
}

static void send_void_bool(Id receiver, const char *name, ObjcBool argument)
{
    ((void (*)(Id, SEL, signed char))objc_msgSend)(receiver, SEL(name),
                                                   argument);
}


static void send_void_size(Id receiver, const char *name, NsSize size)
{
    ((void (*)(Id, SEL, NsSize))objc_msgSend)(receiver, SEL(name), size);
}

static void send_void_rect(Id receiver, const char *name, NsRect rect)
{
    ((void (*)(Id, SEL, NsRect))objc_msgSend)(receiver, SEL(name), rect);
}

static void send_void_range(Id receiver, const char *name, NsRange range)
{
    ((void (*)(Id, SEL, NsRange))objc_msgSend)(receiver, SEL(name), range);
}


static NsRect make_rect(double x, double y, double w, double h)
{
    NsRect rect;
    rect.origin.x = x;
    rect.origin.y = y;
    rect.size.width = w;
    rect.size.height = h;
    return rect;
}

static NsSize make_size(double w, double h)
{
    NsSize size;
    size.width = w;
    size.height = h;
    return size;
}

static Id nsstring(const char *utf8)
{
    return send_id_utf8(class_named("NSString"), "stringWithUTF8String:", utf8);
}

/* ------------------------------------------------------------------------- */
/* Shared state                                                               */
/* ------------------------------------------------------------------------- */

static GlyphInterp *g_interp;
static Id g_application;
static Id g_window;
static Id g_delegate;
static Id g_editor;
static Id g_output;
static Id g_input;
static Id g_status;
static Id g_actions_class;
static GlyphBuf g_log;
static int g_example_index;
static unsigned long g_run_count;
static const char *g_live_snapshot_path;
static int g_live_snapshot_pdf;
static int g_live_snapshot_window;
static int app_snapshot(const char *path);
static int app_snapshot_window(const char *path);
static int app_snapshot_pdf(const char *path);
static void action_live_snapshot(Id self, SEL cmd, Id timer);

static void set_status(const char *text)
{
    send_void_id(g_status, "setStringValue:", nsstring(text));
}

static void set_status_format(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    set_status(buf);
}

static void apply_log(void)
{
    const char *text = g_log.data ? g_log.data : "";
    send_void_id(g_output, "setString:", nsstring(text));
    if (g_log.len)
        send_void_range(g_output, "scrollRangeToVisible:",
                        (NsRange){g_log.len, 0});
}

static void append_log(const char *data, size_t len)
{
    if (!data || !len)
        return;
    buf_append(&g_log, data, len);
    apply_log();
}

static void append_log_text(const char *text)
{
    append_log(text, strlen(text));
}

static void ensure_log_newline(void)
{
    if (g_log.len > 0 && g_log.data[g_log.len - 1] != '\n')
        append_log("\n", 1);
}

static void log_error(const GlyphError *error)
{
    ensure_log_newline();
    buf_printf(&g_log, "Glyph error [line %lu]: %s\n", error->line,
               error->msg ? error->msg : "error");
    apply_log();
}

static char *string_from_object(Id string)
{
    if (!string)
        return strdup("");
    const char *utf8 = (const char *)send_id(string, "UTF8String");
    return strdup(utf8 ? utf8 : "");
}

static char *editor_text(void)
{
    return string_from_object(send_id(g_editor, "string"));
}

static char *input_text(void)
{
    return string_from_object(send_id(g_input, "stringValue"));
}

static void clear_input(void)
{
    send_void_id(g_input, "setStringValue:", nsstring(""));
}

static void show_result_with_log(GlyphResult *result, int show_echo)
{
    if (result->output_len && result->output)
        append_log(result->output, result->output_len);
    if (result->error.msg) {
        log_error(&result->error);
        return;
    }
    if (show_echo && result->echo) {
        ensure_log_newline();
        append_log_text(result->echo);
        append_log("\n", 1);
    }
}

/* ------------------------------------------------------------------------- */
/* Actions                                                                    */
/* ------------------------------------------------------------------------- */

static void action_run_editor(Id self, SEL cmd, Id sender)
{
    (void)self;
    (void)cmd;
    (void)sender;
    char *source = editor_text();
    GlyphResult result = glyph_interp_eval(g_interp, source, 0);
    g_run_count++;
    if (result.output_len)
        append_log(result.output, result.output_len);
    if (result.error.msg) {
        log_error(&result.error);
        set_status_format("程序错误 · line %lu · 第 %lu 次运行",
                          result.error.line, g_run_count);
    } else {
        if (!result.output_len) {
            if (g_log.len)
                ensure_log_newline();
            append_log_text("（程序没有输出；裸表达式不会在运行程序中回显。）\n");
        }
        set_status_format("程序运行完成 · 第 %lu 次 · 状态保留在解释器中",
                          g_run_count);
    }
    glyph_result_free(&result);
    free(source);
}

static void action_run_input(Id self, SEL cmd, Id sender)
{
    (void)self;
    (void)cmd;
    (void)sender;
    char *input = input_text();
    if (!input[0]) {
        set_status("输入框是空的。请输入一个 Glyph 表达式。");
        free(input);
        return;
    }
    ensure_log_newline();
    if (g_log.len > 0 && g_log.data[g_log.len - 1] != '\n')
        append_log("\n", 1);
    append_log_text("glyph> ");
    append_log_text(input);
    append_log("\n", 1);

    GlyphResult result = glyph_interp_eval(g_interp, input, 1);
    show_result_with_log(&result, 1);
    if (result.error.msg)
        set_status_format("输入错误 · line %lu · 会话继续", result.error.line);
    else
        set_status("输入已求值 · 变量与函数保留 · :reset 可重置");
    glyph_result_free(&result);
    clear_input();
    free(input);
}

static void action_next_example(Id self, SEL cmd, Id sender)
{
    (void)self;
    (void)cmd;
    (void)sender;
    static const GlyphEmbeddedExample examples[] = GLYPH_EXAMPLES_INITIALIZER;
    g_example_index = (g_example_index + 1) % GLYPH_EXAMPLE_COUNT;
    const GlyphEmbeddedExample *example = &examples[g_example_index];
    send_void_id(g_editor, "setString:", nsstring(example->source));
    set_status_format("已载入示例 %d · %s", g_example_index + 1, example->name);
}

static void action_clear_output(Id self, SEL cmd, Id sender)
{
    (void)self;
    (void)cmd;
    (void)sender;
    g_log.len = 0;
    if (g_log.data)
        g_log.data[0] = '\0';
    send_void_id(g_output, "setString:", nsstring(""));
    set_status("输出已清空；解释器变量和函数仍在。");
}

static void action_reset_state(Id self, SEL cmd, Id sender)
{
    (void)self;
    (void)cmd;
    (void)sender;
    glyph_interp_free(g_interp);
    g_interp = glyph_interp_new();
    g_run_count = 0;
    append_log_text("\n── 解释器状态已重置；编辑器和示例保持不变。──\n");
    set_status("变量、函数与调用深度已重置。");
}

static void action_about(Id self, SEL cmd, Id sender)
{
    (void)self;
    (void)cmd;
    (void)sender;
    send_void_id(g_application, "orderFrontStandardAboutPanel:", nil);
}

static ObjcBool should_terminate_after_last_window(Id self, SEL cmd, Id sender)
{
    (void)self;
    (void)cmd;
    (void)sender;
    return 1;
}

static void action_will_terminate(Id self, SEL cmd, Id notification)
{
    (void)self;
    (void)cmd;
    (void)notification;
    buf_free(&g_log);
    glyph_interp_free(g_interp);
    g_interp = NULL;
}

/* ------------------------------------------------------------------------- */
/* Native view construction                                                   */
/* ------------------------------------------------------------------------- */

static Id make_label(Id superview, NsRect frame, const char *text, int bold,
                     double size)
{
    Id label = send_id_id(class_named("NSTextField"), "labelWithString:",
                          nsstring(text));
    send_void_rect(label, "setFrame:", frame);
    Id font;
    if (bold)
        font = send_id_double_double(class_named("NSFont"),
                                     "systemFontOfSize:weight:", size, 0.4);
    else
        font = send_id_double_double(class_named("NSFont"),
                                     "systemFontOfSize:weight:", size, 0.0);
    send_void_id(label, "setFont:", font);
    send_void_id(label, "setTextColor:", send_id(class_named("NSColor"),
                                                 "labelColor"));
    send_void_id(superview, "addSubview:", label);
    return label;
}

static Id make_scroll_text(Id superview, NsRect frame, int editable,
                           const char *initial, double font_size)
{
    Id text_view = send_id_rect(send_id(class_named("NSTextView"), "alloc"),
                                "initWithFrame:", frame);
    Id font = send_id_double_double(class_named("NSFont"),
                                    "monospacedSystemFontOfSize:weight:",
                                    font_size, 0.0);
    if (!font)
        font = ((Id (*)(Id, SEL, Id, double))objc_msgSend)(
            class_named("NSFont"), SEL("fontWithName:size:"), nsstring("Menlo"),
            13.0);
    send_void_id(text_view, "setFont:", font);
    send_void_id(text_view, "setTextColor:", send_id(class_named("NSColor"),
                                                       "textColor"));
    send_void_id(text_view, "setBackgroundColor:", send_id(class_named("NSColor"),
                                                             "whiteColor"));
    send_void_bool(text_view, "setRichText:", 0);
    send_void_bool(text_view, "setEditable:", editable ? 1 : 0);
    send_void_bool(text_view, "setSelectable:", 1);
    send_void_bool(text_view, "setHorizontallyResizable:", 0);
    send_void_bool(text_view, "setVerticallyResizable:", 1);
    send_void_bool(text_view, "setAutomaticQuoteSubstitutionEnabled:", 0);
    send_void_bool(text_view, "setAutomaticDashSubstitutionEnabled:", 0);
    send_void_bool(text_view, "setAutomaticTextReplacementEnabled:", 0);
    send_void_bool(text_view, "setAutomaticSpellingCorrectionEnabled:", 0);
    send_void_bool(text_view, "setAllowsUndo:", editable ? 1 : 0);
    send_void_size(text_view, "setTextContainerInset:", make_size(5, 6));
    send_void_size(text_view, "setMinSize:", make_size(0, 0));
    send_void_size(text_view, "setMaxSize:", make_size(10000000, 10000000));

    Id container = send_id(text_view, "textContainer");
    send_void_bool(container, "setWidthTracksTextView:", 1);
    send_void_size(container, "setContainerSize:",
                   make_size(frame.size.width, 10000000));
    if (initial)
        send_void_id(text_view, "setString:", nsstring(initial));

    Id scroll = send_id_rect(send_id(class_named("NSScrollView"), "alloc"),
                             "initWithFrame:", frame);
    send_void_ulong(scroll, "setBorderType:", 2);
    send_void_bool(scroll, "setHasVerticalScroller:", 1);
    send_void_bool(scroll, "setHasHorizontalScroller:", 0);
    send_void_bool(scroll, "setAutohidesScrollers:", 1);
    send_void_bool(scroll, "setDrawsBackground:", 1);
    send_void_id(scroll, "setDocumentView:", text_view);
    send_void_id(superview, "addSubview:", scroll);
    return text_view;
}

static Id make_button(Id superview, NsRect frame, const char *title,
                      const char *action)
{
    Id created = ((Id (*)(Id, SEL, Id, Id, SEL))objc_msgSend)(
        class_named("NSButton"), SEL("buttonWithTitle:target:action:"),
        nsstring(title), g_delegate, SEL(action));
    send_void_rect(created, "setFrame:", frame);
    Id font = send_id_double_double(class_named("NSFont"),
                                    "systemFontOfSize:weight:", 13.0, 0.0);
    send_void_id(created, "setFont:", font);
    send_void_id(superview, "addSubview:", created);
    return created;
}

static Id make_menu_item(const char *title, const char *action,
                         const char *key, unsigned long modifiers, Id target)
{
    Id item = ((Id (*)(Id, SEL, Id, SEL, Id))objc_msgSend)(
        send_id(class_named("NSMenuItem"), "alloc"),
        SEL("initWithTitle:action:keyEquivalent:"), nsstring(title),
        action ? SEL(action) : NULL, nsstring(key ? key : ""));
    if (target)
        send_void_id(item, "setTarget:", target);
    if (modifiers)
        send_void_ulong(item, "setKeyEquivalentModifierMask:", modifiers);
    return item;
}

/* ------------------------------------------------------------------------- */
/* Application setup                                                          */
/* ------------------------------------------------------------------------- */

static void install_method(Class cls, const char *name, IMP implementation,
                           const char *types)
{
    class_addMethod(cls, SEL(name), implementation, types);
}

static void create_actions_class(void)
{
    g_actions_class = (Class)objc_allocateClassPair(
        (Class)class_named("NSObject"), "GlyphActions", 0);
    if (!g_actions_class) {
        fputs("glyph: cannot create native action class\n", stderr);
        exit(1);
    }
    install_method(g_actions_class, "runEditor:", (IMP)action_run_editor,
                   "v@:@");
    install_method(g_actions_class, "runInput:", (IMP)action_run_input,
                   "v@:@");
    install_method(g_actions_class, "nextExample:", (IMP)action_next_example,
                   "v@:@");
    install_method(g_actions_class, "clearOutput:", (IMP)action_clear_output,
                   "v@:@");
    install_method(g_actions_class, "resetState:", (IMP)action_reset_state,
                   "v@:@");
    install_method(g_actions_class, "showAbout:", (IMP)action_about, "v@:@");
    install_method(g_actions_class,
                   "applicationShouldTerminateAfterLastWindowClosed:",
                   (IMP)should_terminate_after_last_window, "c@:@");
    install_method(g_actions_class, "applicationWillTerminate:",
                   (IMP)action_will_terminate, "v@:@");
    install_method(g_actions_class, "liveSnapshot:", (IMP)action_live_snapshot,
                   "v@:@");
    objc_registerClassPair(g_actions_class);
    g_delegate = send_id(class_named("GlyphActions"), "new");
}

static void install_menus(void)
{
    Id main_menu = send_id(class_named("NSMenu"), "new");
    Id app_item = send_id(class_named("NSMenuItem"), "new");
    send_void_id(app_item, "setTitle:", nsstring("Glyph"));
    Id app_menu = send_id_id(send_id(class_named("NSMenu"), "alloc"),
                             "initWithTitle:", nsstring("Glyph"));
    send_void_id(app_item, "setSubmenu:", app_menu);
    send_void_id(main_menu, "addItem:", app_item);

    send_void_id(app_menu, "addItem:",
                 make_menu_item("关于 Glyph", "showAbout:", "", 0, g_delegate));
    send_void_id(app_menu, "addItem:",
                 make_menu_item("退出 Glyph", "terminate:", "q", 1UL << 20, nil));

    Id run_menu = send_id_id(send_id(class_named("NSMenu"), "alloc"),
                             "initWithTitle:", nsstring("运行"));
    Id run_item = make_menu_item("运行程序", "runEditor:", "\r",
                                 1UL << 20, g_delegate);
    send_void_id(run_menu, "addItem:", run_item);
    Id run_menu_item = send_id(class_named("NSMenuItem"), "new");
    send_void_id(run_menu_item, "setTitle:", nsstring("运行"));
    send_void_id(run_menu_item, "setSubmenu:", run_menu);
    send_void_id(main_menu, "addItem:", run_menu_item);

    Id edit_menu = send_id_id(send_id(class_named("NSMenu"), "alloc"),
                              "initWithTitle:", nsstring("编辑"));
    send_void_id(edit_menu, "addItem:",
                 make_menu_item("撤销", "undo:", "z", 1UL << 20, nil));
    send_void_id(edit_menu, "addItem:",
                 make_menu_item("剪切", "cut:", "x", 1UL << 20, nil));
    send_void_id(edit_menu, "addItem:",
                 make_menu_item("复制", "copy:", "c", 1UL << 20, nil));
    send_void_id(edit_menu, "addItem:",
                 make_menu_item("粘贴", "paste:", "v", 1UL << 20, nil));
    send_void_id(edit_menu, "addItem:",
                 make_menu_item("全选", "selectAll:", "a", 1UL << 20, nil));
    Id edit_menu_item = send_id(class_named("NSMenuItem"), "new");
    send_void_id(edit_menu_item, "setTitle:", nsstring("编辑"));
    send_void_id(edit_menu_item, "setSubmenu:", edit_menu);
    send_void_id(main_menu, "addItem:", edit_menu_item);

    send_void_id(g_application, "setMainMenu:", main_menu);
}

static void build_window(void)
{
    static const GlyphEmbeddedExample examples[] = GLYPH_EXAMPLES_INITIALIZER;
    const double width = 1040.0;
    const double height = 700.0;
    unsigned long style = (1UL << 0) | (1UL << 1) | (1UL << 2);
    g_window = send_id_rect_ulong_ulong_bool(
        send_id(class_named("NSWindow"), "alloc"),
        "initWithContentRect:styleMask:backing:defer:",
        make_rect(0, 0, width, height), style, 2, 0);
    send_void_id(g_window, "setTitle:", nsstring("Glyph — C 解释器"));
    send_void_id(g_window, "setDelegate:", g_delegate);
    send_void_id(g_window, "setBackgroundColor:",
                 ((Id (*)(Id, SEL, double, double, double, double))objc_msgSend)(
                     class_named("NSColor"),
                     SEL("colorWithCalibratedRed:green:blue:alpha:"),
                     0.955, 0.963, 0.978, 1.0));
    Id aqua = send_id_id(class_named("NSAppearance"), "appearanceNamed:",
                         nsstring("NSAppearanceNameAqua"));
    send_void_id(g_window, "setAppearance:", aqua);

    Id content = send_id(g_window, "contentView");
    make_label(content, make_rect(24, 652, 480, 32), "Glyph", 1, 24.0);
    make_label(content, make_rect(24, 628, 900, 22),
               "纯 C 解释器 · 原生 AppKit · 离线交互 · 无 WebView / 无宿主脚本",
               0, 13.0);
    make_label(content, make_rect(800, 658, 216, 24),
               "C11 · UTF-8 · 右结合", 0, 12.0);

    make_label(content, make_rect(24, 598, 470, 20),
               "程序 / 프로그램", 1, 13.0);
    make_label(content, make_rect(510, 598, 506, 20),
               "输出 / REPL", 1, 13.0);

    g_editor = make_scroll_text(content, make_rect(24, 160, 470, 434), 1,
                                examples[g_example_index].source, 13.0);
    g_output = make_scroll_text(content, make_rect(510, 160, 506, 434), 0,
                                "", 12.0);
    buf_init(&g_log);
    append_log_text("Glyph 2.0.0 — C 解释器\n");
    append_log_text("左侧：编辑程序后点「运行程序」或按 ⌘↩。\n");
    append_log_text("下方：在 glyph> 输入框输入表达式按 Enter；变量和函数会在会话中保留。\n");
    append_log_text("示例可用「下一个示例」切换。快捷键也可从菜单查看。\n\n");

    Id run_button = make_button(content, make_rect(24, 118, 128, 30),
                                "▶ 运行程序", "runEditor:");
    (void)run_button;
    make_button(content, make_rect(158, 118, 128, 30), "下一个示例",
                "nextExample:");
    make_button(content, make_rect(292, 118, 104, 30), "清空输出",
                "clearOutput:");
    make_button(content, make_rect(402, 118, 104, 30), "重置状态",
                "resetState:");

    make_label(content, make_rect(24, 88, 40, 20), "REPL", 1, 12.0);
    g_input = send_id_rect(send_id(class_named("NSTextField"), "alloc"),
                           "initWithFrame:", make_rect(68, 82, 842, 31));
    send_void_id(g_input, "setPlaceholderString:",
                 nsstring("输入表达式，例如：보여 +/ 수열 10"));
    send_void_id(g_input, "setFont:",
                 send_id_double_double(class_named("NSFont"),
                                       "monospacedSystemFontOfSize:weight:",
                                       13.0, 0.0));
    send_void_id(g_input, "setTarget:", g_delegate);
    send_void_sel(g_input, "setAction:", SEL("runInput:"));
    send_void_id(content, "addSubview:", g_input);
    make_button(content, make_rect(916, 81, 108, 32), "运行输入", "runInput:");

    g_status = make_label(content, make_rect(24, 52, 1000, 20),
                          "就绪 · 程序状态会保留在解释器中", 0, 11.0);
    make_label(content, make_rect(24, 24, 1000, 18),
               "提示：⌘↩ 运行编辑器；Enter 运行输入框；⌘Q 退出；所有输入均在本地执行。",
               0, 11.0);

    send_void(g_window, "center");
    send_void_id(g_window, "makeKeyAndOrderFront:", nil);
    send_void_bool(g_application, "activateIgnoringOtherApps:", 1);
}


/* ------------------------------------------------------------------------- */
/* Developer self-checks (no event-loop automation, no external capture)       */
/* ------------------------------------------------------------------------- */

typedef struct { double x, y; } NsPointReturn;

static int app_self_test(void)
{
    static const char *program = "# native app self-test\n보여 2 * 3 + 4\n보여 [1 2 3] + 10\n";
    send_void_id(g_editor, "setString:", nsstring(program));
    action_run_editor(NULL, NULL, NULL);
    if (!g_log.data || !strstr(g_log.data, "14\n") ||
        !strstr(g_log.data, "[11 12 13]\n")) {
        fputs("app self-test: editor execution failed\n", stderr);
        return 1;
    }

    send_void_id(g_input, "setStringValue:", nsstring("x <- 7"));
    action_run_input(NULL, NULL, NULL);
    send_void_id(g_input, "setStringValue:", nsstring("x * 3"));
    action_run_input(NULL, NULL, NULL);
    if (!strstr(g_log.data, "21\n")) {
        fputs("app self-test: interactive expression failed\n", stderr);
        return 1;
    }

    send_void_id(g_input, "setStringValue:", nsstring("보여 1 / 0"));
    action_run_input(NULL, NULL, NULL);
    if (!strstr(g_log.data, "division by zero")) {
        fputs("app self-test: error reporting failed\n", stderr);
        return 1;
    }

    action_clear_output(NULL, NULL, NULL);
    if (g_log.len != 0) {
        fputs("app self-test: clear output failed\n", stderr);
        return 1;
    }
    action_reset_state(NULL, NULL, NULL);
    send_void_id(g_input, "setStringValue:", nsstring("x"));
    action_run_input(NULL, NULL, NULL);
    if (!strstr(g_log.data, "undefined name 'x'")) {
        fputs("app self-test: reset state failed\n", stderr);
        return 1;
    }

    puts("app self-test: PASS (editor, REPL echo, error reporting, clear, reset)");
    return 0;
}

static int app_snapshot_pdf(const char *path)
{
    send_void(g_application, "finishLaunching");
    send_void(g_window, "displayIfNeeded");
    Id content = send_id(g_window, "contentView");
    send_void(content, "layoutSubtreeIfNeeded");
    NsRect bounds = ((NsRect (*)(Id, SEL))objc_msgSend)(content, SEL("bounds"));
    Id data = ((Id (*)(Id, SEL, NsRect))objc_msgSend)(
        content, SEL("dataWithPDFInsideRect:"), bounds);
    if (!data) {
        fputs("app snapshot: PDF rendering failed\n", stderr);
        return 1;
    }
    signed char wrote = ((signed char (*)(Id, SEL, Id, signed char))objc_msgSend)(
        data, SEL("writeToFile:atomically:"), nsstring(path), 1);
    if (!wrote) {
        fputs("app snapshot: cannot write PDF\n", stderr);
        return 1;
    }
    printf("app snapshot: %s\n", path);
    return 0;
}

static void action_live_snapshot(Id self, SEL cmd, Id timer)
{
    (void)self;
    (void)cmd;
    (void)timer;
    if (g_live_snapshot_window)
        app_snapshot_window(g_live_snapshot_path);
    else if (g_live_snapshot_pdf)
        app_snapshot_pdf(g_live_snapshot_path);
    else
        app_snapshot(g_live_snapshot_path);
    fflush(stdout);
    send_void_id(g_application, "terminate:", nil);
}

/* Capture our own window through the system window server.  The symbol is
 * looked up at runtime because recent SDK headers deprecate the C entry point.
 * This is only a developer verification path; the normal app never calls it. */
static int app_snapshot_window(const char *path)
{
    void *handle = dlopen("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics",
                          RTLD_LAZY);
    if (!handle) {
        fputs("app snapshot: cannot load CoreGraphics\n", stderr);
        return 1;
    }
    typedef void *(*CreateImageFn)(NsRect, unsigned int, unsigned int, unsigned int);
    CreateImageFn create_image = (CreateImageFn)dlsym(handle, "CGWindowListCreateImage");
    if (!create_image) {
        fputs("app snapshot: CGWindowListCreateImage is unavailable\n", stderr);
        return 1;
    }
    long window_number = ((long (*)(Id, SEL))objc_msgSend)(
        g_window, SEL("windowNumber"));
    NsRect unbounded = {{INFINITY, INFINITY}, {0.0, 0.0}};
    void *image = create_image(unbounded, 1u << 3, (unsigned int)window_number,
                               1u << 0);
    if (!image) {
        fputs("app snapshot: own-window image was not captured\n", stderr);
        return 1;
    }
    Id bitmap = ((Id (*)(Id, SEL, void *))objc_msgSend)(
        send_id(class_named("NSBitmapImageRep"), "alloc"),
        SEL("initWithCGImage:"), image);
    if (!bitmap) {
        fputs("app snapshot: cannot make bitmap from window image\n", stderr);
        return 1;
    }
    Id data = ((Id (*)(Id, SEL, unsigned long, Id))objc_msgSend)(
        bitmap, SEL("representationUsingType:properties:"), 4UL, nil);
    if (!data) {
        fputs("app snapshot: PNG representation failed\n", stderr);
        return 1;
    }
    signed char wrote = ((signed char (*)(Id, SEL, Id, signed char))objc_msgSend)(
        data, SEL("writeToFile:atomically:"), nsstring(path), 1);
    if (!wrote) {
        fputs("app snapshot: cannot write PNG\n", stderr);
        return 1;
    }
    printf("app snapshot: %s\n", path);
    return 0;
}

static int app_snapshot(const char *path)
{
    send_void(g_application, "finishLaunching");
    send_void(g_window, "displayIfNeeded");
    Id content = send_id(g_window, "contentView");
    send_void(content, "layoutSubtreeIfNeeded");
    NsRect bounds = ((NsRect (*)(Id, SEL))objc_msgSend)(content, SEL("bounds"));
    Id rep = ((Id (*)(Id, SEL, NsRect))objc_msgSend)(
        content, SEL("bitmapImageRepForCachingDisplayInRect:"), bounds);
    if (!rep) {
        fputs("app snapshot: cannot create bitmap representation\n", stderr);
        return 1;
    }
    ((void (*)(Id, SEL, NsRect, Id))objc_msgSend)(
        content, SEL("cacheDisplayInRect:toBitmapImageRep:"), bounds, rep);
    Id data = ((Id (*)(Id, SEL, unsigned long, Id))objc_msgSend)(
        rep, SEL("representationUsingType:properties:"), 4UL, nil);
    if (!data) {
        fputs("app snapshot: PNG representation failed\n", stderr);
        return 1;
    }
    signed char wrote = ((signed char (*)(Id, SEL, Id, signed char))objc_msgSend)(
        data, SEL("writeToFile:atomically:"), nsstring(path), 1);
    if (!wrote) {
        fputs("app snapshot: cannot write PNG\n", stderr);
        return 1;
    }
    printf("app snapshot: %s\n", path);
    return 0;
}

int main(int argc, char **argv)
{
    int self_test = argc > 1 && strcmp(argv[1], "--self-test") == 0;
    const char *snapshot_path = NULL;
    if (argc > 1 && strcmp(argv[1], "--snapshot") == 0) {
        if (argc != 3) {
            fputs("usage: Glyph --snapshot OUT.png\n", stderr);
            return 2;
        }
        snapshot_path = argv[2];
    }
    int snapshot_pdf = argc > 1 && strcmp(argv[1], "--snapshot-pdf") == 0;
    int snapshot_live = argc >= 4 && strcmp(argv[1], "--snapshot-live") == 0;
    if (snapshot_live) {
        g_live_snapshot_path = argv[2];
        g_live_snapshot_pdf = strcmp(argv[3], "pdf") == 0;
        g_live_snapshot_window = strcmp(argv[3], "window") == 0;
    }
    glyph_prepare_locale();
    /* Finder gives GUI processes an unpredictable working directory.
     * A stable home-directory cwd makes the language's 읽기 verb useful. */
    const char *home = getenv("HOME");
    if (home && *home)
        (void)chdir(home);
    g_interp = glyph_interp_new();
    g_example_index = 0;

    Id pool = send_id(class_named("NSAutoreleasePool"), "new");
    g_application = send_id(class_named("NSApplication"), "sharedApplication");
    send_void_long(g_application, "setActivationPolicy:", 0);
    create_actions_class();
    send_void_id(g_application, "setDelegate:", g_delegate);
    install_menus();
    build_window();
    if (self_test) {
        int code = app_self_test();
        send_void(pool, "drain");
        return code;
    }
    if (snapshot_pdf) {
        int code = app_snapshot_pdf(argv[2]);
        send_void(pool, "drain");
        return code;
    }
    if (snapshot_path) {
        int code = app_snapshot(snapshot_path);
        send_void(pool, "drain");
        return code;
    }
    if (snapshot_live) {
        Id timer = ((Id (*)(Id, SEL, double, Id, SEL, Id, signed char))objc_msgSend)(
            class_named("NSTimer"),
            SEL("scheduledTimerWithTimeInterval:target:selector:userInfo:repeats:"),
            0.6, g_delegate, SEL("liveSnapshot:"), nil, 0);
        (void)timer;
    }
    send_void(g_application, "run");
    send_void(pool, "drain");
    return 0;
}
