# maz 编译器 IDE — 发布说明

[English version](release_notes.en.md) · [项目说明](README.md) · [语言语法参考](docs/LANGUAGE.md)

> 本文为工作区随发布包附带的发布说明，按**当前仓库源码状态**编写。
> **v1.2.0** 是本次**主干交付**的版本（M2「零依赖可用」里程碑）：解除规模上限、堆增长与字符串 builder、标准库三态、标准 WASI 目标、GUI/CLI 统一驱动、单命令 build 与离线锁全部落地。**GitHub Release 自 v1.1.0 起停更**，编译产物随仓库 `release/` 目录交付，不再打 tag / 建 Release / 上传资产。

## v1.2.0 · M2「零依赖可用」

本版把 M2 的 S7–S16 全部带入主干 `release/` 交付：**不装 gcc/clang 的机器上，一条命令构建并运行**，出错给准确行列与类型信息，不会悄悄换后端或假报成功。三份 zip 与本文双文说明均纳入 git 跟踪，随 `master` 推送即完成交付。

### 1. 解除零依赖路径的规模上限（S7）
代码段从固定间距改成**两档布局**：紧凑档不变，超过间距就整体搬到堆之后的新段重生成一遍（ELF 新增第 2 个 `PT_LOAD`，PE 新增第 3 个 `.text2`），数据段与堆的绝对地址一律不动，helper blob 的机器码字节一个没改。PE 侧 31 项 IAT REL32 patch 由生成表重算，**全 IAT 桩动态执行**配合负向夹具真跑扩展档：1600 行大程序跳进入口，经 `CreatePipe`/`CreateProcessA` 往返输出 `7,8,3.5`。5000 行程序 ELF 直译真跑输出 99。超过 8MB 绝对保护上限才回退 C。

### 2. 堆增长与字符串 builder（S8 / S8+）
每块带 8B 头 `[size|USED]`，`mh_free` 校验后插回单向 freelist，`mh_alloc` 先 first-fit 命中、可切分剩余块；堆耗尽时走独立映射段（ELF 裸 `SYS_mmap`/`SYS_MUNMAP`，PE 新增 `VirtualAlloc`/`VirtualFree` 两项 kernel32 导入，IAT 15→17 项并重布局到 RVA `0x1300`）。32MB BSS 由此从「硬上限」降级为**初始预留**；`mh_heap_stat` 暴露 used/reused/peak/free_blocks。字符串侧 `mh_sb_new/append/finish` 用 2 倍摊销扩容 + 旧缓冲回收，把 `ng_foreign_run` 写侧的 O(n²) 累加改成近似线性：1000 次 append 的 bump 累计仅 1952B（concat 约 500KB）。WASM 侧仍是 8MB bump 硬上限，通用 `txt` 的 `+` 链仍逐次复制，均如实标注。

### 3. 标准库三态与 core 层（S9 / S10）
单一数据源 `g_stdlib_caps[]`：26 项 API × core/std 两层 × 三目标三态（原生 / 回退 C / 不支持），每项带直译载体、替代方案、专属 E 码与绑定回归脚本；`mazc --list-stdlib` 与 `docs/STDLIB.md` 双文从同一份表导出。编译期能力检查挂在语义 pass 之后，命中不支持项报 `E1096` + `[行:列]` + 替代方案，挡住静默换 C 产物。core 层新增 `sum` / `reverse` / `find` 三个方法，三目标与 C 回退输出逐字一致；方法调用现在也能用在赋值右值。WASM 数据区留 1 字节哨兵（地址 0 保留为「空」），三目标 helper 一律可判 `ptr==0`，不必逐个审。

### 4. `wasm32-wasi` 成为标准目标（S11）
产物用纯 `wasi_snapshot_preview1` import、带 `maz_abi` 版本段，能在 wasmtime / wasmer / node WASI 直接跑，不再依赖仓库自带 Node runner 的 13 个自定义 `env` import。配套最小运行器与中英双文差异清单；对沙箱不支持的能力给明确编译期/运行期提示，不假装成功。原自定义宿主目标仍保留。

