# maz Compiler IDE — Release Notes

[中文版](release_notes.md) · [Project README](README.en.md) · [Language Reference](docs/LANGUAGE.en.md)

> These release notes ship with the archives in the workspace and are written against the **current repository source**.
> **v1.2.0** is this **mainline delivery** (the M2 "zero-dependency usability" milestone): the scale ceiling, heap growth and string builder, stdlib three-state matrix, standard WASI target, shared GUI/CLI driver, single-command build and offline lock all landed. **GitHub Releases are frozen at v1.1.0**; build artifacts ship in the repository `release/` directory, with no new tag / Release / asset upload.

## v1.2.0 · M2 "Zero-Dependency Usability"

This delivery brings all M2 steps S7-S16 into the mainline `release/` directory: **on a machine without gcc/clang, one command builds and runs**, errors carry exact line/column and type information, and the compiler never quietly switches back ends or reports false success. The three archives and these bilingual notes are tracked in git, so pushing `master` completes delivery.

### 1. Removing the scale ceiling (S7)
The code segment moved from a fixed gap to **two tiers**: the compact tier is unchanged; past the gap, code is moved past the heap and regenerated (a 2nd `PT_LOAD` for ELF, a 3rd `.text2` section for PE) while data and heap absolute addresses stay put, so helper machine bytes are untouched. On PE, 31 IAT REL32 patches are recomputed from a generated table, and the **full IAT stub** really executes the extended tier (with a negative fixture): a 1600-line program jumps to the entry and outputs `7,8,3.5` through `CreatePipe`/`CreateProcessA`. A 5000-line program runs natively on ELF and prints 99. Only the 8MB absolute guard falls back to C.

### 2. Heap growth and string builder (S8 / S8+)
Each block carries an 8-byte `[size|USED]` header; `mh_free` validates it and pushes it back onto a singly linked freelist, `mh_alloc` first-fits (splitting the remainder) before advancing the bump pointer. When the reserve is exhausted, independent mappings take over (raw `SYS_mmap`/`SYS_MUNMAP` on ELF; two new kernel32 imports `VirtualAlloc`/`VirtualFree` on PE, IAT 15->17 entries relocated to RVA `0x1300`). The 32MB BSS is therefore an **initial reserve** rather than a hard ceiling; `mh_heap_stat` exposes used/reused/peak/free_blocks. `mh_sb_new/append/finish` uses doubling growth plus recycling of old buffers, turning the O(n^2) accumulation on the `ng_foreign_run` write side into near-linear: 1000 appends accumulate only 1952B of bump (concat would need ~500KB). WASM still has an 8MB bump ceiling, and the general `txt` `+` chain still copies each time; both are documented honestly.

### 3. Stdlib three-state matrix and core layer (S9 / S10)
A single source of truth, `g_stdlib_caps[]`: 26 APIs x core/std layers x three states per target (native / C fallback / unsupported), each with its direct carrier, alternative, dedicated E code and bound regression script. `mazc --list-stdlib` and both `docs/STDLIB.md` files derive from the same table. A compile-time capability check after the semantic pass reports `E1096` + `[line:col]` + alternative for unsupported items, blocking a silent switch to C. The core layer gains `sum` / `reverse` / `find`, byte-identical across the three targets and the C fallback; method calls now work on assignment right-hand sides. WASM keeps a 1-byte sentinel (address 0 reserved as "null"), so helpers on all three targets can test `ptr==0` without per-helper auditing.

### 4. `wasm32-wasi` as a standard target (S11)
Artifacts use pure `wasi_snapshot_preview1` imports with a `maz_abi` version section and run directly in wasmtime / wasmer / node WASI, without the repository's 13 custom `env` imports and Node runner. A minimal runner and a bilingual difference list ship with it; capabilities the sandbox cannot support get clear compile-time/runtime messages instead of fake success. The original custom-host target remains available.

### 5. Shared GUI/CLI driver (S12)
`main` was split into `maz_cli_main`; the GUI passes a **CLI-shaped argv** through `mazc_gui_run_cli` to the same driver, with `maz_cli_reset_state` clearing globals before each compile in the long-lived process. Semantic checks (S1), diagnostics (S2), target dispatch and header verification (S3), the capability matrix (S9) and the WASI target (S11) are automatically identical on both sides. The forced-C-fallback bypass is gone; the toolbar now maps to the shared `--force-c` / `--emit-c-only`. `-O` / `-g` / `--target` / `--allow-runtime` / `--trust-me` / JSON diagnostics are exposed in the GUI. **The old "GUI compilation always falls back to C with no `--allow-runtime`" caveat is gone.**

