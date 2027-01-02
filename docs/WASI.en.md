# wasm32-wasi: standard WASI target and semantic-difference list

`--target wasm32-wasi` (alias `wasi`) makes a maz artifact import **only the standard
`wasi_snapshot_preview1`** interface, with no dependency on the repository's custom
`env` host imports. The artifact runs directly under `wasmtime` / `wasmer` / Node WASI,
without `tools/run_wasm.js`.

```
./mazc --target wasm32-wasi hello.txt -o hello.wasm
node tools/maz_wasi_run.js hello.wasm --dir=.
wasmtime --dir=. hello.wasm        # requires a _start export; see "Entry point"
```

## Target list

| target | artifact | import ABI |
|---|---|---|
| `linux-x86_64` | ELF (`e_machine=62`) | raw syscalls, no dynamic segment |
| `windows-x86_64` | PE (`Machine=0x8664`) | 17 kernel32 IAT entries |
| `wasm32` | WASM | 13 custom `env` imports (`tools/run_wasm.js`) |
| **`wasm32-wasi`** | **WASM** | **7 `wasi_snapshot_preview1` imports** |

Anything outside the exact target table is rejected with `E1094`; no artifact is written.

## Import ABI and version

The import section of `wasm32-wasi` has exactly 7 entries, in function-index order `0..6`:

| index | function | purpose |
|---|---|---|
| 0 | `fd_write` | stdout/stderr |
| 1 | `fd_read` | stdin |
| 2 | `path_open` | reserved (S11b) |
| 3 | `fd_close` | reserved (S11b) |
| 4 | `fd_seek` | reserved (S11b) |
| 5 | `path_filestat_get` | reserved (S11b) |
| 6 | `proc_exit` | reserved (S11b) |

Every module carries a **custom section `maz_abi`**: first byte = ABI version (currently
`1`), followed by the mode name (`wasi_snapshot_preview1` / `env`).
`tools/maz_wasi_run.js` validates this section before instantiation and refuses a
version/mode mismatch instead of guessing from the import set.

The 13 I/O call sites in the code generator are unchanged: under the wasi mode they
become **internal shims** (function indices `7..19`) instead of imported functions, and
the shims lower each operation onto preview1 calls. `WH_*` helpers, user functions,
`main` and the wrapper are shifted accordingly. ELF/PE and `wasm32` output structure is
therefore unaffected.

## Entry point

maz exports `main` (`()->i32`) rather than the WASI `_start` convention.
`tools/maz_wasi_run.js` calls `wasi.initialize(inst)` (reactor mode) and then
`inst.exports.main()` directly, providing exactly the preview1 environment that
wasmtime/wasmer would, with no custom imports injected.

## Linear-memory layout

| range | contents |
|---|---|
| address 0 | **sentinel byte**; string constants start at 1 (`ptr==0` means null on all targets) |
| 1 .. `data_len` | string constants + wasi rejection message |
| `scratch` .. +512 | shim scratch: iovec, `nread`/`nwritten`, number buffer, stdin line buffer |
| heap | 8MB bump (global 0 points just past `scratch+512`) |
| top of memory | frame stack grows downward |

## Semantic differences (ELF / PE / wasm32 / wasm32-wasi)

| capability | ELF | PE | wasm32 (env) | wasm32-wasi |
|---|---|---|---|---|
| integer / float / string output, newline | native | native | host | **native shim** |
| input (line / integer) | native | native | host | **native shim (line-buffered)** |
| string/container helpers (`sum`/`reverse`/`find` etc.) | native | native | bytecode helpers | bytecode helpers (same set) |
| file I/O, filesize | native | native | host | **S11b pending, explicit runtime rejection** |
| `https_*` | native | `curl.exe` | host | **S11b pending, explicit runtime rejection** |
| heap growth / `mmap` / `VirtualAlloc` | native | native | 8MB bump ceiling | 8MB bump ceiling |
| spawn / external process | native | native | `E1096` rejection | `E1096` rejection |

**Formatting**: `itoa` emits signed decimal; `ftoa` emits the integer part plus at most
6 fractional digits with trailing zeros stripped (`3.5` → `3.5`, never `3.500000`),
matching the C fallback's `maz_ftoa` on common values.

**Input**: the first read pulls up to 152 bytes of stdin into the scratch line buffer,
then subsequent calls split it line by line; a single long line is truncated at `cap`.
Multi-value `in <== a(int) <== b(int).` no longer drops later lines.

**Rejection stubs**: unimplemented file/network entries never silently return an empty
value — they write a stderr message with the reason and the alternative ("use `wasm32`
+ host runner, or the C fallback") and then return. No fake success.

## Known boundaries (S11b)

1. Implement `readfile` / `writefile` / `filesize` shims with `path_open`, `fd_read`,
   `fd_write`, `fd_seek`, `path_filestat_get`, and verify `--dir` preopens.
2. WASI preview1 has no sockets; `https_*` needs a compile-time capability marker plus
   a host-forwarding alternative.
3. The WASM side still has an 8MB bump heap — no S8 freelist, no S8+ on-demand mapping.
4. Run a real `wasmtime` / `wasmer` matrix (the current sandbox has Node WASI only).
