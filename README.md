# maz — 带图形界面的跨平台编译型语言

**maz** 是一门实验性的静态类型编译语言，配套一个用 Dear ImGui 制作的图形界面 IDE（`mazc_gui`）。编译器前端完成词法/语法分析与类型推断，**主力后端为零依赖直译后端**，可直接生成 Linux ELF、Windows PE（.exe）与 WebAssembly（.wasm）；LLVM IR / 目标文件 / C 转译作为备选。项目使用 **Apache-2.0** 许可。

> 语言语法详见 [docs/LANGUAGE.md](docs/LANGUAGE.md)；Windows 为次要平台，构建细节见 [README_Windows.md](README_Windows.md)。项目以 **Linux 为主要目标平台**，Windows 为次要兼容平台。

## 特性

### 直译后端 (主力, v2.0 新增)

mazc 内置了**零依赖的直接代码生成后端**, 不再需要 gcc/LLVM 等外部工具链:

| 目标 | 说明 |
|------|------|
| 原生机器码 | maz → x86-64 机器码 → 直接产出 Linux ELF 或 Windows PE (.exe) |
| WebAssembly | maz → WASM 二进制, 浏览器/任何 WASM 运行时可直接执行 |

- GUI 默认使用「原生机器码」与「WebAssembly」模式, 开箱即用零依赖
- 支持子集: int/long 算术、比较、赋值、if/else、while、for、break/continue、
  自定义函数 (整数参数/返回值)、main、六类 I/O 语句 (变量项带类型后置、长链、next 例外)、
  **位运算** (`&` `|` `^` `<<` `>>` `~`, 含负数算术右移)、
  **逻辑运算** (`&&` `||`, 短路求值)、
  **固定宽度整数** (`u8~u64` / `s8~s64` / `char`, 按位宽截断与符号扩展)、
  **txt 字符串变量** (字面量赋值与 `out` 输出); 原生模式另支持 -goto/标签
  - **浮点 `double`**：IEEE754 双精度四则、整数/浮点混合运算自动提升、浮点比较与 `out` 输出
  - **数组 `box`**：`create x(box(int))`、`push`/`pop`/`len`/下标读写、动态扩容
  - **字符串增强**：拼接 (`+`)、比较 (`==` `!=` `<` `>` `<=` `>=`)、`len`、`s[i]` 下标读写
  - **指针**：取地址 `&x`、解引用 `*p` 与解引用赋值 (ELF/PE/WASM 三目标均原生支持, 可作函数参数传递)
  - **类型化函数 ABI**：`double`/`txt`/`box`/指针参数与返回值按类型传递 (字符串占 ptr+len 双槽)
  - **输入与文件 I/O**：`in <== x(int)`、`readfile "path" <== s(txt)`、`writefile "path" ==> expr`（六类 I/O 语句变量项一律带类型后置、方向严格、允许长链；按目标类型读整数/整行字符串；ELF 用 Linux syscall、Windows PE 直调 kernel32 Win32 API、WASM 用宿主 import，三目标均零外部依赖；`writefile` 长链由 helper 的「链首截断 + 逐项追加」原生完成，不回退 C；Windows 无需 Wine / C 工具链）
  - 注：返回字符串的函数暂走 C 工具链 (多值返回); `-goto`/标签仅 ELF/PE 支持
- 遇到后端暂不支持的构造时**自动回退**到 C 工具链模式 (备选), 保证兼容性
- LLVM IR / OBJ / C 模式保留为备选 (需 clang/gcc)

#### 直译后端边界 (逐项标注)

主力后端只覆盖上表列出的子集; 除表内标注「原生支持」的项外, 下列构造会打印 `[E2001][行:列]` 并回退到 C 工具链 (`--force-c` 可强制走该路径):

