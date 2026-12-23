# 解释器

- `可执行程序/glyph`：已构建好的 C 程序。无参数时启动 ANSI 终端浏览器；`repl`、`run`、`eval`、`check`、`front`、`ui`、`browser`、`render`、`serve` 等子命令见项目首页和 `glyph --help`。
- `C语言版/include/`：公开 C 头文件（`glyph.h`）与嵌入式示例数据。
- `C语言版/src/`：Glyph 的词法、解析、求值（`lexer.c`、`parser.c`、`interp.c`、`util.c`）、独立 Front 解释器 `front.c`、HTTP 服务 `http.c` 和命令行入口 `main.c`。

重新构建：在项目根目录执行 `make glyph`。运行语言测试：`make test`（测试源码在 `测试/`）。语言规则见 [Glyph 语言语法指南](../文档/01-Glyph语言语法指南.md) 和 [Glyph Front 语言](../文档/02-Glyph-Front语言.md)。
