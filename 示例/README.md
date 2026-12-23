# 示例

在项目根目录执行：

```bash
./解释器/可执行程序/glyph run 示例/hello.gph
./解释器/可执行程序/glyph run 示例/vectors.gph
```

| 文件 | 演示 |
|---|---|
| `hello.gph` | 字符串、右结合算术、向量、广播 |
| `vectors.gph` | 广播、比较、归约、扫描、形状、逆序 |
| `recursion.gph` | 表达式函数、递归、数组渗透、阶乘 |
| `matrix.gph` | 嵌套数组、形状、行与多索引、逆序 |
| `folds.gph` | 函数值、连接、平方、形状 |
| `control.gph` | 命名函数、`동안`、递归、`읽기`（读取 `message.txt`） |
| `front.gfront` | Glyph Front 的循环/条件/函数生成按钮树；用 `glyph front tree 示例/front.gfront` 查看 |
| `message.txt` | `control.gph` 的 UTF-8 输入文本 |

`control.gph` 中的路径 `示例/message.txt` 相对项目根目录；请从根目录运行。也可以把示例复制到任意目录后按新的相对路径读取文件。