| 构造 | 直译后端 | 回退后 |
|------|----------|--------|
| `?` 错误传播、`try` / `catch` | 不支持 | C 工具链 (`E2001`) |
| `https_get` / `https_post`、正则、socket/TLS、多线程 | 不支持 | C 工具链 + 运行时库 |
| `extern "C" function ...` FFI 声明与调用 | 不支持 | C 工具链 (声明进函数表, IR/C 发 declare) |
| `arena` / `arena_alloc` / `arena_free`、`borrow` / `drop` | 不支持 | C 工具链 (IR 路径亦可用, 见下)；表达式形式 `arena_alloc(A, size)` 返回分配指针 |
| `atomic_add` / `atomic_xchg` / `spin_lock` / `mb` 等内核语句 | 不支持 | C 工具链; 首参必须 `&变量`, 否则解析期报 `E1050` |
| 内联汇编、控制寄存器读写、`@entry` / freestanding 内核 | 不支持 | LLVM IR / C 路径 (依赖 clang) |
| 多文件编译链接、返回字符串的函数、含 `txt`/嵌套字段的 struct | 不支持 | 多文件走 IR→.o→链接; 其余回退 C |
| `set` / `let ... run` 外部运行时编排 | **Windows PE 原生支持**（P3：扩 IAT 到 15 项 kernel32、零 CRT；spawn 全链路由全 IAT 桩在 Linux 上动态验证）；**Linux ELF 原生支持**（P4：裸 syscall `pipe2`/`fork`/`execve`/`wait4`、零 libc）；C 工具链回退仍保留（`--force-c`） | **WASM 明确排除** (沙箱无法 spawn 进程) |
| `create a(int),a(long),a(double).` 同名多类型变量 | **原生支持**（P5：局部变量表改 `(name, type)` 复合键，各占独立栈槽、互不覆盖；WASM `nw_*` locals 同等复合键，A10 矩阵含 A） | C 回退路径同样按复合键消歧 |
| 代码超过代码段物理上限（ELF 0x3F00 / PE 0x2C00） | 不支持（长链等大代码量场景） | C 工具链 (`E2001`) |
| `buf(N)` 字符缓冲区 | **原生支持**（C 回退 / ELF / PE / WASM 四路径一致，内联 N 字节，下标字节读写、整体按 C 字符串输出、`len` 返回容量） | LLVM IR 模式不支持；整体赋值/拼接/函数参数/struct 字段请用 `txt` |

`https_get` 相关的运行时桩: 编译时若关闭 curl (`-DMAZ_ENABLE_CURL=0`, 或 Windows MinGW 无 libcurl/OpenSSL 开发库), `maz_https_get/post` 与 TLS 系列是**桩实现**——只返回空值/错误码而不真正发请求; 需要真发请求请在 Linux 上带 curl/OpenSSL 开发库构建运行时库 (`libcurl4-openssl-dev`)。

### 其他特性