### 6. Manifest, single-command build and offline lock (S14 / S15)
`maz.toml` is a minimal TOML subset with no third-party parser, and relative paths resolve against the manifest's directory. A `[build]` section (`out` / `target` / `opt`) and `mazc build` construct a CLI-shaped argv and run the same driver; multiple modules are **inlined as AST** via `import` + `use` over `[modules].paths`, so the direct back end needs no external linker. `maz.lock` records size and FNV-1a 64 hashes for the manifest, the entry and every recursively imported module, plus compiler version / target / optimization level; paths are relative to the manifest, `--locked` verifies strictly, `--update-lock` refreshes, and mismatches report `E1098` and refuse the build. The 4-module example lives in `examples/demo-project/`:

```bash
cd examples/demo-project
mazc build             # -> bin/demo
mazc build --locked    # strict reproduction
./bin/demo             # demo / 6 / 6
```

S15 has no package manager, dependency version resolution or online registry; dependencies ship as local directories (`vendor/thirdparty/` in the example) and the lock guarantees consistency.

### 7. Review and real bugs fixed along the way (S16 / bugfix)
Full 28-suite review: **23 PASS / 5 explicit SKIP / 0 FAIL**, three critical suites green. Added the `maz_emit_c_source` forward declaration and a `test_clang_build.py` guard (clang 16+ errors on implicit declarations, `test_kernel.py` prefers clang as HOST_CC and `ubuntu-latest` ships it); corrected WASM comparison opcode comments, the second IAT stub left over from S8, five hard-coded assertion counts after helper ORDER changes, and P05's explicit SKIP (per S4 rules) when dev headers are missing instead of a false FAIL.

## Version Overview

| Version | Commit | Status | Highlights |
|---------|--------|--------|------------|
| v1.0.0 | `8cc203c` | released | First cross-platform Windows/Linux GUI release |
| v1.0.1 | `ab4eede` | released | A/B class checklist fixes, build artifacts |
| v1.0.2 | `42a4e47` | released | Unified I/O, external runtime front end and runtime core, PE IAT extension, ELF syscalls, same-name multi-type, docs/regression/release |
| v1.0.3 | `4a1d32f` | released | Back-end consistency fixes and leftover verification coverage |
| **released** | `6f03240` | mainline | Removed `docx` alias, added `buf(N)` fixed-length inline character buffer |
| **released** | `ac19dbc` | mainline | §8 `let` variable transforms and rounding strategy (equal on all four paths) |
| **released** | `ac97374` | mainline | Bilingual rewrite of README / LANGUAGE / Windows notes, SVG master visual |
| v1.0.4 | `master` | released | Full icon integration and GUI rebuild |
| **released (source)** | `32560e2` | mainline | M1 implementation: six S1–S5 commits + full regression review |
| v1.1.0 | `master` | released | M1 "trustworthy" delivery, both GUIs and three archives rebuilt |
| **v1.2.0** | `master` | mainline `release/` delivery | M2 "zero-dependency usability" delivery (no tag, no Release), 28-suite review with 0 FAIL |

**Linux is the primary platform, Windows secondary**; the GUI remains Dear ImGui + GLFW, and the compiler is the same `mazc.c`.

## Delivered Artifacts

Since v1.2.0 the three archives below live in the repository **`release/`** directory under git, so pushing `master` completes delivery; GitHub Releases are frozen at v1.1.0 and no assets are uploaded there any more.

- **Linux (primary)**: `maz-linux.zip` — rebuilt `build-linux/mazc_gui` with `libmaz.a`, `maz_runtime.h/.c`, `maz_cn.ttf` in the same directory, plus full source, bilingual documentation and `build_linux.sh`.
- **Windows (secondary)**: `maz-windows.zip` — `build/mazc_gui.exe`, cross-rebuilt with MinGW-w64 for this release (embedded version string 1.2.0, including the S12 shared driver and the `.rsrc` icon) with the same companion files, plus `build_msys2.sh` / `build_windows.bat`.
- **CLI**: `maz-cli-linux.zip` — single-file `mazc` CLI compiler plus runtime library/headers, for scripts and CI.

`mazc.c`, `maz_native.h`, helper machine-code headers, regression scripts and GUI binaries inside the three archives are synced to the current source. Keep the executable and its companion files together: Chinese rendering and "compile maz program in the GUI" depend on them.

## v1.0.3 Fixes

