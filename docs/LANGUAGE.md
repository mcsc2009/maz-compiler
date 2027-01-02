# maz 语言语法参考

[English version](LANGUAGE.en.md) · [项目说明](../README.md) · [Project README (English)](../README.en.md)

maz 是一门静态类型的编译型语言，语法风格独特：**每条语句以句号 `.` 结尾**，用箭头表示数据流动方向（`<==` 流入 / `==>` 流出）。本文基于编译器源码（`mazc.c`、`maz_native.h`）与运行时库（`maz_runtime.c` / `.h`）编写，示例均经过编译器实测验证，并覆盖 C 回退、ELF 直译、PE 直译、WASM 直译四条路径。

> 本文按当前主线源码编写：`buf(N)` 类型与 `let` 变量变换已合入 `master` 并随源码发布；M1「可信」基线（S1 语义检查、S2 诊断契约、S3 目标分派、S4 CI）已合入主线并随源码发布，版本状态见 [README 版本历史](../README.md#20-版本历史)。旧版页面快照中的 `docx` 类型已移除，不带类型后置的 I/O 写法（如 `out ==> a ==> b.`）已废弃。

## 目录

- [1. 词法约定](#1-词法约定)
- [2. 数据类型](#2-数据类型)
- [3. 变量声明与赋值](#3-变量声明与赋值)
- [4. 输入输出（六类统一规定）](#4-输入输出六类统一规定)
- [5. 表达式与运算符](#5-表达式与运算符)
- [6. 控制流](#6-控制流)
- [7. 函数](#7-函数)
- [8. 列表 box](#8-列表-box)
- [9. 字符缓冲区 buf(N)](#9-字符缓冲区-bufn)
- [10. 字符串与文件](#10-字符串与文件)
- [11. 结构体](#11-结构体)
- [12. 外部运行时编排](#12-外部运行时编排)
- [13. let 变量变换与舍入策略](#13-let-变量变换与舍入策略)
- [14. 关键字一览](#14-关键字一览)
- [15. 诊断码一览](#15-诊断码一览)
- [16. 运行时库](#16-运行时库)
- [17. 高级特性（实验性）](#17-高级特性实验性)
- [18. 完整示例](#18-完整示例)
- [19. 文件约定与路径等价](#19-文件约定与路径等价)
- [20. 信任程序员模式](#20-信任程序员模式)
- [21. 内核开发（freestanding）](#21-内核开发freestanding)
- [22. 四路径语义一致性与边界](#22-四路径语义一致性与边界)
- [23. 项目清单与模块搜索路径](#23-项目清单与模块搜索路径)

---

## 1. 词法约定

| 项目 | 规则 |
|------|------|
| 语句结束 | 每条语句以 `.` 结尾（类似中文句号） |
| 注释 | `// 单行注释`、`/* 多行注释 */` |
| 标识符 | 字母或 `_` 开头，可含字母、数字、`_` |
| 数字 | 十进制整数/小数，十六进制 `0x` 前缀 |
| 字符串 | 双引号包裹，支持转义 `\n`、`\t`、`\r` |
| 空白 | 空格、换行、制表符均被忽略 |
| 后缀与魔数 | 源文件不限后缀、不要求魔数，UTF-8 BOM 自动跳过 |

```text
// 这是注释
create x(int).   // 声明并赋值
```

箭头是词法单元：`==>`（流出 / 变换）、`<==`（流入 / 赋值）、`->`（函数返回类型）、`>=` / `<=`（比较）。

---

## 2. 数据类型

| 类型 | 说明 | 存储 |
|------|------|------|
| `int` | 32 位有符号整数（溢出按 32 位截断） | 1 个 64 位槽，读写时按 32 位符号截断/扩展 |
| `long` / `long long` | 64 位整数 | 1 槽 |
| `double` | 双精度浮点 IEEE754 binary64 | 1 槽，存位模式 |
| `char` | 字符（8 位整数语义） | 1 槽 |
| `txt` | 字符串（文本） | 2 槽：`ptr` + `len` |
| `buf(N)` | 固定长度内联字符缓冲区（N 字节，1..4096，初始全 0） | `ceil(N/8)` 个 8 字节槽 |
| `box` / `box(T)` | 列表（可带元素类型，如 `box(int)`） | 1 槽，指向堆上 `MazBox` |
| `u8` `u16` `u32` `u64` | 无符号固定宽度整数 | 1 槽，按位宽掩码 |
| `s8` `s16` `s32` `s64` | 有符号固定宽度整数 | 1 槽，按位宽符号扩展 |
| `struct` | 结构体（字段按 8 字节槽线性布局） | 每字段 1 槽 |
| `*` 后缀 | 指针类型 | 1 槽，64 位地址 |

类型在变量声明、赋值、函数参数/返回值中以括号后缀的形式出现，例如 `x(int)`、`box(int)`、`buf(16)`。

**三条容易混淆的"字符/字符串"类型**：

| 类型 | 类比 | 用途 |
|------|------|------|
| `char` | `int8_t` | 单字节标量，参与整数运算 |
| `buf(N)` | C++ `char a[N];` | 固定长度内联字节数组，声明时清零、NUL 结尾 |
| `txt` | 堆上 `ptr+len` 动态字符串 | 拼接、比较、函数参数/返回值、结构体字段 |

旧版 `docx` 只是 `txt` 的别名（运行时库里没有任何专属实现），已移除。

---

## 3. 变量声明与赋值

**声明**用 `create`，可一次声明多个变量，用逗号分隔，每个变量后可带类型后缀：

```text
create a(int), b(int), name(txt).
```

**赋值**用 `<==`，赋值时变量必须带类型后置（同名可绑定不同类型）：

```text
a(int) <== 10.
name(txt) <== "hello".
```

> `=` 不是赋值运算符，赋值只能用 `<==`。

### 3.1 同名多类型与 `(name, type)` 复合键

`create a(int),a(long),a(double).` 是合法的：符号表按 `(name, type)` 过滤，三个变量各占独立栈槽、互不覆盖。C 回退路径由 `scope_lookup` 按类型过滤、变量名以 `__tN` 后缀区分；直译 ELF/PE 用 `nl_find_ex` / `nl_find_ident` 复合键；WASM `nw_*` locals 表同样使用复合键。

**表达式位置也能带类型后置**：`name(type)` 不只能写在 `create` / 赋值左值 / I/O 项里，右值位置（赋值右值、索引赋值右值、字段赋值右值、一般表达式）同样可以写，用来在同名不同类型变量中精确点名：

```text
create b(box), s(int), s(long long).
s(int) <== 7.
s(long long) <== 99.
b.push(0).
b[0] <== s(int).          // 精确取 s(int)
out ==> b[0] ==> next.     // 7
```

裸 `s` 仍按既有隐式消歧规则（符号表头插顺序，最后一个同名项优先），`long long` 这类双词类型后缀同样可用。解析层把它识别为**类型化变量引用**而非函数调用，因此不会与 `f(int)` 形式的实参语法冲突（实参位置本来也不接受类型关键字）。

> **实现约束**：赋值等使用点的「目标类型提示」（例如 box 元素按 i64 存储、字段按定义类型存储）记录在表达式的 `coerce_type` 上，**不覆盖** `value_type`。`value_type` 始终是变量的真实推断类型，是 `(name, type)` 复合键的退化依据；生成层通过 `nc_expr_type()` 在需要时读取目标类型。混用两者会让 `nl_find_ident()` 拿目标类型去查声明类型的槽，落空报「变量未登记」。

### 3.2 生命周期命令

```text
kill a.          // 释放变量 a
kill -maz.       // 终止当前程序
remember a.      // 标记保留
forget a.        // 取消保留
clean a.         // 清理
```

### 3.3 索引与指针赋值

```text
arr[0] <== 5.    // 列表下标赋值（<==）
*ptr <== 100.    // 解引用赋值
p.x <== 10.      // 结构体字段赋值
```

### 3.4 标签与跳转

标签写作 `名称:.`，跳转用 `-goto 名称.`：

```text
-goto skip.
out ==> "不会输出".
skip:.
out ==> "跳转到这里".
```

---

## 4. 输入输出（六类统一规定）

`in` / `out` / `readfile` / `writefile` / `https_get` / `https_post` 六类语句共用一套「箭头 + 项链」语法，**全局一致、块内块外一致**：

- **变量项一律带类型后置**，写成 `name(type)`，如 `out ==> a(int).`、`in <== n(int).`；字符串/数字字面量与一般表达式（如 `arr[0]`、`p.x`、`a + b`）照旧作项，不带后缀。
- **方向严格**：流入侧（`in` / `readfile` / `https_*`）只接受 `<==`，流出侧（`out` / `writefile`）只接受 `==>`，链内不混用其他箭头。
- **链可以很长**，不限项数，用同一种箭头串联；**唯一例外是 `https_*`**：一次请求只接受一个 `name(txt)` 项，长链/非 `txt` 项报 `E1087`（收紧后由直译后端原生完成，不再回退 C）。
- **长链语义**：`readfile` 的长链是**同一份读入内容依次赋给链上每个变量**；`writefile` 长链是**依次写入各项**（与 `out` 一致）；`in` 长链按顺序各读一次。
- **`next` 是唯一例外**：它只是告诉输出换行的控制项，不算类型、不带类型后置，只出现在 `==>` 链里；每条语句仍以句点 `.` 结尾。
- 路径/URL 字符串是语句自身的参数，不算 I/O 项。

| 语句 | 方向 | 参数 | 典型写法 |
|------|------|------|----------|
| `out` | `==>` | 无 | `out ==> "结果: " ==> 42 ==> next.` |
| `in` | `<==` | 无 | `in <== n(int) <== m(long).` |
| `writefile` | `==>` | 路径 | `writefile "/tmp/out.txt" ==> "内容".` |
| `readfile` | `<==` | 路径 | `readfile "/tmp/out.txt" <== data(txt).` |
| `https_get` | `<==` | URL | `https_get "https://example.com" <== body(txt).`（禁长链） |
| `https_post` | `<==` | URL | `https_post "https://example.com" <== body(txt).`（禁长链） |

**输出**：

```text
out ==> "结果: " ==> 42 ==> next.
```

**输入**（长链按顺序各读一次）：

```text
create n(int), m(long).
in <== n(int) <== m(long).
```

**文件读写**：

```text
writefile "/tmp/out.txt" ==> "内容".
create data(txt).
readfile "/tmp/out.txt" <== data(txt).
```

`writefile` 长链由 helper 的「链首截断 + 逐项追加」原生完成（ELF/PE/WASM 直译均不回退 C）。

**HTTPS 请求**（禁长链，直译后端原生完成；仅 C 回退路径需要 libcurl，Windows MinGW 通常为桩实现）：

```text
create body(txt).
https_get "https://example.com" <== body(txt).
https_post "https://example.com" <== body(txt).
```

直译后端的实现分工：ELF 用裸 syscall 发**明文 `http://`**（仅点分 IPv4，剥掉响应头后把 body 回填）；PE 复用 `mh_foreign_exec` 调系统 `curl.exe`（支持 `https://`）；WASM 由宿主 `https_get`/`https_post` import 发请求并把 body 写进线性内存。`https_post` 的 body 为空，与 C 回退路径一致。

### 4.1 传值协议（外部运行时通道）

在 `let ... run` 的花括号通道里，同一套 `in` / `out` 语法把 I/O 另一端从控制台/键盘换成子进程管道，另有专门协议：

- **一行一值**：换行分隔，空格是值内普通字符；`out` 链每项各占一行，`in` 链每变量各消费一行，按顺序一一对应。
- 行尾兼容 `\r\n`；空行忽略但不占值。
- `next` 在块内是 **no-op**（换行由协议保证），不占一个值行。
- 字符串值内含 `\n` 会破坏协议并报 `E1071`。
- **先全写再全读**（写完所有 `out` → 关 stdin → 等子进程退出 → 读 stdout → 解析回填）；子进程契约是「读完 stdin 后才输出」，输入超阈值改用临时文件中转，避免大输入时管道死锁。

详见 [§12 外部运行时编排](#12-外部运行时编排)。

---

## 5. 表达式与运算符

| 类别 | 运算符 |
|------|--------|
| 算术 | `+` `-` `*` `/` `%` |
| 比较 | `==` `!=` `>` `<` `>=` `<=` |
| 位运算 | `&` `\|` `^` `~` `<<` `>>` |
| 逻辑 | `!`、`&&` `\|\|`（短路求值） |
| 其他 | `len(x)` 求长度、`&x` 取地址、`*x` 解引用、`?` 错误传播 |

优先级由高到低（同一行左结合）：

1. 字面量、`name(type)`、`len()`、函数调用、`s[i]`、`p.x`、`*(type)(p)`、`&x`、`!`、`~`、一元 `-`
2. `*` `/` `%`
3. `+` `-`
4. `<<` `>>`
5. `<` `>` `<=` `>=` `==` `!=`
6. `&`
7. `^`
8. `|`
9. `&&`
10. `||`

表达式可作为输出项、赋值右值、函数实参、控制流条件。整数与浮点混合运算按 `promote_type` 自动提升为 `double`；`int` 结果按 32 位有符号截断。

---

## 6. 控制流

控制流使用 C 风格括号与花括号，块内语句仍以 `.` 结尾。

**if / else**：

```text
if (x > 3) {
    out ==> "big".
} else {
    out ==> "small".
}
```

**while**：

```text
while (i < 3) {
    i(int) <== i + 1.
}
```

**for**：三段用逗号分隔（初始化、条件、步进）：

```text
for (i(int) <== 0, i < 3, i(int) <== i + 1) {
    out ==> i(int).
}
```

**break / continue**：

```text
if (i == 2) { continue. }
if (i == 4) { break. }
```

---

## 7. 函数

函数用 `function` 定义，返回类型用 `->` 标注，用 `return` 返回（以 `.` 结尾）：

```text
function add(a(int), b(int)) -> int {
    return a + b.
}
```

调用：`add(3, 4).` 或作为表达式 `sum(int) <== add(3, 4).`

**主函数**用 `main { ... }`（无需参数和返回类型）。程序通常从 `main` 开始执行，可省略 `main` 直接写顶层语句。

**类型化 ABI**：`double` / `txt` / `box` / 指针参数与返回值按类型传递（字符串占 ptr+len 双槽）；直译后端自有一套调用约定（`narg_slots` + `x_call_label`），C 回退走 C ABI。返回字符串的函数因多值返回暂走 C 工具链。

---

## 8. 列表 box

`box` 是动态列表，元素以 64 位整数存储（整数值或 64 位指针）。

```text
create arr(box(int)).
arr.push(10).
out ==> arr[0] ==> len(arr).
```

列表方法：`push`、`pop`、`clear`（方法调用语法 `arr.push(值).`）。S10 起另有 `arr.sum()`（元素求和，返回整数）、`arr.reverse()`（原地逆序）与 `s.find(t)`（首次出现下标，找不到返回 `-1`）；这三个也可用在表达式右值。三目标经 `mh_box_sum`/`mh_box_reverse`/`mh_str_find` 与 `WH_*` 同名 helper 原生实现，能力矩阵见 [STDLIB.md](STDLIB.md)。

**下标赋值** `arr[i] <== 值.` 会自动扩容：`i` 超出当前长度时按 2 的幂扩展容量，中间位置补 0，长度变为 `i+1`；负索引安全忽略。因此空列表上直接 `arr[0] <== 7.` 也能生效。C 回退与 ELF / PE / WASM 直译三目标语义一致（直译侧由内嵌 `mh_box_set` helper 完成；bump 堆不能 realloc，扩容时另分配并拷贝）。

---

## 9. 字符缓冲区 buf(N)

`buf(N)` 是**固定长度、内联存储**的字符缓冲区，相当于 C++ 的 `char a[N];`，与 `txt`（堆上 `ptr+len` 双槽的动态字符串）、标量 `char`（8 位整数）都不同。N 必须是十进制正整数常量，取值 1..4096（非法报 `E1083`，超限报 `E1084`）。

```text
create s(buf(16)).
s[0] <== 65.
s[1] <== 66.
out ==> s(buf(16)) ==> next.        // 整体按 C 字符串输出: AB
out ==> s[0] ==> "," ==> len(s) ==> next.   // 65,16
```

- 声明时整块清零，保证 NUL 结尾；`len(s)` 返回容量 N。
- 下标读写是**字节级**：写入取表达式低 8 位，读出零扩展为整数。C 回退侧带边界检查且保留末字节为 NUL；直译后端按下标直接寻址，越界由程序员负责（`--trust-me` 不改变这一点）。
- 整体输出扫描到第一个 NUL 或容量上限为止，然后按字符串打印。
- `buf` 在 C 回退、ELF 直译、PE 直译、WASM 直译四种路径语义一致；WASM 侧因其为内联数组而启用线性内存帧（帧内 `ceil(N/8)*8` 字节）。

**本版边界**：`buf` 不支持整体赋值、字符串拼接、函数参数/返回值、struct 字段、I/O 流入链（这些位置请继续用 `txt`）；LLVM IR 模式不支持 `buf`，请用默认直译后端或 C 回退。

---

## 10. 字符串与文件

`txt` 为字符串类型，支持拼接、比较、索引、长度等。运行时提供丰富的字符串函数（见 [§16 运行时库](#16-运行时库)），例如 `maz_str_concat`、`maz_str_find`、`maz_str_split`、`maz_sprintf` 等。

`txt` 变量在直译后端占两个槽（`ptr` 与 `len`）；通用 `+` 表达式拼接仍逐次复制、累计 O(n²) 字节。S8 起 ELF/PE 的 32MB BSS 堆带 freelist 复用与切分（`mh_free` / `mh_heap_stat`），S8+ 起它是**初始预留**：耗尽时由 `mh_heap_map` 按需映射独立段（ELF 裸 `mmap` / PE `VirtualAlloc`），`mh_free` 归还；外部运行时 `out` 链构造改用 `mh_sb_*` builder 摊销线性；WASM 仍是 8MB bump 堆（初始预留 32MB/8MB，后者为硬上限）。溢出或映射失败时 `mh_alloc` 返回 0、安全退化为空串而非崩溃。需要超长拼接请用 `box` 或走 C 回退。

文件读写见 [§4 输入输出](#4-输入输出六类统一规定) 的 `readfile` / `writefile`。

---

## 11. 结构体

`struct` 定义结构体，字段访问用 `.`，字段赋值用 `p.x <== 值.`（类型由定义决定，无需重复标注）：

```text
struct Point {
    x(int).
    y(double).
}.

main {
    create p(Point).
    p.x <== 10.
    p.y <== 2.5.
    out ==> p.x ==> "," ==> p.y.
}
```

结构体在 C 回退与 ELF / PE / WASM 三套直译后端均原生支持，字段按 8 字节槽线性布局（字段 `i` 偏移 `i*8`）。直译后端字段限定为标量类型（`int` / `long` / `double` / `char` / 固定宽度整数 / `box` / 指针）；含 `txt` 字段或嵌套 struct 时自动回退 C 工具链。WASM 侧结构体访问启用线性内存帧。

---

## 12. 外部运行时编排

让 maz 程序挂载别的语言解释器/编译器，通过 **stdin/stdout 通道**双向传值，结果按类型回填进 maz 变量。

```text
set Python <== ("/usr/bin/python3").
main {
    create a(int), a(long), a(double), user_in(long long).
    let Python run ("XXX/XXX/XXX.py") {
        out ==> user_in(long long).
        in <== a(int) <== a(long) <== a(double).
    }
}
```

### 12.1 注册与调用

- **`set 别名 <== ("解释器路径").`**：注册一个运行时别名，绑定可执行文件绝对路径。别名重复给 `E1070`，路径不存在/不可执行给 `E1075`。
- **`let 别名 run ("脚本路径") { ... }`**：按别名 spawn 进程并加载脚本，外层 `}` 后**不跟句点**。别名未注册给 `E1070`，脚本路径不存在给 `E1075`。
- 括号内是**文件路径文本**，不是代码文本；字面量硬编码与类型化变量项两种形式并存，`set` 与 `let ... run` 同理同改。
- **`set 别名 <== ("解释器路径") ==> ("编译命令模板").`**：可选的编译期挂点，见 §12.4。

### 12.2 路径变量形式（运行期决定路径）

解决开发机与用户机解释器路径不一致的问题：

```text
create address(txt), code(txt).
out ==> "请输入您的Python解释器文件路径" ==> next.
in <== address(txt).
code(txt) <== "XXX/XXX/XXX.py".
set Python <== (address(txt)).
let Python run (code(txt)) { ... }
```

- 变量形式要求变量已 `create` 且类型为 `txt`，否则 `E1078`；`set` 变量形式必须写在可执行块内（顶层只能写字面量）。
- **别名跨函数不可见**仅指变量形式：它发射成函数内隐藏 C 变量，别的函数查不到（`E1070`）。字面量形式仍走编译期全局表，全局可见。
- 变量值编译期拿不到，原本的编译期路径审计够不着，因此**运行期审计是硬要求**：`maz_foreign_exec` 入口会做 `access(X_OK)` / `GetFileAttributes` + 危险字符检查，失败打 `E1075 + [行:列]` 且退出码非 0，不会「用户随便输个路径就 exec 任意文件」。字面量形式仍保留编译期审计。
- **路径按运行目标机解释**：`set` 里的解释器路径、`let ... run` 里的脚本路径都按**产物实际运行的那台机器**的文件系统解释，编译器不做跨平台路径改写（不把 `/usr/bin/python3` 换成 `C:\Python\python.exe`，也不做盘符/分隔符转换）。因此同一份源码交叉编译到 Windows 时，路径该写 Windows 的形式；用 `name(txt)` 变量形式让用户在运行期自己输入，正是为了跨机器不写死。

### 12.3 通道块与协议

- **花括号内是子进程 stdin/stdout 通道**，天然只收 `in` / `out`：`out ==> v(type).` 把 maz 值写入子进程 stdin，`in <== a(int) <== b(txt).` 从其 stdout 读回并按类型回填。`readfile` / `writefile` / `https_*` 是别处用的文件/网络 I/O，写进通道块即 `E1076`。
- **语法统一，场所分工**：块内 `in`/`out` 与块外共用同一套项规定（变量带类型后置、方向严格、允许长链、`next` 例外、句点结尾）；差别只在生成阶段把 I/O 另一端从控制台/键盘换成子进程管道。
- 传值协议、时序与死锁对策见 [§4.1](#41-传值协议外部运行时通道)。

### 12.4 信任开关、消歧与编译期编译挂点

- **信任开关**：`set` + `let ... run` 等价于源码内嵌命令执行，必须显式加 `--allow-runtime`；`--trust-me` 不替代（报 `E1077`）。路径还须通过存在性/危险字符审计。
- **`let` 消歧**：`let` 后跟一个 `create` 过的类型化变量且句点结尾 → 变量变换（见 [§13](#13-let-变量变换与舍入策略)）；后跟运行时别名且以 `}` 收尾 → 外部运行时。两者共用一个关键字，解析层按此判据分派。
- **WASM 不参与**：这个功能要 spawn 进程，WASM 沙箱干不了，`--target wasm` 会明确拒绝，不会产生 `.wasm`、不新增 import。其余能力 WASM 同等实现。
- **编译期编译挂点**：`set 别名 <== ("解释器路径") ==> ("编译命令模板").` 让编译器在编译期先调用外部编译器，把 `%s`（源码路径）编译成 `%o`（产物路径），再执行 `let 别名 run ("源码路径")`。模板与解释器路径同源审计（`path_is_safe`），缺 `%s` 或 `%o` 报 `E1088`（早退、不产生连锁路径误报），命令返回非 0 报 `E1089`；产物可执行时同时充当解释器路径，argv[1] 仍是它自己。登记模板后 `run` 只收路径字面量（变量形式 `E1088`）。与 `set` 本身一样由 `--allow-runtime` 放行，WASM 排除。

### 12.5 实现状态（当前）

前端语法、AST、诊断、运行期核心、运行期路径变量、编译期编译挂点（`compile_cmd`）、原生 PE 直译、原生 ELF 直译、直译后端同名多类型均已实现。三条路径并存：

| 路径 | 实现 |
|------|------|
| C 工具链回退 | `maz_foreign_exec`（`fork`/`execv`/`pipe`/`poll`/`waitpid` 或 `CreateProcessA`/`CreatePipe`）；`--force-c` 可强制 |
| 原生 Windows PE 直译 | 扩 IAT 到 17 项 kernel32 导入、内嵌 spawn helper blob、代码段重排到 `0x1400`，零 CRT；spawn 全链路由全 IAT 桩在 Linux 上动态验证 |
| 原生 Linux ELF 直译 | 裸 syscall `pipe2`×3 + `fork` + `dup2` + `execve` + `poll` + `wait4`，零 libc；默认目标即产出原生 ELF，`ldd` 不出现 libc |

两侧 helper blob 共用同一组 `MH_IDX_FOREIGN_*` 索引。诊断与退出码归一化、值格式化与解析回填、换行协议、30 秒超时、stderr 回显、大输入临时文件中转都已覆盖。直译后端按代码规模分档：紧凑档间距按目标区分（ELF `0x3F00`、PE `0x2C00`），超过就自动切扩展档（代码搬到堆之后），不再因长链回退 C；见 README「代码规模分档」。

---

## 13. let 变量变换与舍入策略

`let` 是**值转换**：把源槽当前值按规则算出新值，写入目标槽，等价于一条带舍入策略的赋值。语法（`(cmp阈值)` 括号内空白可省略，推荐紧凑写法）：

```text
let a(int) ==> a(double).              // 只改类型
let a(int) ==> b(int).                 // 只改名字
let a(int) ==> b(double).              // 两个都改
let a(double) ==> a(int)(>0.2).        // 十分位 > 2 时入
let a(double) ==> a(int)(>0.06).       // 百分位 > 6 时入
let a(double) ==> a(int)(<0.2).        // 十分位 < 2 时入（字面语义，不做"更合理"纠正）
let a(double) ==> a(int)(>=0.2).       // 等于该数值的也入
```

- **箭头方向**：`<==` 是绑定/赋值，`==>` 在 `let` 里表示"变成"、在 `out` 里表示输出。靠开头词 `let` / `out` 区分。
- **两侧槽都必须 `create` 过**（沿用符号表纪律），查不到报 `E1082`；类型按 `create` 的后置类型精确匹配，同名不同类型互不干扰。
- **只有浮点→整型需要舍入/进位**。整→浮点是加宽，直接转换；整→整、浮→浮是拷贝。自定义进位规则用在别的方向报 `E1086`。
- **默认四舍五入**（half away from zero，负数按绝对值远离零）：不依赖 libm，用 `±0.5` 加向零截断展开，四路径一致。

### 13.1 自定义进位规则

`(cmp阈值)` 不是舍入方向，而是「**入**」的触发条件：条件成立就 +1，否则舍去。`<0.2` 按字面就是"小数很小时反而进位"，与直觉相反但这是明确定义的自定义区间。

**逐位数字比较，不是小数部分整体比较**：N = 阈值的小数位数，d = 末位数字，取源值小数第 N 位数字 `digit_N`，按 `cmp` 与 d 比较。`>0.06` 是 N=2、d=6，看百分位是否 >6（而**不是**拿整个小数部分与 0.06 比，后者在 0.06 上不等价）。

| cmp | 触发进位的条件 | `digit_N == d` 时 |
|-----|----------------|-------------------|
| `>`  | `digit_N > d`  | **回落默认四舍五入** |
| `>=` | `digit_N >= d` | 入 |
| `<`  | `digit_N < d`  | **回落默认四舍五入** |
| `<=` | `digit_N <= d` | 入 |

- 阈值必须写成 `0.d` 或 `0.0d`（小数位全是数字），格式非法报 `E1085`；N 超过 15 位直接报 `E1081`，不静默处理。
- 自定义进位路径遇**负数源值直接报错** `E1080`（不采用 floor / 远离零等任何方案）；默认四舍五入路径不在此限。
- C 回退、ELF 直译、PE 直译、WASM 直译四种路径语义一致：直译后端新增 `mh_round` 内嵌 helper（不链 libc/libm），WASM 侧新增 `WH_ROUND` 字节码 helper（用 `f64.floor` 等指令等价展开，不新增 import）。

### 13.2 空白与边界

括号内空白一律可省略，推荐紧凑写法 `(>0.2)` / `(<0.2)`；早期草稿里的 `( >0.2)` 只是排版留白，两种写法完全等价（词法层跳过空白）。

**本版边界**：LLVM IR 模式不支持 `let` 变换（报 `E1079`），请用默认直译后端或 C 回退；`let` 明确为值转换/拷贝，不是声明层重绑定或实时转换视图。

---

## 14. 关键字一览

| 类别 | 关键字 |
|------|--------|
| 声明/生命周期 | `create` `kill` `remember` `forget` `clean` `live` `die` |
| 输入输出 | `in` `out` `next` `readfile` `writefile` `https_get` `https_post` |
| 控制流 | `if` `else` `for` `while` `break` `continue` `goto`（`-goto`） |
| 函数 | `function` `return` `main` |
| 类型 | `int` `long` `double` `char` `txt` `buf(N)` `box` `struct` `u8`~`u64` `s8`~`s64` |
| 其他 | `len` `maz` `-C++` `-maz` |
| 模块系统 | `import` `as` `pub` `use` `namespace` |
| 错误处理 | `try` `catch` |
| FFI | `extern` |
| 外部运行时编排 / 变换 | `set` `let` `run` |
| 内存管理 | `arena` `arena_alloc` `arena_free` `borrow` `borrow_mut` `drop` |
| 内核/系统 | `asm` `volatile` `static` `atomic_add` `atomic_cmpxchg` `atomic_xchg` `mb` `rmb` `wmb` `read_cr0`~`read_cr4` `write_cr0`~`write_cr4` `rdmsr` `wrmsr` `spinlock` `spin_lock` `spin_unlock` `maz_putchar` |

### 保留字 / 规划中（词法层识别，语法层未实现）

| 类别 | 保留字 | 当前行为 |
|------|--------|----------|
| 规划中 | `generic` | 报 `E1016`「泛型还在规划中」，不会连环报 `E1001` / `E0001` |
| 规划中 | `-set` `-start` `-end` `-wait` `-save` `-discard` | 词法层识别为 `TOK_*`，语法层落到「这句太抽象」`E1001`（裸 `set` 已实现，与 `-set` 前缀族互不冲突） |

> 逐项复核结论（旧文档曾把 `generic` / `live` / `die` / `set` / `start` / `end` / `wait` / `save` / `discard` 一并记为「规划中」）：
>
> | 名字 | 当前状态 | 依据 |
> |---|---|---|
> | `set`（裸关键字） | **已实现** | 外部运行时编排的别名注册 |
> | `let` / `run` | **已实现** | 外部运行时编排与变量变换共用 `let` |
> | `live` / `die` | **已实现** | 声明/生命周期语句，解析层有 `TOK_LIVE` / `TOK_DIE` 分支 |
> | `generic` | 规划中 | 报 `E1016` |
> | `-set` `-start` `-end` `-wait` `-save` `-discard` | 规划中 | 带 `-` 前缀的 `TOK_*`，语法层落 `E1001` |

---

## 15. 诊断码一览

编译期与运行期错误统一走 `E代码 + [行:列]`，不再裸 `exit(1)`。

**稳定诊断契约**：默认文本格式为 `编译器小姐[error][E1090][3:20]: ...`（人格化前缀 + `[severity]` + `[E码]` + `[行:列]` + 消息），`severity` 取 `error` / `warning` / `note`。`--error-format=json` 是显式结构化输出；`--list-error-codes` 与 [`docs/DIAGNOSTICS.md`](DIAGNOSTICS.md) 给出完整稳定 E 码表及逐条文档锚点，凭 E 码即可定位条目。


| 区段 | 覆盖范围 |
|------|----------|
| `E1011`–`E1016` | 借用检查冲突/未释放、泛型规划中（`E1016`） |
| `E1042`–`E1046` | 作用域检查（未声明/重复变量）、函数表/调用 |
| `E1050`–`E1061` | 原子首参须 `&变量`、模块缺失/循环依赖、别名溢出、头文件缺失、ABI 非 C、遍历/生成层漏登记防线（`E1059`/`E1061`）、代码生成阶段收口（`E1045`） |
| `E1070`–`E1079` | 外部运行时编排：别名、值解析/含换行、行数不足、多余行警告、子进程非零退出、路径、通道块非法语句、信任开关、I/O 项声明/箭头、IR 路径明确拒绝 |
| `E1080`–`E1086` | `let` 变换（负数/位数超限/槽未声明/阈值格式/方向非法）与 `buf(N)` 容量非法/超限 |
| `E1087`–`E1089` | `https_*` 禁止长链、编译命令模板非法、编译步骤失败 |
| `E1090`–`E1095` | 语义分析：类型不匹配、实参个数、字段不存在、IR 不支持的类型操作；目标架构不支持（`E1094`）、产物头不符（`E1095`） |
| `E1096` | 标准库/运行时能力目标不支持（编译期专属码，带 `[行:列]` 与替代方案；三态清单见 `docs/STDLIB.md`） |
| `E1097`–`E1098` | 项目清单语法错误 / 路径与语义错误 |
| `E1099` | 内部编译器错误（带断言位置与最小复现提示） |
| `E2001` | 直译后端不支持该构造 → 自动回退 C 工具链 |
| `E3001`–`E3010` | 路径/工具链/内核与 WASM 特权指令边界（`E3010`：freestanding 不能产出伪装的 WASM） |
| `E4001`–`E4003` | 工具链调用失败、clang 缺失等明确诊断 |

常用对照：

| 现象 | 诊断 |
|------|------|
| 别名重复 / 未注册 | `E1070` |
| 值解析失败 / 字符串值含换行 | `E1071` |
| stdout 行数不足 | `E1072` |
| stdout 多余行 | `E1073`（警告） |
| 子进程非零退出 / 启动失败 / 超时 | `E1074` |
| 路径不存在 / 不可执行 / 含危险字符 | `E1075` |
| 通道块里写了 `readfile`/`writefile`/`https_*` | `E1076` |
| 未加 `--allow-runtime` | `E1077` |
| I/O 项未 `create` / 箭头方向错 / 变量形式 `set` 在顶层 | `E1078` |
| IR 路径遇到 `let` 变换或外部运行时 | `E1079` |
| 自定义进位遇负数 | `E1080` |
| 阈值小数位数 > 15 | `E1081` |
| `let` 变换的源/目标槽未 `create` | `E1082` |
| `buf(N)` 容量非法 / 超限 | `E1083` / `E1084` |
| 阈值格式或比较符非法 | `E1085` |
| 自定义进位用在非浮点→整型方向 | `E1086` |
| `https_*` 长链 / 编译模板缺占位符 / 编译失败 | `E1087` / `E1088` / `E1089` |
| 赋值类型不匹配 / 实参个数错 / 字段不存在 | `E1090` / `E1091` / `E1092` |
| 目标架构不支持 / 产物头不符 | `E1094` / `E1095` |

---

## 16. 运行时库

三态标注（原生支持 / 回退 C / 不支持 + 替代方案）与逐 API 载体见 [STDLIB.md](STDLIB.md)（英文 [STDLIB.en.md](STDLIB.en.md)），`mazc --list-stdlib` 输出同一份机器可读清单；`unsupported` 项在直译路径报 `E1096` 且非 0 退出、不产产物。类型化运行时库 `maz_runtime.h` 提供以下 C 接口（编译器在需要时自动调用）：

- **输出**：`maz_print_int/long/double/char/str`、`maz_println`
- **输入**：`maz_scan_int`、`maz_scan_str`
- **字符串**：`maz_str_concat` `maz_str_cmp` `maz_str_len` `maz_substr` `maz_itos` `maz_ltos` `maz_dtos` `maz_atoi` `maz_atod` `maz_sprintf` `maz_str_find/replace/split/trim/starts_with/ends_with`
- **正则**：`maz_regex_match`、`maz_regex_replace`
- **列表**：`maz_box_create/push/at/len/set/pop/clear/free`
- **文件**：`maz_readfile`、`maz_writefile`
- **网络**：`maz_https_get/post`、`maz_htons/htonl/ntohs/ntohl`、`maz_http_parse_request`、`maz_url_encode/decode`、socket/TLS 系列
- **线程**：`maz_thread_create/join/detach`、`maz_mutex_create/lock/unlock/destroy`
- **进程**：`maz_kill_process`、`maz_kill_self`、`maz_foreign_exec`（外部运行时编排）
- **内存**：`maz_free`、`maz_str_assign`

使用网络/正则功能时，链接阶段需要 `libcurl` 与 `OpenSSL` 开发库；关闭 curl（`-DMAZ_ENABLE_CURL=0`）或 Windows MinGW 无开发库时，HTTPS/TLS 系列为桩实现。

---

## 17. 高级特性（实验性）

这些特性已在词法/语法层支持，接口可能随版本调整：

- **内联汇编**：`asm volatile(...)`，用于内核开发
- **原子操作与内存屏障**：`atomic_add` / `atomic_cmpxchg` / `atomic_xchg`、`mb` / `rmb` / `wmb`
  - 首参是**地址**，必须写 `&变量`（如 `atomic_add(&a, 2).`）；写成 `atomic_add(a, 2).` 会在解析期报 `E1050`
  - `spin_lock` / `spin_unlock` 同理；首参按被指向对象的真实宽度做原子操作（`&long` → `long long*`、`&u8` → `uint8_t*`），也接受指针表达式
- **控制寄存器**：`read_cr0`~`read_cr4`、`write_cr0`~`write_cr4`、`rdmsr` / `wrmsr`
- **多核 SMP**：`spinlock`、`spin_lock` / `spin_unlock`
- **内核入口**：`@entry 函数名` 指令；`#[interrupt]` 中断处理函数标记
- **Arena 与借用检查**：`arena A(1024).` 创建；`arena_alloc(A, size)` 按 size 字节推进 bump 指针（可写可不写结尾句号），`arena_free(A).` 释放。size 在 IR 与 C 两条路径都生效，多次 alloc 各自生成独立变量名；Arena 全局状态在程序级发射。**表达式形式** `p(int*) <== arena_alloc(A, 8).` 会返回分配到的指针，可配合 `*(int)(p) <== 42.` 读写
- **模块与 FFI**：`import "mod.txt" as m.` + `use m::add.` 后可直接调 `add(3,4)`（别名在解析后统一重写）；`extern "C" function puts(txt) -> int.` 的参数支持 `名字(类型)` 与只写类型两种形式，声明会登记进函数表；ABI 目前只实现 `"C"`，其它写 `E1060`
- **模块系统**：`import` / `use` / `pub` / `as` 与 `命名空间::成员`；循环依赖/模块缺失走 `E1051` / `E1052`
- **错误处理**：表达式后缀 `?` 传播错误，`try` / `catch` 语句块（这两者不在直译后端支持子集内，会自动回退 C 工具链）
- **诊断体系**：编译期错误统一走 `E代码 + [行:列]`
- **泛型**：`box(T)` 泛型参数可用；独立 `generic` 语句尚未实现

---

## 18. 完整示例

```text
function add(a(int), b(int)) -> int {
    return a + b.
}

main {
    create sum(int), i(int).
    sum(int) <== add(3, 4).
    out ==> "sum = " ==> sum(int) ==> next.

    for (i(int) <== 0, i < 3, i(int) <== i + 1) {
        out ==> i(int) ==> next.
    }

    create arr(box(int)).
    arr.push(10).
    out ==> arr[0] ==> next.

    create s(buf(8)), d(double), r(int).
    s[0] <== 65.
    out ==> s(buf(8)) ==> next.
    d(double) <== 2.5.
    let d(double) ==> r(int).
    out ==> r(int) ==> next.
    let d(double) ==> r(int)(>0.2).
    out ==> r(int) ==> next.
}
```

编译运行：

```bash
./mazc example.txt -o example
./example
```

---

## 19. 文件约定与路径等价

maz **不规定文件后缀，也不要求魔数**：内容优于后缀与魔数，只要满足 maz 语法即可编译。官方推荐 `.txt`，随时随地可打开、跨设备兼容性最好。

产物目标除 `linux-x86_64` / `windows-x86_64` / `wasm32` 外，还有 **`wasm32-wasi`**（别名 `wasi`）：只导入标准 `wasi_snapshot_preview1`，带 `maz_abi` 版本段，用 `tools/maz_wasi_run.js` 运行；语义差异清单见 [WASI.md](WASI.md)。

代码层面同样如此：输入是源码还是已编译目标文件由内容嗅探（ELF/PE/COFF/Mach-O/ar/WASM）决定，不看 `.o`/`.obj` 后缀；UTF-8 BOM 自动跳过；产物格式（ELF/PE/WASM）由 `-o` 后缀或 `--target wasm` 显式指定，与输入后缀无关。例如 `./mazc hello.anything -o hello` 与 `./mazc hello.txt --target wasm -o hello.bin` 都合法。可用 `python3 tools/test_no_suffix_magic.py` 回归验证。

直译后端（ELF / PE / WASM）与 C 回退在以下语义上保持一致：

- `int` 为 32 位有符号，`long` / `u64` / `s64` 为 64 位；
- `double` 输出为定点最多 6 位小数、去尾零（`|v|>1e18` 输出 `inf`，NaN 输出 `nan`）；C 回退字面量用 `%.17g` 发射以保 IEEE754 round-trip；
- 直译后端 ELF/PE 初始预留 32MB（BSS 不占文件空间），S8+ 起可按需 `mmap`/`VirtualAlloc` 增长；WASM 仍是 8MB bump 堆硬上限；溢出或映射失败时安全退化为空串而不崩溃；ELF/PE 侧自 S8 起支持 freelist 复用与基本释放、`out` 链构造走 builder 摊销线性，但通用 `txt` 的 `+` 表达式链仍逐次复制累计 O(n²) 字节，超长拼接建议使用 `box` 或 C 回退；
- 优化档位 `-O0` / `-O1`（默认）/ `-O2` / `-O3` / `-Ofast` 严格等价、不放宽浮点。

---

## 20. 信任程序员模式

默认编译器保留全部护栏（作用域检查、借用检查、路径安全、堆越界保护）。若想按 C 语言「信任程序员」的哲学关闭所有检查，加 `--trust-me`（别名 `--unchecked`）：作用域、借用、路径检查全部放行，堆越界保护也一并关闭（越界回归裸指针未定义行为）。责任由程序员承担，默认行为不受影响。

`--trust-me` **不能替代** `--allow-runtime`：后者是外部运行时编排专属的信任开关。

---

## 21. 内核开发（freestanding）

用 `@entry _start` 指定内核入口，配合 `--freestanding -e _start` 编译为不链接运行时/ libc 的独立 ELF。支持 `asm volatile("...")` 内联汇编、`read_cr0`~`read_cr4` / `write_cr0`~`write_cr4`、`rdmsr` / `wrmsr`、`mb` / `rmb` / `wmb`（不带括号）、`atomic_add` / `atomic_xchg` / `atomic_cmpxchg`、`spin_lock` / `spin_unlock`、`maz_putchar(ch)`（COM1 串口 0x3F8）。`struct` 在栈上分配，不依赖 `malloc`。完整示例见 `examples/kernel.txt`，可用 `python3 tools/test_kernel.py` 一键回归（含 Unicorn 模拟执行验证串口输出）。

注意：

- 内存屏障写作 `mb.` / `rmb.` / `wmb.`（不带括号）；
- 逐字符遍历字符串用 `*(u8)(p)` 按字节解引用（IR 中字符值语义为 32 位，直接 `*p` 会按 4 字节读取）；
- WASM 是沙箱，不支持端口 I/O 与控制寄存器等特权指令，`--freestanding` 不能搭配 `--target wasm` / `.wasm` 输出（报 `E3010`，不会生成伪装的 ELF）；内核的纯计算子集仍可编译为真 WASM，见 `examples/kernel_logic.txt`。

---

## 22. 四路径语义一致性与边界

| 能力 | C 回退 | ELF 直译 | PE 直译 | WASM 直译 |
|------|--------|----------|---------|-----------|
| 基础运算/控制流/函数 | ✅ | ✅ | ✅ | ✅ |
| 六类 I/O 统一语法、长链 | ✅ | ✅ | ✅ | ✅ |
| `create a(int),a(long),a(double)` 复合键 | ✅ | ✅ | ✅ | ✅ |
| `buf(N)` | ✅ | ✅ | ✅ | ✅（线性内存帧） |
| `let` 变换与自定义进位 | ✅ | ✅（`mh_round`） | ✅（`mh_round`） | ✅（`WH_ROUND`） |
| 外部运行时编排 spawn | ✅ | ✅（裸 syscall） | ✅（17 项 IAT） | ❌ 明确排除 |
| `try` / `?` / `extern` / `arena` / 内核语句 | ✅ | E2001 回退 | E2001 回退 | E2001 回退 |
| 标准库 core 层（字符串/容器/IO/数学） | ✅ | ✅（helper） | ✅（helper） | ✅（宿主 import） |
| 标准库 std 层（正则/线程/socket·TLS 等 C 接口） | ✅ | ❌ E1096 + 替代方案 | ❌ E1096 + 替代方案 | ❌ E1096 + 替代方案 |

代码超出紧凑档间距（ELF `0x3F00` / PE `0x2C00`）时自动切到扩展档，由 ELF 第 2 个 `PT_LOAD` / PE 第 3 个 `.text2` 节承载，数据段与堆地址不变，5k 行级程序零依赖直译通过（口径见 README「代码规模分档」与 `test_code_size_limit.py`）。LLVM IR 模式不支持 `buf(N)` 与 `let` 变换。

上表按**原生支持 / 回退 C / 不支持**三态读：✅ 为原生支持，`E2001 回退` 为回退 C（只对合法但未实现的构造），❌ 为不支持且给专属 E 码。三态绑定回归脚本——语义与诊断见 `test_semantic_check.py` / `test_diagnostics.py` / `test_target_dispatch.py`，四路径能力见 `test_io_unified.py` / `test_buf_type.py` / `test_let_transform.py` / `test_same_name_multitype.py`，文档三态断言见 `test_doc_matrix.py`，标准库逐 API 三态与跨后端一致性见 [STDLIB.md](STDLIB.md) / `test_stdlib_matrix.py`。

---

## 23. 项目清单与模块搜索路径

`maz.toml` 是项目清单（极简 TOML 子集），只认 `[package]`（name / version / entry）与 `[modules]`（`paths = ["lib/", "vendor"]` 或 `root = "src"`）两节。`mazc` 从当前目录向上最多 8 层查找，未命中再从第一个输入文件目录向上找；`--manifest <file>` 显式指定，`--no-manifest` 忽略，`--show-manifest` 打印解析结果。

清单中的相对路径按清单所在目录解析，因此 `cd` 到别处用 `mazc proj/src/main.mz` 仍能命中同一份搜索路径；`paths` 项优先于默认路径 `./`、`std/`、`modules/`、`/workspace/`，末尾缺 `/` 会自动补齐。清单语法错报 `E1097`、路径与语义错（`..` 逃逸、空路径、超过 16 项）报 `E1098`，两者都带 `[行:列]` 且不产产物。清单不影响语言本身的语义：类型错误仍报 `E1090`，`--force-c` 也绕不过。

S15 起可用 `mazc build` 单命令构建：`[build]` 节认 `out` / `target` / `opt`，入口取 `[package].entry`，构造与 CLI 完全同形的 argv 走同一驱动；模块经 `import` + `use` 内联 AST，直译后端不经过外部链接器。`maz.lock` 记录清单、入口与递归 `import` 到的模块文件 size 与 FNV-1a 64 哈希，路径相对清单目录，配合 `--locked` 严格复现 / `--update-lock` 刷新；不一致报 `E1098`。4 模块示例见 `examples/demo-project/`。

清单与锁不改变语言语义：类型错误仍报 `E1090`，`--force-c` 也绕不过。S15 没有包管理器与在线 registry，依赖以本地目录离线携带。