### 5. GUI 与 CLI 同源（S12）
`main` 拆成 `maz_cli_main`，GUI 经 `mazc_gui_run_cli` 传**与命令行完全同形的 argv** 走同一驱动；长驻进程每次编译前 `maz_cli_reset_state` 清全局状态。S1 语义检查、S2 诊断、S3 目标分派与产物头兜底、S9 能力矩阵、S11 WASI 目标两边自动逐字一致。去掉强制 C 回退的旁路，工具栏改为同源的 `--force-c` / `--emit-c-only`；`-O` / `-g` / `--target` / `--allow-runtime` / `--trust-me` / JSON 诊断等选项在 GUI 暴露。**「GUI 内编译走 C 回退且无 `--allow-runtime`」的旧口径至此消失。**

### 6. 清单、单命令构建与离线锁（S14 / S15）
`maz.toml` 极简 TOML 子集、不引第三方解析库，相对路径按清单所在目录解析。新增 `[build]` 节（`out` / `target` / `opt`）与 `mazc build`：读清单后构造与 CLI 完全同形的 argv 走同一驱动，多模块靠 `import` + `use` 经 `[modules].paths` **内联 AST**，直译后端仍零依赖、不过外部链接器。`maz.lock` 记录清单、入口与递归 import 到的每个模块文件的 size 与 FNV-1a 64 哈希，外加编译器版本 / target / 优化档位；路径相对清单目录，配合 `--locked` 严格复现、`--update-lock` 刷新，不一致报 `E1098` 并拒绝编译。4 模块示例在 `examples/demo-project/`：

```bash
cd examples/demo-project
mazc build             # → bin/demo
mazc build --locked    # 严格复现
./bin/demo             # demo / 6 / 6
```

S15 没有包管理器、依赖版本解析与在线 registry；依赖以本地目录（示例里是 `vendor/thirdparty/`）离线携带，一致性由锁保证。

### 7. 复核与顺手修掉的真问题（S16 / bugfix）
全套 28 套回归 **23 PASS / 5 显式 SKIP / 0 FAIL**，三条 critical 全绿。补 `maz_emit_c_source` 前置声明并加 `test_clang_build.py` 护栏（clang 16+ 对隐式声明直接 error，而 `test_kernel.py` 的 HOST_CC 优先 clang、`ubuntu-latest` 预装 clang）；修 WASM 比较点 opcode 注释口径、S8 遗留的第二幅 IAT 桩、helper ORDER 变动后 5 处硬编码断言，以及 P05 缺开发头时按 S4 规则显式 SKIP 而非误判 FAIL。

## 版本速览

| 版本 | 提交 | 状态 | 主要内容 |
|------|------|------|----------|
| v1.0.0 | `8cc203c` | 已发布 | 首个跨平台 Windows/Linux GUI 版本 |
| v1.0.1 | `ab4eede` | 已发布 | A/B 类清单修复、构建产物 |
| v1.0.2 | `42a4e47` | 已发布 | 全局 I/O 统一、外部运行时编排前端与运行期核心、PE 扩 IAT、ELF syscall、同名多类型、文档/回归/发布 |
| v1.0.3 | `4a1d32f` | 已发布 | 后端一致性修复与遗留验证补齐 |
| **已发布** | `6f03240` | 合入主线 | 移除 `docx` 别名，新增 `buf(N)` 固定长度内联字符缓冲区 |
| **已发布** | `ac19dbc` | 合入主线 | §8 `let` 变量变换与舍入策略（四路径同等实现） |
| **已发布** | `ac97374` | 合入主线 | 中英双文重写 README / LANGUAGE / Windows 说明，落 SVG 单源主视觉 |
| v1.0.4 | `master` | 已发布 | 图标全层接入与 GUI 重建 |
| **已发布（随源码）** | `32560e2` | 合入主线 | M1「可信」实施：S1–S5 六个提交与全套复核 |
| v1.1.0 | `master` | 已发布 | M1「可信」交付，两个 GUI 与三份包重建 |
| **v1.2.0** | `master` | 随主干 `release/` 交付 | M2「零依赖可用」交付（无 tag、无 Release），28 套复核 0 FAIL |