v1.0.3 introduced no new syntax; it fixed four back-end consistency issues found after v1.0.2 and turned two leftover verification boundaries into real coverage:

### 1. Use-site target type separated from the P5 composite key (`4105f84`)

`STMT_INDEX_ASSIGN` in `infer_stmt` overwrote the rvalue root's `value_type` with `TYPE_LONG_LONG` when box elements are stored as i64, polluting the `(name, type)` composite key: `nl_find_ident()` looked up a declared-type slot with a target type and failed with "variable not registered". `STMT_FIELD_ASSIGN` / `STMT_DEREF_ASSIGN` had the same overwrite.

Fix: `Expr` gained `coerce_type`; the four overwrites now target it, while `value_type` always keeps the real inferred type; codegen reads the target type through `nc_expr_type()` when needed. Also completed "`name(type)` needed outside unified I/O" — expression positions now recognize typed variable references (including the two-word `long long` suffix).

### 2. Automatic growth in `mh_box_set` (`fbf007c`)

The old helper returned immediately at `idx >= size`, silently swallowing `arr[0] <== 7.` on an empty box (direct back ends read 0), while the C backend grew and zero-filled to output 7. Fixed to grow by powers of two, zero-fill and set `size = idx+1`; the bump heap cannot realloc, so growth allocates a new array and copies.

### 3. WASM `nw_*` locals use a `(name, type)` composite key (`e1a745b`)

The old name-only lookup made three same-name different-type variables share one local; reverting to a single key produced a `.wasm` that would not even pass `WebAssembly.Module()`. Added `nw_find_ex` / `nw_local_ident` with semantics matching the NC side.

### 4. Full PE spawn dynamic execution + Win64 stack alignment fix (`e1a745b`)

`tools/test_foreign_pe.py` embeds a **full IAT stub**: it mmaps the PE `.text`/`.data` at `0x400000`, fills the 15 IAT slots with `ms_abi` stubs, simulates Win32 APIs with Linux primitives, and jumps into the PE entry to really execute the whole chain — no wine, no SKIP. This uncovered a genuine bug hidden by the SKIP: `ng_call_pad` padded 8 bytes on odd `push_depth`, but the correct criterion is **even**; the inverted baseline left `rsp` off by 8 bytes when `ng_foreign_eprint` called Win32 APIs, causing a crash.

## The Four Commits of v1.0.4

### `buf(N)` fixed-length inline character buffer (`6f03240`)

Removed `docx` (merely a `txt` alias), added `buf(N)` (analogous to C++ `char a[N];`): N is a decimal constant 1..4096 (`E1083` / `E1084`), zeroed and NUL-terminated at declaration, byte-level indexed access, whole-buffer C-string output, and `len` returning capacity. Semantically identical on C fallback / ELF / PE / WASM; WASM enables a linear-memory frame. Boundaries: no whole-value assignment, concatenation, function args, struct fields or I/O inbound chains; unsupported in LLVM IR mode.

### §8 `let` variable transforms and rounding (`ac19dbc`)

Value-conversion/copy syntax `let <src>(<type>) ==> <dst>(<type>)[ ( <cmp><threshold> ) ].`:

- Only float→integer needs rounding; default is half away from zero, without libm.
- Custom carry uses **digit-by-digit comparison** with `>` / `>=` / `<` / `<=`; strict comparisons fall back to default rounding when `digit_N == d`; inclusive forms cover the equality case.
- Negative source values on the custom-carry path report `E1080` directly; thresholds with > 15 decimals report `E1081`; both slots must be `create`d (`E1082`); format/comparator `E1085`; illegal direction `E1086`.
- Whitespace inside parentheses is optional; the compact form `(>0.2)` / `(<0.2)` is recommended and fully equivalent.
- Equally implemented on C fallback, ELF/PE direct (new `mh_round` embedded helper) and WASM direct (new `WH_ROUND` bytecode helper); LLVM IR mode reports `E1079`.

Genuine issues fixed along the way: wrong `f64.neg`/`floor`/`trunc` opcodes in the WASM helper made the module fail to compile; raw 64-bit reads of source values on direct back ends made PE integer→float compute garbage; the `E1080` diagnostic string was not registered before data-section layout, causing a silent exit.

### Bilingual docs and SVG master visual (`ac97374`)

