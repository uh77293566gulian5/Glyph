#define _POSIX_C_SOURCE 200809L

#include "http.h"
#include "internal.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#define HTTP_MAX_HEADER (64u * 1024u)
#define HTTP_MAX_BODY (4u * 1024u * 1024u)

typedef struct HttpConnection {
    int fd;
} HttpConnection;

static const char *HTTP_ROOT =
    "TUI browser: run ./解释器/可执行程序/glyph ui\n"
    "\n"
    "Glyph is a terminal application: no web front end is served here.\n"
    "The screen is drawn by browser/C语言版/src/tui.c directly on an ANSI terminal.\n"
    "The interface is built by Glyph Front in 解释器/C语言版/src/front.c.\n"
    "\n"
    "GET  /api/health\n"
    "GET  /api/ui\n"
    "GET  /api/meta\n"
    "POST /api/run\n";

static const char *HTTP_UI_SUMMARY =
    "Glyph terminal UI summary\n"
    "window: 글리프 TUI\n"
    "  front-end language: Glyph Front — procedural, own lexer/parser (解释器/C语言版/src/front.c)\n"
    "  front-end source: 浏览器/界面源码/browser.gfront — builds this tree at runtime\n"
    "  header: 제목줄 — 브랜드 · 터미널 브라우저 · 오른쪽에서 왼쪽 배열 언어 · TUI · ANSI\n"
    "  address: 주소 — glyph://tui/작업.gph · 줄수 · 상태\n"
    "  body: 행 — 기호판 | 작업장 | 실행 테이프\n"
    "    symbol-pad: 기호판 — 단항 · 이항 · 구조 키, 삽입\n"
    "    editor: 글리프 / 작업.gph — 편집기 · 예제줄 · 동작줄\n"
    "    examples: 예 1 인사 · 예 2 벡터 · 예 3 재귀 · 예 4 행렬 · 예 5 접기\n"
    "    console: 실행 테이프 — 표준출력, 테이프 · 테이프발\n"
    "  status: 상태줄 — 상태 · UTF-8 · ANSI\n"
    "  command: 명령줄 — 명령>\n"
    "layout: terminal character grid (행/열, fixed/percentage/flex)\n"
    "renderer: C11, ANSI terminal, zero third-party dependency\n";

static const char *HTTP_META =
    "{\"name\":\"Glyph\",\"version\":\"" GLYPH_VERSION "\","
    "\"engine\":\"right-to-left array\",\"front\":\"Glyph Front\","
    "\"binary\":\"glyph\",\"implementation\":\"C11\"}";

static int send_all(int fd, const char *data, size_t len)
{
    while (len > 0) {
        ssize_t sent = send(fd, data, len, 0);
        if (sent < 0) {
            if (errno == EINTR)
                continue;
            return 0;
        }
        data += sent;
        len -= (size_t)sent;
    }
    return 1;
}

static void send_response(int fd, int status, const char *reason,
                          const char *content_type, const char *status_lang,
                          const char *body, size_t body_len)
{
    char header[1024];
    int n = snprintf(header, sizeof(header),
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: %s\r\n"
                     "Content-Length: %zu\r\n"
                     "Connection: close\r\n"
                     "Cache-Control: no-store\r\n"
                     "Access-Control-Allow-Origin: *\r\n"
                     "%s%s%s"
                     "\r\n",
                     status, reason, content_type, body_len,
                     status_lang ? "X-Lang-Status: " : "",
                     status_lang ? status_lang : "",
                     status_lang ? "\r\n" : "");
    if (n < 0 || (size_t)n >= sizeof(header))
        return;
    send_all(fd, header, (size_t)n);
    if (body_len)
        send_all(fd, body, body_len);
}

static void send_text(int fd, int status, const char *reason,
                      const char *content_type, const char *lang,
                      const char *text)
{
    send_response(fd, status, reason, content_type, lang, text, strlen(text));
}

static int find_header_end(const char *data, size_t len, size_t *end)
{
    for (size_t i = 0; i + 3 < len; i++) {
        if (data[i] == '\r' && data[i + 1] == '\n' &&
            data[i + 2] == '\r' && data[i + 3] == '\n') {
            *end = i + 4;
            return 1;
        }
    }
    return 0;
}

