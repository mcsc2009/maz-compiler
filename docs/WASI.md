# wasm32-wasi：标准 WASI 目标与语义差异清单

`--target wasm32-wasi`（别名 `wasi`）让 maz 产物**只导入标准 `wasi_snapshot_preview1`**，
不再依赖仓库自带的 `env` 宿主 import。产物可直接用 `wasmtime` / `wasmer` / Node WASI
运行，脱离 `tools/run_wasm.js` 这类自定义宿主。

```
./mazc --target wasm32-wasi hello.txt -o hello.wasm
node tools/maz_wasi_run.js hello.wasm --dir=.
wasmtime --dir=. hello.wasm        # 需要模块导出 _start, 见下方「入口」说明
```

## 目标清单

| target | 产物 | import ABI |
|---|---|---|
| `linux-x86_64` | ELF (`e_machine=62`) | 裸 syscall, 无动态段 |
| `windows-x86_64` | PE (`Machine=0x8664`) | 17 项 kernel32 IAT |
| `wasm32` | WASM | 13 项自定义 `env` import（`tools/run_wasm.js`） |
| **`wasm32-wasi`** | **WASM** | **7 项 `wasi_snapshot_preview1`** |

精确目标表之外一律 `E1094` 拒绝，不产出名不副实的文件。

## import ABI 与版本号

`wasm32-wasi` 的 import section 固定为 7 项，顺序即函数索引 `0..6`：

| 索引 | 函数 | 用途 |
|---|---|---|
| 0 | `fd_write` | stdout/stderr 输出 |
| 1 | `fd_read` | stdin 读入 |
| 2 | `path_open` | 预留（S11b） |
| 3 | `fd_close` | 预留（S11b） |
| 4 | `fd_seek` | 预留（S11b） |
| 5 | `path_filestat_get` | 预留（S11b） |
| 6 | `proc_exit` | 预留（S11b） |

模块带 **custom section `maz_abi`**：首字节为 ABI 版本号（当前 `1`），其后为模式名
（`wasi_snapshot_preview1` / `env`）。`tools/maz_wasi_run.js` 会先校验该段，版本或模式
不符即拒绝运行，不靠猜 import 集合来判断。

生成层的 13 个 I/O 调用点保持不变，在 wasi 模式下它们从「导入函数」变成**模块内部
shim**（函数索引 `7..19`），shim 再把语义落到 preview1 调用上；`WH_*` helper、用户函数、
`main` 与 wrapper 的索引整体平移。因此 ELF/PE 与 `wasm32` 的产物结构不受影响。

## 入口

maz 导出 `main`（`()->i32`）而非 WASI 约定的 `_start`。`tools/maz_wasi_run.js` 用
`wasi.initialize(inst)`（reactor 模式）后直接调用 `inst.exports.main()`，等价于
wasmtime/wasmer 提供 preview1 的运行环境，不注入任何自定义 import。

## 线性内存布局

| 区间 | 内容 |
|---|---|
| 地址 0 | **哨兵字节**，字符串常量从 1 起（三目标统一 `ptr==0` 为空指针） |
| 1 .. `data_len` | 字符串常量 + wasi 拒绝文案 |
| `scratch` .. +512 | WASI shim 暂存：iov 结构、`nread`/`nwritten`、数字缓冲、stdin 行缓冲 |
| 堆 | 8MB bump（由 global 0 指向 `scratch+512` 之后） |
| 内存顶 | 帧栈向下增长 |

## 语义差异清单（ELF / PE / wasm32 / wasm32-wasi）

| 能力 | ELF | PE | wasm32 (env) | wasm32-wasi |
|---|---|---|---|---|
| 整数/浮点/字符串输出、换行 | 原生 | 原生 | 宿主 | **shim 原生** |
| 输入（行/整数） | 原生 | 原生 | 宿主 | **shim 原生（行缓冲）** |
| 字符串/容器 helper (`sum`/`reverse`/`find` 等) | 原生 | 原生 | 字节码 helper | 字节码 helper（同一份） |
| 文件 I/O、filesize | 原生 | 原生 | 宿主 | **S11b 待补，运行期明确拒绝** |
| `https_*` | 原生 | `curl.exe` | 宿主 | **S11b 待补，运行期明确拒绝** |
| 堆增长 / `mmap` / `VirtualAlloc` | 原生 | 原生 | 8MB bump 上限 | 8MB bump 上限 |
| spawn / 外部进程 | `E1096` 之外可原生 | 原生 | `E1096` 拒绝 | `E1096` 拒绝 |

**格式化口径**：`itoa` 输出有符号十进制；`ftoa` 输出整数部分 + 最多 6 位小数并去尾部零
（`3.5` → `3.5`，不输出 `3.500000`）。与 C 回退路径的 `maz_ftoa` 在常见值上一致。

**输入口径**：stdin 首次读入最多 152 字节到 scratch 行缓冲，之后逐行切分；超长输入的
单行按 `cap` 截断。多值 `in <== a(int) <== b(int).` 不会丢掉后续行。

**拒绝桩**：S11a 未实现的文件/网络入口不会静默返回空值，而是向 stderr 写一条含原因与
替代方案的文案（「改用 `wasm32` + 宿主运行器，或 C 回退路径」）再返回，绝不假装成功。

## 已知边界（S11b 待办）

1. 用 `path_open` / `fd_read` / `fd_write` / `fd_seek` / `path_filestat_get` 补齐
   `readfile` / `writefile` / `filesize` 的 shim，并验证 `--dir` preopen。
2. WASI preview1 没有 socket；`https_*` 需要编译期能力标注 + 宿主转发方案。
3. WASM 侧仍是 8MB bump 堆，没有 S8 的 freelist 与 S8+ 的按需映射。
4. 在 `wasmtime` / `wasmer` 上做实机矩阵验证（当前沙箱仅有 Node WASI）。