`README.md` / `docs/LANGUAGE.md` / `README_Windows.md` were rewritten in depth, each with an English counterpart (`.en.md`); `assets/maz-icon.svg` was added as the single-source icon master: regular hexagon + concentric ring + three radial spokes, equal stroke width, no text, no rounded corners, plus a `-light` inverse variant. Icon integration covers **only the maz compiler itself and the repository facade** (`.rc` / `.ico` / GLFW window icon / `.desktop` / README header / social preview); **icons of artifacts produced by maz are not maz's responsibility**.

### Full icon integration and GUI rebuild

`assets/maz-icon.svg` is the single-source master (regular hexagon + concentric annulus + three radial spokes, equal stroke width, no text, no rounded corners). This release wires it through: seven sizes in `assets/maz.ico`, `assets/maz-icon.rc` compiled into `mazc_gui.exe`'s `.rsrc` by `windres`, `maz_icon_rgba.h` for `glfwSetWindowIcon`, `assets/maz.desktop` and the hicolor scalable theme icon, and the bilingual README header / §22. Both GUIs and all three archives were rebuilt from this source. Icon scope covers **only the maz compiler itself and the repository facade**; **icons of artifacts produced by maz are not maz's responsibility**.


## v1.1.0 · M1 "Trustworthy"

First milestone of the roadmap: the **correctness and trust baseline**, with no new language features.

### 1. Independent, back-end-agnostic semantic pass (S1)

`infer_program` → `scope_check_program` become one `semantic_check_program`, called by all five compile entries. Three real missed checks are closed: undeclared assignment LHS (`E1042`), duplicate `create` across statements (`E1043`, `(name, type)` composite key), type mismatch (`E1090`, with expected/actual types). Adds `E1091` argument count, `E1092` missing field, `E1099` internal compiler error (assertion site + minimal repro). `--force-c` / `-C` / `-S` / `-c` cannot bypass; diagnostics are classified as user-code error / internal compiler error / back-end-unsupported, with `E2001` falling back to C only for legal but unimplemented constructs.

### 2. Stable diagnostics contract (S2)

Default text `编译器小姐[error][E1090][3:20]: ...`: the **playful wording is a feature kept permanently**, `[severity]` (`error` / `warning` / `note`) is the rigor baseline, both always on with no switch. `--error-format=json` is explicit structured output with fixed fields; the stable E-code table is exported via `--list-error-codes` / `docs/DIAGNOSTICS.md`, so an E-code locates its doc anchor. Adds `--version` and full `--help`.

### 3. Exact `--target` dispatch, no false success (S3)

An exact target table replaces fuzzy `strstr`: only `linux-x86_64` / `windows-x86_64` / `wasm32` (aliases `linux` / `windows` / `wasm`). `linux-aarch64`, `riscv64`, `macos` etc. report `E1094`, non-zero exit, no artifact; validation sits at the single `main` entry, consistent across direct / C / LLVM IR / OBJ / `--force-c`; explicit target vs `-o` suffix conflicts also exit early. The success branch verifies artifact headers (ELF `e_machine=62` / PE `Machine=0x8664` / WASM `\0asm` v1); mismatch → `E1095` + artifact removed + no C fallback.

### 4. CI and trustworthy regression baseline (S4)

`.github/workflows/ci.yml` has four jobs: `regression` (mandatory Linux full suite), `prebuilt-smoke` (downloads the Release prebuilt `mazc`, really runs with zero gcc/clang), `wasm` (Node matrix), `windows` (config self-check). `tools/ci_run.py` collects SKIP detail into an explicit list written to `$GITHUB_STEP_SUMMARY`, never reporting "all passed" when skips exist; the S1/S2/S3 suites are critical — skipping or failing one fails the job.

### 5. Bilingual docs and three-state matrix (S5)

Six `.md` files synced: capabilities tagged **native / C fallback / unsupported** and bound to regression scripts; diagnostics tables extended with `E1087`–`E1095` / `E1099`; version state aligned with the seven M1 commits. `tools/test_doc_matrix.py` provides static assertions so CI can snapshot the docs.

## Verification

**28 regression suites** (self-contained: they build `mazc` / `libmaz.a` in a temp directory and really run the artifacts); the S16 full review `python3 tools/ci_run.py --full` reports **23 PASS / 5 explicit SKIP / 0 FAIL**, with SKIP details listed per S4 rules rather than folded into "all passed":