- **中文风格语法**：语句以句号 `.` 结尾，箭头 `<==` 表示赋值/输入、`==>` 表示输出，例如 `out ==> "你好".`；多个输出项之间也用 `==>` 连接，变量项带类型后置，如 `out ==> a(int) ==> b(int).`；`in` / `out` / `readfile` / `writefile` / `https_*` 六类共用这套规定。右值/一般表达式位置同样支持 `name(type)` 精确点名同名不同类型变量（P5 复合键），使用点的目标类型提示与真实推断类型分离记录，详见 [docs/LANGUAGE.md](docs/LANGUAGE.md)
- **静态类型推断**：标量运算直接生成 IR，字符串/列表/I/O 走类型化运行时库
- **丰富类型**：`int` `long` `double` `char` `txt` `buf(N)` `box`，以及 `u8`~`u64` / `s8`~`s64` 固定宽度整数、`struct`、指针
- **多后端**：LLVM IR（`.ll`）、目标文件（`.o`）、C 代码转译、可执行文件，支持多文件编译链接与交叉编译（`--target`）
- **标准库**：字符串处理、正则、HTTP/HTTPS、socket/TLS、多线程、文件 I/O
- **系统级能力**：内联汇编、原子操作、内存屏障、控制寄存器读写、spinlock、`@entry` 内核入口等（实验性；原子/spinlock 首参须写 `&变量`）
- **图形 IDE**：基于 GLFW + Dear ImGui，内置文件浏览器、编译输出面板、EXE/IR/OBJ 三种编译模式
- **跨平台**：Windows（MinGW-w64 / g++）与 Linux（gcc/g++）均可构建
- **外部运行时编排（已实现）**：`set 别名 <== ("解释器路径").` 注册解释器，`let 别名 run ("脚本.py"){ ... }` 通过 stdin/stdout 通道双向传值，块内 `out` 写子进程 stdin、`in` 从其 stdout 按类型回填；一行一值、换行分隔、先全写再全读。等价于源码内嵌命令执行，**必须显式加 `--allow-runtime`**（`--trust-me` 不替代，报 `E1077`），路径还要过存在性/危险字符审计。花括号内只收 `in`/`out`，块内块外共用同一套 I/O 语法。`--target wasm` 会明确拒绝该功能。详见 [docs/LANGUAGE.md](docs/LANGUAGE.md)。路径也可写成 `set Python <== (address(txt)).` / `let Python run (code(txt)) { ... }`，由 `in <== address(txt).` 等在运行期决定（解决开发机与用户机路径不一致）；括号内是**文件路径文本**，字面量硬编码与类型化变量项两种形式并存，变量形式别名跨函数不可见。编译期拿不到变量值，故 `maz_foreign_exec` 入口有等价运行期路径审计（危险字符 + 存在性/可执行性，失败 `E1075`），字面量形式仍走编译期审计。**路径按运行目标机解释**：`set` / `let ... run` 里的路径按产物实际运行的那台机器的文件系统解释，编译器不做跨平台路径改写（E09）；跨机器部署请用 `name(txt)` 变量形式让用户在运行期输入。**当前阶段**：三条路径并存——C 工具链回退（`--force-c` 可强制）、原生 Windows PE 直译（P3）、原生 Linux ELF 直译（P4）；直译后端的局部变量表已改复合键 `(name, type)`（P5），`create a(int),a(long),a(double).` 同名不同类型各占独立栈槽、互不覆盖。ELF 侧用 `pipe2`×3 + `fork` + `dup2` + `execve` + `poll` + `wait4` 的裸 syscall 序列实现 spawn/双管道/超时/退出码归一化，`ldd` 不出现 libc；两侧 helper blob 共用同一组 `MH_IDX_FOREIGN_*` 索引。Linux 真跑通值往返、换行协议、诊断与 §9 运行期路径审计；Windows 侧 PE 无 wine，spawn 全程动态执行仍记 SKIP（静态证据链 + helper 机器码实跑覆盖其余部分）。

## 目录结构