**以 Linux 为主要平台、Windows 为次要平台**；GUI 仍为 Dear ImGui + GLFW，编译器为同一份 `mazc.c`。

## 交付产物

自 v1.2.0 起，以下三份包存放于仓库 **`release/`** 目录并纳入 git，随 `master` 推送即完成交付；GitHub Release 停更于 v1.1.0，不再上传资产。

- **Linux 版（主）**：`maz-linux.zip` —— 含重新构建的 `build-linux/mazc_gui`，同目录附带 `libmaz.a`、`maz_runtime.h/.c`、`maz_cn.ttf`，以及完整源码、文档（中英双文）与 `build_linux.sh`。
- **Windows 版（次）**：`maz-windows.zip` —— 含本次用 MinGW-w64 交叉重建的 `build/mazc_gui.exe`（内置版本串 1.2.0，含 S12 统一驱动与 `.rsrc` 图标），同目录配套文件同上，以及 `build_msys2.sh` / `build_windows.bat`。
- **命令行版**：`maz-cli-linux.zip` —— 单文件 `mazc` 命令行编译器 + 运行时库/头文件，便于脚本与 CI 直接调用。

三个包内的 `mazc.c`、`maz_native.h`、helper 机器码头、回归脚本与 GUI 二进制按当前源码同步。请保持可执行文件与配套文件在同一目录，中文显示与「GUI 内编译 maz 程序」依赖它们。

## v1.0.3 修复内容

v1.0.3 不含新语法，集中修复 v1.0.2 之后发现的四处后端一致性问题，并把两条遗留验证边界补成真实覆盖：

### 1. 使用点目标类型与 P5 复合键分离（`4105f84`）

`infer_stmt` 的 `STMT_INDEX_ASSIGN` 在 box 元素按 i64 存储时，会把右值表达式根节点的 `value_type` 覆盖成 `TYPE_LONG_LONG`，污染 `(name, type)` 复合键，使 `nl_find_ident()` 拿目标类型去查声明类型的槽、落空报「变量未登记」。`STMT_FIELD_ASSIGN` / `STMT_DEREF_ASSIGN` 有同类覆盖。

修复：`Expr` 新增 `coerce_type`，四处覆盖改写到它，`value_type` 永远保持真实推断类型；生成层通过 `nc_expr_type()` 在需要时读取目标类型。顺带补齐「统一 I/O 之外也需要 `name(type)`」——表达式位置现识别为类型化变量引用（支持 `long long` 双词后缀）。

### 2. `mh_box_set` 越界自动扩容（`fbf007c`）

旧 helper 在 `idx >= size` 时直接 return，空 box 上 `arr[0] <== 7.` 被静默吞掉，直译后端读出 0，而 C 后端会扩容补零输出 7。修复为按 2 的幂扩容、补零、`size = idx+1`；bump 堆不能 realloc，扩容时另分配并拷贝。

### 3. WASM `nw_*` locals 改 `(name, type)` 复合键（`e1a745b`）

原按名字单键查，三个同名不同类型变量在 WASM 里共用一个 local；退回单键时生成的 `.wasm` 连 `WebAssembly.Module()` 都编译不过。新增 `nw_find_ex` / `nw_local_ident`，口径与 NC 侧一致。

### 4. PE spawn 全程动态执行 + Win64 栈对齐修复（`e1a745b`）

`tools/test_foreign_pe.py` 内嵌**全 IAT 桩**，把 PE 的 `.text`/`.data` 原样 mmap 到 `0x400000`、15 个 IAT 槽填 `ms_abi` 桩，用 Linux 原语模拟 Win32 API，从 PE 入口跳进去真跑全链路，无 wine 也不再记 SKIP。顺带修了一个被 SKIP 掩盖的真 bug：`ng_call_pad` 原按 `push_depth` 奇数补 8 字节，正确判据是**偶数补 8**，基准反了会让 `ng_foreign_eprint` 调 Win32 API 时 `rsp` 差 8 字节而崩。

