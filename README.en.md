# maz — A Cross-Platform Compiled Language with a Graphical IDE

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/maz-icon-light.svg">
    <img src="assets/maz-icon.svg" width="128" height="128" alt="maz">
  </picture>
</p>

[中文版](README.md) · [Language Reference (中文)](docs/LANGUAGE.md) · [Language Reference (English)](docs/LANGUAGE.en.md) · [Windows Build Notes (中文)](README_Windows.md) · [Windows Build Notes (English)](README_Windows.en.md)

**maz** is an experimental statically typed compiled language, shipped with a graphical IDE (`mazc_gui`) built on Dear ImGui + GLFW. The compiler front end performs lexing, parsing, scope checking and type inference. The **primary back end is a zero-dependency direct code generator** that emits Linux ELF, Windows PE (`.exe`) and WebAssembly (`.wasm`) binaries directly, with no gcc / clang / LLVM involved in producing them. LLVM IR, object files and C transpilation remain as alternative paths. The project is licensed under **Apache-2.0**; **Linux is the primary target platform**, Windows a secondary compatibility target.

> This document describes the current mainline source. **GitHub Releases are frozen at v1.1.0** (the M1 "trustworthy" edition): since v1.2.0, build artifacts ship in the mainline `release/` directory (three archives + bilingual delivery notes + a manifest with SHA-256), with no new tags and no new Releases. The current source version is **v1.2.0** (the M2 "zero-dependency usability" edition); the M1 baseline and all M2 steps (code-size tiers, heap reuse and growth, the stdlib three-state matrix, `wasm32-wasi`, the shared GUI/CLI driver, `maz.toml` and the `mazc build` offline lock) are merged into `master` and shipped on the mainline. The `docx` type and the untyped `out ==> a ==> b.` form shown in older page snapshots are obsolete.

---

## Contents