```
maz/
├── mazc.c / mazc.h          编译器前端与多个后端（IR / C / 链接）
├── mazc_gui.cpp             图形界面 IDE（GLFW + Dear ImGui）
├── mazc_gui_api.h           GUI 调用的编译器接口
├── maz_runtime.c / .h       类型化运行时库（字符串/列表/I/O/网络/线程等）
├── maz_portable.h           跨平台兼容层（临时目录、getpid、管道等）
├── maz_native_helpers.c       Linux syscall 运行时 helper 源码
├── maz_native_helpers_win.c   Windows Win32 API 运行时 helper 源码
├── maz_native_helpers.h / _win.h  预编译 helper 机器码 (由下面脚本生成)
├── gen_helpers.py / _win.py  从 helper 目标文件生成机器码数组
├── examples/kernel.txt       maz 迷你内核 (验证 freestanding 内核能力)
├── examples/kernel_logic.txt 内核计算逻辑子集 (WASM 可运行版)
├── tools/compare_win_io.py   Windows 原生 PE vs C 回退 行为对比脚本
├── tools/test_bugfix_regression.py  A/B 类 bug 修复回归 (只需 gcc + ar)
├── tools/test_no_suffix_magic.py  输入不限后缀与魔数 回归测试
├── tools/test_trust_me.py        信任程序员模式两态行为对照回归
├── tools/test_io_unified.py   6 类 I/O 统一(类型后置/长链)回归测试
├── tools/test_runtime_frontend.py 外部运行时编排前端(语法/AST/诊断)回归
├── tools/test_foreign_runtime.py 外部运行时编排核心(协议/值往返/诊断)回归
├── tools/test_foreign_pe.py  外部运行时编排 PE 直译(IAT 重布局/helper 实跑/spawn 全 IAT 桩动态执行)回归
├── tools/test_foreign_elf.py 外部运行时编排 ELF 直译(裸 syscall/零 libc/协议诊断)回归
├── tools/test_same_name_multitype.py 同名多类型(PE IAT 桩/ELF/WASM 真跑)、使用点类型分离/box 扩容回归
├── tools/test_p6_release.py   P6 文档同步/错误收口/发布产物验收
├── tools/test_kernel.py      内核能力自包含回归 (编译 + Unicorn 模拟 + WASM)
├── tools/run_kernel.py       Unicorn 模拟执行内核 ELF, 拦截 COM1 端口
├── tools/run_wasm.js         WASM 宿主 (供回归脚本使用)
├── build.sh                 Linux 一键构建
├── build_msys2.sh           Windows（MSYS2/MinGW）一键构建
├── build_windows.bat        Windows 双击构建入口
├── build_linux.sh           Linux 便捷构建（使用系统 GL/X11）
├── setup_headers.sh         运行时头文件安装脚本
├── deps/
│   ├── glfw/                GLFW 3.4 源码（内置）
│   └── imgui/               Dear ImGui（docking 分支）源码（内置）
├── docs/
│   └── LANGUAGE.md         语言语法参考
├── README_Windows.md        Windows 构建说明
└── LICENSE                  Apache License 2.0
```

## 快速开始

### 使用已编译好的产物

Release 页面提供两个平台的压缩包，解压后直接运行（**Linux 为主力平台**）：

- Linux（主）：`build-linux/mazc_gui`
- Windows（次）：`build/mazc_gui.exe`（已静态链接运行库，无需额外 DLL）

> **请保持 exe 同目录的配套文件完整**（`build/` 或 `build-linux/` 目录整体使用）：
> - `maz_cn.ttf`：中文界面字体，缺失则中文显示为 `?`
> - `libmaz.a`、`maz_runtime.h`、`maz_runtime.c`：在 IDE 内编译 maz 程序时的运行时库/头文件。IDE 会优先从 exe 同目录加载它们；缺失会导致「编译 maz 程序」失败。
>
> 不要把 exe 单独拷走使用；请保留其所在目录的全部配套文件。

### 从源码构建

**Linux（主平台）**

```bash
sudo apt install libgl1-mesa-dev libxrandr-dev libxinerama-dev \
                 libxcursor-dev libxi-dev libcurl4-openssl-dev
bash build.sh          # 或 bash build_linux.sh
```

**Windows（次要平台，MSYS2 UCRT64 / MinGW-w64）**

```bash
pacman -S mingw-w64-ucrt-x86_64-gcc   # 首次准备
bash build_msys2.sh                    # 产物：build/mazc_gui.exe
```

也可双击 `build_windows.bat`，或用 VS Code 打开项目按 `Ctrl+Shift+B`。细节见 [README_Windows.md](README_Windows.md)。

### 命令行编译器

单独编译编译器本体：

```bash
gcc -o mazc mazc.c -std=c99 -O2 -D_GNU_SOURCE
```

常用选项：

```bash
./mazc input.txt -o output       # 编译并链接为可执行文件
./mazc -c input.txt              # 只生成目标文件 .o
./mazc -S input.txt              # 只生成 LLVM IR (.ll)
./mazc -C input.txt -o output    # 转译 C 代码并编译
./mazc -g input.txt -o output    # 生成调试信息
./mazc -O2 input.txt -o output   # 优化级别 0~3 (默认 -O1 保守, -O2/-O3 激进)
./mazc -Ofast input.txt -o output # 激进档 (= -O3, 严格等价, 不放宽浮点)
./mazc a.txt b.txt -o output     # 多文件编译链接
./mazc --target linux-aarch64 input.txt -o output   # 交叉编译
./mazc --target wasm input.txt -o output.bin        # 输出目标显式指定, 不靠后缀
./mazc hello.anything -o output     # 输入不限后缀与魔数 (任意可读源码均可)
./mazc --force-c input.txt -o output # 强制走 C 工具链回退 (用于对比验证)
./mazc --trust-me input.txt -o output # 信任程序员模式 (关闭所有检查, 默认关闭)
./mazc --allow-runtime input.txt -o output # 显式放行外部运行时编排 (spawn 子进程, --trust-me 不替代)
./mazc --help                    # 全部选项
```