## v1.0.4 带入的四个提交

### `buf(N)` 固定长度内联字符缓冲区（`6f03240`）

移除只是 `txt` 别名的 `docx`，新增 `buf(N)`（相当于 C++ 的 `char a[N];`）：N 为 1..4096 的十进制常量（`E1083` / `E1084`），声明时清零、NUL 结尾，下标字节读写、整体按 C 字符串输出、`len` 返回容量。C 回退 / ELF / PE / WASM 四路径语义一致，WASM 侧启用线性内存帧。本版边界：不支持整体赋值/拼接/函数参数/struct 字段/I/O 流入链，LLVM IR 模式不支持。

### §8 `let` 变量变换与舍入策略（`ac19dbc`）

值转换/拷贝语法 `let <源名>(<源类型>) ==> <目标名>(<目标类型>)[ ( <cmp><阈值> ) ].`：

- 仅浮点→整型需要舍入；默认四舍五入（half away from zero，不依赖 libm）。
- 自定义进位按**逐位数字比较**，支持 `>` / `>=` / `<` / `<=`；严格比较且 `digit_N == d` 时回落默认四舍五入；等于该数值也入由含等号形式覆盖。
- 负数源值在自定义进位路径直接报 `E1080`；阈值小数位数 > 15 报 `E1081`；两侧槽必须 `create` 过（`E1082`）；格式/比较符 `E1085`；方向非法 `E1086`。
- 括号内空白可省略，推荐紧凑写法 `(>0.2)` / `(<0.2)`；两种写法等价。
- C 回退、ELF/PE 直译（新增 `mh_round` 内嵌 helper）、WASM 直译（新增 `WH_ROUND` 字节码 helper）四路径同等实现；LLVM IR 模式报 `E1079`。

修掉的真问题：WASM helper 的 `f64.neg`/`floor`/`trunc` opcode 写错导致模块编译失败；直译后端源值裸读 64 位让 PE 侧整→浮算出乱数；`E1080` 诊断文案未在数据段布局前登记导致静默退出。

### 中英双文文档与 SVG 单源主视觉（`ac97374`）

`README.md` / `docs/LANGUAGE.md` / `README_Windows.md` 全面重写扩详细，各配英文版（`.en.md`）；新增 `assets/maz-icon.svg` 作为图标主视觉单源：正六边形 + 同心圆环 + 三条径向辐条，等宽线、无文字、无圆角，另有 `-light` 反色版。图标接入范围只覆盖 **maz 编译器本体与仓库门面**（`.rc` / `.ico` / GLFW 窗口图标 / `.desktop` / README 顶图 / social preview），**maz 编译产物自身的图标不由 maz 负责**。

### 图标全层接入与 GUI 重建

`assets/maz-icon.svg` 为唯一主视觉单源（正六边形 + 同心圆环 + 三条径向辐条，等宽描边、无文字、无圆角）。本次接入：`assets/maz.ico` 七档尺寸、`assets/maz-icon.rc` 经 `windres` 编进 `mazc_gui.exe` 的 `.rsrc`、`maz_icon_rgba.h` 供 `glfwSetWindowIcon` 设置窗口图标、`assets/maz.desktop` 与 hicolor scalable 主题图标、中英 README 顶图与 §22 章节。两个 GUI 与三份发布包按本次源码重建。图标范围只覆盖 maz 编译器本体与仓库门面，**maz 编译产物自身的图标不由 maz 负责**。


## v1.1.0 · M1「可信」

这是路线图的第一个里程碑交付，目标是**正确性底线与可信度**，不含新语言特性。

### 1. 独立、后端无关的语义分析 pass（S1）

