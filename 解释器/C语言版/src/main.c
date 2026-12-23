#define _POSIX_C_SOURCE 200809L

#include "internal.h"
#include "front.h"
#include "tui.h"
#include "http.h"
#include "browser.h"
#include "examples_embedded.h"
#include "browser_gfront.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const GlyphEmbeddedExample embedded_examples[] =
    GLYPH_EXAMPLES_INITIALIZER;

static const char *USAGE =
"Glyph " GLYPH_VERSION " — 从右向左计算的数组语言，纯 C 解释器\n"
"\n"
"用法:\n"
"  glyph                      启动终端浏览器（glyph ui）\n"
"  glyph repl                 进入纯文本交互式 REPL\n"
"  glyph ui [--dump]          终端浏览器（--width N --height N）\n"
"  glyph browser              自绘图形浏览器窗口\n"
"  glyph render --out F.ppm   把浏览器画面导出为 PPM（可回放 --keys/--click）\n"
"  glyph run <file.gph>       运行 Glyph 程序\n"
"  glyph eval '<source>'      直接执行源码\n"
"  glyph check <file.gph>     只做词法/语法检查\n"
"  glyph front check [FILE]   校验 Glyph Front 程序（省略 FILE 用内置界面）\n"
"  glyph front tree [FILE]    输出 Glyph Front 生成的界面节点树\n"
"  glyph front eval '<source>' 直接执行 Glyph Front 源码\n"
"  glyph serve [--port N]     启动本地 HTTP API（仅纯文本/JSON）\n"
"  glyph --help               显示本帮助\n"
"  glyph --version            显示版本\n"
"\n"
"终端浏览器命令: 실행 · 예 N · 지우기 · 도움말 · 편집(:끝) · 종료\n"
"REPL 命令: :help  :load FILE  :example N  :reset  :quit\n"
"  未闭合的 () [] {} 会自动续行；完整语句立即执行，空行忽略。\n"
"  REPL 中最后一个裸表达式会显示其值（run/eval 不会）。\n";

static char *read_entire_file(const char *path, size_t *length, int *errnum)
{
    FILE *file = fopen(path, "rb");
    if (!file) {
        if (errnum)
            *errnum = errno;
        return NULL;
    }
    size_t len = 0, cap = 4096;
    char *data = malloc(cap);
    if (!data) {
        fclose(file);
        if (errnum)
            *errnum = ENOMEM;
        return NULL;
    }
    for (;;) {
        if (len == cap) {
            if (cap > ((size_t)-1) / 2) {
                free(data);
                fclose(file);
                if (errnum)
                    *errnum = ENOMEM;
                return NULL;
            }
            cap *= 2;
            char *grown = realloc(data, cap);
            if (!grown) {
                free(data);
                fclose(file);
                if (errnum)
                    *errnum = ENOMEM;
                return NULL;
            }
            data = grown;
        }
        size_t wanted = cap - len;
        size_t got = fread(data + len, 1, wanted, file);
        len += got;
        if (got < wanted)
            break;
    }
    if (ferror(file)) {
        int saved = errno ? errno : EIO;
        free(data);
        fclose(file);
        if (errnum)
            *errnum = saved;
        return NULL;
    }
    fclose(file);
    char *nul = realloc(data, len + 1);
    if (!nul) {
        free(data);
        if (errnum)
            *errnum = ENOMEM;
        return NULL;
    }
    nul[len] = '\0';
    if (length)
        *length = len;
    return nul;
}

static void print_error(const GlyphError *error)
{
    if (error->msg)
        fprintf(stderr, "Glyph error [line %lu]: %s\n", error->line,
                error->msg);
}

static void flush_stdout(void)
{
    fflush(stdout);
}

static int print_result(GlyphResult *result, int print_echo)
{
    if (result->output_len && result->output) {
        fwrite(result->output, 1, result->output_len, stdout);
    }
    if (print_echo && !result->error.msg && result->echo) {
        fputs(result->echo, stdout);
        fputc('\n', stdout);
    }
    flush_stdout();
    if (result->error.msg) {
        print_error(&result->error);
        return 1;
    }
    return 0;
}

static void evaluate_and_report(GlyphInterp *interp, const char *source,
                                int echo)
{
    GlyphResult result = glyph_interp_eval(interp, source, echo);
    print_result(&result, echo);
    glyph_result_free(&result);
}

static char *trimmed(char *text)
{
    while (*text == ' ' || *text == '\t' || *text == '\r')
        text++;
    size_t len = strlen(text);
    while (len > 0 && (text[len - 1] == ' ' || text[len - 1] == '\t' ||
                       text[len - 1] == '\r' || text[len - 1] == '\n'))
        text[--len] = '\0';
    return text;
}