### Windows I/O 等价性验证（零 Wine）

`in` 输入与文件读写在 Linux ELF（syscall）、Windows PE（Win32 API）、WebAssembly（宿主 import）三目标均原生直译完成，零外部工具链。Wine 是给 Linux 跑 `.exe` 用的，Windows 用户本就不需要它；而 Linux 用户想确认「直译产物 `.exe`」与「C 回退产物 `.exe`」等价也不必装 Wine。对比脚本默认用三段证据链做零 Wine 确认：

1. 同一源码的直译 ELF 与 C 回退 ELF 在 Linux 上真实执行，比对退出码 / stdout / 写出文件；
2. 直译 ELF 与直译 PE 的数据段逐字节一致（共用 `nc_layout_data`）；
3. 直译 PE 的 Win32 I/O 导入齐备（kernel32 6 项，零 CRT）。

```bash
python3 tools/compare_win_io.py              # 零 Wine 等价确认（默认）
python3 tools/compare_win_io.py --with-wine  # 可选：装了 Wine 时追加实测两份 .exe
```

Linux 交叉验证需 `x86_64-w64-mingw32-gcc`；Windows 真机直接用本机 gcc，均不依赖 Wine。

### 直译后端与 C 回退的路径等价

benchmark 加强度后曾暴露出两条路径之间的三处裂缝，现已统一：

| 项目 | 统一行为 |
|------|----------|
| `int` 宽度 | **32 位有符号**（与 `s32` 一致）；直译 ELF/PE/WASM 对变量、算术结果、字面量输出、函数参数与返回值做 32 位符号截断，与 C 回退 `int`、LLVM IR `i32` 对齐。`long` / `u64` / `s64` 仍为 64 位 |
| `double` 输出 | 定点最多 6 位小数、去尾零（`\|v\|>1e18` 输出 `inf`，NaN 输出 `nan`）；C 回退字面量改用 `%.17g` 发射以保 IEEE754 round-trip，避免 `%g` 的 6 位有效数字把 `13214226602.56652` 悄悄截断 |
| 堆边界 | ELF/PE 数据段之后 32MB BSS 堆（不撑大输出文件）、WASM 8MB 线性内存堆；`mh_alloc` 越界返回 0，字符串/box/I/O helper 安全退化而不写空指针，消除大 n 拼接 segfault |

`int_loop` / `f64_loop` / `str_concat` / `ptr_scan` / `struct_rw` 五个 workload 在直译 ELF、C 回退、WASM 三路径输出逐字一致。字符串拼接仍为 bump 分配、逐次复制累计 O(n²) 字节，单次运行默认堆上限 32MB（ELF/PE）/ 8MB（WASM），超出时安全退化为空串而非崩溃；需要超长拼接请用 `box` 或走 C 回退。

### 优化档位

编译只进行一次、运行会反复进行，因此支持在编译期选择更激进的优化：

| 档位 | 前端 | 直译后端 (ELF/PE) | C 回退 |
|------|------|-------------------|--------|
| `-O0` | 关闭 | 栈机直出 | `-O0` |
| `-O1`（默认，保守） | 常量折叠 + 死代码消除 | 栈机直出 | `-O1` |
| `-O2` / `-O3` / `-Ofast`（激进） | 同上 | 右操作数叶子直传寄存器，消除 `push/pop` 栈往返 | `-O2` / `-O3` |

所有档位**严格等价、不放宽浮点**，五 workload 四档 × 三路径输出逐字一致。热点循环实测 `-O3` 相对 `-O1` 提速约 1.2–1.3×（`int_loop`、`ptr_scan`）。默认 `-O1` 保守，需要压榨运行速度时加 `-O3`。

