# Glyph Front 界面语言

Glyph Front 是第二门独立语言：有自己的词法、语法、AST、值模型、环境和解释器（`解释器/C语言版/src/front.c`）。它**不是** Glyph 的语法糖，也不是 HTML/CSS/模板；浏览器界面由 `浏览器/界面源码/browser.gfront` 中的函数、循环与 `node(...)` 构造出来。终端/图形渲染器只读它返回的节点树。

本语言的实现位于 [解释器/C语言版/src/front.c](../解释器/C语言版/src/front.c)，可直接运行的示例位于 [示例/front.gfront](../示例/front.gfront)。

## 1. 命令

```bash
./解释器/可执行程序/glyph front check                       # 内置 浏览器/界面源码/browser.gfront → 93 nodes
./解释器/可执行程序/glyph front check FILE.gfront           # 指定文件
./解释器/可执行程序/glyph front tree [FILE]                 # 打印缩进节点树
./解释器/可执行程序/glyph front eval 'fn fact(n){...} return node(...);'
```

| 模式 | 成功输出 | 失败 |
|---|---|---|
| `front check [FILE]` | `Glyph Front ok: N nodes (LABEL)`，退出 0 | `LABEL: Glyph Front error [line N]: …`，退出 1 |
| `front tree [FILE]` | 与 `check` 相同的节点树（每节点一行） | 同上 |
| `front eval '<source>'` | 把多个参数用空格连接成源码，成功打印节点树 | 标签 `<eval>`；退出 1 |

省略 FILE 时，检查嵌入的 `浏览器/界面源码/browser.gfront`，标签就是该路径。`--help` 输出用法。读文件失败是 `glyph front: cannot read '…'` 退出 1；未知模式或 `eval` 缺源是用法错误退出 2。**每种模式最后都需要结果是 node**，否则在解析/求值后报 `program result must be a node, found <type>`。Front 诊断与 Glyph 的 `Glyph error` 格式独立。

## 2. 词法与语法

- 注释：`#` 到行尾。空白/换行是分隔，**语句必须以 `;` 结束**（`fn` 和 `if/while` 的 `}` 后面的简单语句分隔仍要有 `;`；空 `;` 可忽略）。`block` 用 `{}`。
- 关键字：`let if else while fn return break continue true false null`。标识符规则与 Glyph 类似（Unicode 字母或 `_` 开头，后续字母/数字/`_`），关键字整词匹配。数字是 `十进制整数[.小数]`；不支持 `.5`、`1.`、指数、十六进制；负号是表达式一元运算。字符串双引号，支持 `\n` `\t` `\r` `\0` `\\` `\"` 和 `\u{HEX}`（Unicode 码点）；非法转义/未闭合报错。数组 `[a, b, …]`（尾逗号允许）。`true`/`false`/`null` 是独立类型值。
- 语句：
  - `let name = expr;` 在当前块作用域声明/覆盖；变量可重复声明。
  - `name = expr;` 沿词法父链寻找最近绑定并修改；找不到报 `assignment to undefined variable 'name'`。块（`if`/`while` 的 `{}`）有自己的作用域；函数体块也局部；未声明的赋值不合法的普通标识符（不能索引赋值）。
  - `if (expr) { … } [else if (expr) { … }] [else { … }]`：条件用真值规则（见第 3 节），**必须有花括号**，不能写单语句体。
  - `while (expr) { … }`；`break;` / `continue;` 只在循环内有效，否则运行错误。
  - `return expr;` 退出当前函数并返回值；**顶层 `return`** 结束程序并给出结果。顶层没有 `return` 时最后一个语句的值就是结果；函数没有 `return` 时返回最后一个语句值，空函数返回 `null`；`let`/赋值等语句的值是 `null`。
  - `fn name(a, b) { … }` 定义/覆盖当前作用域的函数值（可递归、可在块内定义）；参数必须用逗号分隔，尾逗号允许，重复参数？实现允许最后的绑定覆盖（文档建议不要重名）。函数声明是语句，**不是**表达式；没有 lambda/匿名函数字面量，也没有 `**`/三元复合运算符。
  - 表达式语句 `expr;` 值可用于函数/程序返回。
