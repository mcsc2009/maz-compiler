# maz Standard Library Capability Matrix (M2S9 / S10)

This is the authoritative **three-state standard-library annotation**, exported from the single source `g_stdlib_caps[]` in `mazc.c`; `mazc --list-stdlib` emits the same machine-readable table and `tools/test_stdlib_matrix.py` cross-checks all three. It mirrors the C interface list in [LANGUAGE.en.md §16](LANGUAGE.en.md).

## Layers and states

- **core**: strings / containers / I/O / math. Implemented natively by embedded helpers or the six unified I/O statements (carrier shown in `via`), with no CRT linking and no C fallback. S10 adds three method entries: math reduction (`sum`), container (`reverse`) and string extension (`find`).
- **std**: regex / threads / socket·TLS / formatted strings / extended string operations needing a C runtime or host facilities. **Explicitly annotated at compile time**; a C fallback is never presented as a standard-library implementation.

| State | Meaning | Diagnostic |
|---|---|---|
| `native` | Native on this target; carrier in `via` | none |
| `fallback-c` | Legal construct not implemented in the direct back end; the construct and reason are stated | `E2001` (note, automatic C toolchain fallback) |
| `unsupported` | Not supported on this target, **no C fallback**, non-zero exit, no artifact | `E1096` (error, with an alternative) |

`E1096` carries `[line:col]` and a concrete alternative; under `--error-format=json` it is a structured object with `severity=error, code=1096`. The capability check runs only on the direct path (where `compile_native_mode` knows the target kind); C / LLVM IR paths are unaffected.

- **Entry layers**: `native` means the capability is implemented by a language-level entry (six I/O statements / box / let transforms / embedded helpers); the `maz_*` names in §16 are C interfaces, **not maz language-level APIs**. Calling them directly also yields `E1096` with `via` as the alternative; the `fallback-c` entry (`maz_sprintf`) still uses `E2001` with the construct stated before falling back to C.

**WASI target**: output, input and the core helpers are native on `wasm32-wasi`; file I/O, `filesize` and `https_*` use runtime rejection stubs with a documented alternative (S11b pending). See [WASI.en.md](WASI.en.md).

## API list