`infer_program` → `scope_check_program` 收成单个 `semantic_check_program`，五个编译入口统一调用。堵住三个实测漏检：未 `create` 的赋值左值（`E1042`）、跨语句重复 `create`（`E1043`，按 `(name, type)` 复合键）、类型不匹配（`E1090`，期望/实际类型明确）。补 `E1091` 实参个数、`E1092` 字段不存在、`E1099` 内部编译器错误（带断言位置与最小复现）。`--force-c` / `-C` / `-S` / `-c` 都绕不过；分类为「用户代码错误 / 内部编译器错误 / 后端不支持」三类，`E2001` 只对合法但直译后端未实现的构造回退 C。

### 2. 稳定诊断契约（S2）

默认文本 `编译器小姐[error][E1090][3:20]: ...`：**沙雕文案是特色、永久保留**，`[severity]`（`error` / `warning` / `note`）是严谨性底线，二者恒定输出、无开关。`--error-format=json` 为显式结构化输出（字段固定）；稳定 E 码表经 `--list-error-codes` / `docs/DIAGNOSTICS.md` 导出，凭 E 码可定位文档锚点。补 `--version` 与完整 `--help`。

### 3. `--target` 精确分派，消灭假成功（S3）

精确目标表取代 `strstr` 模糊匹配：仅 `linux-x86_64` / `windows-x86_64` / `wasm32`（别名 `linux` / `windows` / `wasm`）。`linux-aarch64` / `riscv64` / `macos` 等报 `E1094`、非 0 退出、不产产物；校验在 `main` 唯一入口，直译 / C / LLVM IR / OBJ / `--force-c` 五条路径语义一致；显式 target 与 `-o` 后缀冲突同样早退。成功分支读产物头兜底（ELF `e_machine=62` / PE `Machine=0x8664` / WASM `\0asm` v1），不符报 `E1095` + 删产物 + 不回退 C。

### 4. CI 与可信回归基线（S4）

`.github/workflows/ci.yml` 四 job：`regression`（Linux 必跑全套）、`prebuilt-smoke`（下载 Release 的预编译 `mazc`，零 gcc/clang 真跑）、`wasm`（Node 矩阵）、`windows`（配置元断言）。`tools/ci_run.py` 把 SKIP 明细收进显式清单写入 `$GITHUB_STEP_SUMMARY`，有跳过时绝不报「全部通过」；S1/S2/S3 三套标 critical，被跳过或失败即 job 失败。

### 5. 中英双文文档与三态矩阵（S5）

六份 `.md` 同步：能力按 **原生支持 / 回退 C / 不支持** 三态逐项标注并绑定回归脚本；诊断表补 `E1087`–`E1095` / `E1099`；版本口径与 M1 七个提交对齐。`tools/test_doc_matrix.py` 做静态断言，CI 可对文档状态做快照。

## 验证

**28 套回归脚本**（自包含，临时目录内编译 `mazc` / `libmaz.a` 并真跑产物）；S16 全套复核 `python3 tools/ci_run.py --full` 结果 **23 PASS / 5 显式 SKIP / 0 FAIL**，SKIP 明细按 S4 规矩列出，未混入「全部通过」：

