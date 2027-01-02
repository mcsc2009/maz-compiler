# maz — 带图形界面的跨平台编译型语言

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/maz-icon-light.svg">
    <img src="assets/maz-icon.svg" width="128" height="128" alt="maz">
  </picture>
</p>

[English version](README.en.md) · [语言语法参考](docs/LANGUAGE.md) · [Language Reference](docs/LANGUAGE.en.md) · [Windows 构建说明](README_Windows.md) · [Windows Build Notes](README_Windows.en.md)

**maz** 是一门实验性的静态类型编译语言，配套一个用 Dear ImGui + GLFW 编写的图形界面 IDE（`mazc_gui`）。编译器前端完成词法/语法分析、作用域检查与类型推断；**主力后端是零依赖直译后端**，可直接生成 Linux ELF、Windows PE（`.exe`）与 WebAssembly（`.wasm`），生成过程不需要 gcc / clang / LLVM 参与；LLVM IR、目标文件与 C 代码转译作为备选路径保留。项目使用 **Apache-2.0** 许可，以 **Linux 为主要目标平台**、Windows 为次要兼容平台。

> 本文按当前主线源码编写。**GitHub Release 自 v1.1.0（M1「可信」版）起停更**：自 v1.2.0 起，编译产物随主干 `release/` 目录交付（三份 zip + 中英双文交付说明 + 清单与 SHA-256），不再打新 tag、不建新 Release。当前源码版本 **v1.2.0**（M2「零依赖可用」版），M1 可信基线与 M2 全部步骤（代码规模分档、堆复用与增长、标准库三态、`wasm32-wasi`、GUI/CLI 统一驱动、`maz.toml` 与 `mazc build` 离线锁）均已合入 `master` 并随主干交付。旧版页面快照中提到的 `docx` 类型、`out ==> a ==> b.` 不带类型后置的写法均已废弃。

---

## 目录