/* Returns the number of still-open grouping delimiters in the buffered
 * source.  Quotes and comments are skipped; strings cannot span lines. */
static int open_delimiters(const char *source, size_t len)
{
    int round = 0, square = 0, curly = 0;
    int in_string = 0, in_comment = 0;
    for (size_t i = 0; i < len; i++) {
        char c = source[i];
        if (in_comment) {
            if (c == '\n')
                in_comment = 0;
            continue;
        }
        if (in_string) {
            if (c == '\\' && i + 1 < len)
                i++;
            else if (c == '"')
                in_string = 0;
            else if (c == '\n')
                in_string = 0; /* an unterminated string is a syntax error */
            continue;
        }
        switch (c) {
        case '#': in_comment = 1; break;
        case '"': in_string = 1; break;
        case '(': round++; break;
        case ')': round--; break;
        case '[': square++; break;
        case ']': square--; break;
        case '{': curly++; break;
        case '}': curly--; break;
        default: break;
        }
    }
    if (round > 0 || square > 0 || curly > 0)
        return round + square + curly;
    return 0;
}

static void repl_help(void)
{
    puts("交互命令:");
    puts("  :help              显示此帮助");
    puts("  :load FILE         读取并运行 Glyph 文件（保留当前变量）");
    puts("  :example N         运行内置示例 1..5");
    puts("  :reset             清空变量、函数和输出");
    puts("  :quit              退出 (也可按 Ctrl-D)");
    puts("");
    puts("直接输入 Glyph 源码。括号/花括号未闭合时自动续行；完整语句立即执行，空行忽略。");
    puts("最后一个裸表达式会在 REPL 中回显；보여 语句仍按语言规则输出。");
    puts("REPL 中的错误不会终止会话。");
    for (int i = 0; i < GLYPH_EXAMPLE_COUNT; i++)
        printf("  예제 %d: %s\n", i + 1, embedded_examples[i].name);
}

static int repl_command(GlyphInterp **interp, char *command)
{
    char *word = command;
    char *rest = word;
    while (*rest && *rest != ' ' && *rest != '\t')
        rest++;
    if (*rest)
        *rest++ = '\0';
    rest = trimmed(rest);

    if (strcmp(word, ":quit") == 0 || strcmp(word, ":q") == 0 ||
        strcmp(word, ":exit") == 0 || strcmp(word, ":종료") == 0) {
        return 2;
    }
    if (strcmp(word, ":help") == 0 || strcmp(word, ":h") == 0 ||
        strcmp(word, ":도움") == 0) {
        repl_help();
        return 0;
    }
    if (strcmp(word, ":reset") == 0 || strcmp(word, ":초기화") == 0) {
        glyph_interp_free(*interp);
        *interp = glyph_interp_new();
        puts("已重置。");
        return 0;
    }
    if (strcmp(word, ":load") == 0 || strcmp(word, ":불러오기") == 0) {
        if (!*rest) {
            puts("用法: :load FILE");
            return 0;
        }
        int saved_errno = 0;
        size_t source_len = 0;
        char *source = read_entire_file(rest, &source_len, &saved_errno);
        if (!source) {
            printf("glyph: cannot read '%s': %s\n", rest,
                   strerror(saved_errno));
            return 0;
        }
        if (memchr(source, '\0', source_len)) {
            printf("glyph: cannot read '%s': source contains a NUL byte\n", rest);
        } else if (!glyph_utf8_valid(source, source_len)) {
            printf("glyph: cannot read '%s': source is not valid UTF-8\n", rest);
        } else {
            evaluate_and_report(*interp, source, 0);
        }
        free(source);
        return 0;
    }
    if (strcmp(word, ":example") == 0 || strcmp(word, ":예제") == 0) {
        char *end = NULL;
        errno = 0;
        long number = strtol(rest, &end, 10);
        if (errno || !*rest || (end && *trimmed(end)) || number < 1 ||
            number > GLYPH_EXAMPLE_COUNT) {
            printf("用法: :example N  (1..%d)\n", GLYPH_EXAMPLE_COUNT);
            return 0;
        }
        evaluate_and_report(*interp,
                            embedded_examples[number - 1].source, 0);
        return 0;
    }
    printf("未知命令 '%s'。输入 :help 查看命令。\n", word);
    return 0;
}

