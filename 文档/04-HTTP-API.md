# Glyph 本地 HTTP API

`serve` 子命令启动一个小型、仅本机回环、只返回纯文本/JSON 的 HTTP/1.1 服务。它不是浏览器前端，也不托管网页或静态资源；接口和源码位于 [解释器/C语言版/src/http.c](../解释器/C语言版/src/http.c)。

## 本地 HTTP API

```bash
./解释器/可执行程序/glyph serve [--port N]          # 默认 8132；打印 http://127.0.0.1:8132/ 后阻塞服务
```

纯文本或 JSON 响应，无 HTML 页面。响应头统一含 `Content-Type`、精确字节 `Content-Length`、`Connection: close`、`Cache-Control: no-store`、`Access-Control-Allow-Origin: *`；API 路由另带 `X-Lang-Status: ok|error`。

| 方法与路径 | 响应（HTTP 状态；body） |
|---|---|
| `GET /` | 200、`text/plain; charset=utf-8`：说明终端浏览器和 API 的纯文本；明确无 web 前端 |
| `GET /api/health` | 200、`ok`（2 字节，无换行）、`X-Lang-Status: ok` |
| `GET /api/ui` | 200、纯文本界面摘要：`Glyph terminal UI summary`、Front 节点说明、`renderer: C11, ANSI terminal, zero third-party dependency` |
| `GET /api/meta` | 200、`application/json; charset=utf-8`：`{"name":"Glyph","version":"2.0.0","engine":"right-to-left array","front":"Glyph Front","binary":"glyph","implementation":"C11"}` |
| `POST /api/run` | 200、`text/plain`：请求体是 Glyph 源码，body 为它的 `보여` 输出（无输出为空）；有语言错误则追加 `Glyph error [line N]: …\n` 且 `X-Lang-Status: error`。仍返回 HTTP 200。每次请求新建解释器，不共享变量/函数。 |
| 未知路径 | 404、`not found\n`（无 X-Lang-Status）；`/api/run` 用错方法返回 405、`method not allowed\n` |

- 请求体按 UTF-8 验证；NUL 字节或非法 UTF-8 返回 400 文本错误。请求头最多 64 KiB，body 最多 4 MiB；不完整 body/损坏请求/非法 Content-Length 返回 400 并关闭连接。
- `serve --port` 接受 1..65535；缺值/非法端口/未知选项退出 2。服务只在 `127.0.0.1` 上 bind，无 TLS、无认证；每个连接用 pthread，连接结束关闭。不保存日志文件；stdout 只打印监听 URL。
- API 的 `/api/run` 与 CLI/REPL 共用 Glyph 求值器与 `Glyph error` 文本格式；UI 的 `/api/ui` 只描述终端界面，不执行前端程序来生成响应。