static char *header_value(char *headers, const char *name, size_t *value_len)
{
    size_t name_len = strlen(name);
    char *line = headers;
    while (*line) {
        char *next = strstr(line, "\r\n");
        size_t len = next ? (size_t)(next - line) : strlen(line);
        if (len > name_len && strncasecmp(line, name, name_len) == 0 &&
            line[name_len] == ':') {
            char *value = line + name_len + 1;
            size_t vlen = len - name_len - 1;
            while (vlen > 0 && (*value == ' ' || *value == '\t')) {
                value++;
                vlen--;
            }
            while (vlen > 0 && (value[vlen - 1] == ' ' || value[vlen - 1] == '\t'))
                vlen--;
            *value_len = vlen;
            return value;
        }
        if (!next)
            break;
        line = next + 2;
    }
    return NULL;
}

static int parse_content_length(char *headers, size_t *length, int *malformed)
{
    *length = 0;
    *malformed = 0;
    size_t vlen = 0;
    char *value = header_value(headers, "Content-Length", &vlen);
    if (!value)
        return 1;
    char number[32];
    if (vlen == 0 || vlen >= sizeof(number)) {
        *malformed = 1;
        return 0;
    }
    memcpy(number, value, vlen);
    number[vlen] = '\0';
    char *end = NULL;
    errno = 0;
    unsigned long long parsed = strtoull(number, &end, 10);
    if (errno || !end || *end != '\0' || parsed > HTTP_MAX_BODY) {
        *malformed = 1;
        return 0;
    }
    *length = (size_t)parsed;
    return 1;
}

static char *read_http_body(int fd, size_t length, const char *initial,
                            size_t initial_len, size_t *out_len)
{
    char *body = malloc(length + 1);
    if (!body)
        return NULL;
    size_t have = initial_len < length ? initial_len : length;
    if (have)
        memcpy(body, initial, have);
    while (have < length) {
        ssize_t got = recv(fd, body + have, length - have, 0);
        if (got <= 0) {
            free(body);
            return NULL;
        }
        have += (size_t)got;
    }
    body[length] = '\0';
    *out_len = length;
    return body;
}

static int api_run(int fd, const char *request_body, size_t body_len)
{
    char *source = malloc(body_len + 1);
    if (!source) {
        send_text(fd, 500, "Internal Server Error", "text/plain; charset=utf-8",
                  "error", "out of memory\n");
        return 0;
    }
    memcpy(source, request_body, body_len);
    source[body_len] = '\0';
    if (memchr(request_body, '\0', body_len)) {
        send_text(fd, 400, "Bad Request", "text/plain; charset=utf-8",
                  "error", "source contains a NUL byte\n");
        free(source);
        return 0;
    }
    if (!glyph_utf8_valid(source, body_len)) {
        send_text(fd, 400, "Bad Request", "text/plain; charset=utf-8",
                  "error", "source is not valid UTF-8\n");
        free(source);
        return 0;
    }
    GlyphResult result = glyph_eval_once(source);
    free(source);

    GlyphBuf body;
    buf_init(&body);
    if (result.output_len)
        buf_append(&body, result.output, result.output_len);
    const char *lang = "ok";
    if (result.error.msg) {
        lang = "error";
        if (body.len && body.data[body.len - 1] != '\n')
            buf_putc(&body, '\n');
        buf_printf(&body, "Glyph error [line %lu]: %s\n", result.error.line,
                   result.error.msg);
    }
    send_response(fd, 200, "OK", "text/plain; charset=utf-8", lang,
                  body.data ? body.data : "", body.len);
    buf_free(&body);
    glyph_result_free(&result);
    return 1;
}

