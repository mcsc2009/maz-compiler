# maz 语言语法参考

maz 是一门静态类型的编译型语言，语法风格独特：**每条语句以句号 `.` 结尾**，用箭头表示数据流动方向（`<==` 流入 / `==>` 流出）。本文基于编译器源码（`mazc.c`）与运行时库（`maz_runtime.h`）编写，示例均经过编译器实测验证。

## 目录

- [词法约定](#词法约定)
- [数据类型](#数据类型)
- [变量声明与赋值](#变量声明与赋值)
- [输入输出](#输入输出)
- [表达式与运算符](#表达式与运算符)
- [控制流](#控制流)
- [函数](#函数)
- [列表 box](#列表-box)
- [字符串与文件](#字符串与文件)
- [结构体](#结构体)
- [外部运行时编排](#外部运行时编排)
- [let 变量变换与舍入策略](#let-变量变换与舍入策略)
- [关键字一览](#关键字一览)
- [运行时库](#运行时库)
- [高级特性（实验性）](#高级特性实验性)

## 词法约定

- **语句结束**：每条语句以 `.` 结尾（类似中文句号）。
- **注释**：`// 单行注释`、`/* 多行注释 */`。
- **标识符**：字母或 `_` 开头，可含字母、数字、`_`。
- **数字**：十进制整数/小数，十六进制 `0x` 前缀。
- **字符串**：双引号包裹，支持转义 `\n`、`\t`、`\r`。
- **空白**：空格、换行、制表符均被忽略。

```text
// 这是注释
create x(int).   // 声明并赋值
```

## 数据类型

| 类型 | 说明 |
|------|------|
| `int` | 32 位有符号整数（溢出按 32 位截断，直译后端 / C 回退 / LLVM IR 一致） |
| `long` / `long long` | 64 位整数 |
| `double` | 双精度浮点 |
| `char` | 字符 |
| `txt` | 字符串（文本） |
| `buf(N)` | 固定长度内联字符缓冲区（N 字节，1..4096，初始全 0），类似 C++ 的 `char a[N];` |
| `box` / `box(T)` | 列表（可带元素类型，如 `box(int)`） |
| `u8` `u16` `u32` `u64` | 无符号固定宽度整数 |
| `s8` `s16` `s32` `s64` | 有符号固定宽度整数 |
| `struct` | 结构体 |
| `*` 后缀 | 指针类型 |

类型在变量声明、赋值、函数参数/返回值中以括号后缀的形式出现，例如 `x(int)`、`box(int)`。

## 变量声明与赋值

**声明**用 `create`，可一次声明多个变量，用逗号分隔，每个变量后可带类型后缀：

```text
create a(int), b(int), name(txt).
```

**赋值**用 `<==`，赋值时变量必须带类型后缀（同名可绑定不同类型）：

```text
a(int) <== 10.
name(txt) <== "hello".
```

> 注意：`=` 不是赋值运算符，赋值只能用 `<==`。
> P5 起原生 ELF/PE 直译后端（`nc_*`/`ng_*` 路径）按 `(name, type)` 复合键分配栈槽，
> 与 C 回退路径的 `scope_lookup` 语义一致：`create a(int),a(long),a(double).` 三个值互不覆盖。

**表达式位置也能带类型后置**：`name(type)` 不只能写在 `create` / 赋值左值 / I/O 项里，
右值位置（赋值右值、索引赋值右值、字段赋值右值、一般表达式）同样可以写，用来在同名
不同类型变量中精确点名：

```text
create b(box), s(int), s(long long).
s(int) <== 7.
s(long long) <== 99.
b.push(0).
b[0] <== s(int).          // 精确取 s(int)
out ==> b[0] ==> next.     // 7
```

裸 `s` 仍按既有隐式消歧规则（符号表头插顺序，最后一个同名项优先），`long long` 这类
双词类型后缀同样可用。解析层把它识别为**类型化变量引用**而非函数调用，因此不会与
`f(int)` 形式的实参语法冲突（实参位置本来也不接受类型关键字）。

> 实现约束：赋值等使用点的「目标类型提示」（例如 box 元素按 i64 存储、字段按定义
> 类型存储）记录在表达式的 `coerce_type` 上，**不覆盖** `value_type`。`value_type`
> 始终是变量的真实推断类型，是 `(name, type)` 复合键的退化依据；生成层通过
> `nc_expr_type()` 在需要时读取目标类型。混用两者会让 `nl_find_ident()` 拿目标类型
> 去查声明类型的槽，落空报「变量未登记」。

**生命周期命令**：

```text
kill a.          // 释放变量 a
kill -maz.       // 终止当前程序
remember a.      // 标记保留
forget a.        // 取消保留
clean a.         // 清理
```

**索引与指针赋值**：

```text
arr[0] <== 5.    // 列表下标赋值（<==）
*ptr <== 100.    // 解引用赋值
```

**标签与跳转**：标签写作 `名称:.`，跳转用 `-goto 名称.`：

```text
-goto skip.
out ==> "不会输出".
skip:.
out ==> "跳转到这里".
```

## 输入输出

`in` / `out` / `readfile` / `writefile` / `https_get` / `https_post` 六类语句共用一套
「箭头 + 项链」语法，全局一致：

- **变量项一律带类型后置**，写成 `name(type)`，如 `out ==> a(int).`、`in <== n(int).`；
  字符串/数字字面量与一般表达式（如 `arr[0]`、`p.x`、`a + b`）照旧作项，不带后缀。
- **方向严格**：流入侧（`in` / `readfile` / `https_*`）只接受 `<==`，
  流出侧（`out` / `writefile`）只接受 `==>`，链内不混用其他箭头。
- **链可以很长**，不限项数，用同一种箭头串联；`readfile` / `https_*` 的长链是
  同一份读入内容依次赋给链上每个变量，`writefile` 长链是依次写入各项（与 `out` 一致）。
- **`next` 是唯一例外**：它只是告诉输出换行的控制项，不算类型、不带类型后置，
  只出现在 `==>` 链里；每条语句仍以句点 `.` 结尾。
- 路径/URL 字符串是语句自身的参数，不算 I/O 项。

**输出**用 `out ==>`：

```text
out ==> "结果: " ==> 42 ==> next.
```

**输入**用 `in <==` 读取到类型化变量（长链按顺序各读一次）：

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

**HTTPS 请求**（需要 libcurl）：

```text
create body(txt).
https_get "https://example.com" <== body(txt).
https_post "https://example.com" <== body(txt).
```

## 表达式与运算符

| 类别 | 运算符 |
|------|--------|
| 算术 | `+` `-` `*` `/` `%` |
| 比较 | `==` `!=` `>` `<` `>=` `<=` |
| 位运算 | `&` `\|` `^` `~` `<<` `>>` |
| 逻辑 | `!` |
| 其他 | `len(x)` 求长度、`&x` 取地址、`*x` 解引用、`?` 错误传播 |

表达式可作为输出项、赋值右值、函数实参、控制流条件。

## 控制流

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

## 函数

函数用 `function` 定义，返回类型用 `->` 标注，用 `return` 返回（以 `.` 结尾）：

```text
function add(a(int), b(int)) -> int {
    return a + b.
}
```

调用：`add(3, 4).` 或作为表达式 `sum(int) <== add(3, 4).`

**主函数**用 `main { ... }`（无需参数和返回类型）。程序通常从 `main` 开始执行，可省略 `main` 直接写顶层语句。

## 列表 box

`box` 是动态列表，元素以 64 位整数存储（整数值或 64 位指针）。

```text
create arr(box(int)).
arr.push(10).
out ==> arr[0] ==> len(arr).
```

列表方法：`push`、`pop`、`clear`（方法调用语法 `arr.push(值).`）。

**下标赋值** `arr[i] <== 值.` 会自动扩容：`i` 超出当前长度时按 2 的幂扩展容量，
中间位置补 0，长度变为 `i+1`；负索引安全忽略。因此空列表上直接 `arr[0] <== 7.`
也能生效。C 回退与 ELF / PE / WASM 直译三目标语义一致（直译侧由内嵌
`mh_box_set` helper 完成，bump 堆不能 realloc，扩容时另分配并拷贝）。

## 字符缓冲区 buf(N)

`buf(N)` 是**固定长度、内联存储**的字符缓冲区，相当于 C++ 的 `char a[N];`，
与 `txt`（堆上 `ptr+len` 双槽的动态字符串）、标量 `char`（8 位整数）都不同。
N 必须是十进制正整数常量，取值 1..4096（非法报 `E1083`，超限报 `E1084`）。

```text
create s(buf(16)).
s[0] <== 65.
s[1] <== 66.
out ==> s(buf(16)) ==> next.        // 整体按 C 字符串输出: AB
out ==> s[0] ==> "," ==> len(s) ==> next.   // 65,16
```

- 声明时整块清零，保证 NUL 结尾；`len(s)` 返回容量 N。
- 下标读写是**字节级**：写入取表达式低 8 位，读出零扩展为整数。
  C 回退侧带边界检查且保留末字节为 NUL；直译后端按下标直接寻址，越界由程序员负责
  （`--trust-me` 不改变这一点）。
- 整体输出扫描到第一个 NUL 或容量上限为止，然后按字符串打印。
- `buf` 在 C 回退、ELF 直译、PE 直译、WASM 直译四种路径语义一致；WASM 侧因其为
  内联数组而启用线性内存帧（帧内 `ceil(N/8)*8` 字节）。

**本版边界**：`buf` 不支持整体赋值、字符串拼接、函数参数/返回值、struct 字段、
I/O 流入链（这些位置请继续用 `txt`）；LLVM IR 模式不支持 `buf`，请用默认直译
后端或 C 回退。旧版 `docx` 只是 `txt` 的别名，已移除。

## 字符串与文件

`txt` 为字符串类型，支持拼接、比较、索引、长度等。运行时提供丰富的字符串函数（见[运行时库](#运行时库)），例如 `maz_str_concat`、`maz_str_find`、`maz_str_split`、`maz_sprintf` 等。

文件读写见[输入输出](#输入输出)一节的 `readfile` / `writefile`。

## 结构体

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

## 外部运行时编排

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

- **`set 别名 <== ("解释器路径").`**：注册一个运行时别名，绑定可执行文件绝对路径。别名重复给 `E1070`，路径不存在/不可执行给 `E1075`。
- **`let 别名 run ("脚本路径") { ... }`**：按别名 spawn 进程并加载脚本，外层 `}` 后**不跟句点**。别名未注册给 `E1070`，脚本路径不存在给 `E1075`。
- **路径也可以来自运行期输入**（解决开发机与用户机路径不一致）：括号内除了字符串字面量，还可写 `名字(txt)` 类型化变量项，两种形式并存、`set` 与 `let ... run` 同理同改。括号内是**文件路径文本**，不是代码文本：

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
  - 变量值编译期拿不到，原本的编译期路径审计够不着，因此**运行期审计是硬要求**：`maz_foreign_exec` 入口会做 `access(X_OK)` / `GetFileAttributes` + 危险字符检查，失败打 `E1075 + [行:列]` 且退出码非 0，不会"用户随便输个路径就 exec 任意文件"。字面量形式仍保留编译期审计。
- **路径按运行目标机解释**：`set` 里的解释器路径、`let ... run` 里的脚本路径都按**产物实际运行的那台机器**的文件系统解释，编译器不做跨平台路径改写（不把 `/usr/bin/python3` 换成 `C:\Python\python.exe`，也不做盘符/分隔符转换）。因此同一份源码交叉编译到 Windows 时，路径该写 Windows 的形式；用 `name(txt)` 变量形式让用户在运行期自己输入，正是为了跨机器不写死。
- **花括号内是子进程 stdin/stdout 通道**，天然只收 `in` / `out`：`out ==> v(type).` 把 maz 值写入子进程 stdin，`in <== a(int) <== b(txt).` 从其 stdout 读回并按类型回填。`readfile` / `writefile` / `https_*` 是别处用的文件/网络 I/O，写进通道块即 `E1076`。
- **语法统一，场所分工**：块内 `in`/`out` 与块外共用同一套项规定（变量带类型后置、方向严格、允许长链、`next` 例外、句点结尾，见[输入输出](#输入输出)）；差别只在生成阶段把 I/O 另一端从控制台/键盘换成子进程管道。
- **传值协议**：一行一值（换行分隔，空格是值内普通字符）；`out` 链每项各占一行，`in` 链每变量各消费一行，按顺序一一对应。`next` 在块内是 no-op（换行由协议保证），字符串值内含 `\n` 会破坏协议并报 `E1071`。行尾兼容 `\r\n`，空行忽略但不占值。
- **时序**：先全写再全读（写完所有 `out` → 关 stdin → 等子进程退出 → 读 stdout → 解析回填）。子进程契约是「读完 stdin 后才输出」，输入超阈值改用临时文件中转，避免大输入时管道死锁。
- **信任开关**：`set` + `let ... run` 等价于源码内嵌命令执行，必须显式加 `--allow-runtime`；`--trust-me` 不替代（报 `E1077`）。路径还须通过存在性/危险字符审计。
- **`let` 消歧**：`let` 后跟一个 `create` 过的类型化变量且句点结尾 → 变量变换（见[let 变量变换与舍入策略](#let-变量变换与舍入策略)）；后跟运行时别名且以 `}` 收尾 → 外部运行时。两者共用一个关键字，解析层按此判据分派。
- **WASM 不参与**：这个功能要 spawn 进程，WASM 沙箱干不了，`--target wasm` 会明确拒绝，不会产生 `.wasm`、不新增 import。
- 诊断码：`E1070` 别名、`E1071` 值解析/含换行、`E1072` 行数不足、`E1073` 多余行（警告）、`E1074` 子进程非零退出、`E1075` 路径、`E1076` 通道块非法语句、`E1077` 信任开关、`E1078` I/O 项声明/箭头、`E1079` 预留。

> 当前进度：前端语法、AST、诊断、**运行期核心**、**运行期路径变量**、**原生 PE 直译（P3）**、**原生 ELF 直译（P4）**与**直译后端同名多类型（P5）**均已实现。
> 三条路径并存：C 工具链回退（`--force-c`，Linux 与 MinGW 交叉产物）、**原生 Windows PE 直译**（扩 IAT 到 15 项 kernel32 导入、内嵌 helper blob、代码段重排到 0x1400，零 CRT）、**原生 Linux ELF 直译**（内嵌 syscall 版 helper blob，零 libc、零外部工具链）。
> 两者都由 `maz_foreign_exec` / `mh_foreign_exec` 完成 spawn / 双管道 / 先全写再全读 / 退出码归一化，按类型格式化与解析回填。
> WASM 明确排除。ELF 直译 syscall 路径（P4）已接入：默认目标即产出原生 ELF，
> `ldd` 不出现 libc；`--force-c` 可显式改走 C 工具链回退。
> PE 的 `mh_foreign_*` 解析 helper 机器码已在 Linux 上原样 mmap 实跑验证，
> spawn 全程动态执行需 wine（沙箱暂无，回归脚本记为 SKIP）。
> 直译后端的代码段上限按目标区分（ELF 0x3F00、PE 0x2C00），过长链会回退 C。

## let 变量变换与舍入策略

`let` 是**值转换**：把源槽当前值按规则算出新值，写入目标槽，等价于一条带舍入策略的赋值。
语法（`(cmp阈值)` 括号内空白可省略，推荐紧凑写法）：

```text
let a(int) ==> a(double).              // 只改类型
let a(int) ==> b(int).                 // 只改名字
let a(int) ==> b(double).              // 两个都改
let a(double) ==> a(int)(>0.2).        // 十分位 > 2 时入
let a(double) ==> a(int)(>0.06).       // 百分位 > 6 时入
let a(double) ==> a(int)(<0.2).        // 十分位 < 2 时入 (字面语义, 不做"更合理"纠正)
let a(double) ==> a(int)(>=0.2).       // 等于该数值的也入
```

- **箭头方向**：`<==` 是绑定/赋值，`==>` 在 `let` 里表示"变成"、在 `out` 里表示输出。
  靠开头词 `let` / `out` 区分，别和 `out ==> ...` 混。
- **两侧槽都必须 `create` 过**（沿用符号表纪律），查不到报 `E1082`；类型按
  `create` 的后置类型精确匹配，同名不同类型互不干扰。
- **只有浮点→整型需要舍入/进位**。整→浮点是加宽，直接转换；整→整、浮→浮是拷贝。
  自定义进位规则用在别的方向报 `E1086`。
- **默认四舍五入**（half away from zero，负数按绝对值远离零）：不依赖 libm，
  用 `±0.5` 加向零截断展开，四路径一致。

### 自定义进位规则

`(cmp阈值)` 不是舍入方向，而是「**入**」的触发条件：条件成立就 +1，否则舍去。
`<0.2` 按字面就是"小数很小时反而进位"，与直觉相反但这是明确定义的自定义区间。

**逐位数字比较，不是小数部分整体比较**：N = 阈值的小数位数，d = 末位数字，
取源值小数第 N 位数字 `digit_N`，按 `cmp` 与 d 比较。`>0.06` 是 N=2、d=6，
看百分位是否 >6（而**不是**拿整个小数部分与 0.06 比，后者在 0.06 上不等价）。

| cmp | 触发进位的条件 | `digit_N == d` 时 |
|-----|----------------|-------------------|
| `>`  | `digit_N > d`  | **回落默认四舍五入** |
| `>=` | `digit_N >= d` | 入 |
| `<`  | `digit_N < d`  | **回落默认四舍五入** |
| `<=` | `digit_N <= d` | 入 |

- 阈值必须写成 `0.d` 或 `0.0d`（小数位全是数字），格式非法报 `E1085`；
  N 超过 15 位直接报 `E1081`，不静默处理。
- 自定义进位路径遇**负数源值直接报错** `E1080`（不采用 floor / 远离零等任何方案）；
  默认四舍五入路径不在此限。
- C 回退、ELF 直译、PE 直译、WASM 直译四种路径语义一致：直译后端新增
  `mh_round` 内嵌 helper（不链 libc/libm），WASM 侧新增 `WH_ROUND` 字节码 helper
  （用 `f64.floor` / `f64.nearest` 等价展开，不新增 import）。

**本版边界**：LLVM IR 模式不支持 `let` 变换（报 `E1079`），请用默认直译后端或 C 回退；
`let` 明确为值转换/拷贝，不是声明层重绑定或实时转换视图。
诊断码：`E1080` 负数、`E1081` 位数超限、`E1082` 槽未声明、`E1085` 阈值格式/
比较符、`E1086` 方向非法。

## 关键字一览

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
| 外部运行时编排 | `set` `let` `run` |
| 内存管理 | `arena` `arena_alloc` `arena_free` `borrow` `borrow_mut` `drop` |
| 内核/系统 | `asm` `volatile` `static` `atomic_add` `atomic_cmpxchg` `atomic_xchg` `mb` `rmb` `wmb` `read_cr0`~`read_cr4` `write_cr0`~`write_cr4` `rdmsr` `wrmsr` `spinlock` `spin_lock` `spin_unlock` `maz_putchar` |

### 保留字 / 规划中（词法层识别，语法层未实现）

| 类别 | 保留字 | 当前行为 |
|------|--------|----------|
| 规划中 | `generic` | 报 `E1016`「泛型还在规划中」，不会连环报 `E1001` / `E0001` |
| 规划中 | `-set` `-start` `-end` `-wait` `-save` `-discard` | 词法层识别为 `TOK_*`，语法层落到「这句太抽象」`E1001`（裸 `set` 已实现，见[外部运行时编排](#外部运行时编排)，与 `-set` 前缀族互不冲突） |

> 这些名字只在枚举与关键字表里占位，**不要当成可用语法**；其余上表关键字均有对应的解析与代码生成路径。
>
> **逐项复核结论**（旧文档曾把 `generic` / `live` / `die` / `set` / `start` / `end` / `wait` / `save` / `discard` 一并记为「规划中」，现按实际解析与生成路径拆开）：
>
> | 名字 | 当前状态 | 依据 |
> |---|---|---|
> | `set`（裸关键字） | **已实现** | 外部运行时编排的别名注册，见[外部运行时编排](#外部运行时编排) |
> | `live` / `die` | **已实现** | 声明/生命周期语句，解析层有 `TOK_LIVE` / `TOK_DIE` 分支 |
> | `generic` | 规划中 | 报 `E1016` |
> | `-set` `-start` `-end` `-wait` `-save` `-discard` | 规划中 | 词法层识别为带 `-` 前缀的 `TOK_*`，语法层落 `E1001`；与裸 `set` 互不冲突 |
>
> 即：`set` / `let` / `run` 已进关键字一览的「外部运行时编排」行，`-set` 前缀族仍留在「规划中」表，两者不混。

## 运行时库

类型化运行时库 `maz_runtime.h` 提供以下 C 接口（编译器在需要时自动调用）：

- **输出**：`maz_print_int/long/double/char/str`、`maz_println`
- **输入**：`maz_scan_int`、`maz_scan_str`
- **字符串**：`maz_str_concat` `maz_str_cmp` `maz_str_len` `maz_substr` `maz_itos` `maz_ltos` `maz_dtos` `maz_atoi` `maz_atod` `maz_sprintf` `maz_str_find/replace/split/trim/starts_with/ends_with`
- **正则**：`maz_regex_match`、`maz_regex_replace`
- **列表**：`maz_box_create/push/at/len/set/pop/clear/free`
- **文件**：`maz_readfile`、`maz_writefile`
- **网络**：`maz_https_get/post`、`maz_htons/htonl/ntohs/ntohl`、`maz_http_parse_request`、`maz_url_encode/decode`、socket/TLS 系列
- **线程**：`maz_thread_create/join/detach`、`maz_mutex_create/lock/unlock/destroy`
- **进程**：`maz_kill_process`、`maz_kill_self`
- **内存**：`maz_free`、`maz_str_assign`

使用网络/正则功能时，链接阶段需要 `libcurl` 与 `OpenSSL` 开发库。

## 高级特性（实验性）

这些特性已在词法/语法层支持，接口可能随版本调整：

- **内联汇编**：`asm volatile(...)`，用于内核开发
- **原子操作与内存屏障**：`atomic_add` / `atomic_cmpxchg` / `atomic_xchg`、`mb` / `rmb` / `wmb`
  - 首参是**地址**，必须写 `&变量`（如 `atomic_add(&a, 2).`）；写成 `atomic_add(a, 2).` 会在解析期报 `E1050`，避免把变量值当地址解引用导致 segfault
  - `spin_lock` / `spin_unlock` 同理：`spin_lock(&mylock).`，`spin_unlock(&mylock).`
- **控制寄存器**：`read_cr0`~`read_cr4`、`write_cr0`~`write_cr4`、`rdmsr` / `wrmsr`
- **多核 SMP**：`spinlock`、`spin_lock` / `spin_unlock`
- **内核入口**：`@entry 函数名` 指令；`#[interrupt]` 中断处理函数标记
- **Arena 与借用检查**：`arena A(1024).` 创建；`arena_alloc(A, size)` 按 `size` 字节推进 bump 指针（可写可不写结尾句号），`arena_free(A).` 释放。size 在 IR 与 C 两条路径都生效，多次 alloc 各自生成独立变量名；Arena 全局状态在程序级发射。**表达式形式** `p(int*) <== arena_alloc(A, 8).` 会返回分配到的指针，可配合 `*(int)(p) <== 42.` 读写
- **原子/自旋锁**：首参按被指向对象的真实宽度做原子操作（`&long` → `long long*`、`&u8` → `uint8_t*`），也接受指针表达式；值语义首参报 `E1050`
- **模块与 FFI**：`import "mod.txt" as m.` + `use m::add.` 后可直接调 `add(3,4)`（别名在解析后统一重写，作用域检查与各后端看到同一符号）；`extern "C" function puts(txt) -> int.` 的参数支持 `名字(类型)` 与只写类型两种形式，声明会登记进函数表；ABI 目前只实现 `"C"`，其它写 `E1060`
- **模块系统**：`import` / `use` / `pub` / `as` 与 `命名空间::成员`
- **错误处理**：表达式后缀 `?` 传播错误，`try` / `catch` 语句块（这两者不在直译后端支持子集内，会自动回退 C 工具链，详见 README「直译后端边界」）
- **诊断体系**：编译期错误统一走 `E代码 + [行:列]`；借用冲突（`E1012`/`E1014`/`E1015`）、导出/别名溢出（`E1056`/`E1057`/`E1055`）、头文件缺失（`E1058`）、模块缺失/循环依赖（`E1052`/`E1051`）都不再裸 `exit(1)`
- **泛型**：`box(T)` 泛型参数可用；独立 `generic` 语句尚未实现（见上表保留字）

## 完整示例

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
}
```

编译运行：

```bash
./mazc example.txt -o example
./example
```

## 文件约定与路径等价

maz **不规定文件后缀，也不要求魔数**：内容优于后缀与魔数，只要满足 maz 语法即可编译，后缀只是给人类看的，魔数只是给电脑看的。官方推荐 `.txt`，随时随地可打开、跨设备兼容性最好。

代码层面同样如此：输入是源码还是已编译目标文件由内容嗅探（ELF/PE/COFF/Mach-O/ar/WASM）决定，不看 `.o`/`.obj` 后缀；UTF-8 BOM 自动跳过；产物格式（ELF/PE/WASM）由 `-o` 后缀或 `--target wasm` 显式指定，与输入后缀无关。例如 `./mazc hello.anything -o hello` 与 `./mazc hello.txt --target wasm -o hello.bin` 都合法。可用 `python3 tools/test_no_suffix_magic.py` 回归验证。

直译后端（ELF / PE / WASM）与 C 回退在以下语义上保持一致：

- `int` 为 32 位有符号，`long` / `u64` / `s64` 为 64 位；
- `double` 输出为定点最多 6 位小数、去尾零（`|v|>1e18` 输出 `inf`，NaN 输出 `nan`）；
- 直译后端堆上限为 32MB（ELF/PE，BSS 不占文件空间）/ 8MB（WASM），越界时安全退化为空串而不崩溃；字符串拼接逐次复制累计 O(n²) 字节，超长拼接建议使用 `box` 或 C 回退。

### 信任程序员模式

默认编译器保留全部护栏（作用域检查、借用检查、路径安全、堆越界保护）。若想按 C 语言「信任程序员」的哲学关闭所有检查，加 `--trust-me`（别名 `--unchecked`）：作用域、借用、路径检查全部放行，堆越界保护也一并关闭（越界回归裸指针未定义行为）。责任由程序员承担，默认行为不受影响。

### 内核开发（freestanding）

用 `@entry _start` 指定内核入口，配合 `--freestanding -e _start` 编译为不链接运行时/ libc 的独立 ELF。支持 `asm volatile("...")` 内联汇编、`read_cr0`~`read_cr4` / `write_cr0`~`write_cr4`、`rdmsr` / `wrmsr`、`mb` / `rmb` / `wmb`（无括号）、`atomic_add` / `atomic_xchg` / `atomic_cmpxchg`、`spin_lock` / `spin_unlock`、`maz_putchar(ch)`（COM1 串口 0x3F8）。`struct` 在栈上分配，不依赖 `malloc`。完整示例见 `examples/kernel.txt`，可用 `python3 tools/test_kernel.py` 一键回归（含 Unicorn 模拟执行验证串口输出）。

注意：

- 内存屏障写作 `mb.` / `rmb.` / `wmb.`（不带括号）；
- 逐字符遍历字符串用 `*(u8)(p)` 按字节解引用（IR 中字符值语义为 32 位，直接 `*p` 会按 4 字节读取）；
- WASM 是沙箱，不支持端口 I/O 与控制寄存器等特权指令，`--freestanding` 不能搭配 `--target wasm` / `.wasm` 输出（报 `E3010`，不会生成伪装的 ELF）；内核的纯计算子集仍可编译为真 WASM，见 `examples/kernel_logic.txt`。
