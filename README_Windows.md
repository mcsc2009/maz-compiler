# maz 编译器 IDE — Windows 构建说明

[English version](README_Windows.en.md) · [项目说明](README.md) · [Project README (English)](README.en.md) · [语言语法参考](docs/LANGUAGE.md)

本项目已改造为**跨平台**，可在 Windows 上仅用 **g++（MinGW-w64）** 编译出图形界面 `mazc_gui.exe`，无需 clang / CMake / vcpkg；GLFW 与 Dear ImGui 源码内置于 `deps/`，无需联网。项目以 **Linux 为主要平台**，Windows 为次要兼容平台。

> 本文按当前主线源码编写。**GitHub Release 自 v1.1.0（M1「可信」版）起停更**；当前源码版本 **v1.2.0**（M2「零依赖可用」版）的编译产物随主干 `release/` 目录交付，不再打新 tag / 建 Release。M1 可信基线与 M2 全部步骤（含 GUI/CLI 统一驱动、`wasm32-wasi`、`mazc build` 离线锁）均已合入 `master`。

## 目录

- [1. 准备工具链](#1-准备工具链)
- [2. 一键构建](#2-一键构建)
- [3. 运行与配套文件](#3-运行与配套文件)
- [4. 命令行编译器](#4-命令行编译器)
- [5. Windows 平台后端能力](#5-windows-平台后端能力)
- [6. 为 Windows 兼容所做的改动](#6-为-windows-兼容所做的改动)
- [7. 等价性验证](#7-等价性验证)
- [8. 图标](#8-图标)
- [9. 已知限制](#9-已知限制)

---

## 1. 准备工具链（一次性）

推荐安装 **MSYS2**（https://www.msys2.org/），安装后在 **UCRT64** 终端执行：

```bash
pacman -S mingw-w64-ucrt-x86_64-gcc
```

这会提供 `gcc` / `g++` / `ar`。

## 2. 一键构建

### 方式 A：双击批处理（最简单）

双击 `build_windows.bat`。它会自动定位 `C:\msys64\ucrt64\bin`（或 `mingw64\bin`）下的工具链并构建。

### 方式 B：MSYS2 终端

在 **MSYS2 UCRT64** 终端进入项目目录：

```bash
cd /c/path/to/maz
bash build_msys2.sh
```

### 方式 C：VS Code

用 VS Code 打开项目文件夹，按 `Ctrl+Shift+B`，默认构建任务会调用 `build_msys2.sh`。

### 自定义编译器

脚本支持通过环境变量覆盖编译器，便于使用其它 MinGW 工具链：

```bash
CC=gcc CXX=g++ AR=ar bash build_msys2.sh
```

### 使用 Release 预编译包（无需构建）

`maz-windows.zip` 已包含重新构建的 `build/mazc_gui.exe` 与同目录配套文件，解压后双击即可运行；包内还带 `build_msys2.sh` / `build_windows.bat` 与完整源码，便于二次构建。

## 3. 运行与配套文件

```bash
./build/mazc_gui.exe
```

或直接双击 `build\mazc_gui.exe`。

> **运行库说明**：`mazc_gui.exe` 已**静态链接** MinGW 运行库（`libstdc++` / `libgcc`），不依赖 `libstdc++-6.dll`、`libgcc_s_seh-1.dll` 或 `libwinpthread-1.dll`，无需安装任何额外 DLL。

> **同目录配套文件（重要）**：请在 `build/` 目录整体使用，不要单独拷走 exe。exe 同目录需保留：
> - `maz_cn.ttf`：中文界面字体（缺失则中文显示为 `?`）
> - `libmaz.a` / `maz_runtime.h` / `maz_runtime.c`：仅在 C 工具链 / IR / OBJ 备选模式下需要的运行时库/头文件（默认主力模式零依赖）
>
> 程序会自动从 exe 所在目录查找以上文件。

## 4. 命令行编译器

单独编译编译器本体（Windows 下由 MinGW 提供 gcc）：

```bash
gcc -o mazc.exe mazc.c -std=c99 -O2 -D_GNU_SOURCE
```

常用选项：

```bash
mazc.exe input.txt -o output.exe      # 默认直译后端；指定 .exe 或 --target windows-x86_64 出原生 PE
mazc.exe --target windows-x86_64 input.txt -o output.exe
mazc.exe --force-c input.txt -o output.exe    # 强制 C 工具链回退
mazc.exe --allow-runtime input.txt -o output.exe  # 放行外部运行时编排 (spawn)
mazc.exe --trust-me input.txt -o output.exe       # 信任程序员模式
mazc.exe --help
```

`--allow-runtime` 与 `--trust-me` 是两道不同的闸：外部运行时编排（`set` / `let ... run`）必须显式加前者，后者不能替代（报 `E1077`）。

## 5. Windows 平台后端能力

Windows 产物有两条路径，行为不同但语义一致：

| 路径 | 依赖 | 说明 |
|------|------|------|
| **PE 直译（主力）** | 无 | `maz_native.h` 直接发射 x86-64 机器码构造 PE32+；代码段 RVA `0x1400` 起；IAT 扩到 15 项 kernel32 导入（`CreatePipe` / `CreateProcessA` / `PeekNamedPipe` / `WaitForSingleObject` / `GetExitCodeProcess` / `TerminateProcess` / `GetTickCount` 等）；零 CRT |
| **C 回退（备选）** | MinGW gcc + `libmaz.a` | 生成 C 后编译链接；GUI 里由「C 工具链」模式显式选择；遇到直译后端不支持的构造自动 `E2001` 回退 |

PE 直译原生支持的能力：基础运算与控制流、六类 I/O 统一语法（含 `writefile` 长链「链首截断 + 逐项追加」）、`buf(N)`、`let` 变换与自定义进位、同名多类型复合键、指针与结构体、**外部运行时编排 spawn 全链路**（`mh_foreign_exec` 用 `CreatePipe`×3 + `CreateProcessA` + `PeekNamedPipe`/`ReadFile` + 30 秒超时 + 退出码归一化）。

Win64 调用栈对齐：函数体起始 `rsp ≡ 8 (mod 16)`，`ng_call_pad` 在 `push_depth` 为**偶数**时补 8 字节，保证调用 Win32 API 前 16 字节对齐；`tools/test_foreign_pe.py` 用全 IAT 桩在 Linux 上动态验证了该路径。

## 6. 为 Windows 兼容所做的改动

| 文件 | 改动 |
|------|------|
| `maz_portable.h`（新增） | 跨平台兼容层：临时目录、`getpid`、`pipe/dup/read/close`、`system()` 工具名与空设备重定向 |
| `mazc.c` | `sys/wait.h`/`libgen.h` 仅在非 Windows 引入；临时文件路径改用兼容层；`cc`/`clang`/`ar`/`rm` 用可配置宏；Windows 下链接器用 gcc |
| `mazc_gui.cpp` | 引入兼容层；临时文件路径改用兼容层；目录判断由 `d_type` 改为 `stat()`（MinGW 的 dirent 无 `d_type`） |
| `deps/glfw/src/glfw_config.h`（新增） | GLFW 3.4 的 Win32 + WGL 构建配置 |
| `build_msys2.sh`（新增） | MSYS2/MinGW 一键构建脚本 |
| `build_windows.bat`（新增） | Windows 双击构建脚本 |
| `.vscode/tasks.json` | 跨平台构建任务 |

原有的 `build.sh` / `setup_headers.sh`（Linux 构建）保留，Linux 下仍可使用。

## 7. 等价性验证

Windows 真机可直接用本机 gcc 交叉验证；Linux 上装 `x86_64-w64-mingw32-gcc` 后也能做「零 Wine」确认：

```bash
python3 tools/compare_win_io.py              # 零 Wine 等价确认（默认）
python3 tools/compare_win_io.py --with-wine  # 可选：装了 Wine 时追加实测两份 .exe
python3 tools/test_foreign_pe.py             # PE 直译 IAT 重布局/helper 实跑/spawn 全 IAT 桩动态执行
```

`compare_win_io.py` 的三段证据链：同源码直译 ELF 与 C 回退 ELF 真跑比对；直译 ELF 与直译 PE 数据段逐字节一致；直译 PE 的 Win32 I/O 导入齐备且 17 项 IAT 重布局核对通过。

`tools/test_foreign_runtime.py` 里仍有一条 SKIP：那是 **P2 的 C 回退 PE**（MinGW 编译带 CRT 的 `.exe`）在 Linux 无 wine 跑不了；PE 直译 spawn 全链路已由全 IAT 桩动态覆盖，两条不是一回事。

## 8. 图标

`build_msys2.sh` 的第 4 步用 `windres` 把 `assets/maz-icon.rc` 编成 COFF `.o`（`.rsrc` 段），再链进 `mazc_gui.exe`；图标位图 `assets/maz.ico` 由主视觉 `assets/maz-icon.svg` 导出 16/24/32/48/64/128/256 七档。交叉构建（Linux 上用 MinGW 生成 Windows 包）时指定资源编译器：

```bash
WINDRES=x86_64-w64-mingw32-windres CC=x86_64-w64-mingw32-gcc \
  CXX=x86_64-w64-mingw32-g++ bash build_msys2.sh
```

窗口标题栏图标另由 `mazc_gui.cpp` 的 `glfwSetWindowIcon` 从 `maz_icon_rgba.h` 设置，与 exe 资源图标同源。规格、`.desktop`、hicolor 主题图标与「产物图标不由 maz 负责」的边界见 [README §22](README.md#22-图标与视觉识别)。

## 9. 已知限制

- **Windows 下 HTTPS / TLS**：MinGW-w64 通常不带 libcurl / OpenSSL 开发库，因此 Windows 版运行时库对 `https_get` / `https_post` / TLS 系列采用桩实现（返回空值或错误）；字符串、列表、I/O、socket 网络、线程等功能完整可用。链接已自动带上 `ws2_32`。Linux 版保留完整 HTTPS / TLS。
- **IR / OBJ 编译模式**依赖 `clang` 编译 LLVM IR；Windows 若未安装 clang，这两种模式不可用，请使用默认的主力模式或 C 回退。IR 模式也不支持 `buf(N)` 与 `let` 变换（分别按边界处理、报 `E1079`）。
- **GUI 与 CLI 共用同一驱动**：界面选项翻译成同形 `argv`，语义检查、诊断与后端选择一致；工具栏已有 `--allow-runtime` / `--trust-me` / JSON 诊断开关。默认主力模式零依赖，仅 C 工具链 / IR / OBJ 备选模式需要同目录 `libmaz.a` 等配套文件。
- **路径按运行目标机解释**：`set` 里的解释器路径与 `let ... run` 里的脚本路径按 Windows 文件系统解释，编译器不做跨平台路径改写。跨机器部署请用 `name(txt)` 变量形式让用户在运行期输入。
- **WASM 明确排除外部运行时编排**：spawn 进程沙箱装不下，`--target wasm` 专属拒绝；其余能力 WASM 同等实现。
- 交叉编译验证环境：Ubuntu 22.04 + `x86_64-w64-mingw32-*` 13.2，已成功产出 PE32+ 的 `mazc_gui.exe`。
