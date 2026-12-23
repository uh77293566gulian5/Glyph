# 浏览器与原生界面

- `可执行程序/Glyph.app`：可双击的 macOS 应用包，提供原生编辑器、输出区、输入框和菜单。它由 `C语言版/src/app.c` 构建，使用标准 AppKit 文本控件。
- `界面源码/browser.gfront`：用 Glyph Front 写成的界面定义，生成 93 个节点的 UI 树。终端和图形渲染器都读取这个模型。
- `C语言版/src/tui.c`：ANSI 终端浏览器，字符网格布局、宽字符处理与 256 色 TTY 渲染。
- `C语言版/src/browser.c`：自绘图形浏览器，RGBA 帧缓冲、CoreGraphics/CoreText 绘制、地址历史、页面、点击命中与 `--keys`/`--click` 回放。
- `C语言版/Info.plist`：应用包元数据。`C语言版/include/browser_gfront.h` 是 `browser.gfront` 的嵌入副本。

`解释器/可执行程序/glyph browser` 打开自绘窗口；`... glyph render --out frame.ppm` 在无窗口模式导出同一帧。操作和页面语义见 [交互界面与浏览器](../文档/03-交互界面与浏览器.md)。在项目根目录用 `make app` 重新构建应用包。
