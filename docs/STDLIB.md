# maz 标准库能力矩阵（M2S9 / S10）

本文件是**标准库三态标注**的权威清单，由 `mazc.c` 的 `g_stdlib_caps[]` 单一数据源导出；`mazc --list-stdlib` 输出同样一份机器可读表，`tools/test_stdlib_matrix.py` 逐项核对三者一致。与 [LANGUAGE.md §16](LANGUAGE.md) 的 C 接口列表对应。

## 分层与三态

- **core**：字符串 / 容器 / I/O / 数学。直译后端经内嵌 helper 或六类 I/O 语句原生实现（`via` 给出载体），不链接 CRT、不回退 C。S10 补了数学归约（`sum`）、容器（`reverse`）、字符串扩展（`find`）三个方法入口。
- **std**：正则 / 线程 / socket·TLS / 格式化串 / 扩展字符串处理等需 C 运行时或宿主能力的模块。**编译期明确标注**，不把"回退 C"当作标准库实现。

| 状态 | 含义 | 诊断 |
|---|---|---|
| `native` | 目标后端原生支持，载体见 `via` | 无 |
| `fallback-c` | 合法构造但直译后端未实现，明确写出构造与原因 | `E2001`（note 级，自动回退 C 工具链） |
| `unsupported` | 目标不支持，**不回退 C**、非 0 退出、不产产物 | `E1096`（error 级，带替代方案） |

`E1096` 文案带 `[行:列]` 与具体替代方案；`--error-format=json` 下为 `severity=error, code=1096` 的结构化对象。能力检查只对直译路径（`compile_native_mode` 已知目标 kind）执行，C / LLVM IR 路径不受影响。

- **入口层次**：能力表的 `native` 表示该能力在直译后端经语言层入口（六类 I/O 语句 / box / let 变换 / 内嵌 helper）原生实现；§16 的 `maz_*` 是 C 接口名，**不是 maz 语言层 API**。直接调用这些名字时，编译期同样报 `E1096`，文案把 `via` 作为替代方案；`fallback-c` 项（`maz_sprintf`）仍按 `E2001` 写明构造后回退 C。

**WASI 目标口径**：`wasm32-wasi` 的输出/输入与 core 层 helper 原生可用；文件 I/O、`filesize`、`https_*` 由运行期拒绝桩给出替代方案（S11b 待补），详见 [WASI.md](WASI.md)。

## API 清单

| API | 层 | ELF | PE | WASM | E 码 | 载体 / 替代方案 | 绑定测试 |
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

## 达标口径

- 文档列出的每个标准库 API 在 ELF / PE / WASM 上要么 `native`、要么明确 `unsupported` + 替代方案（`fallback-c` 项须写明构造与原因）。
- `E1096` 是编译期专属码：错误级、非 0 退出、不产产物，且 `compile_c_mode` 的"真报错不回退"分支保证不静默换成 C 产物。
- 每条 `native` 断言绑定一个回归脚本（见末列），`test_stdlib_matrix.py` 另做 core 层四路径一致性实跑。
- WASM 侧仍是 8MB bump 堆、沙箱无进程；`maz_free` / `maz_foreign_exec` / `maz_kill_process` 在该目标为 `unsupported`。
- 注意：**六类 I/O 语句**与 §16 的 `maz_*` C 接口是两个层次。例如 `https_get`/`https_post` 语句三目标原生，而直接调用同名 C 接口属于 std 层能力。