static void *http_connection(void *argument)
{
    HttpConnection *connection = argument;
    int fd = connection->fd;
    free(connection);

    char *request = malloc(HTTP_MAX_HEADER + 1);
    if (!request) {
        close(fd);
        return NULL;
    }
    size_t len = 0;
    size_t header_end = 0;
    while (len < HTTP_MAX_HEADER) {
        ssize_t got = recv(fd, request + len, HTTP_MAX_HEADER - len, 0);
        if (got <= 0)
            break;
        len += (size_t)got;
        if (find_header_end(request, len, &header_end))
            break;
    }
    if (len == 0 || !find_header_end(request, len, &header_end)) {
        send_text(fd, 400, "Bad Request", "text/plain; charset=utf-8", NULL,
                  "bad request\n");
        free(request);
        close(fd);
        return NULL;
    }
    request[len] = '\0';
    char *line_end = strstr(request, "\r\n");
    if (!line_end) {
        send_text(fd, 400, "Bad Request", "text/plain; charset=utf-8", NULL,
                  "bad request\n");
        free(request);
        close(fd);
        return NULL;
    }
    *line_end = '\0';
    char method[16], target[1024];
    method[0] = target[0] = '\0';
    int parsed = sscanf(request, "%15s %1023s", method, target);
    *line_end = '\r';
    if (parsed != 2) {
        send_text(fd, 400, "Bad Request", "text/plain; charset=utf-8", NULL,
                  "bad request\n");
        free(request);
        close(fd);
        return NULL;
    }
    char *headers = line_end + 2;

    size_t content_length = 0;
    int malformed = 0;
    parse_content_length(headers, &content_length, &malformed);
    if (malformed) {
        send_text(fd, 400, "Bad Request", "text/plain; charset=utf-8", NULL,
                  "bad Content-Length\n");
        free(request);
        close(fd);
        return NULL;
    }
    if (strcmp(method, "POST") == 0 && strcmp(target, "/api/run") == 0) {
        size_t inline_body = len - header_end;
        size_t body_len = 0;
        char *body = read_http_body(fd, content_length, request + header_end,
                                    inline_body, &body_len);
        if (!body) {
            send_text(fd, 400, "Bad Request", "text/plain; charset=utf-8", NULL,
                      "incomplete request body\n");
            free(request);
            close(fd);
            return NULL;
        }
        api_run(fd, body, body_len);
        free(body);
    } else if (strcmp(method, "GET") == 0 && strcmp(target, "/") == 0) {
        send_text(fd, 200, "OK", "text/plain; charset=utf-8", NULL, HTTP_ROOT);
    } else if (strcmp(method, "GET") == 0 &&
               strcmp(target, "/api/health") == 0) {
        send_text(fd, 200, "OK", "text/plain; charset=utf-8", "ok", "ok");
    } else if (strcmp(method, "GET") == 0 &&
               strcmp(target, "/api/ui") == 0) {
        send_text(fd, 200, "OK", "text/plain; charset=utf-8", "ok",
                  HTTP_UI_SUMMARY);
    } else if (strcmp(method, "GET") == 0 &&
               strcmp(target, "/api/meta") == 0) {
        send_text(fd, 200, "OK", "application/json; charset=utf-8", "ok",
                  HTTP_META);
    } else if ((strcmp(method, "GET") == 0 || strcmp(method, "POST") == 0) &&
               strcmp(target, "/api/run") == 0) {
        send_text(fd, 405, "Method Not Allowed", "text/plain; charset=utf-8",
                  "error", "method not allowed\n");
    } else {
        send_text(fd, 404, "Not Found", "text/plain; charset=utf-8", NULL,
                  "not found\n");
    }
    free(request);
    close(fd);
    return NULL;
}

static int run_server(int port)
{
    signal(SIGPIPE, SIG_IGN);
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    if (listener < 0) {
        fprintf(stderr, "glyph: server error: %s\n", strerror(errno));
        return 1;
    }
    int yes = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons((unsigned short)port);
    inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
    if (bind(listener, (struct sockaddr *)&address, sizeof(address)) < 0) {
        fprintf(stderr, "glyph: server error: %s\n", strerror(errno));
        close(listener);
        return 1;
    }
    if (listen(listener, 64) < 0) {
        fprintf(stderr, "glyph: server error: %s\n", strerror(errno));
        close(listener);
        return 1;
    }
    printf("http://127.0.0.1:%d/\n", port);
    fflush(stdout);
    for (;;) {
        int client = accept(listener, NULL, NULL);
        if (client < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        HttpConnection *connection = malloc(sizeof(*connection));
        if (!connection) {
            close(client);
            continue;
        }
        connection->fd = client;
        pthread_t thread;
        if (pthread_create(&thread, NULL, http_connection, connection) != 0) {
            http_connection(connection);
        } else {
            pthread_detach(thread);
        }
    }
    close(listener);
    return 0;
}

int http_command(int argc, char **argv)
{
    int port = 8132;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0) {
            if (i + 1 >= argc) {
                fputs("glyph: '--port' needs a number\n", stderr);
                return 2;
            }
            char *end = NULL;
            errno = 0;
            long number = strtol(argv[i + 1], &end, 10);
            if (errno || !end || *end != '\0' || number < 1 || number > 65535) {
                fprintf(stderr, "glyph: invalid port '%s'\n", argv[i + 1]);
                return 2;
            }
            port = (int)number;
            i++;
        } else {
            fprintf(stderr, "glyph: unknown serve option '%s'\n", argv[i]);
            return 2;
        }
    }
    glyph_prepare_locale();
    return run_server(port);
}
