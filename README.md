# Glyph

**Glyph（글리프）** 是一门从右向左求值的通用数组语言，使用韩语关键字。它把数组计算（广播、归约、扫描、索引）与变量、函数、递归、条件和循环结合在一起；所有二元动词同级并右结合，没有运算符优先级表。

本仓库是 Glyph 2.0.0 的完整 C11 实现：同一个原生程序里包含 Glyph 解释器、独立的前端语言 **Glyph Front**、ANSI 终端浏览器、自绘图形浏览器、PPM 画面导出和本地 HTTP API；另附可双击打开的原生 macOS 编辑器窗口。项目没有第三方库，也没有 C 以外的宿主语言、HTML、JavaScript 或 WebView。

![Glyph 自绘图形浏览器](文档/图片/glyph-browser-window.png)

## 目录

```text
.
├── README.md
├── LICENSE
├── Makefile
├── 解释器/
│   ├── README.md
│   ├── 可执行程序/glyph          可直接运行的 C 解释器程序
│   └── C语言版/
│       ├── include/              glyph.h 等公开头文件
│       └── src/                  lexer / parser / interp / front / http / main
├── 浏览器/
│   ├── README.md
│   ├── 可执行程序/Glyph.app      双击运行的原生编辑/REPL 窗口
│   ├── 界面源码/browser.gfront    Glyph Front 编写的界面
│   └── C语言版/
│       ├── include/              嵌入的界面字节数组
│       ├── src/                  tui / browser / app
│       └── Info.plist
├── 示例/                         6 个 Glyph 示例、1 个 Front 示例与输入文件
├── 测试/test_glyph.c             253 项 C 测试
└── 文档/
    ├── 01-Glyph语言语法指南.md
    ├── 02-Glyph-Front语言.md
    ├── 03-交互界面与浏览器.md
    ├── 04-HTTP-API.md
    ├── 05-架构与实现.md
    ├── 06-测试与验证.md
    ├── 07-已知边界.md
    └── 图片/
```

每个目录的直接文件数都少于 100。只有 `解释器/C语言版/src`、`浏览器/C语言版/src` 和 `浏览器/界面源码` 等必要位置放置 C 源文件、头文件与 Front 源码。

## 快速开始

需要 macOS、Xcode 或 Command Line Tools（clang 与系统框架）。在项目根目录执行：

```bash
make                 # 构建解释器可执行文件和 Glyph.app
./解释器/可执行程序/glyph          # ANSI 终端浏览器（默认入口）
./解释器/可执行程序/glyph repl     # 交互式 REPL
./解释器/可执行程序/glyph browser  # 自绘图形浏览器窗口
open 浏览器/可执行程序/Glyph.app    # 或双击该应用包
make test            # C 测试 + Glyph.app 自检
```

常用子命令：

```bash
./解释器/可执行程序/glyph run 示例/hello.gph
./解释器/可执行程序/glyph eval '보여 +/ 수열 10'
./解释器/可执行程序/glyph check 示例/hello.gph
./解释器/可执行程序/glyph front check
./解释器/可执行程序/glyph front tree 示例/front.gfront
./解释器/可执行程序/glyph ui --dump --width 100 --height 30
./解释器/可执行程序/glyph render --out frame.ppm --width 900 --height 620
./解释器/可执行程序/glyph serve --port 8132
./解释器/可执行程序/glyph --help
```

`make clean` 删除构建产物；`make glyph` 只构建主程序；`make app` 只构建原生窗口；`make examples` 依次运行全部示例。`make test` 的当前结果是 `PASS 253 tests` 加 `app self-test: PASS`。

## 学习 Glyph

- 先读 [Glyph 语言语法规则与学习指南](文档/01-Glyph语言语法指南.md)：从“为什么 `2 * 3 + 4` 是 14”开始，逐步到数组、归约、函数、递归、条件、循环和第一个完整程序。文末有 8 步学习路线和入门自检清单。
- 想看界面如何由程序生成，读 [Glyph Front 语言](文档/02-Glyph-Front语言.md)。Front 是独立的第二门语言，有自己的词法、语法、AST、环境和解释器；它把界面写成节点树而不是标记文本。
- 终端/图形浏览器、密钥/点击回放与原生窗口的操作见 [交互界面与浏览器](文档/03-交互界面与浏览器.md)。
- 本地 API 见 [HTTP API](文档/04-HTTP-API.md)，实现分层与构建见 [架构与实现](文档/05-架构与实现.md)。
- 质量验证过程见 [测试与验证](文档/06-测试与验证.md)，语言与界面的真实边界见 [已知边界](文档/07-已知边界.md)。

一个最小的 Glyph 程序：

```glyph
보여 "안녕, 글리프"
보여 2 * 3 + 4
보여 수열 5
보여 [1 2 3] + 10
```

```text
"안녕, 글리프"
14
[0 1 2 3 4]
[11 12 13]
```

## 两套语言与界面

| 部分 | 位置 | 说明 |
|---|---|---|
| Glyph 数组语言 | `解释器/C语言版/src/{lexer,parser,interp}.c` | 右结合表达式、数组、函数、循环、闭包、GC |
| Glyph Front | `解释器/C语言版/src/front.c` | 程序式界面语言；生成浏览器/终端使用的节点树 |
| CLI 与 REPL | `解释器/C语言版/src/main.c` | 批处理 `run`/`eval`/`check`，交互式 REPL |
| ANSI 终端浏览器 | `浏览器/C语言版/src/tui.c`、`浏览器/界面源码/browser.gfront` | 字符网格渲染、编辑会话、256 色 TTY 输出 |
| 自绘图形浏览器 | `浏览器/C语言版/src/browser.c` | RGBA 帧缓冲、CoreText、`glyph://` 页面、输入回放 |
| 原生窗口 | `浏览器/C语言版/src/app.c`、`浏览器/可执行程序/Glyph.app` | 编辑器、输出、输入框与菜单 |
| HTTP API | `解释器/C语言版/src/http.c` | `127.0.0.1` 上的 `/api/health`、`/api/ui`、`/api/meta`、`/api/run` |

整个项目由 C 源文件构建；没有 `.py`、`.js`、`.html`、`.css`、`.rs`、`.m`、`.mm`、`.swift` 或启动脚本。`Makefile` 只调用 C 编译器与系统签名工具；`Info.plist`/`PkgInfo` 是 macOS 应用包元数据。界面运行时不需要外部文件：界面源码在构建时嵌入，图形画面由程序自己画出。

## 许可

MIT License，见 [LICENSE](LICENSE)。示例与文档均包含在仓库中。