- [1. 项目概览](#1-项目概览)
- [2. 编译器管线与架构](#2-编译器管线与架构)
- [3. 后端矩阵](#3-后端矩阵)
- [4. 直译后端能力](#4-直译后端能力)
- [5. 直译后端边界（逐项标注）](#5-直译后端边界逐项标注)
- [6. 快速开始](#6-快速开始)
- [7. 命令行选项](#7-命令行选项)
- [8. 语言速览](#8-语言速览)
- [9. 诊断体系](#9-诊断体系)
- [10. 目录结构](#10-目录结构)
- [11. 回归与验证](#11-回归与验证)
- [12. 内嵌 helper 机器码重建](#12-内嵌-helper-机器码重建)
- [13. 语义一致性约定](#13-语义一致性约定)
- [14. 优化档位](#14-优化档位)
- [15. Win64 调用栈对齐](#15-win64-调用栈对齐)
- [16. 图形界面](#16-图形界面)
- [17. 源文件约定](#17-源文件约定)
- [18. 信任程序员开关](#18-信任程序员开关)
- [19. 迷你内核（freestanding）](#19-迷你内核freestanding)
- [20. 版本历史](#20-版本历史)
- [21. 已知限制](#21-已知限制)
- [22. 图标与视觉识别](#22-图标与视觉识别)
- [23. 项目清单与模块搜索路径](#23-项目清单与模块搜索路径)
- [许可](#许可)

---

## 1. 项目概览

| 项目 | 内容 |
|------|------|
| 语言 | 静态类型、编译型、中文风格语法（语句以句号 `.` 结尾） |
| 编译器 | `mazc.c` 单文件 C99 前端 + 多后端；`maz_native.h` 为零依赖直译后端 |
| 运行时 | `maz_runtime.c` / `maz_runtime.h` 类型化运行时库（字符串、列表、文件、网络、线程等） |
| 图形 IDE | `mazc_gui.cpp`（GLFW 3.4 + Dear ImGui docking 分支，源码内置于 `deps/`） |
| 产物 | Linux ELF、Windows PE32+、WebAssembly 模块、LLVM IR (`.ll`)、`.o`、转译 C 代码 |
| 许可 | Apache License 2.0 |
| 主平台 | Linux；Windows 为次要兼容平台 |

设计上的两条主线：

1. **零依赖优先**：常用语言子集由直译后端直接发射机器码，最终产物不链 libc / CRT / libgcc，也不需要目标机装工具链。
2. **兼容性兜底**：遇到直译后端不支持的构造，自动回退到 C 工具链路径（打印 `[E2001][行:列]`），保证语言全集仍可用。

---

## 2. 编译器管线与架构

```
源码 (任意后缀, 内容嗅探)
   │
   ├─ 词法 → 语法 → AST
   ├─ 模块前缀改写 / 别名重写 (import/use)
   ├─ 作用域检查 + 借用检查
   ├─ 类型推断 (infer_stmt) → 常量折叠 / 死代码消除 (按 -O 档位)
   │
   ├─ 直译后端 (主力)
   │    ├─ nc_check_stmt 支持性预检 ── 不支持 → E2001 回退 C
   │    ├─ 局部变量表 (name, type) 复合键 + 栈帧布局
   │    ├─ ng_* 发射 x86-64 机器码 / nw_* 发射 WASM 字节码
   │    └─ 内嵌 helper blob (mh_* 机器码, 26 个入口)
   │         ├─ ELF: 裸 Linux syscall
   │         ├─ PE : kernel32 IAT (17 项), 零 CRT
   │         └─ WASM: 字节码 helper + 13 个宿主 import
   │
   ├─ C 回退 (备选)  → 生成 C → gcc/MinGW 编译 → 链接 libmaz.a
   ├─ LLVM IR (备选) → .ll → clang 汇编为目标文件
   └─ 链接 / 输出
```

关键实现文件：

| 文件 | 职责 |
|------|------|
| `mazc.c` | 词法、语法、AST、作用域/借用检查、类型推断、IR 生成、C 代码生成、驱动与工具链调用 |
| `maz_native.h` | 直译后端：`nc_*` 局部变量表与支持性预检、`ng_*` x86-64 代码生成、`nw_*` WASM 代码生成、ELF/PE/WASM 文件构造 |
| `maz_native_helpers.c` | 直译后端内嵌 helper 源码（堆、字符串、box、I/O、spawn、舍入），编译为机器码后嵌入产物 |
| `maz_native_helpers_win.c` | 同上，Win32 API 版（复用纯计算部分，替换 I/O 与 spawn） |
| `maz_native_helpers.h` / `_win.h` | 由 `gen_helpers.py` / `gen_helpers_win.py` 生成的机器码数组与 `MH_IDX_*` 索引 |
| `maz_runtime.c` / `.h` | C 回退路径的运行时库 |
| `maz_portable.h` | 跨平台兼容层（临时目录、`getpid`、管道、工具名、空设备重定向） |

---

## 3. 后端矩阵

| 后端 | 触发方式 | 依赖 | 产物 | 说明 |
|------|----------|------|------|------|
| ELF 直译 | 默认（Linux 宿主） | 无 | Linux x86-64 ELF | 单 `PT_LOAD`、无 `PT_INTERP`、无动态段；`ldd` 显示 `not a dynamic executable` |
| PE 直译 | `--target windows-x86_64` 或 `-o *.exe` | 无 | Windows PE32+ | 17 项 kernel32 导入、代码段 RVA `0x1400` 起、零 CRT |
| WASM 直译 | `--target wasm` 或 `-o *.wasm` | 无（运行需 WASM 宿主） | `.wasm` 二进制 | 13 个宿主 import（print / scan / readfile / writefile / itoa / ftoa / filesize / https_get / https_post 等） |
| C 回退 | 自动（`E2001`）或 `--force-c` | gcc / MinGW + `libmaz.a` | 可执行文件 | 语言全集兜底；GUI 里由「可执行文件 (C 工具链)」模式显式选择 |
| LLVM IR | `-S` | clang（汇编 `.ll` 时） | `.ll` / `.o` | 系统级/内核特性走此路径 |
| 目标文件 | `-c` | 宿主 C 编译器 | `.o` | 多文件编译链接 |

`--target` 只接受 `linux-x86_64` / `windows-x86_64` / `wasm32`（别名 `linux` / `windows` / `wasm`）；`linux-aarch64`、`riscv64`、`macos` 等不受支持的架构会明确报 `E1094`、非 0 退出且不产产物，直译 / C / LLVM IR 三条路径口径一致。产物成功后还会读文件头兜底（不符报 `E1095`）。输入是否已是目标文件由**内容嗅探**（ELF/PE/COFF/Mach-O/ar/WASM）决定，不看后缀。

**能力三态口径**：文档中每条能力声明按 **原生支持 / 回退 C / 不支持** 三态标注，并绑定回归脚本，CI 可对文档断言做快照：

| 能力 | 三态 | 绑定回归 |
|------|------|----------|
| 语义检查（赋值左值/重复声明/类型不匹配）、`--force-c` 绕不过 | 原生支持 | `test_semantic_check.py` |
| 诊断契约（`--error-format=json`、E 码表、`--version`）、`[severity]` 分级 | 原生支持 | `test_diagnostics.py` |
| `--target` 精确分派、产物头字段兜底（`E1094` / `E1095`） | 原生支持 | `test_target_dispatch.py` |
| 六类 I/O、`buf(N)`、`let` 变换、同名多类型复合键 | 原生支持 | `test_io_unified.py` / `test_buf_type.py` / `test_let_transform.py` / `test_same_name_multitype.py` |
| `https_*` 禁长链、`compile_cmd` 编译期挂点 | 原生支持 | `test_compile_cmd_https.py` |
| 外部运行时 spawn（ELF 裸 syscall / PE 17 项 IAT） | 原生支持；**WASM 不支持**（沙箱排除） | `test_foreign_elf.py` / `test_foreign_pe.py` |
| 图标单源与派生一致性、`.rsrc` 接入 | 原生支持 | `test_icon_assets.py` |
| `try` / `?` / `extern` / `arena` / 内核语句 | **回退 C**（`E2001`，只对合法但未实现的构造） | `test_foreign_elf.py` / `test_p6_release.py` |
| 代码规模分档（紧凑档 / 扩展档，5k 行级程序零依赖直译） | 原生支持 | `test_code_size_limit.py` / `test_foreign_pe.py`（扩展档 spawn 全 IAT 桩动态执行） |
| 标准库三态标注（core 原生 / std 明确不支持 + 替代方案 / fallback-c 写明构造）、`--list-stdlib` 能力清单 | 原生支持（编译期能力矩阵，直译三目标） | `test_stdlib_matrix.py` |
| 堆复用 + 增长（freelist / 切分 / mmap·VirtualAlloc 映射段）、字符串 builder 摊销增长 | 原生支持（ELF/PE helper，32MB BSS 为初始预留）；WASM 仍 bump | `test_heap_builder.py` / `test_foreign_pe.py` |
| `generic` 泛型、WASM 内核特权指令 | **不支持**（`E1016` / `E3010`） | `test_trust_me.py` / `test_kernel.py` |
| CI 清单、SKIP 显式汇总、预编译冒烟 | 原生支持 | `test_p6_release.py` / `test_doc_matrix.py` |

S10 把 core 层补齐了三个方法入口：`arr.sum()`（数学归约）、`arr.reverse()`（容器原地逆序）、`s.find(t)`（字符串首次下标），三目标经内嵌 helper / `WH_*` 原生实现，也可用在赋值右值；`std` 层仍按三态标注，不靠回退 C 冒充标准库。三态不是修辞：`原生支持` 与 `回退 C` 的分界由 `E2001` 与 `E1099` 划定，`不支持` 必须给专属 E 码且非 0 退出、不产产物。标准库逐 API 的三态权威清单见 [docs/STDLIB.md](docs/STDLIB.md)（英文 [STDLIB.en.md](docs/STDLIB.en.md)），`mazc --list-stdlib` 输出同一份机器可读表；`unsupported` 项编译期报 `E1096` + 替代方案，C / IR 路径不受影响。

**堆增长与字符串 builder（S8 / S8+）**：ELF/PE 的 32MB BSS 不再是「单调 bump 的硬上限」，而是**初始预留**。每个块带 8B 头 `[size|USED]`（S8+ 起另有 `BLK_MAPPED` 位），`mh_free` 校验后插回单向 freelist，`mh_alloc` 先 first-fit 命中、可切分剩余块，未命中才推进 bump 顶；`mh_heap_stat` 暴露 used/reused/peak/free_blocks/mapped_bytes/mapped_blocks 供基准断言。堆元数据占 `0x414000..0x414100`（BSS 零填充），实际块起点 `0x414100`。**预留耗尽时由 `mh_heap_map` 向宿主申请独立映射段**：ELF 侧走裸 `SYS_mmap`/`SYS_MUNMAP` syscall（零 libc、零新增依赖），PE 侧走新增的 `VirtualAlloc`/`VirtualFree` 两项 kernel32 导入；映射块头标 `BLK_MAPPED`，`mh_free` 走 `mh_heap_unmap` 整段归还，不进 freelist。为此 PE 的 IAT 从 15 项扩到 **17 项**，并从 RVA `0x1280` 后移到 `0x1300`（ILT `0x1200` → 间距 `0x100` = 32 项容量，仍不侵入代码段 `0x1400`）；helper blob 入口 32 → **34**（末尾追加两个平台钩子），PE IAT REL32 patch 29 → **31** 项。字符串 builder `mh_sb_new/append/finish` 按 2 倍摊销扩容、旧缓冲 `mh_free` 回收，外部运行时 `out` 链的 `acc = concat(acc, item)` 累加（最集中的 O(n²)）已改用它，摊销线性；**通用 `txt` 的 `+` 表达式链仍逐次复制**，WASM 侧仍是 8MB bump 堆、无映射增长。

**代码规模分档（S7）**：紧凑档代码紧接文件头，数据段固定在 RVA `0x4000`（ELF `0x3F00` / PE `0x2C00` 的间距）；超过该间距就切到**扩展档**——代码整体搬到堆之后 RVA `0x2014000`，数据段与堆的绝对地址保持不变，ELF 加第 2 个 `PT_LOAD`、PE 加第 3 个 `.text2` 节，文件里不写 32MB BSS 空洞。PE helper blob 内指向 IAT 槽位的 REL32 由生成层按新代码基址 patch（偏移表由 `gen_helpers_win.py` 导出），两份 blob 的机器码字节不变。因此 5k–10k 行程序不再回退 C；仅当代码超过 8MB 绝对保护上限才回退。


---

## 4. 直译后端能力

主力后端覆盖以下子集，**四种路径（C 回退 / ELF 直译 / PE 直译 / WASM 直译）语义一致**：

- **类型**：`int`（32 位有符号）、`long` / `long long`（64 位）、`double`（IEEE754 双精度）、`char`、`txt`、`buf(N)`、`box`、固定宽度整数 `u8`~`u64` / `s8`~`s64`、`struct`、指针
- **运算**：四则与取模、比较、位运算（`&` `|` `^` `~` `<<` `>>`，含负数算术右移）、逻辑运算（`&&` `||` 短路）、整数/浮点混合运算自动提升
- **控制流**：`if` / `else`、`while`、`for`、`break` / `continue`、`-goto` / 标签（ELF/PE）
- **函数**：自定义函数、`main`、类型化 ABI（`double` / `txt` / `box` / 指针参数与返回值；`txt` 占 ptr+len 双槽）
- **变量**：`create` 多变量声明、类型后置赋值、同名多类型变量（`(name, type)` 复合键，各占独立栈槽）
- **字符串**：`txt` 字面量赋值、拼接 (`+`)、六种比较、`len`、`s[i]` 下标读写
- **数组**：`box` 的 `push` / `pop` / `clear` / `len` / 下标读写与自动扩容
- **字符缓冲区**：`buf(N)` 内联字节数组，下标字节读写、整体按 C 字符串输出、`len` 返回容量
- **指针**：`&x` 取地址、`*p` 解引用与解引用赋值（ELF/PE/WASM 三目标原生支持，可作函数参数）
- **I/O**：六类语句（`in` / `out` / `readfile` / `writefile` / `https_get` / `https_post`）共用的「箭头 + 项链」语法；变量项带类型后置、方向严格、允许长链、`next` 为换行例外（`https_*` 是唯一例外：禁止长链，只能回填一个 `txt` 变量，`E1087`）
- **外部运行时编排**：`set` 注册解释器、`let ... run` spawn 子进程，通过 stdin/stdout 通道双向传值；`set` 可带 `==> ("编译命令模板")` 在**编译期调用其他编译器**再执行产物（ELF/PE 原生，C 回退可用，**WASM 明确排除**）
- **let 变量变换**：值转换/拷贝、默认四舍五入、自定义进位规则（四路径同等实现）

内嵌 helper blob 现有 **27 个入口**（含 `mh_https`）：Linux 侧用裸 syscall，PE 侧用 kernel32 IAT，WASM 侧用字节码 helper；两侧 x86-64 blob 共用同一组 `MH_IDX_*` 索引。

---

## 5. 直译后端边界（逐项标注）

除上节列出的原生支持项外，下列构造会打印 `[E2001][行:列]` 并回退到 C 工具链（`--force-c` 可强制走该路径）：

| 构造 | 直译后端 | 回退后 |
|------|----------|--------|
| `?` 错误传播、`try` / `catch` | 不支持 | C 工具链（`E2001`） |
| `https_get` / `https_post`（**禁长链**） | **原生支持**：ELF 裸 syscall 明文 HTTP / PE 复用 `mh_foreign_exec` 调 `curl.exe` / WASM 宿主 import；一次请求只回填一个 `txt` 变量（`E1087`） | 无需回退 |
| `https://` TLS URL（ELF 直译）、正则、socket/TLS、多线程 | 不支持 | C 工具链 + 运行时库；ELF 侧 https 只认 `http://` + 点分 IPv4 |
| `extern "C" function ...` FFI 声明与调用 | 不支持 | C 工具链（声明进函数表，IR/C 发 declare） |
| `arena` / `arena_alloc` / `arena_free`、`borrow` / `drop` | 不支持 | C 工具链（IR 路径亦可用）；表达式形式 `arena_alloc(A, size)` 返回分配指针 |
| `atomic_add` / `atomic_xchg` / `spin_lock` / `mb` 等内核语句 | 不支持 | C 工具链；首参必须 `&变量`，否则解析期报 `E1050` |
| 内联汇编、控制寄存器读写、`@entry` / freestanding 内核 | 不支持 | LLVM IR / C 路径（依赖 clang） |
| 多文件编译链接、返回字符串的函数、含 `txt`/嵌套字段的 struct | 不支持 | 多文件走 IR→.o→链接；其余回退 C |
| `set` / `let ... run` 外部运行时编排 | **Windows PE 原生支持**（扩 IAT 到 17 项 kernel32、零 CRT，spawn 全程由全 IAT 桩动态验证）；**Linux ELF 原生支持**（裸 `pipe2`/`fork`/`execve`/`wait4`，零 libc）；C 回退保留（`--force-c`） | **WASM 明确排除**（沙箱无法 spawn 进程） |
| `create a(int),a(long),a(double).` 同名多类型 | **原生支持**（局部变量表 `(name, type)` 复合键；WASM `nw_*` 同等复合键） | C 回退按符号表类型过滤消歧 |
| `buf(N)` 字符缓冲区 | **原生支持**（四路径一致，内联 N 字节） | LLVM IR 模式不支持；整体赋值/拼接/函数参数/struct 字段请用 `txt` |
| `let` 变量变换与舍入策略 | **原生支持**（四路径一致，`mh_round` / `WH_ROUND` helper） | LLVM IR 模式报 `E1079` |
| 代码超过紧凑档间距（ELF `0x3F00` / PE `0x2C00`） | **自动切扩展档**（代码搬到堆之后，ELF 第 2 个 `PT_LOAD` / PE `.text2` 节；数据段与堆地址不变） | 无需回退；仅超过 8MB 绝对保护上限才回 C |

**`https_*` 的两条路径要分清**：直译后端原生完成（禁长链后无需 C 回退），ELF 侧用裸 `socket`/`connect`/`read`/`write` 实现明文 `http://` + 点分 IPv4，PE 侧复用 17 项 kernel32 IAT 调系统 `curl.exe`（因此也支持 `https://`），WASM 侧由宿主 `https_get`/`https_post` import 发真实请求并写回线性内存。只有 **C 回退路径**仍走 `maz_https_get/post`：编译时若关闭 curl（`-DMAZ_ENABLE_CURL=0`，或 Windows MinGW 无 libcurl/OpenSSL 开发库），它们是桩实现，只返回空值/错误码；需要真发请求请在 Linux 上带 curl/OpenSSL 开发库构建运行时库（`libcurl4-openssl-dev`）。

---

## 6. 快速开始

### 6.1 使用已编译好的产物

Release 页面提供三个压缩包，解压后直接使用（**Linux 为主力平台**）：

| 包 | 内容 |
|----|------|
| `maz-linux.zip` | `build-linux/mazc_gui` + 同目录 `libmaz.a` / `maz_runtime.h` / `maz_runtime.c` / `maz_cn.ttf` + 完整源码与构建脚本 |
| `maz-windows.zip` | `build/mazc_gui.exe`（静态链接 MinGW 运行库，无需额外 DLL）+ 同目录配套文件 + `build_msys2.sh` / `build_windows.bat` |
| `maz-cli-linux.zip` | 单文件 `mazc` 命令行编译器 + 运行时库/头文件，便于脚本与 CI |

> **请保持可执行文件同目录的配套文件完整**：
> - `maz_cn.ttf`：中文界面字体，缺失则中文显示为 `?`
> - `libmaz.a`、`maz_runtime.h`、`maz_runtime.c`：**仅在 C 工具链 / IR / OBJ 等备选模式**下需要的运行时库/头文件，IDE 优先从 exe 同目录加载；默认的「原生机器码 / WebAssembly」主力模式零依赖，不需要它们
>
> 不要把 exe 单独拷走使用；请整体保留 `build/` 或 `build-linux/` 目录。
>
> **资产对应提交**：v1.2.0 的三份压缩包现存放于仓库 `release/` 目录并纳入 git，随 `master` 一起推送即完成交付，不再上传 GitHub Release；v1.1.0 是最后一个 GitHub Release，其 tag 指向 `b6c31cc`（M1 可信版），旧资产曾由 `5ebc4b5`（M2S13）替换上传。

### 6.2 从源码构建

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

### 6.3 单独编译命令行编译器

```bash
gcc -o mazc mazc.c -std=c99 -O2 -D_GNU_SOURCE
```

---

## 7. 命令行选项

```bash
./mazc input.txt -o output        # 编译并链接为可执行文件
./mazc -c input.txt               # 只生成目标文件 .o
./mazc -S input.txt               # 只生成 LLVM IR (.ll)
./mazc -C input.txt -o output     # 转译 C 代码并编译
./mazc -g input.txt -o output     # 生成调试信息
./mazc -O2 input.txt -o output    # 优化级别 0~3 (默认 -O1 保守)
./mazc -Ofast input.txt -o output # 激进档 (= -O3, 严格等价, 不放宽浮点)
./mazc a.txt b.txt -o output      # 多文件编译链接
./mazc --target windows-x86_64 input.txt -o output.exe # 交叉产出 Windows PE
./mazc --target wasm input.txt -o output.bin        # 输出目标显式指定, 不靠后缀
./mazc hello.anything -o output   # 输入不限后缀与魔数
./mazc --force-c input.txt -o output      # 强制走 C 工具链回退 (用于对比验证)
./mazc --trust-me input.txt -o output     # 信任程序员模式 (关闭所有检查)
./mazc --allow-runtime input.txt -o output  # 显式放行外部运行时编排
./mazc --freestanding -e _start examples/kernel.txt -o kernel.elf
./mazc --help                     # 全部选项
```

`--allow-runtime` 与 `--trust-me` 是两道不同的闸：`set` + `let ... run` 等价于源码内嵌命令执行，**必须**显式加 `--allow-runtime`；`--trust-me` 不能替代它（报 `E1077`）。

---

## 8. 语言速览

完整语法见 [docs/LANGUAGE.md](docs/LANGUAGE.md)（[English](docs/LANGUAGE.en.md)）。这里给出最容易被旧文档误导的几条：

**六类 I/O 语句共用一套规定**：`in` / `out` / `readfile` / `writefile` / `https_get` / `https_post` 的变量项**一律带类型后置**；流入侧只接受 `<==`、流出侧只接受 `==>`；链可很长；`next` 是唯一的换行控制例外。**例外**：`https_*` 禁止长链，一次请求只 `<==` 一个 `name(txt)`（`E1087`）——正是这条收紧让它能交给直译后端原生完成。

```text
create a(int), b(int).
a(int) <== 10.
b(int) <== 20.
out ==> a(int) ==> b(int) ==> next.        // 1020\n
in <== a(int) <== b(int).                  // 长链按顺序各读一次
```

**`buf(N)` 是固定长度内联字符缓冲区**，相当于 C++ 的 `char a[N];`，与 `txt`（堆上 ptr+len 双槽动态字符串）和标量 `char`（8 位整数）都不同。旧版 `docx` 只是 `txt` 的别名，已移除。

**`let` 变量变换**是值转换/拷贝，`==>` 在此表示"变成"而非输出：

```text
let a(int) ==> a(double).          // 只改类型
let a(int) ==> b(int).             // 只改名字
let a(double) ==> a(int)(>0.2).    // 自定义进位：十分位 > 2 时入
```

仅浮点→整型需要舍入；默认四舍五入（half away from zero）；`(>0.2)` / `(>=0.2)` / `(<0.2)` / `(<=0.2)` 按**逐位数字比较**触发进位，括号内空白可省略。负数在自定义进位路径直接报 `E1080`。

**外部运行时编排**：让 maz 挂载别的语言解释器，通过 stdin/stdout 通道双向传值。

```text
set Python <== ("/usr/bin/python3").
main {
  create a(int), a(long), a(double), user_in(long long).
  let Python run ("script.py") {
    out ==> user_in(long long).
    in <== a(int) <== a(long) <== a(double).
  }
}
```

传值协议为**一行一值**（换行分隔，空格是值内普通字符）、**先全写再全读**；花括号内是子进程通道，天然只收 `in` / `out`（语法统一、场所分工）。路径可以硬编码，也可以写成 `set Python <== (address(txt)).` 由用户在运行期输入，以解决开发机与用户机路径不一致（**路径按运行目标机解释**：`set` / `let ... run` 里的路径按产物实际运行的那台机器的文件系统解释，编译器不做跨平台路径改写）。变量形式有等价的**运行期路径审计**，避免任意文件执行。
**编译期编译挂点**（`compile_cmd`）：`set` 可再带一个 `==> ("模板")`，在**编译期**调用其他编译器把源码编成产物，再让 `let ... run` 执行产物路径。模板里 `%s` 是源码路径、`%o` 是产物路径，两者都必须出现：

```text
set CC <== ("/usr/bin/gcc") ==> ("gcc -x c %s -o %o").
main {
  create a(int), a(long), a(double).
  let CC run ("hello.c") {
    in <== a(int) <== a(long) <== a(double).
  }
  out ==> a(int) ==> "," ==> a(long) ==> "," ==> a(double) ==> next.
}
```

模板是源码字面量，走与解释器路径同源的危险字符审计；模板缺占位符报 `E1088`，外部编译器返回非 0 报 `E1089`（带归一化退出码），命令失败时不产生连锁路径误报。登记了模板的别名要求 `run` 用路径字面量（变量形式 `E1088`）。这一步发生在编译期，与 `--allow-runtime` 的运行期 spawn 共用信任开关，WASM 仍明确排除。


---

## 9. 诊断体系

编译期与运行期错误统一走 `E代码 + [行:列]`，不再裸 `exit(1)`。主要区段：

| 区段 | 覆盖范围 |
|------|----------|
| `E1011`–`E1016` | 借用检查冲突/未释放、泛型规划中（`E1016`） |
| `E1042`–`E1046` | 作用域检查（未声明/重复变量）、函数表/调用 |
| `E1050`–`E1061` | 原子操作首参须 `&变量`、模块缺失/循环依赖、别名溢出、头文件缺失、ABI 非 C、各遍历/生成层漏登记防线（`E1059` / `E1061`）、代码生成阶段收口（`E1045`） |
| `E1070`–`E1079` | 外部运行时编排：别名、值解析/含换行、行数不足、多余行警告、子进程非零退出、路径、通道块非法语句、信任开关、I/O 项声明/箭头、IR 路径明确拒绝 |
| `E1080`–`E1086` | `let` 变换：负数、位数超限、槽未声明、诊断码；`buf(N)` 容量非法/超限；阈值格式/比较符；规则方向非法 |
| `E1087`–`E1089` | `https_*` 禁止长链；编译命令模板缺占位符/危险字符/变量形式；编译步骤失败（带归一化退出码） |
| `E1090`–`E1095` | 语义分析：类型不匹配、实参个数、字段不存在、IR 不支持的类型操作；目标架构不支持/与后缀冲突（`E1094`）、产物文件头不符（`E1095`） |
| `E1097`–`E1098` | 项目清单 `maz.toml` 语法错误 / 路径与语义错误（均带 `[行:列]`，见 §23） |
| `E1099` | 内部编译器错误（带断言位置与最小复现提示） |
| `E2001` | 直译后端不支持该构造 → 自动回退 C 工具链 |
| `E3001`–`E3010` | 路径/工具链/内核与 WASM 特权指令边界（`E3010`：freestanding 不能产出伪装的 WASM） |
| `E4001`–`E4003` | 工具链调用失败、clang 缺失等明确诊断 |

例如自定义进位遇负数、目标槽未 `create`、通道块里写了 `readfile` 分别会得到 `E1080` / `E1082` / `E1076`，且都带 `[行:列]`。

**稳定诊断契约**：默认文本是 **`编译器小姐[error][E1090][3:20]: ...`** —— 人格化前缀与沙雕正文是本项目特色，恒定保留、无开关；`[severity]` 取 `error` / `warning` / `note`，是诊断严谨性底线。`--error-format=json` 为显式结构化输出（每行一个 JSON 对象，字段 `severity` / `code` / `line` / `col` / `message` / `title` / `doc`），与文本同源。`--list-error-codes` 与 **`docs/DIAGNOSTICS.md`** 提供稳定 E 码表及文档锚点（`--version` 查编译器版本）；`E1099` 为内部编译器错误，`E2001` 只对合法但直译后端未实现的构造回退 C。


---

## 10. 目录结构

```
maz/
├── mazc.c                      编译器前端与多个后端 (IR / C / 链接 / 驱动)
├── maz_native.h                零依赖直译后端 (ELF/PE/WASM 代码生成)
├── maz_native_helpers.c        直译后端 helper 源码 (syscall 版)
├── maz_native_helpers_win.c    直译后端 helper 源码 (Win32 API 版)
├── maz_native_helpers.h / _win.h   预编译 helper 机器码数组 + MH_IDX_* 索引
├── gen_helpers.py / gen_helpers_win.py  从 helper .o 生成机器码数组
├── maz_runtime.c / .h          类型化运行时库 (C 回退路径)
├── maz_portable.h              跨平台兼容层
├── mazc_gui.cpp / mazc_gui_api.h   图形界面 IDE (GLFW + Dear ImGui)
├── maz_icon_rgba.h             窗口图标 64x64 RGBA 数组 (由 SVG 生成)
├── build.sh / build_linux.sh   Linux 一键构建
├── build_msys2.sh / build_windows.bat  Windows 一键构建
├── setup_headers.sh            运行时头文件安装脚本
├── deps/glfw/ deps/imgui/      内置依赖源码
├── assets/                    图标主视觉单源与各派生 (见 §22)
├── docs/LANGUAGE.md            语言语法参考 (中文)
├── docs/LANGUAGE.en.md         语言语法参考 (English)
├── examples/kernel.txt         迷你内核 (freestanding 能力验证)
├── examples/kernel_logic.txt   内核纯计算子集 (WASM 可运行版)
├── tools/                      回归与验证脚本 (见 §11)
├── README.md / README.en.md    项目说明 (中 / 英)
├── README_Windows.md / .en.md  Windows 构建说明 (中 / 英)
└── LICENSE                     Apache License 2.0
```

---

## 11. 回归与验证

仓库自带 **28 套回归脚本**，均为自包含（临时目录内编译 `mazc` / `libmaz.a`，真跑产物），可直接 `python3 tools/xxx.py`：

| 脚本 | 覆盖 |
|------|------|
| `test_io_unified.py` | P0.5 六类 I/O 统一（类型后置/长链/方向严格/诊断） |
| `test_runtime_frontend.py` | P1 外部运行时前端（语法/AST/诊断/遍历层登记） |
| `test_foreign_runtime.py` | P2 运行期核心（协议/值往返/长链/大输入中转/E1071–E1078） |
| `test_foreign_pe.py` | P3 PE 直译（IAT 重布局、helper 机器码实跑、spawn 全 IAT 桩动态执行） |
| `test_foreign_elf.py` | P4 ELF 直译（裸 syscall / 零 libc / 协议诊断 / helper ORDER 一致） |
| `test_same_name_multitype.py` | P5 同名多类型复合键、使用点类型分离、box 扩容、WASM 复合键、PE IAT 桩 |
| `test_buf_type.py` | `buf(N)` 类型四路径语义 / E1083–E1084 诊断 / docx 退役 |
| `test_let_transform.py` | §8 `let` 变换、默认四舍五入、四种 cmp 自定义进位、E1080–E1086 |
| `test_p6_release.py` | 文档同步、生成阶段错误收口、三个发布 zip 内容核对 |
| `test_bugfix_regression.py` | A/B 类历史 bug 修复回归 |
| `test_trust_me.py` | 信任开关两态行为对照 |
| `test_no_suffix_magic.py` | 输入不限后缀与魔数、目标文件嗅探 |
| `test_kernel.py` | 内核能力自包含回归（编译 + Unicorn 模拟 + WASM） |
| `compare_win_io.py` | 零 Wine 的直译 PE 与 C 回退等价确认（三段证据链） |
| `test_icon_assets.py` | 图标单源 / 派生一致性 / `.rsrc` 与窗口图标接入（见 §22） |
| `test_compile_cmd_https.py` | `compile_cmd` 编译期挂点、E1088/E1089 诊断、`https_*` 禁长链与三目标直译 |
| `test_semantic_check.py` | M1S1 独立语义分析 pass（负向集、E 码快照、五入口不可绕过） |
| `test_diagnostics.py` | M1S2 稳定诊断契约（文本/JSON/分级/E 码表/CLI） |
| `test_target_dispatch.py` | M1S3 目标精确分派、产物头字段断言、假成功防线 |
| `test_doc_matrix.py` | M1S5 中英双文文档断言（三态、诊断表、版本口径、旧数字） |
| `test_code_size_limit.py` | M2S7 代码规模分档（5k 行 ELF 真跑、PE 三节与 IAT REL32 patch、紧凑档不回归） |
| `test_stdlib_matrix.py` | M2S9 标准库三态逐项断言、E1096 编译期拒绝；S10 的 sum/reverse/find 方法四路径一致性 |
| `test_heap_builder.py` | M2S8+ 堆复用与增长（free/切分/double free/mmap 映射段/归还）与 builder 摊销、长 out 链三路径一致 |
| `test_wasi_target.py` | M2S11 标准 WASI 目标（纯 preview1 import / ABI 版本 / Node WASI 运行器 / 四路径一致性 / 拒绝桩） |
| `test_clang_build.py` | clang 直接编译编译器本体、前置声明/无隐式声明护栏（gcc 严格模式等价兜底） |
| `test_project_build.py` | M2S15 单命令 build、`maz.lock` 生成/校验/刷新、跨目录复现、GUI/CLI 同源、4 模块示例 |
| `test_manifest.py` | M2S14 项目清单解析、cwd 无关性、CLI 开关、E1097/E1098 诊断、默认路径兼容 |
| `test_gui_cli_parity.py` | M2S12 GUI/CLI 同一驱动：13 组选项逐项比对退出码/诊断/产物字节，长驻进程状态不残留 |

辅助工具：`tools/maz_wasi_run.js`（Node WASI 最小运行器，见下方「标准 WASI 目标」）、`tools/run_wasm.js`（WASM 宿主）、`tools/run_kernel.py`（Unicorn 模拟内核 ELF，拦截 COM1 端口）、`tools/gen_icon_assets.py`（由 SVG 主视觉重新生成图标派生文件，见 §22）。

### 标准 WASI 目标（M2S11）

`--target wasm32-wasi`（别名 `wasi`）让产物**只导入标准 `wasi_snapshot_preview1`**：7 个 WASI import + 13 个模块内部 shim，不再依赖仓库自带的 `env` 宿主 import。产物带 custom section `maz_abi`（版本号 1 + 模式名），可由 `tools/maz_wasi_run.js`、wasmtime / wasmer 直接运行。输出、输入（行缓冲）、数字格式化与 S10 的 `sum`/`reverse`/`find` helper 在 WASI 目标上原生可用且与 `wasm32` 逐字一致；文件 I/O、`filesize`、`https_*` 由拒绝桩给出明确替代方案，不假装成功（S11b 待补）。完整的 import ABI、线性内存布局与 ELF/PE/WASM 语义差异清单见 [docs/WASI.md](docs/WASI.md) / [WASI.en.md](docs/WASI.en.md)。

### CI 与可信回归基线

`.github/workflows/ci.yml` 在每次 push / PR 自动跑，四个 job：

| Job | 内容 |
|-----|------|
| `regression` | Linux 必跑全套，经 `tools/ci_run.py --full` 统一汇总 |
| `prebuilt-smoke` | 下载最新 Release 的 `maz-cli-linux.zip`，用**预编译 `mazc`** 零 gcc/clang 跑冒烟（`tools/ci_smoke.py`） |
| `wasm` | Node 宿主侧的 WASM 相关回归子集 |
| `windows` | CI 配置元断言（纯 Python，不依赖编译器） |

`ci_run.py` 把每个脚本的 `SKIP` 明细单独收进**显式 SKIP 清单**并写入 `$GITHUB_STEP_SUMMARY`：有 SKIP 时结果写「通过, 但有 N 项显式 SKIP」，绝不混进「全部通过」。`test_semantic_check.py` / `test_diagnostics.py` / `test_target_dispatch.py` 被标为 **critical**（对应 M1 的 S1 语义、S2 诊断契约、S3 目标分派三项），critical 项被 SKIP 或直接失败即整个 job 失败。`ci_smoke.py` 不编译编译器本体，用现成二进制覆盖三条底线：类型错误 `E1090` 且 `--force-c` 绕不过、JSON 诊断与 `[error][E码][行:列]` 文本、`--target linux-aarch64` 报 `E1094`/真 WASM 与 PE 头字段。

### Windows I/O 等价性验证（零 Wine）

`in` 输入与文件读写在 Linux ELF（syscall）、Windows PE（Win32 API）、WebAssembly（宿主 import）三目标均原生直译完成，零外部工具链。Wine 是给 Linux 跑 `.exe` 用的，Windows 用户本就不需要它；Linux 用户想确认「直译产物 `.exe`」与「C 回退产物 `.exe`」等价也不必装 Wine：

1. 同一源码的直译 ELF 与 C 回退 ELF 在 Linux 上真实执行，比对退出码 / stdout / 写出文件；
2. 直译 ELF 与直译 PE 的数据段逐字节一致（共用 `nc_layout_data`）；
3. 直译 PE 的 Win32 I/O 导入齐备，且 17 项 IAT 重布局（IAT RVA `0x1300`）核对通过。

```bash
python3 tools/compare_win_io.py              # 零 Wine 等价确认（默认）
python3 tools/compare_win_io.py --with-wine  # 可选：装了 Wine 时追加实测两份 .exe
```

Linux 交叉验证需 `x86_64-w64-mingw32-gcc`；Windows 真机直接用本机 gcc，均不依赖 Wine。

---

## 12. 内嵌 helper 机器码重建

若修改了 helper 源码，需重新生成内嵌机器码（两侧 ORDER 必须一致，共用 `MH_IDX_*` 索引）：

```bash
gcc -c -O2 -fno-builtin -fno-stack-protector -fno-pic -mno-red-zone \
    -ffunction-sections -fdata-sections maz_native_helpers.c -o /tmp/h.o
python3 gen_helpers.py /tmp/h.o maz_native_helpers.h
x86_64-w64-mingw32-gcc -c -O2 -fno-builtin -fno-stack-protector \
    -ffunction-sections -fdata-sections maz_native_helpers_win.c -o /tmp/hw.o
python3 gen_helpers_win.py /tmp/hw.o maz_native_helpers_win.h
```

约束：helper 不得调用任何外部函数（含 `memcpy`/`printf`/libgcc）、不得引用全局变量/符号；编译后的目标文件必须无未解析重定位。`test_same_name_multitype.py` 里有「两份 blob 头与当前 helper 源码重生成结果逐字节一致」的防漏断言，防止改了源码忘记重新生成。

---

## 13. 语义一致性约定

直译后端与 C 回退路径之间曾暴露三处裂缝，现已统一：

| 项目 | 统一行为 |
|------|----------|
| `int` 宽度 | **32 位有符号**（与 `s32` 一致）；直译 ELF/PE/WASM 对变量、算术结果、字面量输出、函数参数与返回值做 32 位符号截断，与 C 回退 `int`、LLVM IR `i32` 对齐。`long` / `u64` / `s64` 仍为 64 位 |
| `double` 输出 | 定点最多 6 位小数、去尾零（`\|v\|>1e18` 输出 `inf`，NaN 输出 `nan`）；C 回退字面量改用 `%.17g` 发射以保 IEEE754 round-trip |
| 标准库能力 | core 层三目标原生（helper / 六类 I/O 语句）；std 层编译期 `E1096` + 替代方案；`fallback-c` 项 `E2001` 写明构造；权威清单 `docs/STDLIB.md` |
| 堆边界 | ELF/PE 数据段之后 32MB BSS **初始预留**（不撑大输出文件），S8 起带 freelist 复用/切分/基本释放，S8+ 起预留耗尽时按需映射独立段（ELF `mmap` / PE `VirtualAlloc`）；WASM 8MB 线性内存堆仍为 bump；`mh_alloc` 在溢出或映射失败时返回 0，helper 安全退化而不写空指针 |
| 统一空指针契约（S11） | WASM 线性内存地址 0 保留为**哨兵字节**、字符串常量从 1 起（ELF/PE 常量区起于 `0x4040C0`），于是 `ptr==0` 在三目标一律表示空/分配失败；helper 用 `if(!p)` 判空不必按后端分叉，新 helper 无需逐个审查地址 0 语义 |

`int_loop` / `f64_loop` / `str_concat` / `ptr_scan` / `struct_rw` 五个 workload 在直译 ELF、C 回退、WASM 三路径输出逐字一致。外部运行时 `out` 链构造已改用 `mh_sb_*` builder（2 倍摊销 + 旧缓冲回收），摊销线性；通用 `txt` 的 `+` 表达式链仍逐次复制累计 O(n²) 字节，超长拼接建议用 `box` 或走 C 回退（详见「堆复用与字符串 builder」）。

另有一条实现纪律：使用点的「目标类型提示」记录在 `Expr.coerce_type`，**不覆盖** `value_type`（真实推断类型，也是 `(name, type)` 复合键的退化依据）。混用两者会让 `nl_find_ident()` 拿目标类型去查声明类型的槽，落空报「变量未登记」。

---

## 14. 优化档位

| 档位 | 前端 | 直译后端 (ELF/PE) | C 回退 |
|------|------|-------------------|--------|
| `-O0` | 关闭 | 栈机直出 | `-O0` |
| `-O1`（默认，保守） | 常量折叠 + 死代码消除 | 栈机直出 | `-O1` |
| `-O2` / `-O3` / `-Ofast`（激进） | 同上 | 右操作数叶子直传寄存器，消除 `push/pop` 栈往返 | `-O2` / `-O3` |

所有档位**严格等价、不放宽浮点**，五 workload 四档 × 三路径输出逐字一致。热点循环实测 `-O3` 相对 `-O1` 提速约 1.2–1.3×（`int_loop`、`ptr_scan`）。

---

## 15. Win64 调用栈对齐

PE 生成代码调用 Win32 API / helper 前必须让 `rsp` 16 字节对齐（`callee` 入口 `rsp ≡ 8 mod 16`）。函数体起始 `rsp ≡ 8`，故 `ng_call_pad` 在 **`push_depth` 为偶数**时补 8 字节、`ng_call_unpad` 用同一判据恢复。早期实现按奇数补，基准反了：桩里一用 `movaps`（真实 Windows 的 `WriteFile` 等 API 内部常见）就会崩。全 IAT 桩动态回归（`tools/test_foreign_pe.py`）覆盖了该路径，正常值往返与 `E1071`/`E1072`/`E1073`/`E1074` 诊断均真跑通过；S7 扩展档（3 节、入口在堆之后）由同一副桩动态加载并真跑 spawn 全链路，是 31 项 IAT REL32 patch 的动态验证，另配「撤销 patch 必崩」负向夹具。

---

## 16. 图形界面

运行 `mazc_gui` 后，左侧文件浏览器选择源码文件（显示目录下所有文件），右侧选择编译模式（EXE / IR / OBJ）、调试与优化选项，点击编译即可在输出面板查看结果。

**GUI 与 CLI 共用同一个驱动**（M2S12）：界面只把选项翻译成与命令行完全同形的 `argv`，再调 `mazc_gui_run_cli`；语义检查、诊断契约、`--target` 分派与产物头兜底、标准库三态、WASI 目标在两边逐字一致。工具栏可直接选 `-O` / `-g` / `--target`（含 `wasm32-wasi`）/ `--force-c` / `--emit-c-only` / `-S` / `-c`，并暴露 `--allow-runtime`、`--trust-me` 与 JSON 诊断复选框。**同一源码 + 同一选项，GUI 与 CLI 的产出与报错一致**，由 `tools/test_gui_cli_parity.py` 回归保证；GUI 每次编译前重置长驻进程的全局状态，上一轮的信任开关不会残留。默认主力模式零依赖，不需要 `libmaz.a`；只有显式选择 C 工具链 / IR / OBJ 备选模式时才需要同目录配套文件与外部工具链。

---

## 17. 源文件约定

maz **不规定文件后缀，也不要求魔数**——哲学是「内容优于后缀与魔数」：只要内容合乎 maz 语法就可以编译。官方推荐后缀为 `.txt`，因为随时随地都能打开、跨设备兼容性最好。

代码层面同样如此：

- **输入分类只看字节内容**：`input_is_object()` 按内容嗅探 ELF/PE/COFF/Mach-O/ar/WASM 目标文件；`.o`/`.obj` 后缀但内容是 maz 源码照样编译。
- **不要求文件头魔数，也容忍文本魔数**：源码以 `main { ... }` 等语法起头即可，UTF-8 BOM 自动跳过；`lex_getc()` 按无符号字节读取，`0xFF` 不再被误判成 EOF。
- **输出目标与输入后缀解耦**：产物格式由 `-o` 后缀或显式 `--target` 决定。

```bash
python3 tools/test_no_suffix_magic.py   # 任意后缀/无后缀/BOM/目标文件嗅探/--target wasm 全回归
```

---

## 18. 信任程序员开关

C 语言同款哲学：默认保留全部检查，加上 `--trust-me`（别名 `--unchecked`）后一次性关闭，把越界与未定义行为的责任交还程序员：

| 检查 | 默认 | `--trust-me` |
|---|---|---|
| 作用域检查（未声明/重复变量 `E1042`/`E1043`） | 编译期拦截 | 放行 |
| 借用检查器（`E1011`–`E1015`） | 编译期拦截 | 放行 |
| 路径安全检查（shell 元字符 `E3008`） | 拒绝危险路径 | 放行 |
| 堆越界保护（`mh_alloc` 越界返回 0） | 开启 | 关闭 |

`--trust-me` **不能替代** `--allow-runtime`：后者是外部运行时编排专属的信任开关。

```bash
python3 tools/test_trust_me.py   # 两态行为对照全回归
```

---

## 19. 迷你内核（freestanding）

`examples/kernel.txt` 是一个不依赖 libc / 运行时的迷你内核，覆盖 `@entry` 入口、`asm volatile`、`struct`、`read_cr0`/`write_cr0`、`mb`/`rmb`/`wmb`、`atomic_add`/`atomic_xchg`、`spin_lock`/`spin_unlock`、`maz_putchar`（COM1 串口）、字符串常量与显式字节解引用 `*(u8)(p)`。

```bash
./mazc --freestanding -e _start examples/kernel.txt -o kernel.elf
python3 tools/run_kernel.py kernel.elf 'MAZ-KERNEL-OK\n'  # 需 pip install unicorn
python3 tools/test_kernel.py                              # 一键自包含回归
```

`run_kernel.py` 用 Unicorn 模拟执行内核 ELF，拦截 `in 0x3FD`（COM1 状态）与 `out 0x3F8`（COM1 数据），验证串口输出 `MAZ-KERNEL-OK\n` 逐字一致（191 条指令后 `hlt` 停机）。

**WASM 边界**：WASM 是沙箱字节码，没有端口 I/O、控制寄存器、`cli`/`hlt` 等特权指令，因此完整内核无法编译为 WASM；`--freestanding` 搭配 `--target wasm` 或 `.wasm` 输出会明确报 `E3010`。内核的纯计算子集（`examples/kernel_logic.txt`）仍可经直译后端编译为**真 WASM**，输出与原生 ELF 逐字一致。

---

## 20. 版本历史

| 版本 | 提交 | 主要内容 |
|------|------|----------|
| v1.0.0 | `8cc203c` | 首个跨平台 Windows/Linux GUI 版本 |
| v1.0.1 | `ab4eede` | A/B 类清单修复、构建产物 |
| v1.0.2 | `42a4e47` | P0.5 全局 I/O 统一、P1 前端、P2 运行期核心、P3 PE 扩 IAT、P4 ELF syscall、P5 同名多类型、P6 文档/回归/发布 |
| v1.0.3 | `4a1d32f` | 使用点类型分离、`mh_box_set` 扩容、WASM 复合键、PE spawn 全程动态执行与 Win64 栈对齐修复 |
| **已发布** | `6f03240` | 移除 `docx` 别名，新增 `buf(N)` 固定长度内联字符缓冲区 |
| **已发布** | `ac19dbc` | §8 `let` 变量变换与舍入策略（四路径同等实现） |
| **已发布** | `ac97374` | 中英双文重写 README / LANGUAGE / Windows 说明，落 SVG 单源主视觉 |
| v1.0.4 | `5a185ea` | 图标全层接入（`.rc`/`.ico`/GLFW 窗口图标/`.desktop`/README 顶图）与 GUI 重建 |
| **v1.1.0** | `b6c31cc` | M1「可信」：独立语义分析 pass、稳定诊断契约、`--target` 精确分派与产物头兜底、CI 与预编译冒烟、中英双文文档三态矩阵、20 套回归复核 |
| **v1.2.0** | `master` | M2「零依赖可用」，随主干 `release/` 交付（无 tag、无 Release）：代码规模分档与 PE 扩展档全 IAT 桩动态执行、堆 freelist 复用与 mmap/VirtualAlloc 增长、字符串 builder、标准库三态与 core 层、`wasm32-wasi` 标准 WASI 目标、GUI/CLI 统一驱动、`maz.toml` 清单与 `mazc build` + `maz.lock` 离线锁、4 模块示例项目、28 套回归复核 |
| **已发布（随源码）** | `35dc753` | `compile_cmd` 编译期挂点；`https_*` 禁长链后三目标原生直译 |
| **已发布（随源码）** | `84528c2` | M1S1 独立、后端无关的语义分析 pass，堵住漏检与假回退 |
| **已发布（随源码）** | `082c959` | M1S2 稳定诊断契约（JSON / E 码表 / `--version` / 完整 `--help`） |
| **已发布（随源码）** | `28e589c` | M1S2 修正：删除 `--fun`，沙雕报错文案永久保留 |
| **已发布（随源码）** | `c4e9f12` | M1S2 修正：文本诊断塞回 `[severity]` |
| **已发布（随源码）** | `621973c` | M1S3 `--target` 精确分派、产物头字段兜底（`E1094` / `E1095`） |
| **已发布（随源码）** | `b437e37` | M1S4 CI 工作流、SKIP 显式标记、预编译冒烟 |

**状态口径**：项目按「主线提交即视为已发布」记录；自 v1.2.0 起这条口径直接落到主干 `release/` 目录——编译产物（GUI/CLI zip、中英双文交付说明、清单与 SHA-256）纳入 git 跟踪，随 `master` 一起推送即完成交付，不再打新 tag / 建 Release / 上传资产。**v1.1.0 是最新、也是最后一个 GitHub Release**（M1「可信」版，tag `b6c31cc`），**GitHub Release 自 v1.1.0 起停更**；当前源码版本 v1.2.0 对应 M2「零依赖可用」交付，其产物在 `release/` 而非 Release 页面。历史资产口径：v1.1.0 页面上的三份 zip 曾由 **`5ebc4b5`（M2S13）** 替换上传（资产对应 `5ebc4b5`、tag 对应 `b6c31cc`），保留以便追溯。M2 的 S7–S16 全部合入主线并按 S16 完成 28 套复核（0 FAIL，SKIP 显式列出）。文档不编造尚不存在的 Release。


---

## 21. 已知限制

- **IR / OBJ 编译模式**依赖 `clang`；日常编译请使用默认的「原生机器码」或「WebAssembly」主力模式。直译 ELF 生成时自动加可执行权限，可直接运行。
- **Windows 下的 HTTPS / TLS**：MinGW-w64 通常不带 libcurl / OpenSSL 开发库，Windows 版运行时库对这些功能采用桩实现；其余（字符串、列表、I/O、socket、线程）完整可用。Linux 版保留完整 HTTPS / TLS。
- 仅在 C 工具链 / IR / OBJ 备选模式下，IDE 内编译才依赖 exe 同目录的 `libmaz.a` / `maz_runtime.h` / `maz_runtime.c`；请勿单独移动 exe。默认主力直译模式零依赖。
- 内核开发、SMP、Arena/借用检查等特性走 freestanding + LLVM IR 路径（依赖 clang），仍在实验阶段；WASM 沙箱不支持内核特权指令。
- `import` 的循环依赖 / 模块缺失统一走 `E1051` / `E1052` + `[行:列]`；`generic` 只报一次 `E1016` 并跳过该语句。
- 多文件链接在缺 `clang` 时自动降级为「生成 C → 宿主 C 编译器编 `.o` → 链接」；`freestanding` 内核缺 clang 时给 `E4002` 明确诊断。
- C 工具链调用失败时 `mazc` 返回非 0（`system()` 的 wait status 已归一化），CI / 脚本可直接用退出码判错。
- 内核里逐字符遍历字符串请用 `*(u8)(p)` 按字节解引用（IR 路径的 `char` 值语义为 32 位，直接 `*p` 会按 4 字节读取）。
- `tools/test_foreign_runtime.py` 仍有一条 SKIP：那是 **P2 的 C 回退 PE**（MinGW 编译带 CRT 的 `.exe`）在 Linux 无 wine 跑不了；PE 直译 spawn 全链路已由全 IAT 桩动态覆盖。

---

## 22. 图标与视觉识别

`assets/maz-icon.svg` 是**唯一的主视觉单源**（单色描边、`fill:none`、无任何文字与字形）：

| 规格 | 定值 |
|------|------|
| 外框 | 正六边形，尖顶朝上（外接半径 44，中心 50,50） |
| 选点 | 交替三顶点，三条径向辐条互成 120°（一条垂直向上、两条斜向下） |
| 内环 | 同心圆环（外缘 28 / 中线 25 / 内缘 22），环心**空心、不接文字** |
| 辐条 | 从顶点沿半径向内，**严格止于环外缘**；其延长线交于环心 |
| 线宽 | 六边形 = 环带 = 辐条 = 6，同一个 `stroke-width` |
| 顶点 | `stroke-linejoin="miter"`，**无圆角**；`stroke-linecap="butt"` |
| 颜色 | 主文件 `currentColor` + `prefers-color-scheme` 自适应；`maz-icon-light.svg` 为固定浅色反色版 |

几何只讲一件事：三个方向指向一个**空原点**。三个空着的顶点不是缺，是节奏（6 重对称降到 3 重，图形有了朝向）。

### 单源与派生

| 文件 | 角色 |
|------|------|
| `assets/maz-icon.svg` | 主视觉单源（唯一需要设计的图） |
| `assets/maz-icon-light.svg` | 固定浅色反色版，结构逐字相同，仅描边色不同 |
| `assets/maz.ico` | 多尺寸 Windows 图标（16/24/32/48/64/128/256，PNG 压缩条目） |
| `assets/maz-icon.rc` | Windows 资源脚本，`IDI_ICON1 ICON "maz.ico"` |
| `assets/maz.desktop` | Linux 桌面入口（`Icon=maz`） |
| `assets/hicolor/scalable/apps/maz.svg` | hicolor 主题图标，主 SVG 副本 |
| `maz_icon_rgba.h` | 64×64 RGBA 数组，供 `glfwSetWindowIcon` 使用，**不引入 PNG 解码依赖** |
| `tools/gen_icon_assets.py` | 由主 SVG 重新生成以上全部派生（需 `rsvg-convert` + Pillow） |

改主视觉后执行 `python3 tools/gen_icon_assets.py`，再跑 `python3 tools/test_icon_assets.py` 核对结构一致性；`test_p6_release.py` 另有发布包内素材的断言。

### 接入的各层

1. **`mazc_gui.exe` 图标**：`build_msys2.sh` 用 `windres` 把 `.rc` 编成 COFF `.o`（`.rsrc` 段）链进 exe；交叉构建时用 `WINDRES=x86_64-w64-mingw32-windres bash build_msys2.sh` 指定资源编译器。
2. **GLFW 运行时窗口图标**：`mazc_gui.cpp` 在 `glfwCreateWindow` 后调 `glfwSetWindowIcon`，像素来自 `maz_icon_rgba.h`；Linux 任务栏与 Windows 标题栏共用这一份。
3. **Linux 桌面入口**：把 `maz.desktop` 装到 `~/.local/share/applications/`、`hicolor/scalable/apps/maz.svg` 装到 `~/.local/share/icons/hicolor/scalable/apps/maz.svg`（或对应的系统级目录），`Exec` 按需改成 `mazc_gui` 的实际路径。
4. **仓库门面**：本页顶部 `<picture>` 顶图（深主题自动切反色版）与 GitHub social preview 均从同一份 SVG 导出，不再绘制第二套图形。
5. **发布包**：Windows 包含 `.ico` / `.rc` / SVG / `.desktop`，Linux 包含 SVG 与 `.desktop`，CLI 包附一份 SVG 便于二次使用。

### 范围边界

图标接入**只覆盖 maz 编译器本体与仓库门面**。**maz 编译出来的产物（原生 ELF / PE / WASM、GUI 内编译生成的 exe）自身的图标不由 maz 负责**——直译 PE 由 `maz_native.h` 手工构造，没有资源段，也不打算为产物加 `.rsrc`。产物图标归产物作者或宿主环境处理。

SVG 单源把「小尺寸糊成一坨」整类问题删掉了：无需备 16/24/32 简化稿、无需管字距、无需为反色另存一份图形。`.ico` 的多尺寸只是**导出档**，不是另一版设计。

## 23. 项目清单与模块搜索路径

`mazc` 会在**当前目录向上最多 8 层**查找 `maz.toml`；当前目录链没命中时，再从第一个输入文件所在目录向上找。清单是极简 TOML 子集，不引入第三方解析库：

```toml
[package]
name = "demo"
version = "0.2.0"
entry = "src/main.mz"

[modules]
paths = ["lib/", "vendor"]    # 也可写 root = "src"

[build]
out = "bin/demo"
target = "linux-x86_64"
opt = 2
```

- `[package]` 认 `name` / `version` / `entry`；`[modules]` 认 `paths`（字符串数组）与 `root`；`[build]` 认 `out` / `target` / `opt`（0–3）。
- 只认这三个节，`#` 整行注释与空行忽略；语法错报 **`E1097`**，路径/语义错（含 `..` 逃逸、空路径、超过 16 项、锁不一致）报 **`E1098`**，都带 `[行:列]`、非 0 退出、不产产物。
- 清单路径**优先于**默认搜索路径 `./`、`std/`、`modules/`、`/workspace/`；找不到清单时行为与旧版逐字兼容。
- 相对路径按**清单所在目录**解析，与当前工作目录无关；末尾缺 `/` 会自动补（`module_resolve_path` 用 `%s%s` 直接拼路径）。`--manifest maz.toml` 与自动发现的输出逐字一致。
- 开关：`--manifest <file>` 指定清单、`--no-manifest` 忽略清单、`--show-manifest` 打印解析结果与搜索路径表后退出。GUI 与 CLI 共用同一入口，且长驻状态在每次编译前重置。

### 单命令 build 与离线锁（S15）

`mazc build` 读 `[package].entry` 与 `[build]`，构造与 CLI 完全同形的 argv（如 `--manifest maz.toml --target linux-x86_64 -O2 -o bin/demo src/main.mz`）走同一驱动：语义检查、诊断契约、目标分派、后端选择一字不差。多模块靠 `import` + `use` 经 `[modules].paths` **内联 AST**，直译后端仍零依赖，不经过外部链接器；`vendor/` 这类目录离线携带依赖，没有在线 registry。

`maz.lock` 是**离线可复现锁**：记录清单、入口与递归 `import` 到的每个模块文件的 size 与 FNV-1a 64 哈希，外加编译器版本 / target / 优化档位；路径一律相对清单所在目录，故 `mazc build --manifest examples/demo-project/maz.toml --locked` 从别处也能复现。首次 `build` 自动生成锁，之后 `build` 与 `build --locked` 都先校验；任一参与文件被改动、锁条目增删或锁缺失（`--locked`）都报 `E1098` 并拒绝编译，确认刷新用 `mazc build --update-lock`。

完整 4 模块示例在 [`examples/demo-project/`](examples/demo-project/)（含随仓库交付的 `maz.lock`）：

```bash
cd examples/demo-project
mazc --show-manifest   # 清单解析 + 搜索路径表
mazc build             # → bin/demo
mazc build --locked    # 严格复现
./bin/demo             # demo / 6 / 6
```

**范围边界**：S15 没有包管理器、依赖版本解析与在线 registry；依赖以本地目录离线携带，一致性由锁保证。逐项回归见 `tools/test_manifest.py` 与 `tools/test_project_build.py`。

---

## 许可

[Apache License 2.0](LICENSE)