若修改了 helper 源码，需重新生成内嵌机器码：

```bash
gcc -c -O2 -fno-builtin -fno-stack-protector -fno-pic -mno-red-zone \
    -ffunction-sections -fdata-sections maz_native_helpers.c -o /tmp/h.o
python3 gen_helpers.py /tmp/h.o maz_native_helpers.h
x86_64-w64-mingw32-gcc -c -O2 -fno-builtin -fno-stack-protector \
    -ffunction-sections -fdata-sections maz_native_helpers_win.c -o /tmp/hw.o
python3 gen_helpers_win.py /tmp/hw.o maz_native_helpers_win.h
```

### Win64 调用栈对齐

PE 生成代码调用 Win32 API / helper 前必须让 `rsp` 16 字节对齐（`callee` 入口 `rsp ≡ 8 mod 16`）。
函数体起始 `rsp ≡ 8`，故 `ng_call_pad` 在 **`push_depth` 为偶数**时补 8 字节、
`ng_call_unpad` 用同一判据恢复。早期实现按奇数补，基准反了：桩里一用 `movaps`
（真实 Windows 的 `WriteFile` 等 API 内部常见）就会崩。全 IAT 桩动态回归
（`tools/test_foreign_pe.py`）覆盖了该路径，正常值往返与 E1071/E1072/E1073/E1074
诊断均真跑通过。

### 图形界面

运行 `mazc_gui` 后，左侧文件浏览器选择源码文件（显示目录下所有文件），右侧选择编译模式（EXE / IR / OBJ）、调试与优化选项，点击编译即可在输出面板查看结果。

## 源码文件约定

maz **不规定文件后缀，也不要求魔数**——哲学是「内容优于后缀与魔数」：只要内容合乎 maz 语法就可以编译，后缀只是给人类看的，魔数只是给电脑看的，maz 只看合不合乎语法。官方推荐后缀为 `.txt`，因为随时随地都能打开，对所有设备的兼容性也最好。

这不是文档口号，编译器在代码层面也是这么做的：

- **输入分类只看字节内容，不看后缀**：`input_is_object()` 按内容嗅探 ELF/PE/COFF/Mach-O/ar/WASM 目标文件，只有本身已是目标文件的输入才走链接路径；`.o`/`.obj` 后缀但内容是 maz 源码照样编译，任意后缀的目标文件也能正确链接。
- **不要求文件头魔数，也容忍文本魔数**：源码以 `main { ... }` 等语法起头即可，UTF-8 BOM（`EF BB BF`）会自动跳过；`lex_getc()` 按无符号字节读取，`0xFF` 不再被误判成 EOF。
- **输出目标与输入后缀解耦**：产物格式（ELF/PE/WASM）由 `-o` 后缀或显式的 `--target wasm` 决定，与输入文件叫什么、开头是什么字节无关。

```bash
python3 tools/test_no_suffix_magic.py   # 任意后缀/无后缀/BOM/目标文件嗅探/--target wasm 全回归
```

## 信任程序员开关

C 语言同款哲学：默认仍保留全部检查（作用域、借用、路径安全、堆越界保护），加上 `--trust-me`（别名 `--unchecked`）后一次性关闭全部检查，把越界与未定义行为的责任交还程序员：

| 检查 | 默认（关闭开关） | `--trust-me` |
|---|---|---|
| 作用域检查（未声明/重复变量 E1042/E1043） | 编译期拦截 | 放行 |
| 借用检查器（借用冲突/未释放 E1011–E1015） | 编译期拦截 | 放行 |
| 路径安全检查（shell 元字符 E3008） | 拒绝危险路径 | 放行 |
| 堆越界保护（`mh_alloc` 越界返回 0、helper 安全退化） | 开启 | 关闭，回归裸指针 UB |

```bash
python3 tools/test_trust_me.py   # 两态行为对照全回归 (14 项)
```

## 迷你内核（freestanding 内核能力）