static int run_repl(void)
{
    GlyphInterp *interp = glyph_interp_new();
    int interactive = isatty(STDIN_FILENO);
    if (interactive) {
        printf("Glyph %s — C 解释器 · 交互模式\n", GLYPH_VERSION);
        puts("输入 Glyph 源码，:help 查看命令，:quit 退出。");
        puts("");
    }

    GlyphBuf pending;
    buf_init(&pending);
    char *line = NULL;
    size_t capacity = 0;
    ssize_t got;
    int exit_code = 0;

    for (;;) {
        if (interactive) {
            fputs(pending.len ? "     ... " : "glyph> ", stdout);
            flush_stdout();
        }
        got = getline(&line, &capacity, stdin);
        if (got < 0)
            break;

        if (pending.len == 0) {
            char *copy = malloc((size_t)got + 1);
            if (!copy) {
                fputs("glyph: out of memory\n", stderr);
                exit_code = 1;
                break;
            }
            memcpy(copy, line, (size_t)got);
            copy[got] = '\0';
            char *check = trimmed(copy);
            if (*check == ':') {
                int action = repl_command(&interp, check);
                free(copy);
                if (action == 2)
                    break;
                continue;
            }
            if (!*check) {
                free(copy);
                continue;
            }
            free(copy);
        }

        buf_append(&pending, line, (size_t)got);
        if (got == 0 || line[got - 1] != '\n')
            buf_putc(&pending, '\n');

        if (open_delimiters(pending.data, pending.len) == 0) {
            GlyphResult result = glyph_interp_eval(interp, pending.data, 1);
            int failed = print_result(&result, 1);
            glyph_result_free(&result);
            if (failed)
                exit_code = 0; /* REPL sessions continue after language errors */
            pending.len = 0;
            if (pending.data)
                pending.data[0] = '\0';
        }
    }

    if (pending.len) {
        GlyphResult result = glyph_interp_eval(interp, pending.data, 1);
        print_result(&result, 1);
        glyph_result_free(&result);
    }
    free(line);
    buf_free(&pending);
    glyph_interp_free(interp);
    if (interactive)
        puts("再见。");
    return exit_code;
}

static int run_file(const char *path)
{
    int saved_errno = 0;
    size_t source_len = 0;
    char *source = read_entire_file(path, &source_len, &saved_errno);
    if (!source) {
        fprintf(stderr, "glyph: cannot read '%s': %s\n", path,
                strerror(saved_errno));
        return 1;
    }
    if (memchr(source, '\0', source_len)) {
        fprintf(stderr, "glyph: cannot read '%s': source contains a NUL byte\n",
                path);
        free(source);
        return 1;
    }
    if (!glyph_utf8_valid(source, source_len)) {
        fprintf(stderr, "glyph: cannot read '%s': source is not valid UTF-8\n",
                path);
        free(source);
        return 1;
    }
    GlyphResult result = glyph_eval_once(source);
    int code = print_result(&result, 0);
    glyph_result_free(&result);
    free(source);
    return code;
}

static int run_check(const char *path)
{
    int saved_errno = 0;
    size_t source_len = 0;
    char *source = read_entire_file(path, &source_len, &saved_errno);
    if (!source) {
        fprintf(stderr, "glyph: cannot read '%s': %s\n", path,
                strerror(saved_errno));
        return 1;
    }
    if (memchr(source, '\0', source_len) ||
        !glyph_utf8_valid(source, source_len)) {
        fprintf(stderr, "glyph: '%s' is not valid UTF-8 text\n", path);
        free(source);
        return 1;
    }
    GlyphError error;
    memset(&error, 0, sizeof(error));
    if (!glyph_check_source(source, &error)) {
        fprintf(stderr, "Glyph error [line %lu]: %s\n", error.line,
                error.msg ? error.msg : "syntax error");
        free(error.msg);
        free(source);
        return 1;
    }
    printf("Glyph check ok: %s\n", path);
    free(source);
    return 0;
}


static void front_usage(void)
{
    puts("usage:");
    puts("  glyph front check [FILE]   Glyph Front 소스 검사 (FILE 생략 시 내장 UI 소스)");
    puts("  glyph front tree [FILE]    Glyph Front UI 트리 출력");
    puts("  glyph front eval '<source>' Glyph Front 소스 문자열 직접 실행");
}

