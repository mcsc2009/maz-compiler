# maz 编译器 IDE — Windows 构建说明

本项目已改造为 **跨平台**，可在 Windows 上仅用 **g++（MinGW-w64）** 编译出图形界面 `mazc_gui.exe`，无需 clang / CMake / vcpkg，GLFW 与 Dear ImGui 源码已内置于 `deps/`，无需联网。

## 一、准备工具链（一次性）

推荐安装 **MSYS2**（ https://www.msys2.org/ ），安装后在 **UCRT64** 终端执行：

```bash
pacman -S mingw-w64-ucrt-x86_64-gcc
```

这会提供 `gcc` / `g++` / `ar`。

## 二、一键构建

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

## 三、运行

```bash
./build/mazc_gui.exe
```

或直接双击 `build\mazc_gui.exe`。

> **运行库说明**：`mazc_gui.exe` 已**静态链接** MinGW 运行库（`libstdc++` / `libgcc`），不依赖 `libstdc++-6.dll`、`libgcc_s_seh-1.dll` 或 `libwinpthread-1.dll`，无需安装任何额外 DLL。

> **同目录配套文件（重要）**：请在 `build/` 目录整体使用，不要单独拷走 exe。exe 同目录需保留：
> - `maz_cn.ttf`：中文界面字体（缺失则中文显示为 `?`）
> - `libmaz.a` / `maz_runtime.h` / `maz_runtime.c`：在 IDE 里编译 maz 程序时的运行时库/头文件（缺失则「编译」失败）
>
> 程序会自动从 exe 所在目录查找以上文件。

## 四、本次为 Windows 兼容所做的改动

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

## 五、已知限制

- **Windows 下 HTTPS / TLS**：MinGW-w64 通常不带 libcurl / OpenSSL 开发库，因此 Windows 版运行时库对 `https_get` / `https_post` / TLS 系列采用桩实现（返回空值或错误）；字符串、列表、I/O、socket 网络、线程等功能完整可用。链接已自动带上 `ws2_32`，无需手动安装开发库。Linux 版保留完整 HTTPS / TLS。
- **IR / OBJ 编译模式**依赖 `clang` 编译 LLVM IR；Windows 若未安装 clang，这两种模式不可用，请使用默认的 EXE（C 代码）模式。EXE 模式只需 PATH 中有 `gcc`（MSYS2 UCRT64 自带）。
- 交叉编译验证环境：Ubuntu 22.04 + `x86_64-w64-mingw32-*` 13.2，已成功产出 PE32+ 的 `mazc_gui.exe`。