```bash
python3 tools/test_io_unified.py            # P0.5 六类 I/O 统一
python3 tools/test_runtime_frontend.py      # P1 前端语法/AST/诊断
python3 tools/test_foreign_runtime.py       # P2 运行期核心/协议/诊断
python3 tools/test_foreign_pe.py            # P3 PE 直译 (含 spawn 全 IAT 桩动态执行 + S7 扩展档)
python3 tools/test_foreign_elf.py           # P4 ELF 直译 (裸 syscall/零 libc)
python3 tools/test_same_name_multitype.py   # P5 复合键/box 扩容/WASM 复合键
python3 tools/test_buf_type.py              # buf(N) 四路径语义/诊断
python3 tools/test_let_transform.py         # §8 let 变换/四舍五入/自定义进位
python3 tools/test_p6_release.py            # 文档同步/错误收口/发布产物
python3 tools/test_bugfix_regression.py     # A/B 类修复
python3 tools/test_trust_me.py              # 信任开关两态
python3 tools/test_no_suffix_magic.py       # 输入不限后缀与魔数
python3 tools/test_kernel.py                 # 内核能力
python3 tools/compare_win_io.py             # 零 Wine 的 PE 等价确认
python3 tools/test_icon_assets.py           # 图标单源/派生/接入层
python3 tools/test_compile_cmd_https.py     # compile_cmd/https_* 三目标直译
python3 tools/test_semantic_check.py        # M1S1 语义分析 pass
python3 tools/test_diagnostics.py           # M1S2 诊断契约
python3 tools/test_target_dispatch.py       # M1S3 目标分派/头字段
python3 tools/test_doc_matrix.py            # M1S5 双文文档三态断言
python3 tools/test_code_size_limit.py       # M2S7 代码规模分档 (5k 行零依赖直译)
python3 tools/test_heap_builder.py          # M2S8+ 堆复用与 mmap 增长、字符串 builder
python3 tools/test_stdlib_matrix.py         # M2S9 标准库三态与跨后端一致性
python3 tools/test_wasi_target.py           # M2S11 标准 WASI 目标 / ABI 版本 / 运行器
python3 tools/test_gui_cli_parity.py        # M2S12 GUI/CLI 同一驱动、同选项同结果
python3 tools/test_clang_build.py           # clang 构建编译器本体 / 无隐式声明护栏
python3 tools/test_manifest.py              # M2S14 项目清单解析 / 模块搜索路径
python3 tools/test_project_build.py         # M2S15 单命令 build / 离线锁 / 多模块示例
python3 tools/ci_run.py --full              # CI 统一 runner (SKIP 显式汇总)
```

helper blob 现有 **37 个入口**，两侧 ORDER 一致、共用 `MH_IDX_*` 索引；回归脚本含「两份 blob 头与当前 helper 源码重生成结果逐字节一致」的防漏断言。
## 已知边界

- **GitHub Release 停更**：v1.1.0 是最新、也是最后一个 GitHub Release；v1.2.0 及之后的编译产物一律走主干 `release/` 目录，不打 tag、不建 Release、不上传资产。CI 的 `prebuilt-smoke` 仍下载最新 Release 的预编译 `mazc` 作零工具链冒烟基线，该基线固定于 v1.1.0。


- **零依赖是默认路径**：GUI 与 CLI 共用同一驱动与后端选择，GUI 也能产出直译 ELF/PE/WASM；只有 C 工具链 / IR / OBJ 备选模式需要同目录 `libmaz.a` / `maz_runtime.h` / `maz_cn.ttf`。
- **SKIP 显式列出**：S16 复核的 5 项 PASS_WITH_SKIP 都是环境缺工具（MinGW-w64、clang、unicorn、libcurl 开发头）或静态断言替代，不混入「全部通过」。PE 直译 spawn 全链路仍由全 IAT 桩动态覆盖。
- **WASM 明确排除外部运行时编排**：由能力表报 `E1096` + 替代方案，不产 `.wasm`、不新增 import、不设计降级；WASM 侧堆仍是 8MB bump 硬上限，无映射增长。
- 代码超过紧凑档间距（ELF `0x3F00` / PE `0x2C00`）时自动切扩展档，不再回退 C；仅超过 8MB 绝对保护上限才回退。通用 `txt` 的 `+` 链仍逐次复制（O(n²)），builder 只覆盖生成层写侧累加。
- 直译后端只支持语言子集；合法但尚未实现的构造才走 `E2001` 回退 C 并写明原因，`E1096` 类不支持项给替代方案、不静默换产物。逐项对照见 README「直译后端边界」与「能力三态口径」表。
- **S15 没有包管理器、依赖版本解析与在线 registry**：依赖以本地目录离线携带，`maz.lock` 保证一致性。
- `freestanding` 内核编译依赖 clang 汇编 LLVM IR；`https_get` 在关闭 curl 时为桩；Windows 下 HTTPS/TLS 的 C 回退运行时为桩实现，直译 PE 侧走系统 `curl.exe`。