static int front_command(int argc, char **argv)
{
    const char *mode = argc > 2 ? argv[2] : NULL;
    if (!mode) {
        front_usage();
        return 2;
    }
    if (strcmp(mode, "--help") == 0 || strcmp(mode, "-h") == 0 ||
        strcmp(mode, "help") == 0) {
        front_usage();
        return 0;
    }

    char *owned_source = NULL;
    const char *source = NULL;
    const char *label = NULL;
    if (strcmp(mode, "check") == 0 || strcmp(mode, "tree") == 0) {
        if (argc > 4) {
            fputs("glyph front: too many arguments\n", stderr);
            front_usage();
            return 2;
        }
        if (argc == 4) {
            int saved_errno = 0;
            size_t source_len = 0;
            owned_source = read_entire_file(argv[3], &source_len, &saved_errno);
            if (!owned_source) {
                fprintf(stderr, "glyph front: cannot read '%s': %s\n", argv[3],
                        strerror(saved_errno));
                return 1;
            }
            if (memchr(owned_source, '\0', source_len)) {
                fprintf(stderr, "glyph front: cannot read '%s': source contains a NUL byte\n",
                        argv[3]);
                free(owned_source);
                return 1;
            }
            if (!glyph_utf8_valid(owned_source, source_len)) {
                fprintf(stderr, "glyph front: cannot read '%s': source is not valid UTF-8\n",
                        argv[3]);
                free(owned_source);
                return 1;
            }
            source = owned_source;
            label = argv[3];
        } else {
            source = GLYPH_BROWSER_SOURCE;
            label = GLYPH_BROWSER_SOURCE_FILE;
        }
    } else if (strcmp(mode, "eval") == 0) {
        if (argc < 4) {
            fputs("glyph front: 'eval' needs a source argument\n", stderr);
            front_usage();
            return 2;
        }
        GlyphBuf joined;
        buf_init(&joined);
        for (int i = 3; i < argc; i++) {
            if (i > 3)
                buf_putc(&joined, ' ');
            buf_puts(&joined, argv[i]);
        }
        owned_source = buf_take(&joined, NULL);
        source = owned_source;
        label = "<eval>";
    } else {
        fprintf(stderr, "glyph front: unknown command '%s'\n", mode);
        front_usage();
        return 2;
    }

    FrontResult result = front_run_source(source);
    free(owned_source);
    if (result.error.msg) {
        fprintf(stderr, "%s: Glyph Front error [line %lu]: %s\n", label,
                result.error.line, result.error.msg);
        front_result_free(&result);
        return 1;
    }
    if (strcmp(mode, "check") == 0)
        printf("Glyph Front ok: %zu nodes (%s)\n", result.nodes, label);
    else
        fputs(result.tree, stdout);
    front_result_free(&result);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2)
        return tui_command(0, NULL);

    const char *command = argv[1];
    if (strcmp(command, "repl") == 0) {
        if (argc > 2) {
            fprintf(stderr, "glyph: 'repl' takes no arguments\n");
            return 2;
        }
        return run_repl();
    }
    if (strcmp(command, "--help") == 0 || strcmp(command, "-h") == 0 ||
        strcmp(command, "help") == 0) {
        fputs(USAGE, stdout);
        return 0;
    }
    if (strcmp(command, "--version") == 0 || strcmp(command, "-V") == 0) {
        printf("glyph %s (C)\n", GLYPH_VERSION);
        return 0;
    }
    if (strcmp(command, "ui") == 0)
        return tui_command(argc - 2, argv + 2);
    if (strcmp(command, "browser") == 0)
        return browser_command(argc - 2, argv + 2, 0);
    if (strcmp(command, "render") == 0)
        return browser_command(argc - 2, argv + 2, 1);
    if (strcmp(command, "serve") == 0)
        return http_command(argc - 2, argv + 2);
    if (strcmp(command, "front") == 0)
        return front_command(argc, argv);
    if (strcmp(command, "run") == 0) {
        if (argc != 3) {
            fputs("usage: glyph run <file.gph>\n", stderr);
            return 2;
        }
        return run_file(argv[2]);
    }
    if (strcmp(command, "check") == 0) {
        if (argc != 3) {
            fputs("usage: glyph check <file.gph>\n", stderr);
            return 2;
        }
        return run_check(argv[2]);
    }
    if (strcmp(command, "eval") == 0) {
        if (argc < 3) {
            fputs("usage: glyph eval '<source>'\n", stderr);
            return 2;
        }
        GlyphBuf source;
        buf_init(&source);
        for (int i = 2; i < argc; i++) {
            if (i > 2)
                buf_putc(&source, ' ');
            buf_puts(&source, argv[i]);
        }
        GlyphResult result = glyph_eval_once(source.data);
        int code = print_result(&result, 0);
        glyph_result_free(&result);
        buf_free(&source);
        return code;
    }

    /* Convenience: glyph FILE.gph */
    if (command[0] != '-' && strchr(command, '.') != NULL) {
        FILE *probe = fopen(command, "rb");
        if (probe) {
            fclose(probe);
            return run_file(command);
        }
    }

    fprintf(stderr, "glyph: unknown command '%s'\n\n", command);
    fputs(USAGE, stderr);
    return 2;
}