- [1. Overview](#1-overview)
- [2. Compiler Pipeline and Architecture](#2-compiler-pipeline-and-architecture)
- [3. Back-End Matrix](#3-back-end-matrix)
- [4. Direct Back-End Capabilities](#4-direct-back-end-capabilities)
- [5. Direct Back-End Boundaries](#5-direct-back-end-boundaries)
- [6. Getting Started](#6-getting-started)
- [7. Command-Line Options](#7-command-line-options)
- [8. Language at a Glance](#8-language-at-a-glance)
- [9. Diagnostics](#9-diagnostics)
- [10. Repository Layout](#10-repository-layout)
- [11. Regression and Verification](#11-regression-and-verification)
- [12. Rebuilding Embedded Helper Machine Code](#12-rebuilding-embedded-helper-machine-code)
- [13. Semantic Equivalence Rules](#13-semantic-equivalence-rules)
- [14. Optimization Levels](#14-optimization-levels)
- [15. Win64 Stack Alignment](#15-win64-stack-alignment)
- [16. Graphical IDE](#16-graphical-ide)
- [17. Source File Conventions](#17-source-file-conventions)
- [18. Trust-the-Programmer Switch](#18-trust-the-programmer-switch)
- [19. Mini Kernel (freestanding)](#19-mini-kernel-freestanding)
- [20. Version History](#20-version-history)
- [21. Known Limitations](#21-known-limitations)
- [22. Icon and Visual Identity](#22-icon-and-visual-identity)
- [23. Project Manifest and Module Search Paths](#23-project-manifest-and-module-search-paths)
- [License](#license)

---

## 1. Overview

| Item | Detail |
|------|--------|
| Language | Statically typed, compiled, Chinese-style syntax (statements end with a period `.`) |
| Compiler | `mazc.c` — single-file C99 front end + multiple back ends; `maz_native.h` — zero-dependency direct back end |
| Runtime | `maz_runtime.c` / `maz_runtime.h` — typed runtime library (strings, lists, files, networking, threads) |
| GUI IDE | `mazc_gui.cpp` (GLFW 3.4 + Dear ImGui docking branch, sources vendored under `deps/`) |
| Outputs | Linux ELF, Windows PE32+, WebAssembly module, LLVM IR (`.ll`), `.o`, transpiled C |
| License | Apache License 2.0 |
| Primary platform | Linux; Windows is a secondary compatibility target |

Two design principles:

1. **Zero dependencies first**: the common language subset is emitted directly as machine code; the resulting binary links neither libc / CRT / libgcc nor requires a toolchain on the target machine.
2. **Compatibility fallback**: unsupported constructs automatically fall back to the C toolchain path (printing `[E2001][line:col]`), so the full language remains usable.

---

## 2. Compiler Pipeline and Architecture

```
Source (any extension, content sniffing)
   │
   ├─ Lexer → Parser → AST
   ├─ Module prefix rewrite / alias rewrite (import/use)
   ├─ Scope check + borrow check
   ├─ Type inference (infer_stmt) → constant folding / DCE (by -O level)
   │
   ├─ Direct back end (primary)
   │    ├─ nc_check_stmt capability check ── unsupported → E2001, fall back to C
   │    ├─ Local variable table with (name, type) composite key + stack frame layout
   │    ├─ ng_* emits x86-64 machine code / nw_* emits WASM bytecode
   │    └─ Embedded helper blob (mh_* machine code, 26 entries)
   │         ├─ ELF: raw Linux syscalls
   │         ├─ PE : kernel32 IAT (15 entries), no CRT
   │         └─ WASM: bytecode helpers + 13 host imports
   │
   ├─ C fallback (alternate)  → generate C → gcc/MinGW → link libmaz.a
   ├─ LLVM IR (alternate)     → .ll → clang assembles to an object file
   └─ Link / emit
```

Key implementation files:

| File | Responsibility |
|------|----------------|
| `mazc.c` | Lexer, parser, AST, scope/borrow checking, type inference, IR generation, C code generation, driver and toolchain invocation |
| `maz_native.h` | Direct back end: `nc_*` local table and capability checks, `ng_*` x86-64 codegen, `nw_*` WASM codegen, ELF/PE/WASM file construction |
| `maz_native_helpers.c` | Embedded helper source (heap, strings, box, I/O, spawn, rounding), compiled to machine code and embedded into outputs |
| `maz_native_helpers_win.c` | Same, Win32 API edition (reuses the pure-compute part, replaces I/O and spawn) |
| `maz_native_helpers.h` / `_win.h` | Machine-code arrays and `MH_IDX_*` indices generated by `gen_helpers.py` / `gen_helpers_win.py` |
| `maz_runtime.c` / `.h` | Runtime library for the C fallback path |
| `maz_portable.h` | Cross-platform compatibility layer (temp dirs, `getpid`, pipes, tool names, null-device redirection) |

---

## 3. Back-End Matrix

| Back end | Trigger | Dependencies | Output | Notes |
|----------|---------|--------------|--------|-------|
| ELF direct | default (Linux host) | none | Linux x86-64 ELF | Single `PT_LOAD`, no `PT_INTERP`, no dynamic segment; `ldd` reports `not a dynamic executable` |
| PE direct | `--target windows-x86_64` or `-o *.exe` | none | Windows PE32+ | 15 kernel32 imports, code section from RVA `0x1400`, no CRT |
| WASM direct | `--target wasm` or `-o *.wasm` | none (a WASM host to run it) | `.wasm` binary | 13 host imports (print / scan / readfile / writefile / itoa / ftoa / filesize / https_get / https_post, etc.) |
| C fallback | automatic (`E2001`) or `--force-c` | gcc / MinGW + `libmaz.a` | executable | Full-language fallback; explicitly selected by the GUI "C toolchain" mode |
| LLVM IR | `-S` | clang (to assemble `.ll`) | `.ll` / `.o` | Used by system-level / kernel features |
| Object file | `-c` | host C compiler | `.o` | Multi-file compilation and linking |

`--target` accepts only `linux-x86_64` / `windows-x86_64` / `wasm32` (aliases `linux` / `windows` / `wasm`); unsupported architectures such as `linux-aarch64`, `riscv64`, `macos` fail explicitly with `E1094`, non-zero exit and no artifact, consistently across the direct / C / LLVM IR paths. After a successful direct build the artifact header is verified (mismatch → `E1095`). Whether an input is already an object file is decided by **content sniffing** (ELF/PE/COFF/Mach-O/ar/WASM), not by its extension.

**Capability three-state convention**: every capability claim is tagged **native / C fallback / unsupported** and bound to a regression script, so CI can snapshot the docs:

| Capability | State | Bound regression |
|------|----------|----------|
| Semantic checks (assignment LHS / duplicate declare / type mismatch), `--force-c` cannot bypass | native | `test_semantic_check.py` |
| Diagnostics contract (`--error-format=json`, E-code table, `--version`), `[severity]` levels | native | `test_diagnostics.py` |
| `--target` dispatch, artifact-header verification (`E1094` / `E1095`) | native | `test_target_dispatch.py` |
| Six-kind I/O, `buf(N)`, `let` transforms, same-name multitype composite key | native | `test_io_unified.py` / `test_buf_type.py` / `test_let_transform.py` / `test_same_name_multitype.py` |
| `https_*` no-chain, `compile_cmd` compile-time hook | native | `test_compile_cmd_https.py` |
| External runtime spawn (ELF raw syscalls / PE 15-entry IAT) | native; **unsupported on WASM** (sandbox exclusion) | `test_foreign_elf.py` / `test_foreign_pe.py` |
| Icon single source / derivatives / `.rsrc` wiring | native | `test_icon_assets.py` |
| `try` / `?` / `extern` / `arena` / kernel statements | **C fallback** (`E2001`, only for legal but unimplemented constructs) | `test_foreign_elf.py` / `test_p6_release.py` |
| Code-size tiers (compact / extended, 5k-line programs via the direct back end) | native | `test_code_size_limit.py` / `test_foreign_pe.py` (extended-tier spawn, full IAT stub dynamic run) |
| Standard-library three-state annotation (core native / std unsupported + alternative / fallback-c with reason), `--list-stdlib` capability list | native (compile-time capability matrix, three direct targets) | `test_stdlib_matrix.py` |
| Heap reuse + growth (freelist / splitting / mmap·VirtualAlloc mappings), amortized string builder | native (ELF/PE helpers, 32MB BSS as initial reserve); WASM still bump | `test_heap_builder.py` / `test_foreign_pe.py` |
| `generic` generics, WASM kernel privileged instructions | **unsupported** (`E1016` / `E3010`) | `test_trust_me.py` / `test_kernel.py` |
| CI suite list, explicit SKIP reporting, prebuilt smoke | native | `test_p6_release.py` / `test_doc_matrix.py` |

S10 adds three core method entries: `arr.sum()` (math reduction), `arr.reverse()` (in-place container reversal) and `s.find(t)` (first substring index), native on all three targets via embedded helpers / `WH_*`, also usable on expression right-hand sides. The std layer keeps its three-state annotation rather than pretending a C fallback is the standard library. The states are not rhetoric: `native` vs `C fallback` is delimited by `E2001` and `E1099`, and `unsupported` must carry a dedicated E-code with non-zero exit and no artifact. The authoritative per-API matrix is [docs/STDLIB.en.md](docs/STDLIB.en.md) (Chinese [STDLIB.md](docs/STDLIB.md)); `mazc --list-stdlib` emits the same machine-readable table. An `unsupported` entry reports `E1096` + alternative at compile time; C / IR paths are unaffected.

**Heap growth and string builder (S8 / S8+)**: the 32MB BSS of ELF/PE is no longer a monotonic-bump hard ceiling but an **initial reserve**. Each block carries an 8-byte `[size|USED]` header (plus a `BLK_MAPPED` bit since S8+); `mh_free` validates it and pushes it onto a singly-linked freelist, and `mh_alloc` first tries first-fit with splitting before advancing the bump pointer. `mh_heap_stat` exposes used/reused/peak/free_blocks/mapped_bytes/mapped_blocks for benchmarks. Heap metadata occupies `0x414000..0x414100` (BSS zero-fill), with the actual block start at `0x414100`. **When the reserve is exhausted `mh_heap_map` asks the host for a separate mapping**: the ELF side uses raw `SYS_mmap`/`SYS_MUNMAP` syscalls (no libc, no new dependency), the PE side uses two new kernel32 imports `VirtualAlloc`/`VirtualFree`. Mapped blocks carry `BLK_MAPPED` and `mh_free` returns them wholesale via `mh_heap_unmap` instead of the freelist. Consequently the PE IAT grew from 15 to **17 entries** and moved from RVA `0x1280` to `0x1300` (ILT stays at `0x1200`, giving a `0x100` gap = 32 slots, still clear of code at `0x1400`); the helper blob grew 32 → **34** entries (two platform hooks appended) and PE IAT REL32 patches 29 → **31**. The `mh_sb_new/append/finish` string builder grows geometrically and recycles old buffers via `mh_free`; the `acc = concat(acc, item)` accumulation in external-runtime `out` chains (the most concentrated O(n²) case) now uses it and is amortized linear. **Generic `txt` `+` expression chains still copy repeatedly**; WASM keeps an 8MB bump heap with no mapping growth.

**Code-size tiers (S7)**: in the compact tier code follows the file header and data stays at RVA `0x4000` (a gap of ELF `0x3F00` / PE `0x2C00`); beyond that gap the **extended tier** moves the whole code block past the heap to RVA `0x2014000`. Data/heap absolute addresses are unchanged, ELF gains a second `PT_LOAD` and PE a third `.text2` section, and no 32MB BSS hole is written to the file. REL32 entries in the PE helper blob that point at IAT slots are patched by the codegen layer against the new code base (offset table exported by `gen_helpers_win.py`); neither blob's machine-code bytes change. So 5k–10k-line programs no longer fall back to C; only the 8MB absolute guard limit does.


---

## 4. Direct Back-End Capabilities

The primary back end covers the following subset, **semantically identical across four paths (C fallback / ELF direct / PE direct / WASM direct)**:

- **Types**: `int` (32-bit signed), `long` / `long long` (64-bit), `double` (IEEE754 binary64), `char`, `txt`, `buf(N)`, `box`, fixed-width `u8`–`u64` / `s8`–`s64`, `struct`, pointers
- **Operators**: arithmetic and modulo, comparisons, bitwise (`&` `|` `^` `~` `<<` `>>`, including arithmetic right shift of negatives), logical (`&&` `||` with short-circuit), automatic promotion in mixed integer/float arithmetic
- **Control flow**: `if` / `else`, `while`, `for`, `break` / `continue`, `-goto` / labels (ELF/PE)
- **Functions**: user functions, `main`, typed ABI (`double` / `txt` / `box` / pointer parameters and returns; `txt` occupies a ptr+len slot pair)
- **Variables**: multi-variable `create`, type-suffixed assignment, same-name different-type variables (`(name, type)` composite key, independent stack slots)
- **Strings**: `txt` literal assignment, concatenation (`+`), six comparisons, `len`, `s[i]` indexed read/write
- **Lists**: `box` `push` / `pop` / `clear` / `len` / indexed read/write with automatic growth
- **Character buffers**: `buf(N)` inline byte array, byte-level indexed access, whole-buffer C-string output, `len` returns capacity
- **Pointers**: `&x` address-of, `*p` dereference and dereference assignment (native on ELF/PE/WASM, usable as function arguments)
- **I/O**: one unified "arrow + item chain" grammar shared by six statement kinds (`in` / `out` / `readfile` / `writefile` / `https_get` / `https_post`); variable items carry a type suffix, direction is strict, chains may be long, `next` is the newline exception
- **External runtime orchestration**: `set` registers an interpreter, `let ... run` spawns a process and exchanges values over stdin/stdout; `set` may carry `==> ("compile template")` to **call another compiler at compile time** before executing the artifact (native ELF/PE, available via C fallback, **explicitly excluded on WASM**)
- **`let` variable transforms**: value conversion/copy, default rounding, custom carry rules (equally implemented on all four paths)

The embedded helper blob currently has **27 entries** (including `mh_https`): raw Linux syscalls on ELF, kernel32 IAT calls on PE, and bytecode helpers on WASM. Both x86-64 blobs share one set of `MH_IDX_*` indices.

---

## 5. Direct Back-End Boundaries

Constructs outside the native subset print `[E2001][line:col]` and fall back to the C toolchain (`--force-c` forces that path):

| Construct | Direct back end | After fallback |
|-----------|-----------------|----------------|
| `?` error propagation, `try` / `catch` | unsupported | C toolchain (`E2001`) |
| `https_get` / `https_post` (**no long chains**) | **native**: ELF raw-syscall plaintext HTTP / PE reuses `mh_foreign_exec` with `curl.exe` / WASM host imports; one request fills one `txt` variable (`E1087`) | no fallback needed |
| `https://` TLS URLs (direct ELF), regex, socket/TLS, threads | unsupported | C toolchain + runtime library; direct ELF https accepts `http://` + dotted IPv4 only |
| `extern "C" function ...` FFI | unsupported | C toolchain (declared in function table, IR/C emits `declare`) |
| `arena` / `arena_alloc` / `arena_free`, `borrow` / `drop` | unsupported | C toolchain (IR path also works); expression form `arena_alloc(A, size)` returns a pointer |
| `atomic_add` / `atomic_xchg` / `spin_lock` / `mb` and other kernel statements | unsupported | C toolchain; first argument must be `&var`, otherwise `E1050` at parse time |
| Inline assembly, control-register access, `@entry` / freestanding kernel | unsupported | LLVM IR / C path (requires clang) |
| Multi-file linking, string-returning functions, structs with `txt` / nested fields | unsupported | multi-file via IR→.o→link; others fall back to C |
| `set` with `==> ("compile template")` | **native at compile time**: `%s`/`%o` template expanded and an external compiler invoked before `let ... run`; `E1088` (bad template), `E1089` (compile step failed) | — |
| `set` / `let ... run` external runtime orchestration | **native on Windows PE** (IAT extended to 15 kernel32 entries, no CRT, full spawn chain dynamically verified by a full IAT stub); **native on Linux ELF** (raw `pipe2`/`fork`/`execve`/`wait4`, no libc); C fallback retained (`--force-c`) | **explicitly excluded on WASM** (a sandbox cannot spawn processes) |
| `create a(int),a(long),a(double).` same-name multi-type | **native** (local table `(name, type)` composite key; WASM `nw_*` uses the same composite key) | C fallback disambiguates by type through the symbol table |
| `buf(N)` character buffer | **native** (identical on all four paths, inline N bytes) | unsupported in LLVM IR mode; use `txt` for whole-value assignment / concatenation / function args / struct fields |
| `let` variable transform and rounding | **native** (identical on all four paths, `mh_round` / `WH_ROUND` helpers) | LLVM IR mode reports `E1079` |
| Code exceeding the compact-tier gap (ELF `0x3F00` / PE `0x2C00`) | **auto-switches to the extended tier** (code moves past the heap; 2nd ELF `PT_LOAD` / PE `.text2`; data/heap addresses unchanged) | no fallback; only the 8MB absolute guard falls back to C |

Runtime stubs for `https_get`: when curl is disabled at build time (`-DMAZ_ENABLE_CURL=0`, or Windows MinGW without libcurl/OpenSSL dev packages), `maz_https_get/post` and the TLS family are **stubs** returning empty values / error codes instead of performing requests. To make real requests, build the runtime on Linux with curl/OpenSSL development packages (`libcurl4-openssl-dev`).

---

## 6. Getting Started

### 6.1 Using prebuilt artifacts

The Releases page provides three archives (Linux is the primary platform):

| Archive | Contents |
|---------|----------|
| `maz-linux.zip` | `build-linux/mazc_gui` plus `libmaz.a` / `maz_runtime.h` / `maz_runtime.c` / `maz_cn.ttf` in the same directory, full source and build scripts |
| `maz-windows.zip` | `build/mazc_gui.exe` (statically linked MinGW runtime, no extra DLLs) plus companion files and `build_msys2.sh` / `build_windows.bat` |
| `maz-cli-linux.zip` | Single-file `mazc` CLI compiler plus runtime library/headers, for scripts and CI |

> **Keep the companion files next to the executable**:
> - `maz_cn.ttf` — Chinese UI font; missing it renders Chinese as `?`
> - `libmaz.a`, `maz_runtime.h`, `maz_runtime.c` — needed **only by the C-toolchain / IR / OBJ alternate modes**; the IDE looks for them beside the exe first. The default "native / WebAssembly" modes are zero-dependency
>
> Do not copy the exe out on its own; keep the whole `build/` or `build-linux/` directory.
>
> **Asset commit**: the three v1.2.0 archives now live in the repository `release/` directory under git, so pushing `master` completes delivery; they are no longer uploaded to a GitHub Release. v1.1.0 is the last GitHub Release, its tag pointing to `b6c31cc` (M1 "trustworthy"), and its older assets were once replaced by `5ebc4b5` (M2S13).

### 6.2 Building from source

**Linux (primary)**

```bash
sudo apt install libgl1-mesa-dev libxrandr-dev libxinerama-dev \
                 libxcursor-dev libxi-dev libcurl4-openssl-dev
bash build.sh          # or bash build_linux.sh
```

**Windows (secondary, MSYS2 UCRT64 / MinGW-w64)**

```bash
pacman -S mingw-w64-ucrt-x86_64-gcc   # first-time setup
bash build_msys2.sh                    # output: build/mazc_gui.exe
```

You can also double-click `build_windows.bat`, or open the project in VS Code and press `Ctrl+Shift+B`. See [README_Windows.en.md](README_Windows.en.md).

### 6.3 Building just the CLI compiler

```bash
gcc -o mazc mazc.c -std=c99 -O2 -D_GNU_SOURCE
```

---

## 7. Command-Line Options

```bash
./mazc input.txt -o output        # compile and link to an executable
./mazc -c input.txt               # emit an object file .o only
./mazc -S input.txt               # emit LLVM IR (.ll) only
./mazc -C input.txt -o output     # transpile to C and compile
./mazc -g input.txt -o output     # emit debug information
./mazc -O2 input.txt -o output    # optimization level 0..3 (default -O1 conservative)
./mazc -Ofast input.txt -o output # aggressive (= -O3, strictly equivalent, no FP relaxation)
./mazc a.txt b.txt -o output      # multi-file compile and link
./mazc --target windows-x86_64 input.txt -o output.exe # cross emit a Windows PE
./mazc --target wasm input.txt -o output.bin        # explicit output target, not extension-based
./mazc hello.anything -o output   # input extension and magic number are unrestricted
./mazc --force-c input.txt -o output      # force the C toolchain fallback (for comparison)
./mazc --trust-me input.txt -o output     # trust-the-programmer mode (disables all checks)
./mazc --allow-runtime input.txt -o output  # explicitly allow external runtime orchestration
./mazc --freestanding -e _start examples/kernel.txt -o kernel.elf
./mazc --help                     # all options
```

`--allow-runtime` and `--trust-me` are two distinct gates: `set` + `let ... run` is equivalent to embedded command execution in the source and **requires** `--allow-runtime`; `--trust-me` cannot substitute for it (`E1077`).

---

## 8. Language at a Glance

Full syntax: [docs/LANGUAGE.md](docs/LANGUAGE.md) ([English](docs/LANGUAGE.en.md)). The points most likely to be misread from older docs:

**Six I/O statement kinds share one grammar**: `in` / `out` / `readfile` / `writefile` / `https_get` / `https_post`. Variable items **always carry a type suffix**; the inbound side accepts only `<==`, the outbound side only `==>`; chains can be long; `next` is the sole newline-control exception. **Carve-out**: `https_*` forbids long chains and takes exactly one `name(txt)` (`E1087`) — this restriction is what lets the direct back ends handle it natively.

```text
create a(int), b(int).
a(int) <== 10.
b(int) <== 20.
out ==> a(int) ==> b(int) ==> next.        // 1020\n
in <== a(int) <== b(int).                  // long chain, one read per item in order
```

**`buf(N)` is a fixed-length inline character buffer**, analogous to C++ `char a[N];`, distinct from `txt` (heap ptr+len dynamic string) and scalar `char` (8-bit integer). The old `docx` was merely an alias of `txt` and has been removed.

**`let` variable transforms** are value conversions/copies; here `==>` means "becomes", not "output":

```text
let a(int) ==> a(double).          // change type only
let a(int) ==> b(int).             // change name only
let a(double) ==> a(int)(>0.2).    // custom carry: round up when tenths > 2
```

Only float→integer needs rounding; the default is half-away-from-zero; `(>0.2)` / `(>=0.2)` / `(<0.2)` / `(<=0.2)` trigger carry via **digit-by-digit comparison**, and whitespace inside the parentheses is optional. Negative values on the custom-carry path report `E1080` directly.

**External runtime orchestration** mounts another language's interpreter and exchanges values over an stdin/stdout channel:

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

The value protocol is **one value per line** (newline-separated; spaces are ordinary characters inside a value) and **write-all-then-read-all**. The braces delimit the child-process channel and naturally contain only `in` / `out` (unified syntax, division of place). Paths may be hardcoded or supplied as `set Python <== (address(txt)).` at runtime to address differing developer/user machines (paths are interpreted on the machine that runs the artifact; the compiler performs no cross-platform rewriting). The variable form carries an equivalent **runtime path audit** to prevent arbitrary file execution.

---

## 9. Diagnostics

Compile-time and runtime errors uniformly use `E-code + [line:col]`, never a bare `exit(1)`. Main ranges:

| Range | Coverage |
|-------|----------|
| `E1011`–`E1016` | Borrow-check conflicts / unfreed borrows, generics planned (`E1016`) |
| `E1042`–`E1046` | Scope checks (undeclared/duplicate), function table / calls |
| `E1050`–`E1061` | Atomic first argument must be `&var`, missing/cyclic modules, alias overflow, missing headers, non-C ABI, missing-registration guards in traversal/codegen (`E1059` / `E1061`), codegen failure collection (`E1045`) |
| `E1070`–`E1079` | External runtime orchestration: alias, value parse / embedded newline, too few lines, extra-line warning, non-zero child exit, path, illegal statement in channel block, trust switch, I/O item declaration/arrow, explicit IR-path rejection |
| `E1087`–`E1089` | `https_*` no-chain; compile-template placeholder / dangerous char / variable form; compile step failed (normalized exit code) |
| `E1080`–`E1086` | `let` transforms: negative value, digit overflow, undeclared slot; `buf(N)` capacity invalid / out of range; threshold format / comparator; illegal rule direction |
| `E1090`–`E1095` | Semantic analysis: type mismatch, argument count, missing field, unsupported IR type op; unsupported/conflicting target (`E1094`), artifact-header mismatch (`E1095`) |
| `E1099` | Internal compiler error (assertion site + minimal repro hint) |
| `E2001` | Direct back end does not support this construct → automatic C toolchain fallback |
| `E3001`–`E3010` | Path / toolchain / kernel and WASM privileged-instruction boundaries (`E3010`: freestanding cannot emit a disguised WASM) |
| `E4001`–`E4003` | Toolchain invocation failures, missing clang, etc. |

For example, a negative value under custom carry, a target slot not `create`d, and a `readfile` inside the channel block yield `E1080` / `E1082` / `E1076` respectively, each with `[line:col]`.

**Stable diagnostics contract**: default text is **`编译器小姐[error][E1090][3:20]: ...`** — the personified prefix and playful wording are a project feature, always on with no switch; `[severity]` is `error` / `warning` / `note`, the rigor baseline. `--error-format=json` is explicit structured output (one JSON object per line: `severity` / `code` / `line` / `col` / `message` / `title` / `doc`), from the same source. `--list-error-codes` and **`docs/DIAGNOSTICS.md`** provide the stable E-code table and doc anchors (`--version` prints the compiler version); `E1099` is an internal compiler error, and `E2001` falls back to C only for legal constructs the direct back end does not implement.


---

## 10. Repository Layout

```
maz/
├── mazc.c                      Compiler front end + multiple back ends (IR / C / linking / driver)
├── maz_native.h                Zero-dependency direct back end (ELF/PE/WASM codegen)
├── maz_native_helpers.c        Embedded helper source (syscall edition)
├── maz_native_helpers_win.c    Embedded helper source (Win32 API edition)
├── maz_native_helpers.h / _win.h   Precompiled helper machine-code arrays + MH_IDX_* indices
├── gen_helpers.py / gen_helpers_win.py  Generate machine-code arrays from helper .o files
├── maz_runtime.c / .h          Typed runtime library (C fallback path)
├── maz_portable.h              Cross-platform compatibility layer
├── mazc_gui.cpp / mazc_gui_api.h   Graphical IDE (GLFW + Dear ImGui)
├── maz_icon_rgba.h             64x64 RGBA window-icon array (generated from the SVG)
├── build.sh / build_linux.sh  Linux one-shot builds
├── build_msys2.sh / build_windows.bat  Windows one-shot builds
├── setup_headers.sh            Runtime header installation script
├── deps/glfw/ deps/imgui/      Vendored dependency sources
├── assets/                    Icon master and all derivatives (see §22)
├── docs/LANGUAGE.md            Language reference (Chinese)
├── docs/LANGUAGE.en.md         Language reference (English)
├── examples/kernel.txt         Mini kernel (freestanding capability check)
├── examples/kernel_logic.txt   Pure-compute kernel subset (WASM-runnable)
├── tools/                      Regression and verification scripts (see §11)
├── README.md / README.en.md    Project docs (Chinese / English)
├── README_Windows.md / .en.md  Windows build notes (Chinese / English)
└── LICENSE                    Apache License 2.0
```

---

## 11. Regression and Verification

The repository ships **28 self-contained regression suites** (they build `mazc` / `libmaz.a` in a temp directory and actually run the artifacts); invoke with `python3 tools/xxx.py`:

| Script | Coverage |
|--------|----------|
| `test_io_unified.py` | P0.5 six-kind unified I/O (type suffix / long chain / strict direction / diagnostics) |
| `test_runtime_frontend.py` | P1 external-runtime front end (syntax / AST / diagnostics / traversal registration) |
| `test_foreign_runtime.py` | P2 runtime core (protocol / value round-trip / long chain / large-input temp file / E1071–E1078) |
| `test_foreign_pe.py` | P3 PE direct (IAT relayout, real helper machine-code execution, full IAT stub dynamic spawn) |
| `test_foreign_elf.py` | P4 ELF direct (raw syscalls / no libc / protocol diagnostics / helper ORDER consistency) |
| `test_same_name_multitype.py` | P5 composite key, use-site type separation, box growth, WASM composite key, PE IAT stub |
| `test_buf_type.py` | `buf(N)` four-path semantics / E1083–E1084 diagnostics / `docx` retirement |
| `test_let_transform.py` | §8 `let` transforms, default rounding, four cmp custom-carry rules, E1080–E1086 |
| `test_p6_release.py` | Doc sync, codegen error collection, verification of the three release zips |
| `test_bugfix_regression.py` | Historical A/B class bugfix regression |
| `test_trust_me.py` | Two-state behavior of the trust switch |
| `test_no_suffix_magic.py` | Extension/magic-free input, object-file sniffing |
| `test_kernel.py` | Self-contained kernel capability regression (compile + Unicorn emulation + WASM) |
| `compare_win_io.py` | Wine-free equivalence check between direct PE and C fallback (three evidence chains) |
| `test_compile_cmd_https.py` | `compile_cmd` compile-time hook, E1088/E1089 diagnostics, `https_*` no-chain + direct back ends |
| `test_icon_assets.py` | Icon single-source / derivative consistency / `.rsrc` and window-icon wiring (see §22) |
| `test_semantic_check.py` | M1S1 independent semantic pass (negative set, E-code snapshots, five-entry non-bypass) |
| `test_diagnostics.py` | M1S2 stable diagnostics contract (text / JSON / levels / E-code table / CLI) |
| `test_target_dispatch.py` | M1S3 exact target dispatch, artifact-header assertions, false-success guard |
| `test_doc_matrix.py` | M1S5 bilingual doc assertions (three states, diagnostics table, version state, stale numbers) |
| `test_code_size_limit.py` | M2S7 code-size tiers (5k-line ELF real run, PE 3 sections + IAT REL32 patch, compact tier non-regression) |
| `test_stdlib_matrix.py` | M2S9 three-state per-API assertions, E1096 rejection; S10 sum/reverse/find four-path equivalence |
| `test_heap_builder.py` | M2S8+ heap reuse and growth (free/split/double free/mmap mappings/release) + builder amortization, long out chain on three paths |
| `test_wasi_target.py` | M2S11 standard WASI target (pure preview1 imports / ABI version / Node WASI runner / four-path equivalence / rejection stubs) |
| `test_clang_build.py` | clang build of the compiler itself, forward-declaration / no-implicit-declaration guard (strict gcc equivalent fallback) |
| `test_project_build.py` | M2S15 single-command build, `maz.lock` generation/check/refresh, cross-directory reproduction, GUI/CLI parity, 4-module example |
| `test_manifest.py` | M2S14 manifest parsing, cwd independence, CLI switches, E1097/E1098 diagnostics, default-path compatibility |
| `test_gui_cli_parity.py` | M2S12 one shared driver: 13 option sets compared on exit code / diagnostics / artifact bytes, no state leakage in the long-lived process |

Helpers: `tools/maz_wasi_run.js` (minimal Node WASI runner, see "Standard WASI target" below), `tools/run_wasm.js` (WASM host), `tools/run_kernel.py` (Unicorn-emulated kernel ELF, intercepting the COM1 port), `tools/gen_icon_assets.py` (regenerates icon derivatives from the SVG master, see §22).

### Standard WASI target (M2S11)

`--target wasm32-wasi` (alias `wasi`) emits an artifact that imports **only the standard `wasi_snapshot_preview1`** interface: 7 WASI imports plus 13 internal shims, with no dependency on the repository's custom `env` host imports. Each module carries a `maz_abi` custom section (version 1 + mode name) and runs directly under `tools/maz_wasi_run.js`, wasmtime or wasmer. Output, input (line-buffered), number formatting and the S10 `sum`/`reverse`/`find` helpers are native on this target and byte-for-byte identical to `wasm32`. File I/O, `filesize` and `https_*` are explicit rejection stubs with a documented alternative — no fake success (S11b). See [docs/WASI.md](docs/WASI.md) / [WASI.en.md](docs/WASI.en.md) for the import ABI, linear-memory layout and the full ELF/PE/WASM semantic-difference list.

### CI and trustworthy regression baseline

`.github/workflows/ci.yml` runs on every push / PR with four jobs:

| Job | Coverage |
|-----|------|
| `regression` | Mandatory Linux full suite via `tools/ci_run.py --full` |
| `prebuilt-smoke` | Downloads the latest Release `maz-cli-linux.zip` and smokes the **prebuilt `mazc`** with zero gcc/clang (`tools/ci_smoke.py`) |
| `wasm` | WASM-related regression subset on a Node host |
| `windows` | CI config self-check (pure Python, no compiler needed) |

`ci_run.py` collects every script's `SKIP` detail into an **explicit SKIP list** written to `$GITHUB_STEP_SUMMARY`: when skips exist the result says "passed with N explicit SKIPs", never "all passed". `test_semantic_check.py`, `test_diagnostics.py` and `test_target_dispatch.py` are marked **critical** (M1's S1 semantics, S2 diagnostics contract, S3 target dispatch); a skipped or failing critical item fails the whole job. `ci_smoke.py` never builds the compiler itself: it uses the prebuilt binary to cover the three baselines — `E1090` type errors that `--force-c` cannot bypass, JSON diagnostics and `[error][E####][line:col]` text, and `--target linux-aarch64` reporting `E1094` plus real WASM/PE header fields.

### Windows I/O equivalence verification (no Wine)

`in` input and file I/O are natively compiled on all three targets — Linux ELF (syscalls), Windows PE (Win32 API), WebAssembly (host imports) — with no external toolchain. Wine exists to run `.exe` files on Linux; Windows users do not need it, and Linux users comparing a direct `.exe` against a C-fallback `.exe` do not need it either:

1. Run direct ELF and C-fallback ELF for the same source on Linux, compare exit code / stdout / written files;
2. Byte-compare the data sections of direct ELF and direct PE (shared `nc_layout_data`);
3. Verify the direct PE's Win32 I/O imports and the 15-entry IAT relayout.

```bash
python3 tools/compare_win_io.py              # Wine-free equivalence check (default)
python3 tools/compare_win_io.py --with-wine  # optional: also run both .exe under Wine
```

Cross-verification on Linux needs `x86_64-w64-mingw32-gcc`; on Windows the native gcc is used. Neither depends on Wine.

---

## 12. Rebuilding Embedded Helper Machine Code

After modifying helper source, regenerate the embedded machine code (the two ORDER lists must match; they share `MH_IDX_*` indices):

```bash
gcc -c -O2 -fno-builtin -fno-stack-protector -fno-pic -mno-red-zone \
    -ffunction-sections -fdata-sections maz_native_helpers.c -o /tmp/h.o
python3 gen_helpers.py /tmp/h.o maz_native_helpers.h
x86_64-w64-mingw32-gcc -c -O2 -fno-builtin -fno-stack-protector \
    -ffunction-sections -fdata-sections maz_native_helpers_win.c -o /tmp/hw.o
python3 gen_helpers_win.py /tmp/hw.o maz_native_helpers_win.h
```

Constraints: helpers must not call any external function (including `memcpy` / `printf` / libgcc), must not reference globals/symbols, and the compiled object must have no unresolved relocations. `test_same_name_multitype.py` includes a "both blob headers byte-identical to a fresh regeneration from current helper source" assertion to catch a forgotten regeneration.

---

## 13. Semantic Equivalence Rules

Three cracks once appeared between the direct back end and the C fallback; all are now unified:

| Item | Unified behavior |
|------|------------------|
| `int` width | **32-bit signed** (same as `s32`); direct ELF/PE/WASM apply 32-bit signed truncation to variables, arithmetic results, literal output, function arguments and returns, matching C fallback `int` and LLVM IR `i32`. `long` / `u64` / `s64` remain 64-bit |
| `double` output | Fixed point with at most 6 decimals, trailing zeros trimmed (`\|v\|>1e18` prints `inf`, NaN prints `nan`); C fallback emits literals with `%.17g` to preserve IEEE754 round-trip |
| Standard-library capabilities | core native on three targets (helpers / six I/O statements); std rejected at compile time with `E1096` + alternative; `fallback-c` uses `E2001` with the construct stated; authoritative list `docs/STDLIB.en.md` |
| Heap bounds | 32MB BSS **initial reserve** after the ELF/PE data section (does not enlarge the output file), with freelist reuse/splitting/basic free since S8 and on-demand separate mappings since S8+ (ELF `mmap` / PE `VirtualAlloc`); WASM keeps an 8MB bump heap; `mh_alloc` returns 0 on overflow or mapping failure and helpers degrade safely instead of writing to a null pointer |
| Unified null-pointer contract (S11) | WASM reserves linear-memory address 0 as a **sentinel byte** so string constants start at 1 (ELF/PE constants start at `0x4040C0`); `ptr==0` therefore means null/allocation failure on all three targets, and helpers can use `if(!p)` without per-backend forks. New helpers need no address-0 review |

Five workloads — `int_loop` / `f64_loop` / `str_concat` / `ptr_scan` / `struct_rw` — produce byte-identical output on direct ELF, C fallback and WASM. External-runtime `out` chain construction now uses the `mh_sb_*` builder (geometric growth + recycling old buffers) and is amortized linear; generic `txt` `+` expression chains still copy O(n²) bytes cumulatively, so use `box` or the C fallback for very long concatenations (see "Heap reuse and string builder").

One implementation discipline: the "target type hint" at a use site is stored in `Expr.coerce_type` and **never overwrites** `value_type` (the real inferred type, also the fallback basis of the `(name, type)` composite key). Mixing the two makes `nl_find_ident()` look up a declared-type slot with a target type and fail with "variable not registered".

---

## 14. Optimization Levels

| Level | Front end | Direct back end (ELF/PE) | C fallback |
|-------|-----------|--------------------------|------------|
| `-O0` | off | straight stack-machine emission | `-O0` |
| `-O1` (default, conservative) | constant folding + DCE | straight stack-machine emission | `-O1` |
| `-O2` / `-O3` / `-Ofast` (aggressive) | same | leaf right operands passed directly in registers, removing `push/pop` round-trips | `-O2` / `-O3` |

All levels are **strictly equivalent, with no floating-point relaxation**; five workloads × four levels × three paths are byte-identical. Measured `-O3` speedup over `-O1` on hot loops is about 1.2–1.3× (`int_loop`, `ptr_scan`).

---

## 15. Win64 Stack Alignment

PE-generated code must 16-byte-align `rsp` before calling Win32 APIs / helpers (at `callee` entry `rsp ≡ 8 mod 16`). At function-body start `rsp ≡ 8`, so `ng_call_pad` adds 8 bytes when **`push_depth` is even** and `ng_call_unpad` restores by the same criterion. An earlier implementation padded on odd depth — the baseline was inverted, so a `movaps` in a stub (common inside real Windows APIs such as `WriteFile`) crashed. Full IAT stub dynamic regression (`tools/test_foreign_pe.py`) covers this path; normal value round-trips and `E1071`/`E1072`/`E1073`/`E1074` diagnostics are all really executed.

---

## 16. Graphical IDE

After launching `mazc_gui`, pick a source file in the left file browser (it lists all files in the directory), choose a compile mode (EXE / IR / OBJ), debug and optimization options on the right, and click compile to see results in the output panel.

**The GUI and CLI share one driver** (M2S12): the UI translates its options into an `argv` shaped exactly like the command line and calls `mazc_gui_run_cli`. Semantic checks, the diagnostics contract, `--target` dispatch and artifact-header verification, the stdlib capability matrix and the WASI target are therefore identical on both sides. The toolbar exposes `-O` / `-g` / `--target` (including `wasm32-wasi`) / `--force-c` / `--emit-c-only` / `-S` / `-c`, plus `--allow-runtime`, `--trust-me` and JSON-diagnostics checkboxes. **Same source + same options ⇒ same artifact and same diagnostics**, enforced by `tools/test_gui_cli_parity.py`; the long-lived process resets all global state before each build, so a trust flag never leaks into the next one. The default modes are zero-dependency; only the C-toolchain / IR / OBJ alternates need the files beside the exe and an external toolchain.

---

## 17. Source File Conventions

maz **imposes no file extension and requires no magic number** — "content over extension and magic": any content that conforms to maz syntax compiles. The recommended extension is `.txt`, since it opens anywhere and has the best cross-device compatibility.

This holds in the implementation too:

- **Input classification reads bytes only**: `input_is_object()` sniffs ELF/PE/COFF/Mach-O/ar/WASM object files; a `.o`/`.obj` whose content is maz source is compiled as source.
- **No header magic required, text magic tolerated**: source may begin with `main { ... }`; a UTF-8 BOM is skipped; `lex_getc()` reads unsigned bytes so `0xFF` is no longer mistaken for EOF.
- **Output target decoupled from input extension**: artifact format is decided by the `-o` extension or an explicit `--target`.

```bash
python3 tools/test_no_suffix_magic.py   # any extension / no extension / BOM / object sniffing / --target wasm
```

---

## 18. Trust-the-Programmer Switch

C-style philosophy: all checks are on by default; `--trust-me` (alias `--unchecked`) disables them in one shot, returning responsibility for out-of-bounds and undefined behavior to the programmer:

| Check | Default | `--trust-me` |
|-------|---------|--------------|
| Scope check (undeclared/duplicate `E1042`/`E1043`) | enforced at compile time | allowed |
| Borrow checker (`E1011`–`E1015`) | enforced at compile time | allowed |
| Path safety (shell metacharacters `E3008`) | dangerous paths rejected | allowed |
| Heap bounds protection (`mh_alloc` returns 0) | on | off |

`--trust-me` **cannot replace** `--allow-runtime`: the latter is the dedicated trust gate for external runtime orchestration.

```bash
python3 tools/test_trust_me.py   # two-state regression
```

---

## 19. Mini Kernel (freestanding)

`examples/kernel.txt` is a mini kernel with no libc / runtime dependency, covering `@entry`, `asm volatile`, `struct`, `read_cr0`/`write_cr0`, `mb`/`rmb`/`wmb`, `atomic_add`/`atomic_xchg`, `spin_lock`/`spin_unlock`, `maz_putchar` (COM1 serial port), string constants and explicit byte dereference `*(u8)(p)`.

```bash
./mazc --freestanding -e _start examples/kernel.txt -o kernel.elf
python3 tools/run_kernel.py kernel.elf 'MAZ-KERNEL-OK\n'  # requires pip install unicorn
python3 tools/test_kernel.py                              # one-shot self-contained regression
```

`run_kernel.py` emulates the kernel ELF with Unicorn, intercepting `in 0x3FD` (COM1 status) and `out 0x3F8` (COM1 data), verifying the serial output `MAZ-KERNEL-OK\n` byte-for-byte (halt after 191 instructions).

**WASM boundary**: a WASM sandbox has no port I/O, control registers, or privileged instructions like `cli`/`hlt`, so the full kernel cannot compile to WASM; `--freestanding` with `--target wasm` or a `.wasm` output reports `E3010` rather than emitting a disguised ELF. The pure-compute kernel subset (`examples/kernel_logic.txt`) still compiles to **real WASM** through the direct back end with output identical to native ELF.

---

## 20. Version History

| Version | Commit | Highlights |
|---------|--------|------------|
| v1.0.0 | `8cc203c` | First cross-platform Windows/Linux GUI release |
| v1.0.1 | `ab4eede` | A/B class checklist fixes, build artifacts |
| v1.0.2 | `42a4e47` | P0.5 unified I/O, P1 front end, P2 runtime core, P3 PE IAT extension, P4 ELF syscalls, P5 same-name multi-type, P6 docs/regression/release |
| v1.0.3 | `4a1d32f` | Use-site type separation, `mh_box_set` growth, WASM composite key, full PE spawn dynamic execution, Win64 stack alignment fix |
| v1.0.4 | `5a185ea` | Full icon integration (`.rc`/`.ico`/GLFW window icon/`.desktop`/README header) and GUI rebuild |
| **v1.1.0** | `b6c31cc` | M1 "trustworthy": independent semantic pass, stable diagnostics contract, exact `--target` dispatch with header verification, CI + prebuilt smoke, bilingual docs three-state matrix, 20-suite regression review |
| **v1.2.0** | `master` | M2 "zero-dependency usability", shipped in mainline `release/` (no tag, no Release): code-size tiers with PE extended-tier full-IAT-stub dynamic execution, heap freelist reuse and mmap/VirtualAlloc growth, string builder, stdlib three-state matrix and core layer, the `wasm32-wasi` standard WASI target, shared GUI/CLI driver, `maz.toml` manifest with `mazc build` + `maz.lock` offline lock, a 4-module example project, 28-suite regression review |
| **released** | `6f03240` | Removed `docx` alias, added `buf(N)` fixed-length inline character buffer |
| **released** | `ac19dbc` | §8 `let` variable transforms and rounding strategy (equal on all four paths) |
| **released** | `ac97374` | Bilingual rewrite of README / LANGUAGE / Windows notes, SVG master visual |
| **released (source)** | `35dc753` | `compile_cmd` compile-time hook; `https_*` no-chain + three-target native direct back ends |
| **released (source)** | `84528c2` | M1S1 independent back-end-agnostic semantic pass, closing missed checks and false fallback |
| **released (source)** | `082c959` | M1S2 stable diagnostics contract (JSON / E-code table / `--version` / full `--help`) |
| **released (source)** | `28e589c` | M1S2 fix: removed `--fun`, playful diagnostics kept permanently |
| **released (source)** | `c4e9f12` | M1S2 fix: `[severity]` restored in text diagnostics |
| **released (source)** | `621973c` | M1S3 exact `--target` dispatch with artifact-header verification (`E1094` / `E1095`) |
| **released (source)** | `b437e37` | M1S4 CI workflow, explicit SKIP reporting, prebuilt smoke |

**State convention**: the project records "a mainline commit is considered released"; since v1.2.0 this is implemented literally by the mainline `release/` directory — build artifacts (GUI/CLI archives, bilingual delivery notes, manifest and SHA-256) are tracked in git, so pushing `master` completes delivery, with no new tag / Release / asset upload. **v1.1.0 is the latest and last GitHub Release** (M1 "trustworthy", tag `b6c31cc`); **GitHub Releases are frozen at v1.1.0**. The current source version v1.2.0 corresponds to the M2 "zero-dependency usability" delivery, whose artifacts live in `release/` rather than on a Release page. Historical asset convention: the three archives on the v1.1.0 page were once replaced at **`5ebc4b5` (M2S13)** (assets `5ebc4b5`, tag `b6c31cc`), kept for traceability. M2 steps S7-S16 have all landed on `master`, with the S16 review of 28 suites (0 FAIL, explicit SKIP list). The docs do not invent a Release that does not exist yet.


---

## 21. Known Limitations

- **IR / OBJ modes** depend on `clang`; use the default "native machine code" or "WebAssembly" modes for everyday compilation. Direct ELF outputs are given executable permission automatically.
- **HTTPS / TLS on Windows**: MinGW-w64 usually lacks libcurl / OpenSSL dev packages, so the Windows runtime stubs these features; strings, lists, I/O, sockets and threads remain fully functional. Linux keeps complete HTTPS / TLS support.
- Only the C-toolchain / IR / OBJ alternate modes depend on `libmaz.a` / `maz_runtime.h` / `maz_runtime.c` beside the exe; do not move the exe alone. The default direct-codegen mode is zero-dependency.
- Kernel development, SMP, Arena/borrow-check features use the freestanding + LLVM IR path (requires clang) and are experimental; the WASM sandbox cannot support kernel privileged instructions.
- `import` cycle / missing module errors use `E1051` / `E1052` with `[line:col]`; `generic` reports `E1016` once and skips the statement.
- Multi-file linking downgrades to "generate C → host C compiler → `.o` → link" when clang is missing; a freestanding kernel without clang reports `E4002` instead of failing silently.
- When the C toolchain invocation fails, `mazc` returns non-zero (the `system()` wait status is normalized), so CI/scripts can rely on the exit code.
- When iterating a string character by character in the kernel, use `*(u8)(p)`; on the IR path a `char` value is 32-bit, so plain `*p` reads 4 bytes.
- `tools/test_foreign_runtime.py` still has one SKIP: that is the **P2 C-fallback PE** (a MinGW-built `.exe` with CRT) which cannot run on Linux without wine. The direct PE spawn chain is fully covered dynamically by the full IAT stub.

---

## 22. Icon and Visual Identity

`assets/maz-icon.svg` is the **single-source master** (single-color stroke, `fill:none`, no text or glyphs of any kind):

| Parameter | Value |
|-----------|-------|
| Outer frame | Regular hexagon, point up (circumradius 44, center 50,50) |
| Selected vertices | Three alternating vertices; radial spokes 120° apart (one straight up, two down-outward) |
| Inner ring | Concentric annulus (outer 28 / midline 25 / inner 22), **empty hub, no text** |
| Spokes | From vertices along the radius, **stopping exactly at the ring's outer edge**; their extensions meet at the ring center |
| Stroke width | Hexagon = ring band = spokes = 6, one shared `stroke-width` |
| Vertices | `stroke-linejoin="miter"`, **no rounded corners**; `stroke-linecap="butt"` |
| Color | Master uses `currentColor` + `prefers-color-scheme`; `maz-icon-light.svg` is the fixed light inverse |

The geometry says exactly one thing: three directions pointing at an **empty origin**. The three unused vertices are not missing — they are the rhythm (6-fold symmetry reduced to 3-fold, giving the figure an orientation).

### Single source and derivatives

| File | Role |
|------|------|
| `assets/maz-icon.svg` | Master visual (the only design artefact) |
| `assets/maz-icon-light.svg` | Fixed light inverse; geometry identical word for word, stroke color only |
| `assets/maz.ico` | Multi-size Windows icon (16/24/32/48/64/128/256, PNG-compressed entries) |
| `assets/maz-icon.rc` | Windows resource script, `IDI_ICON1 ICON "maz.ico"` |
| `assets/maz.desktop` | Linux desktop entry (`Icon=maz`) |
| `assets/hicolor/scalable/apps/maz.svg` | hicolor theme icon, a copy of the master |
| `maz_icon_rgba.h` | 64×64 RGBA array for `glfwSetWindowIcon`, **no PNG decoder dependency** |
| `tools/gen_icon_assets.py` | Regenerates all derivatives from the master (needs `rsvg-convert` + Pillow) |

After changing the master, run `python3 tools/gen_icon_assets.py`, then `python3 tools/test_icon_assets.py` to verify structural consistency; `test_p6_release.py` also asserts the assets inside the release archives.

### Integration layers

1. **`mazc_gui.exe` icon**: `build_msys2.sh` compiles the `.rc` into a COFF `.o` (`.rsrc` section) with `windres` and links it into the exe. For cross builds use `WINDRES=x86_64-w64-mingw32-windres bash build_msys2.sh`.
2. **GLFW runtime window icon**: `mazc_gui.cpp` calls `glfwSetWindowIcon` right after `glfwCreateWindow`, with pixels from `maz_icon_rgba.h`. Linux taskbars and Windows title bars share this one array.
3. **Linux desktop entry**: install `maz.desktop` into `~/.local/share/applications/` and `hicolor/scalable/apps/maz.svg` into `~/.local/share/icons/hicolor/scalable/apps/maz.svg` (or the system-wide equivalents); adjust `Exec` to the actual `mazc_gui` path.
4. **Repository facade**: the `<picture>` header on this page (auto-switching to the inverse under dark mode) and the GitHub social preview both derive from the same SVG — no second drawing.
5. **Release archives**: the Windows archive carries `.ico` / `.rc` / SVG / `.desktop`, Linux carries SVG and `.desktop`, and the CLI archive includes one SVG for reuse.

### Scope

Icon integration covers **only the maz compiler itself and the repository facade**. **Icons of artifacts produced by maz (native ELF / PE / WASM, and exe files compiled inside the GUI) are not maz's responsibility** — direct PE is hand-built by `maz_native.h` with no resource section, and none will be added for output artifacts. Those belong to the artifact's author or host environment.

A single SVG master removes the whole "melts into a blob at small sizes" problem class: no 16/24/32 simplified variant, no letter-spacing worries, no separate drawing for the inverse. The `.ico` sizes are **export targets**, not another design.

## 23. Project Manifest and Module Search Paths

`mazc` searches for `maz.toml` **up to 8 levels up from the current directory**; if that chain misses, it retries upward from the first input file's directory. The manifest is a minimal TOML subset with no third-party parser:

```toml
[package]
name = "demo"
version = "0.2.0"
entry = "src/main.mz"

[modules]
paths = ["lib/", "vendor"]    # root = "src" is also accepted

[build]
out = "bin/demo"
target = "linux-x86_64"
opt = 2
```

- `[package]` accepts `name` / `version` / `entry`; `[modules]` accepts `paths` (string array) and `root`; `[build]` accepts `out` / `target` / `opt` (0–3).
- Only those three sections exist; `#` full-line comments and blank lines are ignored. Syntax errors report **`E1097`**; path/semantic errors (including `..` escapes, empty paths, more than 16 entries, lock mismatches) report **`E1098`**. Both carry `[line:col]`, exit non-zero and produce no artifact.
- Manifest paths come **before** the defaults `./`, `std/`, `modules/`, `/workspace/`; with no manifest the behavior is byte-for-byte the old one.
- Relative paths resolve against the **manifest's own directory**, independent of the working directory; a missing trailing `/` is added automatically. `--manifest maz.toml` and auto-discovery produce identical output.
- Switches: `--manifest <file>`, `--no-manifest`, and `--show-manifest` (print the parsed result and search-path table, then exit). The GUI and CLI share this entry point, and the long-lived GUI state is reset before every compile.

### Single-command build and offline lock (S15)

`mazc build` reads `[package].entry` and `[build]`, then constructs a CLI-shaped argv (e.g. `--manifest maz.toml --target linux-x86_64 -O2 -o bin/demo src/main.mz`) and runs the same driver: semantic checks, diagnostics, target dispatch and backend selection are identical. Multiple modules are **inlined as AST** via `import` + `use` over `[modules].paths`, so the direct backend stays zero-dependency with no external linker; dependencies such as `vendor/` ship offline, with no online registry.

`maz.lock` is the **offline reproducibility lock**: it records size and FNV-1a 64 hashes for the manifest, the entry and every recursively imported module, plus the compiler version / target / optimization level. Paths are always relative to the manifest's directory, so `mazc build --manifest examples/demo-project/maz.toml --locked` reproduces from elsewhere. The first `build` writes the lock; later `build` / `build --locked` verify it first. Any changed participating file, added/removed lock entry or missing lock (with `--locked`) reports `E1098` and refuses to compile; `mazc build --update-lock` refreshes it.

The full 4-module example lives in [`examples/demo-project/`](examples/demo-project/) with its committed `maz.lock`:

```bash
cd examples/demo-project
mazc --show-manifest   # parsed manifest + search paths
mazc build             # -> bin/demo
mazc build --locked    # strict reproduction
./bin/demo             # demo / 6 / 6
```

**Scope**: S15 has no package manager, dependency version resolution or online registry; dependencies ship as local directories and the lock guarantees consistency. See `tools/test_manifest.py` and `tools/test_project_build.py` for the regressions.

---

## License

[Apache License 2.0](LICENSE)