| API | Layer | ELF | PE | WASM | E-code | Carrier / alternative | Bound suite |
|---|---|---|---|---|---|---|---|
| `maz_print_int` | core | native | native | native | 0 | out 语句 + mh_itoa/WH_ITOA (含 long/double/char/str/println 同族) | `test_io_unified.py` |
| `maz_scan_int` | core | native | native | native | 0 | in 语句 + mh_scan_int/WH_SCAN_STR (含 maz_scan_str) | `test_io_unified.py` |
| `maz_str_concat` | core | native | native | native | 0 | mh_str_concat / WH_STR_CONCAT | `test_heap_builder.py` |
| `maz_str_cmp` | core | native | native | native | 0 | mh_str_cmp / WH_STR_CMP | `test_io_unified.py` |
| `maz_str_len` | core | native | native | native | 0 | txt 的 (ptr,len) 双槽 / WASM 线性内存帧 | `test_buf_type.py` |
| `maz_itos` | core | native | native | native | 0 | mh_itoa / WH_ITOA (含 maz_ltos) | `test_io_unified.py` |
| `maz_dtos` | core | native | native | native | 0 | mh_ftoa / WH_FTOA | `test_io_unified.py` |
| `maz_atoi` | core | native | native | native | 0 | mh_foreign_atoi / WH_FOREIGN_ATOI | `test_foreign_elf.py` |
| `maz_atod` | core | native | native | native | 0 | mh_foreign_atod / WH_FOREIGN_ATOD | `test_foreign_elf.py` |
| `maz_box_create` | core | native | native | native | 0 | mh_box_* helper / WH_BOX_* + __maz_method_push/pop/clear (含 at/len/set/pop/clear/free; S10 另加 sum/reverse) | `test_same_name_multitype.py` |
| `maz_readfile` | core | native | native | native | 0 | readfile 语句 + mh_readfile / WH_READFILE | `test_io_unified.py` |
| `maz_writefile` | core | native | native | native | 0 | writefile 语句 + mh_writefile / WH_WRITEFILE | `test_io_unified.py` |
| `maz_https_get` | core | native | native | native | 0 | https_get/https_post 语句三目标原生 (ELF 裸 syscall / PE curl.exe / WASM 宿主 import); C 接口直接调用仍属 std | `test_compile_cmd_https.py` |
| `maz_free` | core | native | native | unsupported | 1096 | mh_free / mh_heap_map / mh_heap_unmap (S8+ 堆复用与增长); WASM 仍 8MB bump / 替代: WASM 侧改用短生命周期 box, 或走 --force-c | `test_heap_builder.py` |
| `maz_str_assign` | core | native | native | native | 0 | txt 双槽赋值 + mh_str_dup_n / WH_STR_DUP_N | `test_io_unified.py` |
| `maz_foreign_exec` | core | native | native | unsupported | 1096 | let ... run 编排 (ELF 裸 syscall / PE 17 项 IAT); WASM 沙箱明确排除 / 替代: WASM 请把逻辑写成 maz 语句, 或让宿主侧用 https_get/post 转发 | `test_foreign_pe.py` |
| `maz_kill_process` | core | native | native | unsupported | 1096 | ELF syscall / PE TerminateProcess IAT; WASM 无进程 / 替代: WASM 目标不支持进程操作 | `test_foreign_pe.py` |
| `maz_sprintf` | std | fallback-c | fallback-c | fallback-c | 2001 | 合法构造但直译后端未实现格式化串 (IR/C 路径有 declare) / 替代: E2001 回退 C (明确写出构造); 或改用 out 语句逐项输出 | `test_stdlib_matrix.py` |
| `maz_substr` | std | unsupported | unsupported | unsupported | 1096 | 需 C 运行时堆与字符串族 / 替代: 用 --force-c 走 C 运行时库 (需 gcc), 或用 let ... run 编排外部脚本处理 | `test_stdlib_matrix.py` |
| `maz_str_find` | core | native | native | native | 0 | mh_str_find / WH_STR_FIND + __maz_method_find (S10 字符串扩展: 首次下标, 找不到 -1); replace/split/trim/starts_with/ends_with 仍属 std | `test_stdlib_matrix.py` |
| `maz_box_sum` | core | native | native | native | 0 | mh_box_sum / WH_BOX_SUM + __maz_method_sum (S10 数学归约: box 元素求和) | `test_stdlib_matrix.py` |
| `maz_box_reverse` | core | native | native | native | 0 | mh_box_reverse / WH_BOX_REVERSE + __maz_method_reverse (S10 容器扩展: 原地逆序) | `test_stdlib_matrix.py` |
| `maz_regex_match` | std | unsupported | unsupported | unsupported | 1096 | 需正则引擎 (含 maz_regex_replace) / 替代: 用 --force-c 走 C 运行时库 (需 gcc), 或用 let ... run 编排外部脚本处理 | `test_stdlib_matrix.py` |
| `maz_thread_create` | std | unsupported | unsupported | unsupported | 1096 | 需 pthread/Win32 线程 (含 join/detach) / 替代: 用 --force-c 走 C 运行时库 (需 gcc), 或用 let ... run 编排外部脚本处理 | `test_stdlib_matrix.py` |
| `maz_mutex_create` | std | unsupported | unsupported | unsupported | 1096 | 需线程同步原语 (含 lock/unlock/destroy) / 替代: 用 --force-c 走 C 运行时库 (需 gcc), 或用 let ... run 编排外部脚本处理 | `test_stdlib_matrix.py` |
| `maz_htons` | std | unsupported | unsupported | unsupported | 1096 | 需 socket/TLS 系列 (含 htonl/ntohs/ntohl) / 替代: 用 --force-c 走 C 运行时库 (需 gcc), 或用 let ... run 编排外部脚本处理 | `test_stdlib_matrix.py` |
| `maz_http_parse_request` | std | unsupported | unsupported | unsupported | 1096 | 需 HTTP 解析与 socket/TLS 系列; https_get/post 语句已三目标原生 / 替代: 改用 https_get/https_post 语句; 解析需求用 --force-c 走 C 运行时库 (需 gcc), 或用 let ... run 编排外部脚本处理 | `test_stdlib_matrix.py` |
| `maz_url_encode` | std | unsupported | unsupported | unsupported | 1096 | 需 URL 编解码 (含 maz_url_decode) / 替代: 用 --force-c 走 C 运行时库 (需 gcc), 或用 let ... run 编排外部脚本处理 | `test_stdlib_matrix.py` |

## Acceptance criteria

- Every documented API is either `native` on ELF / PE / WASM or explicitly `unsupported` with an alternative (a `fallback-c` entry must state the construct and reason).
- `E1096` is a dedicated compile-time code: error severity, non-zero exit, no artifact, and the "real error, no fallback" branch in `compile_c_mode` guarantees no silent C product.
- Every `native` claim is bound to a regression suite (last column); `test_stdlib_matrix.py` additionally runs a core-layer four-path equivalence check.
- WASM keeps an 8MB bump heap and has no processes; `maz_free` / `maz_foreign_exec` / `maz_kill_process` are `unsupported` there.
- Note: the **six I/O statements** and the `maz_*` C interfaces in §16 are different layers. For example the `https_get`/`https_post` statements are native on all three targets, while calling the C interfaces directly is a std-layer capability.
