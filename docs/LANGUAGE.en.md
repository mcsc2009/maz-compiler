# maz Language Reference

[中文版](LANGUAGE.md) · [Project README (中文)](../README.md) · [Project README (English)](../README.en.md)

maz is a statically typed compiled language with a distinctive syntax: **every statement ends with a period `.`**, and arrows denote the direction of data flow (`<==` in / `==>` out). This document is written against the compiler sources (`mazc.c`, `maz_native.h`) and the runtime library (`maz_runtime.c` / `.h`). Examples have been verified against the compiler and cover four paths: C fallback, ELF direct, PE direct and WASM direct.

> This document describes the current mainline source: the `buf(N)` type and `let` variable transforms are merged into `master` and shipped with the source; the M1 "trustworthy" baseline (S1 semantic checks, S2 diagnostics contract, S3 target dispatch, S4 CI) is merged into mainline and shipped with the source; see the [README version history](../README.en.md#20-version-history) for release status. The `docx` type shown in older page snapshots has been removed, and I/O forms without type suffixes (e.g. `out ==> a ==> b.`) are obsolete.

## Contents

- [1. Lexical Conventions](#1-lexical-conventions)
- [2. Data Types](#2-data-types)
- [3. Variable Declaration and Assignment](#3-variable-declaration-and-assignment)
- [4. Input/Output (Six Unified Statement Kinds)](#4-inputoutput-six-unified-statement-kinds)
- [5. Expressions and Operators](#5-expressions-and-operators)
- [6. Control Flow](#6-control-flow)
- [7. Functions](#7-functions)
- [8. Lists (`box`)](#8-lists-box)
- [9. Character Buffers (`buf(N)`)](#9-character-buffers-bufn)
- [10. Strings and Files](#10-strings-and-files)
- [11. Structs](#11-structs)
- [12. External Runtime Orchestration](#12-external-runtime-orchestration)
- [13. `let` Variable Transforms and Rounding](#13-let-variable-transforms-and-rounding)
- [14. Keyword Index](#14-keyword-index)
- [15. Diagnostic Codes](#15-diagnostic-codes)
- [16. Runtime Library](#16-runtime-library)
- [17. Advanced Features (Experimental)](#17-advanced-features-experimental)
- [18. Complete Example](#18-complete-example)
- [19. File Conventions and Path Equivalence](#19-file-conventions-and-path-equivalence)
- [20. Trust-the-Programmer Mode](#20-trust-the-programmer-mode)
- [21. Kernel Development (freestanding)](#21-kernel-development-freestanding)
- [22. Four-Path Equivalence and Boundaries](#22-four-path-equivalence-and-boundaries)
- [23. Project Manifest and Module Search Paths](#23-project-manifest-and-module-search-paths)

---

## 1. Lexical Conventions

| Item | Rule |
|------|------|
| Statement end | Every statement ends with `.` (like a Chinese full stop) |
| Comments | `// line comment`, `/* block comment */` |
| Identifiers | Start with a letter or `_`, then letters, digits, `_` |
| Numbers | Decimal integers/decimals, hexadecimal `0x` prefix |
| Strings | Double quoted, escapes `\n`, `\t`, `\r` |
| Whitespace | Spaces, newlines and tabs are ignored |
| Extension/magic | Source files have no required extension or magic number; UTF-8 BOM is skipped |

```text
// This is a comment
create x(int).   // declare and assign
```

Arrows are tokens: `==>` (out / transform), `<==` (in / assignment), `->` (function return type), `>=` / `<=` (comparison).

---

## 2. Data Types

| Type | Meaning | Storage |
|------|---------|---------|
| `int` | 32-bit signed integer (overflow truncated to 32 bits) | One 64-bit slot, 32-bit signed truncation/extension on access |
| `long` / `long long` | 64-bit integer | 1 slot |
| `double` | IEEE754 binary64 | 1 slot, bit pattern |
| `char` | Character (8-bit integer semantics) | 1 slot |
| `txt` | String (text) | 2 slots: `ptr` + `len` |
| `buf(N)` | Fixed-length inline character buffer (N bytes, 1..4096, zero-initialized) | `ceil(N/8)` 8-byte slots |
| `box` / `box(T)` | List (optional element type, e.g. `box(int)`) | 1 slot, points to heap `MazBox` |
| `u8` `u16` `u32` `u64` | Unsigned fixed-width integers | 1 slot, masked to width |
| `s8` `s16` `s32` `s64` | Signed fixed-width integers | 1 slot, sign-extended to width |
| `struct` | Struct (fields laid out linearly in 8-byte slots) | 1 slot per field |
| `*` suffix | Pointer type | 1 slot, 64-bit address |

Types appear as parenthesized suffixes in declarations, assignments, and function parameters/returns: `x(int)`, `box(int)`, `buf(16)`.

**Three easily confused "character/string" types**:

| Type | Analog | Purpose |
|------|--------|---------|
| `char` | `int8_t` | Single-byte scalar participating in integer arithmetic |
| `buf(N)` | C++ `char a[N];` | Fixed-length inline byte array, zeroed at declaration, NUL-terminated |
| `txt` | Heap `ptr+len` dynamic string | Concatenation, comparison, function args/returns, struct fields |

The old `docx` was merely an alias of `txt` (no dedicated runtime implementation) and has been removed.

---

## 3. Variable Declaration and Assignment

**Declaration** uses `create`; multiple variables are separated by commas, each with an optional type suffix:

```text
create a(int), b(int), name(txt).
```

**Assignment** uses `<==`; the variable must carry a type suffix (the same name may bind different types):

```text
a(int) <== 10.
name(txt) <== "hello".
```

> `=` is not an assignment operator; only `<==` assigns.

### 3.1 Same-Name Multi-Type and the `(name, type)` Composite Key

`create a(int),a(long),a(double).` is legal: the symbol table filters by `(name, type)` and the three variables occupy independent stack slots without overwriting each other. The C fallback filters by type through `scope_lookup` and distinguishes names with `__tN` suffixes; direct ELF/PE uses `nl_find_ex` / `nl_find_ident` composite keys; WASM `nw_*` locals use the same composite key.

**Expression positions also accept type suffixes**: `name(type)` is not limited to `create` / assignment lvalues / I/O items — it works in rvalue positions (assignment rvalue, index-assignment rvalue, field-assignment rvalue, general expressions) to name a specific variable among same-name different-type ones:

```text
create b(box), s(int), s(long long).
s(int) <== 7.
s(long long) <== 99.
b.push(0).
b[0] <== s(int).          // precisely s(int)
out ==> b[0] ==> next.     // 7
```

A bare `s` still follows the legacy implicit disambiguation rule (symbol table head-insertion order, last same-name entry wins); two-word type suffixes such as `long long` work too. The parser recognizes this as a **typed variable reference**, not a function call, so it does not conflict with `f(int)`-style argument syntax (argument positions do not accept type keywords anyway).

> **Implementation constraint**: the "target type hint" at a use site (e.g. box elements stored as i64, fields stored at their declared type) is recorded in `Expr.coerce_type` and **never overwrites** `value_type`. `value_type` always holds the real inferred type and is the fallback basis of the `(name, type)` composite key; codegen reads the target type through `nc_expr_type()` when needed. Mixing the two makes `nl_find_ident()` look up a declared-type slot with a target type and fail with "variable not registered".

### 3.2 Lifetime Commands

```text
kill a.          // release variable a
kill -maz.       // terminate the current program
remember a.      // mark retained
forget a.        // unmark retained
clean a.         // clean up
```

### 3.3 Indexed and Pointer Assignment

```text
arr[0] <== 5.    // list index assignment (<==)
*ptr <== 100.    // dereference assignment
p.x <== 10.      // struct field assignment
```

### 3.4 Labels and Jumps

Labels are written `name:.`; jumps use `-goto name.`:

```text
-goto skip.
out ==> "won't print".
skip:.
out ==> "jumped here".
```

---

## 4. Input/Output (Six Unified Statement Kinds)

`in` / `out` / `readfile` / `writefile` / `https_get` / `https_post` share one "arrow + item chain" grammar, **globally consistent, inside and outside channel blocks**:

- **Variable items always carry a type suffix**, written `name(type)`, e.g. `out ==> a(int).`, `in <== n(int).`; string/number literals and general expressions (`arr[0]`, `p.x`, `a + b`) remain items without suffixes.
- **Direction is strict**: the inbound side (`in` / `readfile` / `https_*`) accepts only `<==`, the outbound side (`out` / `writefile`) only `==>`; chains never mix arrows.
- **Chains can be long**, with no item limit, joined by one kind of arrow; **the sole exception is `https_*`**: one request takes exactly one `name(txt)` item, long chains / non-`txt` items report `E1087` (this tightening hands it to the direct back ends natively).
- **Long-chain semantics**: a `readfile` chain assigns **the same read content to each variable on the chain in order**; a `writefile` chain **writes each item in order** (like `out`); an `in` chain reads once per item in order.
- **`next` is the sole exception**: a newline control item, not a type, without a type suffix, appearing only in `==>` chains; each statement still ends with `.`.
- Path/URL strings are parameters of the statement, not I/O items.

| Statement | Direction | Parameter | Typical form |
|-----------|-----------|-----------|--------------|
| `out` | `==>` | none | `out ==> "Result: " ==> 42 ==> next.` |
| `in` | `<==` | none | `in <== n(int) <== m(long).` |
| `writefile` | `==>` | path | `writefile "/tmp/out.txt" ==> "content".` |
| `readfile` | `<==` | path | `readfile "/tmp/out.txt" <== data(txt).` |
| `https_get` | `<==` | URL | `https_get "https://example.com" <== body(txt).` (no long chains) |
| `https_post` | `<==` | URL | `https_post "https://example.com" <== body(txt).` (no long chains) |

**Output**:

```text
out ==> "Result: " ==> 42 ==> next.
```

**Input** (long chain, one read per item in order):

```text
create n(int), m(long).
in <== n(int) <== m(long).
```

**File I/O**:

```text
writefile "/tmp/out.txt" ==> "content".
create data(txt).
readfile "/tmp/out.txt" <== data(txt).
```

A `writefile` chain is handled natively by the helper's "truncate on first item + append each remaining item" (no C fallback on ELF/PE/WASM direct paths).

**HTTPS requests** (requires libcurl; usually a stub on Windows MinGW):

```text
create body(txt).
https_get "https://example.com" <== body(txt).
https_post "https://example.com" <== body(txt).
```

### 4.1 Value Protocol (External Runtime Channel)

Inside a `let ... run` brace channel, the same `in` / `out` grammar swaps the other I/O end from console/keyboard to child-process pipes, with a dedicated protocol:

- **One value per line**: newline-separated; spaces are ordinary characters inside a value. Each `out` item occupies one line; each `in` variable consumes one line, in order.
- `\r\n` line endings are accepted; blank lines are ignored and do not count as values.
- `next` inside the block is a **no-op** (newlines are guaranteed by the protocol) and does not occupy a value line.
- A string value containing `\n` breaks the protocol and reports `E1071`.
- **Write-all-then-read-all** (write all `out` → close stdin → wait for child exit → read stdout → parse back); the child contract is "output only after stdin is fully read", and oversized input is relayed through a temporary file to avoid pipe deadlock.

See [§12 External Runtime Orchestration](#12-external-runtime-orchestration).

---

## 5. Expressions and Operators

| Category | Operators |
|----------|-----------|
| Arithmetic | `+` `-` `*` `/` `%` |
| Comparison | `==` `!=` `>` `<` `>=` `<=` |
| Bitwise | `&` `\|` `^` `~` `<<` `>>` |
| Logical | `!`, `&&` `\|\|` (short-circuit) |
| Other | `len(x)` length, `&x` address-of, `*x` dereference, `?` error propagation |

Precedence, highest to lowest (left-associative within a row):

1. Literals, `name(type)`, `len()`, calls, `s[i]`, `p.x`, `*(type)(p)`, `&x`, `!`, `~`, unary `-`
2. `*` `/` `%`
3. `+` `-`
4. `<<` `>>`
5. `<` `>` `<=` `>=` `==` `!=`
6. `&`
7. `^`
8. `|`
9. `&&`
10. `||`

Expressions can be output items, assignment rvalues, function arguments and control-flow conditions. Mixed integer/float arithmetic promotes to `double` via `promote_type`; `int` results are truncated to 32-bit signed.

---

## 6. Control Flow

Control flow uses C-style parentheses and braces; statements inside blocks still end with `.`.

**if / else**:

```text
if (x > 3) {
    out ==> "big".
} else {
    out ==> "small".
}
```

**while**:

```text
while (i < 3) {
    i(int) <== i + 1.
}
```

**for**: three comma-separated parts (init, condition, step):

```text
for (i(int) <== 0, i < 3, i(int) <== i + 1) {
    out ==> i(int).
}
```

**break / continue**:

```text
if (i == 2) { continue. }
if (i == 4) { break. }
```

---

## 7. Functions

Functions use `function`, with the return type marked by `->`, and `return` ending with `.`:

```text
function add(a(int), b(int)) -> int {
    return a + b.
}
```

Calling: `add(3, 4).` or as an expression `sum(int) <== add(3, 4).`

**Main function** uses `main { ... }` (no parameters or return type). Programs usually start at `main`; top-level statements without `main` are also allowed.

**Typed ABI**: `double` / `txt` / `box` / pointer parameters and returns are passed by type (strings occupy a ptr+len slot pair). The direct back end has its own calling convention (`narg_slots` + `x_call_label`), while the C fallback follows the C ABI. String-returning functions currently use the C toolchain due to multi-value returns.

---

## 8. Lists (`box`)

`box` is a dynamic list whose elements are stored as 64-bit integers (integer values or 64-bit pointers).

```text
create arr(box(int)).
arr.push(10).
out ==> arr[0] ==> len(arr).
```

List methods: `push`, `pop`, `clear` (method-call syntax `arr.push(value).`). Since S10: `arr.sum()` (sum of elements, integer), `arr.reverse()` (in-place) and `s.find(t)` (first index, `-1` when absent); these also work on expression right-hand sides. All three targets implement them natively via `mh_box_sum`/`mh_box_reverse`/`mh_str_find` and the matching `WH_*` helpers; see [STDLIB.en.md](STDLIB.en.md).

**Index assignment** `arr[i] <== value.` grows automatically: when `i` exceeds the current length, capacity expands by powers of two, intermediate positions are zero-filled, and length becomes `i+1`; negative indices are safely ignored. So `arr[0] <== 7.` on an empty list works. The C fallback and the ELF / PE / WASM direct targets are semantically identical (the direct side uses the embedded `mh_box_set` helper; the bump heap cannot realloc, so growth allocates a new array and copies).

---

## 9. Character Buffers (`buf(N)`)

`buf(N)` is a **fixed-length, inline-storage** character buffer, analogous to C++ `char a[N];`, distinct from `txt` (heap ptr+len dynamic string) and scalar `char` (8-bit integer). N must be a decimal positive integer constant in 1..4096 (invalid → `E1083`, out of range → `E1084`).

```text
create s(buf(16)).
s[0] <== 65.
s[1] <== 66.
out ==> s(buf(16)) ==> next.        // whole-buffer C-string output: AB
out ==> s[0] ==> "," ==> len(s) ==> next.   // 65,16
```

- Zeroed at declaration, guaranteeing NUL termination; `len(s)` returns capacity N.
- Indexed access is **byte-level**: writes take the low 8 bits of the expression, reads zero-extend to an integer. The C fallback bounds-checks and preserves the last byte as NUL; direct back ends address by index directly, with out-of-bounds being the programmer's responsibility (`--trust-me` does not change this).
- Whole-buffer output scans until the first NUL or capacity, then prints as a string.
- `buf` is semantically identical on C fallback, ELF direct, PE direct and WASM direct; WASM enables a linear-memory frame because it is an inline array (`ceil(N/8)*8` bytes in the frame).

**Current boundaries**: `buf` does not support whole-value assignment, concatenation, function args/returns, struct fields or I/O inbound chains (use `txt` there); LLVM IR mode does not support `buf` — use the default direct back end or C fallback.

---

## 10. Strings and Files

`txt` is the string type, supporting concatenation, comparison, indexing and length. The runtime offers a rich string API (see [§16](#16-runtime-library)) such as `maz_str_concat`, `maz_str_find`, `maz_str_split`, `maz_sprintf`.

A `txt` variable occupies two slots (`ptr` and `len`) on direct back ends. Generic `+` expression concatenation still copies O(n²) bytes cumulatively. Since S8 the 32MB ELF/PE BSS heap has freelist reuse and splitting (`mh_free` / `mh_heap_stat`), and since S8+ it is an **initial reserve**: on exhaustion `mh_heap_map` maps a separate segment on demand (ELF raw `mmap` / PE `VirtualAlloc`), returned by `mh_free`. External-runtime `out` chain construction uses the `mh_sb_*` builder (amortized linear); WASM still uses an 8MB bump heap (32MB/8MB initial reserves, the latter being a hard ceiling). On overflow or mapping failure `mh_alloc` returns 0 and helpers degrade to an empty string rather than crashing. Use `box` or the C fallback for very long concatenations.

File I/O is in [§4](#4-inputoutput-six-unified-statement-kinds) under `readfile` / `writefile`.

---

## 11. Structs

`struct` defines a struct; fields are accessed with `.` and assigned with `p.x <== value.` (type comes from the definition, no repeated annotation):

```text
struct Point {
    x(int).
    y(double).
}.

main {
    create p(Point).
    p.x <== 10.
    p.y <== 2.5.
    out ==> p.x ==> "," ==> p.y.
}
```

Structs are native on the C fallback and all three direct back ends (ELF/PE/WASM), with fields laid out linearly in 8-byte slots (field `i` at offset `i*8`). Direct back ends restrict fields to scalar types (`int` / `long` / `double` / `char` / fixed-width integers / `box` / pointers); a `txt` field or nested struct automatically falls back to the C toolchain. WASM struct access enables a linear-memory frame.

---

## 12. External Runtime Orchestration

Mount another language's interpreter/compiler from a maz program and exchange values bidirectionally over an **stdin/stdout channel**, filling results back into maz variables by type.

```text
set Python <== ("/usr/bin/python3").
main {
    create a(int), a(long), a(double), user_in(long long).
    let Python run ("XXX/XXX/XXX.py") {
        out ==> user_in(long long).
        in <== a(int) <== a(long) <== a(double).
    }
}
```

### 12.1 Registration and Invocation

- **`set alias <== ("interpreter path").`** registers a runtime alias bound to an absolute executable path. Duplicate alias → `E1070`; missing/non-executable path → `E1075`.
- **`let alias run ("script path") { ... }`** spawns a process by alias and loads the script; the outer `}` is **not** followed by a period. Unregistered alias → `E1070`, missing script path → `E1075`.
- Parentheses hold a **file path string**, not source code text; both literal hardcoding and typed-variable items are supported, and `set` and `let ... run` are changed correspondingly.

### 12.2 Path Variable Form (Runtime-Decided Paths)

Addresses differing interpreter paths between developer and user machines:

```text
create address(txt), code(txt).
out ==> "Please enter your Python interpreter path" ==> next.
in <== address(txt).
code(txt) <== "XXX/XXX/XXX.py".
set Python <== (address(txt)).
let Python run (code(txt)) { ... }
```

- The variable form requires the variable to be `create`d with type `txt`, otherwise `E1078`; a variable-form `set` must appear inside an executable block (top level allows literals only).
- **Aliases are not visible across functions** applies only to the variable form: it is emitted as a hidden C variable inside the function, so other functions cannot see it (`E1070`). The literal form still uses the compile-time global table and is globally visible.
- Since variable values are unavailable at compile time, the compile-time path audit cannot reach them, making a **runtime audit mandatory**: `maz_foreign_exec` performs `access(X_OK)` / `GetFileAttributes` plus dangerous-character checks at entry; failure prints `E1075 + [line:col]` with a non-zero exit code, so "user types any path and we exec any file" cannot happen. The literal form keeps its compile-time audit.
- **Paths are interpreted on the target machine**: interpreter paths in `set` and script paths in `let ... run` refer to the filesystem of **the machine where the artifact actually runs**; the compiler performs no cross-platform path rewriting (no `/usr/bin/python3` → `C:\Python\python.exe`, no drive-letter/separator conversion). When cross-compiling the same source to Windows, paths should be written in Windows form; the `name(txt)` variable form lets users supply their own at runtime precisely to avoid hardcoding.

### 12.3 Channel Block and Protocol

- **The braces delimit a child-process stdin/stdout channel** and naturally contain only `in` / `out`: `out ==> v(type).` writes a maz value to the child's stdin, `in <== a(int) <== b(txt).` reads from its stdout and fills back by type. `readfile` / `writefile` / `https_*` are file/network I/O used elsewhere; writing them inside the channel block yields `E1076`.
- **Unified syntax, division of place**: `in`/`out` inside the block share the same item rules as outside (typed suffix, strict direction, long chains, `next` exception, period terminator); the only difference is that codegen swaps the other I/O end from console/keyboard to child-process pipes.
- Value protocol, timing and deadlock mitigation are in [§4.1](#41-value-protocol-external-runtime-channel).

### 12.4 Trust Switch, Disambiguation and Compile-Time Hook

- **Trust switch**: `set` + `let ... run` is equivalent to embedded command execution in the source and requires an explicit `--allow-runtime`; `--trust-me` cannot substitute (`E1077`). Paths must additionally pass existence/dangerous-character audits.
- **`let` disambiguation**: if `let` is followed by a `create`d typed variable and ends with a period → variable transform (see [§13](#13-let-variable-transforms-and-rounding)); if followed by a runtime alias and closed by `}` → external runtime. Both share one keyword, dispatched by this criterion in the parser.
- **WASM does not participate**: this feature needs process spawning, which a WASM sandbox cannot do; `--target wasm` rejects it explicitly, producing no `.wasm` and adding no imports. All other capabilities are implemented equally on WASM.

### 12.5 Implementation Status (Current)

Front-end syntax, AST, diagnostics, runtime core, runtime path variables, native PE direct, native ELF direct, and same-name multi-type on direct back ends are all implemented. Three paths coexist:

| Path | Implementation |
|------|----------------|
| C toolchain fallback | `maz_foreign_exec` (`fork`/`execv`/`pipe`/`poll`/`waitpid` or `CreateProcessA`/`CreatePipe`); `--force-c` forces it |
| Native Windows PE direct | IAT extended to 15 kernel32 imports, embedded spawn helper blob, code section relocated to `0x1400`, no CRT; full spawn chain dynamically verified by a full IAT stub on Linux |
| Native Linux ELF direct | Raw syscalls `pipe2`×3 + `fork` + `dup2` + `execve` + `poll` + `wait4`, no libc; the default target emits native ELF and `ldd` shows no libc |

Both helper blobs share one set of `MH_IDX_FOREIGN_*` indices. Diagnostic and exit-code normalization, value formatting and parse-back, the newline protocol, a 30-second timeout, stderr echo and large-input temp-file relay are all covered. Direct back ends use code-size tiers: the compact-tier gap differs by target (ELF `0x3F00`, PE `0x2C00`); beyond it the extended tier moves code past the heap, so long chains no longer fall back to C (see the README "Code-size tiers" section).

---

## 13. `let` Variable Transforms and Rounding

`let` is a **value transform**: compute a new value from the source slot's current value under the rule and write it to the target slot — equivalent to an assignment with a rounding strategy. Syntax (whitespace inside `(cmpthreshold)` is optional; the compact form is recommended):

```text
let a(int) ==> a(double).              // change type only
let a(int) ==> b(int).                 // change name only
let a(int) ==> b(double).              // change both
let a(double) ==> a(int)(>0.2).        // round up when tenths > 2
let a(double) ==> a(int)(>0.06).       // round up when hundredths > 6
let a(double) ==> a(int)(<0.2).        // round up when tenths < 2 (literal semantics, no "more sensible" correction)
let a(double) ==> a(int)(>=0.2).       // equality also rounds up
```

- **Arrow direction**: `<==` binds/assigns; `==>` in `let` means "becomes", while in `out` it means output. The leading keyword `let` / `out` distinguishes them.
- **Both slots must have been `create`d** (symbol-table discipline); missing → `E1082`. Types match exactly by the `create` suffix, so same-name different-type variables do not interfere.
- **Only float→integer needs rounding/carry**. Integer→float is widening with direct conversion; integer→integer and float→float are copies. Using a custom carry rule in another direction → `E1086`.
- **Default rounding** is half away from zero (negatives go away from zero by absolute value), implemented without libm via `±0.5` plus truncation toward zero, identical on all four paths.

### 13.1 Custom Carry Rules

`(cmpthreshold)` is not a rounding direction but the trigger condition for **"round up"**: when the condition holds, add 1; otherwise drop. `<0.2` literally means "carry when the fraction is very small" — counterintuitive, but this is the explicitly defined custom interval.

**Digit-by-digit comparison, not whole-fraction comparison**: N = number of decimal places in the threshold, d = its last digit; take the N-th fractional digit `digit_N` of the source value and compare it with d under `cmp`. `>0.06` is N=2, d=6 — checking whether the hundredths digit is >6 (and **not** comparing the entire fractional part with 0.06, which differs at 0.06).

| cmp | Carry condition | When `digit_N == d` |
|-----|-----------------|---------------------|
| `>`  | `digit_N > d`  | **fall back to default rounding** |
| `>=` | `digit_N >= d` | carry |
| `<`  | `digit_N < d`  | **fall back to default rounding** |
| `<=` | `digit_N <= d` | carry |

- Thresholds must be written `0.d` or `0.0d` (all decimal places digits); invalid format → `E1085`; N > 15 → `E1081`, never silently handled.
- On the custom-carry path, a **negative source value reports an error directly** (`E1080`), with no floor / away-from-zero scheme; the default rounding path is exempt.
- C fallback, ELF direct, PE direct and WASM direct are semantically identical: direct back ends add the `mh_round` embedded helper (no libc/libm linking), WASM adds a `WH_ROUND` bytecode helper (built from instructions such as `f64.floor`, no new imports).

### 13.2 Whitespace and Boundaries

Whitespace inside the parentheses is always optional; the compact form `(>0.2)` / `(<0.2)` is recommended. `( >0.2)` in early drafts was merely typographic padding — the two forms are fully equivalent (the lexer skips whitespace).

**Current boundaries**: LLVM IR mode does not support `let` transforms (`E1079`); use the default direct back end or C fallback. `let` is explicitly a value transform/copy, not a declaration-level rebinding or a live conversion view.

---

## 14. Keyword Index

| Category | Keywords |
|----------|----------|
| Declaration/lifetime | `create` `kill` `remember` `forget` `clean` `live` `die` |
| I/O | `in` `out` `next` `readfile` `writefile` `https_get` `https_post` |
| Control flow | `if` `else` `for` `while` `break` `continue` `goto` (`-goto`) |
| Functions | `function` `return` `main` |
| Types | `int` `long` `double` `char` `txt` `buf(N)` `box` `struct` `u8`–`u64` `s8`–`s64` |
| Other | `len` `maz` `-C++` `-maz` |
| Modules | `import` `as` `pub` `use` `namespace` |
| Error handling | `try` `catch` |
| FFI | `extern` |
| External runtime / transforms | `set` `let` `run` |
| Memory management | `arena` `arena_alloc` `arena_free` `borrow` `borrow_mut` `drop` |
| Kernel/system | `asm` `volatile` `static` `atomic_add` `atomic_cmpxchg` `atomic_xchg` `mb` `rmb` `wmb` `read_cr0`–`read_cr4` `write_cr0`–`write_cr4` `rdmsr` `wrmsr` `spinlock` `spin_lock` `spin_unlock` `maz_putchar` |

### Reserved / Planned (recognized by lexer, not implemented in parser)

| Category | Reserved | Current behavior |
|----------|----------|------------------|
| Planned | `generic` | Reports `E1016` "generics still planned", no cascading `E1001` / `E0001` |
| Planned | `-set` `-start` `-end` `-wait` `-save` `-discard` | Lexer produces `TOK_*`; parser lands on "too abstract" `E1001` (bare `set` is implemented and does not conflict with the `-set` prefix family) |

> Item-by-item review (older docs once lumped `generic` / `live` / `die` / `set` / `start` / `end` / `wait` / `save` / `discard` together as "planned"):
>
> | Name | Status | Basis |
> |---|---|---|
> | `set` (bare keyword) | **implemented** | Alias registration for external runtime orchestration |
> | `let` / `run` | **implemented** | Shared `let` for external runtime orchestration and variable transforms |
> | `live` / `die` | **implemented** | Declaration/lifetime statements with `TOK_LIVE` / `TOK_DIE` parser branches |
> | `generic` | planned | Reports `E1016` |
> | `-set` `-start` `-end` `-wait` `-save` `-discard` | planned | `-`-prefixed `TOK_*`, parser gives `E1001` |

---

## 15. Diagnostic Codes

Compile-time and runtime errors uniformly use `E-code + [line:col]`, never a bare `exit(1)`.

**Stable diagnostics contract**: the default text format is `编译器小姐[error][E1090][3:20]: ...` (personified prefix + `[severity]` + `[E-code]` + `[line:col]` + message), with `severity` in `error` / `warning` / `note`. `--error-format=json` is explicit structured output; `--list-error-codes` and [`docs/DIAGNOSTICS.md`](DIAGNOSTICS.md) provide the full stable E-code table and per-code doc anchors, so an E-code locates its entry directly.


| Range | Coverage |
|-------|----------|
| `E1011`–`E1016` | Borrow-check conflicts / unfreed borrows, generics planned (`E1016`) |
| `E1042`–`E1046` | Scope checks (undeclared/duplicate), function table / calls |
| `E1050`–`E1061` | Atomic first arg must be `&var`, missing/cyclic modules, alias overflow, missing headers, non-C ABI, missing-registration guards in traversal/codegen (`E1059`/`E1061`), codegen failure collection (`E1045`) |
| `E1070`–`E1079` | External runtime orchestration: alias, value parse / embedded newline, too few lines, extra-line warning, non-zero child exit, path, illegal statement in channel block, trust switch, I/O item declaration/arrow, explicit IR-path rejection |
| `E1080`–`E1086` | `let` transforms (negative / digit overflow / undeclared slot / threshold format / illegal direction) and `buf(N)` capacity invalid / out of range |
| `E1087`–`E1089` | `https_*` no-chain, illegal compile template, compile step failed |
| `E1090`–`E1095` | Semantic analysis: type mismatch, argument count, missing field, unsupported IR type op; unsupported target (`E1094`), header mismatch (`E1095`) |
| `E1097`–`E1098` | Project manifest syntax error / path and semantic error |
| `E1099` | Internal compiler error (assertion site + minimal repro hint) |
| `E2001` | Direct back end does not support this construct → automatic C toolchain fallback |
| `E3001`–`E3010` | Path / toolchain / kernel and WASM privileged-instruction boundaries (`E3010`: freestanding cannot emit a disguised WASM) |
| `E4001`–`E4003` | Toolchain invocation failures, missing clang, etc. |

Common mappings:

| Symptom | Diagnostic |
|---------|------------|
| Duplicate / unregistered alias | `E1070` |
| Value parse failure / string value contains newline | `E1071` |
| Too few stdout lines | `E1072` |
| Extra stdout lines | `E1073` (warning) |
| Child non-zero exit / launch failure / timeout | `E1074` |
| Path missing / non-executable / dangerous characters | `E1075` |
| `readfile`/`writefile`/`https_*` in channel block | `E1076` |
| Missing `--allow-runtime` | `E1077` |
| I/O item not `create`d / wrong arrow / variable-form `set` at top level | `E1078` |
| `let` transform or external runtime on IR path | `E1079` |
| Negative value under custom carry | `E1080` |
| Threshold decimal places > 15 | `E1081` |
| `let` transform source/target slot not `create`d | `E1082` |
| `buf(N)` capacity invalid / out of range | `E1083` / `E1084` |
| Threshold format or comparator invalid | `E1085` |
| Custom carry on a non-float→int direction | `E1086` |
| `https_*` chain / template placeholder missing / compile failed | `E1087` / `E1088` / `E1089` |
| Assignment type mismatch / argument count / missing field | `E1090` / `E1091` / `E1092` |
| Unsupported target / artifact header mismatch | `E1094` / `E1095` |

---

## 16. Runtime Library

The three-state annotation (native / C fallback / unsupported + alternative) and per-API carriers are in [STDLIB.en.md](STDLIB.en.md) (Chinese [STDLIB.md](STDLIB.md)); `mazc --list-stdlib` emits the same machine-readable list. An `unsupported` entry reports `E1096` on the direct path with a non-zero exit and no artifact. The typed runtime library `maz_runtime.h` provides these C interfaces (invoked automatically by the compiler when needed):

- **Output**: `maz_print_int/long/double/char/str`, `maz_println`
- **Input**: `maz_scan_int`, `maz_scan_str`
- **Strings**: `maz_str_concat` `maz_str_cmp` `maz_str_len` `maz_substr` `maz_itos` `maz_ltos` `maz_dtos` `maz_atoi` `maz_atod` `maz_sprintf` `maz_str_find/replace/split/trim/starts_with/ends_with`
- **Regex**: `maz_regex_match`, `maz_regex_replace`
- **Lists**: `maz_box_create/push/at/len/set/pop/clear/free`
- **Files**: `maz_readfile`, `maz_writefile`
- **Networking**: `maz_https_get/post`, `maz_htons/htonl/ntohs/ntohl`, `maz_http_parse_request`, `maz_url_encode/decode`, socket/TLS family
- **Threads**: `maz_thread_create/join/detach`, `maz_mutex_create/lock/unlock/destroy`
- **Processes**: `maz_kill_process`, `maz_kill_self`, `maz_foreign_exec` (external runtime orchestration)
- **Memory**: `maz_free`, `maz_str_assign`

Networking/regex features require `libcurl` and `OpenSSL` development packages at link time. With curl disabled (`-DMAZ_ENABLE_CURL=0`) or on Windows MinGW without dev packages, the HTTPS/TLS family is a stub implementation.

---

## 17. Advanced Features (Experimental)

Supported at the lexical/parser level; interfaces may change between versions:

- **Inline assembly**: `asm volatile(...)` for kernel development
- **Atomics and memory barriers**: `atomic_add` / `atomic_cmpxchg` / `atomic_xchg`, `mb` / `rmb` / `wmb`
  - The first argument is an **address** and must be `&var` (e.g. `atomic_add(&a, 2).`); `atomic_add(a, 2).` reports `E1050` at parse time
  - Same for `spin_lock` / `spin_unlock`; the first argument is typed by the true width of the pointed-to object (`&long` → `long long*`, `&u8` → `uint8_t*`), and pointer expressions are also accepted
- **Control registers**: `read_cr0`–`read_cr4`, `write_cr0`–`write_cr4`, `rdmsr` / `wrmsr`
- **Multicore SMP**: `spinlock`, `spin_lock` / `spin_unlock`
- **Kernel entry**: `@entry name` directive; `#[interrupt]` interrupt-handler marker
- **Arena and borrow checking**: `arena A(1024).` to create; `arena_alloc(A, size)` advances the bump pointer by `size` bytes (trailing period optional), `arena_free(A).` releases. `size` is effective on both IR and C paths, multiple allocs generate distinct variable names, and Arena global state is emitted at program level. The **expression form** `p(int*) <== arena_alloc(A, 8).` returns the allocated pointer, usable with `*(int)(p) <== 42.`
- **Modules and FFI**: `import "mod.txt" as m.` + `use m::add.` allows calling `add(3,4)` directly (aliases are rewritten uniformly after parsing); `extern "C" function puts(txt) -> int.` accepts both `name(type)` and bare-type parameters, registering the declaration in the function table; only the `"C"` ABI is implemented, others → `E1060`
- **Module system**: `import` / `use` / `pub` / `as` and `namespace::member`; cycles / missing modules → `E1051` / `E1052`
- **Error handling**: expression suffix `?` propagates errors, `try` / `catch` blocks (neither is in the direct back end's supported subset; they automatically fall back to the C toolchain)
- **Diagnostics**: compile-time errors uniformly use `E-code + [line:col]`
- **Generics**: `box(T)` generic parameters work; a standalone `generic` statement is not yet implemented

---

## 18. Complete Example

```text
function add(a(int), b(int)) -> int {
    return a + b.
}

main {
    create sum(int), i(int).
    sum(int) <== add(3, 4).
    out ==> "sum = " ==> sum(int) ==> next.

    for (i(int) <== 0, i < 3, i(int) <== i + 1) {
        out ==> i(int) ==> next.
    }

    create arr(box(int)).
    arr.push(10).
    out ==> arr[0] ==> next.

    create s(buf(8)), d(double), r(int).
    s[0] <== 65.
    out ==> s(buf(8)) ==> next.
    d(double) <== 2.5.
    let d(double) ==> r(int).
    out ==> r(int) ==> next.
    let d(double) ==> r(int)(>0.2).
    out ==> r(int) ==> next.
}
```

Compile and run:

```bash
./mazc example.txt -o example
./example
```

---

## 19. File Conventions and Path Equivalence

maz **imposes no file extension and requires no magic number**: content over extension and magic; any conforming maz syntax compiles. The recommended extension is `.txt`, openable anywhere with the best cross-device compatibility.

Besides `linux-x86_64` / `windows-x86_64` / `wasm32`, **`wasm32-wasi`** (alias `wasi`) is a supported target: it imports only standard `wasi_snapshot_preview1`, carries a `maz_abi` version section and runs via `tools/maz_wasi_run.js`; see [WASI.en.md](WASI.en.md) for the semantic-difference list.\n\nThis holds in the implementation too: whether an input is source or an already-compiled object is decided by content sniffing (ELF/PE/COFF/Mach-O/ar/WASM), not by `.o`/`.obj`; a UTF-8 BOM is skipped; artifact format (ELF/PE/WASM) is chosen by the `-o` extension or an explicit `--target wasm`, independent of input extension. Both `./mazc hello.anything -o hello` and `./mazc hello.txt --target wasm -o hello.bin` are valid. Verify with `python3 tools/test_no_suffix_magic.py`.

Direct back ends (ELF / PE / WASM) and the C fallback agree on:

- `int` is 32-bit signed; `long` / `u64` / `s64` are 64-bit;
- `double` output is fixed point with at most 6 decimals and trailing zeros trimmed (`|v|>1e18` prints `inf`, NaN prints `nan`); C fallback emits literals with `%.17g` to preserve IEEE754 round-trip;
- Direct back ends start with a 32MB (ELF/PE, BSS does not enlarge the file) / 8MB (WASM) reserve; since S8+ ELF/PE grow on demand via `mmap`/`VirtualAlloc`, while WASM keeps an 8MB hard ceiling, degrading safely to an empty string on overflow or mapping failure instead of crashing; since S8 ELF/PE support freelist reuse and basic free and `out` chains use an amortized builder, but generic `txt` `+` expression chains still copy O(n²) bytes cumulatively, so use `box` or C fallback for very long concatenations;
- Optimization levels `-O0` / `-O1` (default) / `-O2` / `-O3` / `-Ofast` are strictly equivalent with no floating-point relaxation.

---

## 20. Trust-the-Programmer Mode

By default the compiler keeps all guardrails (scope check, borrow check, path safety, heap-bounds protection). To adopt the C-style "trust the programmer" philosophy and disable them all, add `--trust-me` (alias `--unchecked`): scope, borrow and path checks are all allowed through, and heap-bounds protection is turned off (out-of-bounds reverts to raw-pointer undefined behavior). Responsibility falls to the programmer; default behavior is unchanged.

`--trust-me` **cannot replace** `--allow-runtime`: the latter is the dedicated trust gate for external runtime orchestration.

---

## 21. Kernel Development (freestanding)

Use `@entry _start` to set the kernel entry and compile with `--freestanding -e _start` into a standalone ELF that links neither runtime nor libc. Supported: `asm volatile("...")`, `read_cr0`–`read_cr4` / `write_cr0`–`write_cr4`, `rdmsr` / `wrmsr`, `mb` / `rmb` / `wmb` (no parentheses), `atomic_add` / `atomic_xchg` / `atomic_cmpxchg`, `spin_lock` / `spin_unlock`, `maz_putchar(ch)` (COM1 serial port 0x3F8). Structs are allocated on the stack without `malloc`. The full example is `examples/kernel.txt`; `python3 tools/test_kernel.py` runs a one-shot self-contained regression (including Unicorn-emulated serial output verification).

Notes:

- Memory barriers are written `mb.` / `rmb.` / `wmb.` (no parentheses);
- Iterate a string character by character with `*(u8)(p)` (on the IR path a `char` value is 32-bit, so plain `*p` reads 4 bytes);
- WASM is a sandbox with no port I/O or control registers, so `--freestanding` cannot be combined with `--target wasm` / `.wasm` output (`E3010`, no disguised ELF); the pure-compute kernel subset still compiles to real WASM, see `examples/kernel_logic.txt`.

---

## 22. Four-Path Equivalence and Boundaries

| Capability | C fallback | ELF direct | PE direct | WASM direct |
|------------|-----------|------------|-----------|-------------|
| Basic arithmetic / control flow / functions | ✅ | ✅ | ✅ | ✅ |
| Six unified I/O kinds, long chains | ✅ | ✅ | ✅ | ✅ |
| `create a(int),a(long),a(double)` composite key | ✅ | ✅ | ✅ | ✅ |
| `buf(N)` | ✅ | ✅ | ✅ | ✅ (linear-memory frame) |
| `let` transforms and custom carry | ✅ | ✅ (`mh_round`) | ✅ (`mh_round`) | ✅ (`WH_ROUND`) |
| External runtime spawn | ✅ | ✅ (raw syscalls) | ✅ (15-entry IAT) | ❌ explicitly excluded |
| `try` / `?` / `extern` / `arena` / kernel statements | ✅ | `E2001` fallback | `E2001` fallback | `E2001` fallback |
| Standard library core (strings/containers/IO/math) | ✅ | ✅ (helpers) | ✅ (helpers) | ✅ (host imports) |
| Standard library std (regex/threads/socket·TLS C interfaces) | ✅ | ❌ E1096 + alternative | ❌ E1096 + alternative | ❌ E1096 + alternative |

Beyond the compact-tier gap (ELF `0x3F00` / PE `0x2C00`) the extended tier takes over via a 2nd ELF `PT_LOAD` / 3rd PE `.text2` section, with data/heap addresses unchanged; 5k-line programs compile on the zero-dependency path (see the README "Code-size tiers" section and `test_code_size_limit.py`). LLVM IR mode does not support `buf(N)` or `let` transforms.

Read the table as three states — **native / C fallback / unsupported**: ✅ is native, `E2001 fallback` is C fallback (only for legal but unimplemented constructs), ❌ is unsupported with a dedicated E-code. States are bound to regressions: semantics and diagnostics via `test_semantic_check.py` / `test_diagnostics.py` / `test_target_dispatch.py`, four-path capabilities via `test_io_unified.py` / `test_buf_type.py` / `test_let_transform.py` / `test_same_name_multitype.py`, and the doc three-state assertions via `test_doc_matrix.py`; stdlib per-API states and cross-backend equivalence are in [STDLIB.en.md](STDLIB.en.md) / `test_stdlib_matrix.py`.

---

## 23. Project Manifest and Module Search Paths

`maz.toml` is the project manifest (minimal TOML subset) with two sections only: `[package]` (`name` / `version` / `entry`) and `[modules]` (`paths = ["lib/", "vendor"]` or `root = "src"`). `mazc` looks up to 8 levels up from the current directory, then retries upward from the first input file's directory; `--manifest <file>` selects one explicitly, `--no-manifest` ignores it, and `--show-manifest` prints the parsed result.

Relative manifest paths resolve against the manifest's own directory, so running `mazc proj/src/main.mz` from elsewhere still hits the same search paths. Manifest entries precede the defaults `./`, `std/`, `modules/`, `/workspace/`, and a missing trailing `/` is added. Syntax errors report `E1097`; path/semantic errors (`..` escape, empty path, over 16 entries) report `E1098`; both carry `[line:col]` and produce no artifact. The manifest does not change language semantics: a type error still reports `E1090`, which `--force-c` cannot bypass.

Since S15, `mazc build` is a single-command build: the `[build]` section accepts `out` / `target` / `opt`, the entry comes from `[package].entry`, and a CLI-shaped argv runs the same driver; modules are inlined via `import` + `use`, so the direct backend needs no external linker. `maz.lock` records size and FNV-1a 64 hashes for the manifest, entry and recursively imported modules, with paths relative to the manifest directory; `--locked` verifies strictly and `--update-lock` refreshes, with mismatches reporting `E1098`. A 4-module example lives in `examples/demo-project/`.

The manifest and lock do not change language semantics: a type error still reports `E1090`, which `--force-c` cannot bypass. S15 has no package manager or online registry; dependencies ship as local directories.
