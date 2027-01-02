# maz Compiler IDE — Windows Build Notes

[中文版](README_Windows.md) · [Project README (中文)](README.md) · [Project README (English)](README.en.md) · [Language Reference](docs/LANGUAGE.en.md)

This project is **cross-platform**: on Windows you can build the graphical IDE `mazc_gui.exe` with **g++ (MinGW-w64) only** — no clang / CMake / vcpkg. GLFW and Dear ImGui sources are vendored under `deps/`, so no network access is needed. **Linux is the primary platform**; Windows is a secondary compatibility target.

> Written against the current mainline source. **GitHub Releases are frozen at v1.1.0** (M1 "trustworthy"); the current source version **v1.2.0** (M2 "zero-dependency usability") ships its build artifacts in the mainline `release/` directory, with no new tag / Release. The M1 baseline and all M2 steps (including the shared GUI/CLI driver, `wasm32-wasi` and the `mazc build` offline lock) are merged into `master`.

## Contents

- [1. Toolchain Setup](#1-toolchain-setup)
- [2. One-Shot Builds](#2-one-shot-builds)
- [3. Running and Companion Files](#3-running-and-companion-files)
- [4. CLI Compiler](#4-cli-compiler)
- [5. Windows Back-End Capabilities](#5-windows-back-end-capabilities)
- [6. Changes Made for Windows Compatibility](#6-changes-made-for-windows-compatibility)
- [7. Equivalence Verification](#7-equivalence-verification)
- [8. Icon](#8-icon)
- [9. Known Limitations](#9-known-limitations)

---

## 1. Toolchain Setup (one time)

Install **MSYS2** (https://www.msys2.org/), then in the **UCRT64** terminal:

```bash
pacman -S mingw-w64-ucrt-x86_64-gcc
```

This provides `gcc` / `g++` / `ar`.

## 2. One-Shot Builds

### Option A: Double-click the batch file (simplest)

Double-click `build_windows.bat`. It locates the toolchain under `C:\msys64\ucrt64\bin` (or `mingw64\bin`) and builds automatically.

### Option B: MSYS2 terminal

From the **MSYS2 UCRT64** terminal, enter the project directory:

```bash
cd /c/path/to/maz
bash build_msys2.sh
```

### Option C: VS Code

Open the project folder in VS Code and press `Ctrl+Shift+B`; the default build task calls `build_msys2.sh`.

### Custom compilers

The script supports overriding compilers through environment variables, useful for other MinGW toolchains:

```bash
CC=gcc CXX=g++ AR=ar bash build_msys2.sh
```

### Using a Release archive (no build needed)

`maz-windows.zip` contains a rebuilt `build/mazc_gui.exe` with companion files in the same directory — just unzip and double-click. The archive also includes `build_msys2.sh` / `build_windows.bat` and the full source for rebuilding.

## 3. Running and Companion Files

```bash
./build/mazc_gui.exe
```

Or double-click `build\mazc_gui.exe`.

> **Runtime libraries**: `mazc_gui.exe` **statically links** the MinGW runtime (`libstdc++` / `libgcc`), so it needs neither `libstdc++-6.dll`, `libgcc_s_seh-1.dll` nor `libwinpthread-1.dll`; no extra DLL installation is required.

> **Companion files (important)**: use the whole `build/` directory; do not copy the exe out alone. Keep these beside the exe:
> - `maz_cn.ttf` — Chinese UI font (missing it renders Chinese as `?`)
> - `libmaz.a` / `maz_runtime.h` / `maz_runtime.c` — needed only by the C-toolchain / IR / OBJ alternate modes (default modes are zero-dependency)
>
> The program looks for these files in the exe's directory automatically.

## 4. CLI Compiler

Build just the compiler (gcc comes from MinGW on Windows):

```bash
gcc -o mazc.exe mazc.c -std=c99 -O2 -D_GNU_SOURCE
```

Common options:

```bash
mazc.exe input.txt -o output.exe      # default direct back end; .exe or --target windows-x86_64 emits native PE
mazc.exe --target windows-x86_64 input.txt -o output.exe
mazc.exe --force-c input.txt -o output.exe    # force C toolchain fallback
mazc.exe --allow-runtime input.txt -o output.exe  # allow external runtime orchestration (spawn)
mazc.exe --trust-me input.txt -o output.exe       # trust-the-programmer mode
mazc.exe --help
```

`--allow-runtime` and `--trust-me` are distinct gates: external runtime orchestration (`set` / `let ... run`) explicitly requires the former, and the latter cannot substitute for it (`E1077`).

## 5. Windows Back-End Capabilities

Windows artifacts have two paths — different mechanisms, identical semantics:

| Path | Dependencies | Notes |
|------|--------------|-------|
| **PE direct (primary)** | none | `maz_native.h` emits x86-64 machine code directly to construct PE32+; code section from RVA `0x1400`; IAT extended to 15 kernel32 imports (`CreatePipe` / `CreateProcessA` / `PeekNamedPipe` / `WaitForSingleObject` / `GetExitCodeProcess` / `TerminateProcess` / `GetTickCount`, etc.); no CRT |
| **C fallback (alternate)** | MinGW gcc + `libmaz.a` | Generates C, then compiles and links; explicitly selected by the GUI "C toolchain" mode; unsupported constructs automatically fall back with `E2001` |

PE direct natively supports: basic arithmetic and control flow, six unified I/O kinds (including `writefile` chains via "truncate on first item + append each remaining item"), `buf(N)`, `let` transforms and custom carry, same-name multi-type composite keys, pointers and structs, and the **full external runtime spawn chain** (`mh_foreign_exec` using `CreatePipe`×3 + `CreateProcessA` + `PeekNamedPipe`/`ReadFile`, a 30-second timeout and exit-code normalization).

Win64 stack alignment: at function-body start `rsp ≡ 8 (mod 16)`, so `ng_call_pad` adds 8 bytes when `push_depth` is **even**, guaranteeing 16-byte alignment before Win32 API calls; `tools/test_foreign_pe.py` dynamically verifies this path with a full IAT stub on Linux.

## 6. Changes Made for Windows Compatibility

| File | Change |
|------|--------|
| `maz_portable.h` (added) | Cross-platform layer: temp dirs, `getpid`, `pipe/dup/read/close`, `system()` tool names and null-device redirection |
| `mazc.c` | `sys/wait.h`/`libgen.h` included only on non-Windows; temp paths use the compatibility layer; `cc`/`clang`/`ar`/`rm` are configurable macros; linker is gcc on Windows |
| `mazc_gui.cpp` | Uses the compatibility layer; directory detection switched from `d_type` to `stat()` (MinGW's dirent has no `d_type`) |
| `deps/glfw/src/glfw_config.h` (added) | GLFW 3.4 Win32 + WGL build configuration |
| `build_msys2.sh` (added) | MSYS2/MinGW one-shot build script |
| `build_windows.bat` (added) | Double-click build script for Windows |
| `.vscode/tasks.json` | Cross-platform build task |

The original `build.sh` / `setup_headers.sh` (Linux builds) remain usable on Linux.

## 7. Equivalence Verification

On a real Windows machine, cross-verify with the native gcc. On Linux, install `x86_64-w64-mingw32-gcc` for a "no Wine" confirmation:

```bash
python3 tools/compare_win_io.py              # Wine-free equivalence check (default)
python3 tools/compare_win_io.py --with-wine  # optional: also run both .exe under Wine
python3 tools/test_foreign_pe.py             # PE direct IAT relayout / real helper execution / full IAT stub dynamic spawn
```

`compare_win_io.py` uses three evidence chains: run direct ELF and C-fallback ELF for the same source on Linux and compare; byte-compare the data sections of direct ELF and direct PE; verify the direct PE's Win32 I/O imports and the 15-entry IAT relayout.

`tools/test_foreign_runtime.py` still has one SKIP: that is the **P2 C-fallback PE** (a MinGW-built `.exe` with CRT) which cannot run on Linux without wine. The direct PE spawn chain is fully covered dynamically by the full IAT stub — the two are different things.

## 8. Icon

Step 4 of `build_msys2.sh` uses `windres` to compile `assets/maz-icon.rc` into a COFF `.o` (`.rsrc` section) and links it into `mazc_gui.exe`; `assets/maz.ico` exports seven sizes (16/24/32/48/64/128/256) from the master `assets/maz-icon.svg`. For cross builds (producing the Windows archive on Linux with MinGW), point at the cross resource compiler:

```bash
WINDRES=x86_64-w64-mingw32-windres CC=x86_64-w64-mingw32-gcc \
  CXX=x86_64-w64-mingw32-g++ bash build_msys2.sh
```

The window title-bar icon is set separately by `glfwSetWindowIcon` in `mazc_gui.cpp` from `maz_icon_rgba.h`, from the same source. For the geometry, `.desktop` / hicolor theme icon and the "output artifact icons are not maz's responsibility" boundary, see [README §22](README.en.md#22-icon-and-visual-identity).

## 9. Known Limitations

- **HTTPS / TLS on Windows**: MinGW-w64 usually lacks libcurl / OpenSSL dev packages, so the Windows runtime stubs `https_get` / `https_post` / TLS (returning empty values or errors); strings, lists, I/O, sockets and threads are fully functional. Linking automatically includes `ws2_32`. Linux keeps complete HTTPS / TLS support.
- **IR / OBJ modes** depend on `clang` to assemble LLVM IR; without clang on Windows these modes are unavailable — use the primary direct mode or the C fallback. IR mode also supports neither `buf(N)` nor `let` transforms (handled by boundaries / `E1079`).
- **The GUI and CLI share one driver**: UI options become a CLI-shaped `argv`, with identical semantic checks, diagnostics and backend selection. The toolbar exposes `--allow-runtime` / `--trust-me` / JSON diagnostics. Default modes are zero-dependency; only the C-toolchain / IR / OBJ alternates need `libmaz.a` beside the exe.
- **Paths are interpreted on the target machine**: interpreter paths in `set` and script paths in `let ... run` refer to the Windows filesystem; the compiler performs no cross-platform rewriting. For cross-machine deployment, use the `name(txt)` variable form so users supply their own at runtime.
- **WASM explicitly excludes external runtime orchestration**: a sandbox cannot spawn processes, so `--target wasm` rejects it; all other capabilities are implemented equally on WASM.
- Cross-compilation verification environment: Ubuntu 22.04 + `x86_64-w64-mingw32-*` 13.2, successfully producing a PE32+ `mazc_gui.exe`.