- 表达式优先级和结合（从低到高，全部左结合）：`||` → `&&` → `== !=` → `< > <= >=` → `+ -` → `* / %` → 一元 `- !` → 后缀 `(...)` 调用和 `[...]` 索引。`!` 可作用于任意值（取反真值）；一元 `-` 只接受数字。
  - `*` 只有普通乘法；`**` 会产生语法错误。
  - `a + b`：两个数字相加、两个字符串拼接、两个列表浅连接；其他类型组合报 `operator '+' cannot combine … and …`（数字与布尔不互转）。
  - `- * / %` 要求两边数字，除/模为零报 `division by zero`。
  - 比较 `< > <= >=`：两边同为数字或同为字符串；否则报类型错误（因此 `1 < 2 < 3` 会把 `(1<2)` 布尔与数字比较而报错）。
  - `== !=`：深度比较，类型不同为假；列表按元素递归，节点按 kind/text/属性/子节点递归，函数按**同一个函数对象**身份（同一个闭包 `f == f` 真，两个不同定义假）。`null==null`,`true!=false` 等正常。
  - `&&`、`||` 短路，且结果严格是 **布尔**（`1 && 2` 是 `true`，不是 2）；真值规则：`null`、`false`、数字 0、空字符串、空列表为假，其余（非零数字、非空字符串/列表、节点、函数）为真。`if(1)`、`if("x")` 因此成立。
  - 索引 `x[i]`：列表要求数字非负整数、`0 <= i < len`，越界报 `list index N out of range (length L)`；字符串返回该 **Unicode 码点**的字符串，越界报 `string index N out of range`；其他值类型不能索引。索引数组不允许（与 Glyph 不同）。

- **限制**：一次 Front 程序最多求值 2,000,000 步（超过报 `evaluation limit exceeded (2000000 steps)`）；`range` 最多 1,000,000；用户函数调用深度最多 512（超过报 `call depth limit exceeded (512); possible runaway recursion`）。

## 3. 内建函数

全部是一等函数值（`type(len)` 得 `"function"`），可直接作为变量使用；名字在根环境里，可被局部 `let` 遮蔽。

| 内建 | 实参 | 行为 |
|---|---|---|
| `len(x)` | 1 | 列表元素数或字符串 **Unicode 码点**数（`len("😀a") == 2`）；其他类型报错 |
| `push(list, x)` | 2 | 返回追加 x 的新列表；原列表不修改 |
| `range(n)` | 1 | 非负整数的 `[0, 1, …, n-1]`；`n==0` 空列表；必须数字、整数、≤1,000,000；否则报错 |
| `node(kind, text, attrs, children)` | 4 | 构造不可变 UI 节点，详见第 4 节 |
| `str(x)` | 1 | 值转字符串（见下）；node 得 `<kind>`，列表用 `[1, a, true, null]` 形式（元素字符串不加引号），函数 user 得 `<function>`，native 得 `<native len>` 等 |
| `type(x)` | 1 | `number`/`string`/`boolean`/`null`/`list`/`function`/`node` 之一 |
| `min(a,b)` / `max(a,b)` | 2 | 两个数字返回较小/较大；非数字报错 |

数量错误报 `NAME() expects N argument(s), received M`；类型错误使用英文说明。`str` 数字用与 Glyph 共享的稳定 `format_number` 规则（整数不带 `.0`、浮点噪声规约、无科学计数）。

## 4. 节点与树

`node` 的实参校验：`kind`、`text` 必须是字符串；`attrs` 是列表，每项是长度为 2 的列表 `[name, value]`，name 必须是字符串，value 用 `str` 的显示规则转换成字符串；`children` 是节点的列表（元素不是 node 会报 `node children must be nodes, found <type>`）。节点不可变；同一 node 可被多处引用。属性按插入顺序保存，允许重复键；并在树输出时全部显示。`node_count = 1 + sum(children)`。

```text
# 节点树每行格式（渲染器与 front tree 使用同一文字形式；此处只是示意）
<창> {제목="Glyph Front 예제", 배경="바탕"}
  <단추> "예 1" {동작="예제:1", 종류="일반"}
```

树渲染：每个节点一行，两空格/层的缩进；`<kind>`；非空 `text` 加一个空格并与 attrs/value 一样用双引号转义字符串；非空 attrs 写成 `{name="value", …}`；然后递归子节点。`node("x","t",[],[])` 的 Front 值 `str` 是 `<x>`；但 `front tree` 打印 `<x> "t"`。空 `text` 属性不显示文字，空 attrs 不显示花括号。

`front check` 与 `front tree` 计算并返回这棵树，所以“93 nodes”是 `浏览器/界面源码/browser.gfront` 树中的真实节点数；`front check` 成功文本和 `front tree` 输出都以根节点为起点。 

---