`examples/kernel.txt` 是一个不依赖 libc / 运行时的迷你内核，覆盖 `@entry` 入口、`asm volatile` 内联汇编、`struct`、`read_cr0`/`write_cr0`、`mb`/`rmb`/`wmb` 内存屏障、`atomic_add`/`atomic_xchg`、`spin_lock`/`spin_unlock`、`maz_putchar`（COM1 串口）、字符串常量与显式字节解引用 `*(u8)(p)`。

```bash
./mazc --freestanding -e _start examples/kernel.txt -o kernel.elf
python3 tools/run_kernel.py kernel.elf 'MAZ-KERNEL-OK\n'  # 需 pip install unicorn
python3 tools/test_kernel.py                              # 一键自包含回归
```

`run_kernel.py` 用 Unicorn 模拟执行内核 ELF，拦截 `in 0x3FD`（COM1 状态）与 `out 0x3F8`（COM1 数据），验证串口输出 `MAZ-KERNEL-OK\n` 逐字一致（191 条指令后 `hlt` 停机）。

**WASM 边界**：WASM 是沙箱字节码，没有端口 I/O、控制寄存器、`cli`/`hlt` 等特权指令，因此完整内核无法编译为 WASM；`--freestanding` 搭配 `--target wasm` 或 `.wasm` 输出会明确报 `E3010`，不会把 x86-64 ELF 伪装成 `.wasm`。内核的纯计算子集（`examples/kernel_logic.txt`，struct/循环/字段读写）仍可经直译后端编译为**真 WASM**，输出与原生 ELF 逐字一致。

## 一个例子

```text
create a(int), b(int).
a(int) <== 10.
b(int) <== 20.
out ==> a(int) ==> b(int).
```

输出 `1020`。更多语法与示例见 [docs/LANGUAGE.md](docs/LANGUAGE.md)。

## 已知限制

- **IR / OBJ 编译模式**依赖 `clang`（用于把 LLVM IR 汇编为目标文件）；日常编译请使用默认的「原生机器码」或「WebAssembly」主力模式，二者零外部依赖。直译 ELF 生成时自动加可执行权限，可直接运行。
- **Windows 下的 HTTPS / TLS 功能**：由于 MinGW-w64 通常不附带 libcurl / OpenSSL 开发库，Windows 版运行时库对这些功能采用桩实现（`https_get` / `https_post` / TLS 系列返回空值或错误），其余功能（字符串、列表、I/O、socket 网络、线程等）完整可用。Linux 版保留完整 HTTPS / TLS 支持。
- IDE 内编译 maz 程序依赖 exe 同目录的 `libmaz.a` / `maz_runtime.h` / `maz_runtime.c`，请勿单独移动 exe。
- 内核开发、SMP、Arena/借用检查等特性走 freestanding + LLVM IR 路径（依赖 `clang`），仍在实验阶段，接口可能变化；WASM 沙箱不支持内核特权指令，见上文「迷你内核」。Arena 也可经 C 回退路径使用，`arena_alloc(A, size)` 的 `size` 在 IR / C 两路径均生效。
- `import` 的循环依赖 / 模块缺失统一走 `E1051` / `E1052` + `[行:列]` 诊断；`generic` 只报一次 `E1016` 并跳过该语句，不会连环触发 `E0001`。编译期诊断已全量收编为 `E代码 + [行:列]`，不再裸 `exit(1)`。
- 多文件链接在缺 `clang` 时自动降级为「生成 C → 宿主 C 编译器编 `.o` → 链接」，纯源码 clone 也能用；`freestanding` 内核按设计仍走 LLVM IR 路径（依赖 clang），缺 clang 时给 `E4002` 明确诊断而非静默失败。
- C 工具链调用失败时 `mazc` 返回非 0（`system()` 的 wait status 已归一化），CI / 脚本可直接用退出码判错。
- 内核里逐字符遍历字符串请用 `*(u8)(p)` 按字节解引用（IR 路径的 `char` 值语义为 32 位，直接 `*p` 会按 4 字节读取）。

## 许可

[Apache License 2.0](LICENSE)