```bash
python3 tools/test_io_unified.py            # P0.5 six-kind unified I/O
python3 tools/test_runtime_frontend.py      # P1 front-end syntax/AST/diagnostics
python3 tools/test_foreign_runtime.py       # P2 runtime core/protocol/diagnostics
python3 tools/test_foreign_pe.py            # P3 PE direct (incl. full IAT stub dynamic spawn + S7 extended tier)
python3 tools/test_foreign_elf.py           # P4 ELF direct (raw syscalls/no libc)
python3 tools/test_same_name_multitype.py   # P5 composite key/box growth/WASM composite key
python3 tools/test_buf_type.py              # buf(N) four-path semantics/diagnostics
python3 tools/test_let_transform.py         # §8 let transforms/rounding/custom carry
python3 tools/test_p6_release.py            # doc sync/error collection/release artifacts
python3 tools/test_bugfix_regression.py     # A/B class fixes
python3 tools/test_trust_me.py              # trust switch two states
python3 tools/test_no_suffix_magic.py       # extension/magic-free input
python3 tools/test_kernel.py                 # kernel capability
python3 tools/compare_win_io.py             # Wine-free PE equivalence check
python3 tools/test_icon_assets.py           # icon source/derivatives/wiring
python3 tools/test_compile_cmd_https.py     # compile_cmd/https_* direct back ends
python3 tools/test_semantic_check.py        # M1S1 semantic pass
python3 tools/test_diagnostics.py           # M1S2 diagnostics contract
python3 tools/test_target_dispatch.py       # M1S3 target dispatch/header fields
python3 tools/test_doc_matrix.py            # M1S5 bilingual doc assertions
python3 tools/test_code_size_limit.py       # M2S7 code-size tiers (5k-line direct build)
python3 tools/test_heap_builder.py          # M2S8+ heap reuse/mmap growth and string builder
python3 tools/test_stdlib_matrix.py         # M2S9 stdlib three-state and cross-backend equivalence
python3 tools/test_wasi_target.py           # M2S11 standard WASI target / ABI version / runner
python3 tools/test_gui_cli_parity.py        # M2S12 GUI/CLI shared driver, same options same result
python3 tools/test_clang_build.py           # clang builds of the compiler / no-implicit-declaration guard
python3 tools/test_manifest.py              # M2S14 manifest parsing / module search paths
python3 tools/test_project_build.py         # M2S15 single-command build / offline lock / multi-module example
python3 tools/ci_run.py --full              # CI runner (explicit SKIP reporting)
```

The helper blob now has **37 entries**; both ORDER lists match and share `MH_IDX_*` indices; the regression suites include a "both blob headers byte-identical to a fresh regeneration from current helper source" anti-omission assertion.
## Known Boundaries

- **GitHub Releases are frozen**: v1.1.0 is the latest and last GitHub Release; v1.2.0 and all later build artifacts go to the mainline `release/` directory, with no tag, no Release and no asset upload. The `prebuilt-smoke` CI job still downloads the prebuilt `mazc` from the latest Release as its zero-toolchain smoke baseline, which is now pinned at v1.1.0.


- **Zero-dependency is the default path**: GUI and CLI share one driver and back-end selection, so the GUI also emits direct ELF/PE/WASM; only the C toolchain / IR / OBJ optional modes need `libmaz.a` / `maz_runtime.h` / `maz_cn.ttf` alongside the executable.
- **SKIPs are explicit**: the 5 PASS_WITH_SKIP suites in the S16 review are all missing local tools (MinGW-w64, clang, unicorn, libcurl dev headers) or static-assertion substitutes, never folded into "all passed". The direct PE spawn chain remains dynamically covered by the full IAT stub.
- **WASM explicitly excludes external runtime orchestration**: the capability table reports `E1096` with an alternative; no `.wasm`, no new imports, no designed downgrade. WASM's heap is still an 8MB bump ceiling with no mapped growth.
- Beyond the compact-tier gap (ELF `0x3F00` / PE `0x2C00`) the extended tier takes over; only the 8MB absolute guard falls back to C. The general `txt` `+` chain still copies each time (O(n^2)); the builder covers the generator's write-side accumulation only.
- The direct back end supports a subset; only legal but unimplemented constructs take `E2001` to C with a stated reason, while `E1096` unsupported items give an alternative instead of silently switching artifacts. See the "Direct Back-End Boundaries" and three-state capability tables in the README.
- **S15 has no package manager, dependency version resolution or online registry**: dependencies ship as local directories and `maz.lock` guarantees consistency.
- `freestanding` kernel compilation relies on clang to assemble LLVM IR; `https_get` is a stub when curl is disabled; the C-fallback runtime's HTTPS/TLS is a stub on Windows, while the direct PE target uses the system `curl.exe`.
