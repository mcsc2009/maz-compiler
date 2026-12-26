/* ============================================================
 * maz_native_helpers_win.c
 *
 * Windows PE 直译后端的 Win32 I/O helper 源码。
 * 复用 maz_native_helpers.c 的纯计算部分 (堆/字符串/box/ftoa/itoa),
 * 仅把 Linux syscall 版 I/O 替换为 Win32 API 版。
 *
 * 用 x86_64-w64-mingw32-gcc 编译, 由 gen_helpers_win.py 提取 .text.mh_*
 * 并把 __imp_* 重定位改写为 PE IAT 固定槽位的 RIP 相对调用,
 * 生成 maz_native_helpers_win.h 供 maz_native.h 嵌入 PE 代码段。
 *
 * 编译选项: -O2 -fno-builtin -fno-stack-protector -ffunction-sections -fdata-sections
 * 约束: 不得调用 CRT / libgcc (栈缓冲 < 4KB, 避免 __chkstk)
 * ============================================================ */
#define MAZ_HELPER_WIN32
#define MAZ_ABI __attribute__((sysv_abi))
#include "maz_native_helpers.c"
#include <windows.h>

/* 从 stdin 读一行 (去掉 \r\n), 堆分配, 返回 [ptr,len] */
__attribute__((used, noinline)) MAZ_ABI MazStr mh_scan_str(void) {
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    char buf[1024];
    uint64_t n = 0;
    while (n < sizeof(buf) - 1) {
        DWORD got = 0;
        if (!ReadFile(h, buf + n, 1, &got, NULL) || got == 0) break;
        if (buf[n] == '\n') break;
        n++;
    }
    while (n > 0 && (buf[n - 1] == '\r' || buf[n - 1] == '\n')) n--;
    uint64_t p = mh_alloc(n + 1);
    if (!p) { MazStr r; r.ptr = 0; r.len = 0; return r; }
    char *d = (char *)p;
    for (uint64_t i = 0; i < n; i++) d[i] = buf[i];
    d[n] = 0;
    MazStr r; r.ptr = p; r.len = n;
    return r;
}

/* 从 stdin 读一行, 解析十进制整数 (atoi 语义) */
__attribute__((used, noinline)) MAZ_ABI int64_t mh_scan_int(void) {
    MazStr s = mh_scan_str();
    const char *p = (const char *)s.ptr;
    uint64_t i = 0;
    while (i < s.len && (p[i] == ' ' || p[i] == '\t')) i++;
    int neg = 0;
    if (i < s.len && (p[i] == '-' || p[i] == '+')) { neg = (p[i] == '-'); i++; }
    int64_t v = 0;
    for (; i < s.len && p[i] >= '0' && p[i] <= '9'; i++) v = v * 10 + (p[i] - '0');
    return neg ? -v : v;
}

/* 读整个文件到堆, 返回 [ptr,len]; 失败返回空串 */
__attribute__((used, noinline)) MAZ_ABI MazStr mh_readfile(uint64_t path, uint64_t plen) {
    char pbuf[512];
    uint64_t n = plen < sizeof(pbuf) - 1 ? plen : sizeof(pbuf) - 1;
    const char *src = (const char *)path;
    for (uint64_t i = 0; i < n; i++) pbuf[i] = src[i];
    pbuf[n] = 0;
    HANDLE h = CreateFileA(pbuf, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { MazStr r; r.ptr = 0; r.len = 0; return r; }
    DWORD sz = GetFileSize(h, NULL);
    if (sz == INVALID_FILE_SIZE) sz = 0;
    uint64_t p = mh_alloc((uint64_t)sz + 1);
    if (!p) { CloseHandle(h); MazStr r; r.ptr = 0; r.len = 0; return r; }
    char *d = (char *)p;
    DWORD got = 0;
    while (got < sz) {
        DWORD chunk = 0;
        if (!ReadFile(h, d + got, sz - got, &chunk, NULL) || chunk == 0) break;
        got += chunk;
    }
    d[got] = 0;
    CloseHandle(h);
    MazStr r; r.ptr = p; r.len = got;
    return r;
}

/* 写字符串到文件 (writefile 长链的运行时底座):
 * vlen == (uint64_t)-1 → 链首调用, 只截断/创建文件;
 * 其余调用以 FILE_APPEND_DATA 打开 (不含 FILE_WRITE_DATA 时 Win32 保证写入追加到 EOF),
 * 无需 SetFilePointer, 也不新增 IAT 导入项。 */
__attribute__((used, noinline)) MAZ_ABI void mh_writefile(uint64_t path, uint64_t plen,
                                                  uint64_t val, uint64_t vlen) {
    char pbuf[512];
    uint64_t n = plen < sizeof(pbuf) - 1 ? plen : sizeof(pbuf) - 1;
    const char *src = (const char *)path;
    for (uint64_t i = 0; i < n; i++) pbuf[i] = src[i];
    pbuf[n] = 0;
    int trunc = (vlen == ~(uint64_t)0);
    HANDLE h = CreateFileA(pbuf, trunc ? GENERIC_WRITE : FILE_APPEND_DATA, 0, NULL,
                           trunc ? CREATE_ALWAYS : OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    if (!trunc) {
        const char *d = (const char *)val;
        DWORD off = 0;
        while (off < vlen) {
            DWORD chunk = 0;
            if (!WriteFile(h, d + off, (DWORD)(vlen - off), &chunk, NULL) || chunk == 0) break;
            off += chunk;
        }
    }
    CloseHandle(h);
}
