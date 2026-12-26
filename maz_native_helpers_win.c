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

/* ==================================================================
 * P3: 原生 PE 的外部运行时编排 helper (完全不链 CRT, 只走 kernel32 IAT)
 * ------------------------------------------------------------------
 * 与 P2 的 maz_foreign_exec 等价: CreatePipe × 3 + CreateProcessA,
 * 先全写 stdin 再全读 stdout/stderr, 30s 超时, 退出码归一化。
 * 状态放在数据段固定 scratch (与 maz_native.h 的 NC_FR_* 一致),
 * 避免给机器码生成层引入可变游标参数。
 * 约束: 栈缓冲 < 4KB (不触发 __chkstk), 不调 memset/strtod 等 CRT。
 * ================================================================== */
#define FR_CURSOR  (*(volatile uint64_t *)0x4040A0ull)
#define FR_END     (*(volatile uint64_t *)0x4040A8ull)
#define FR_STATUS  (*(volatile uint64_t *)0x4040B0ull)
#define FR_PERR    (*(volatile uint64_t *)0x4040B8ull)
#define FR_CAP     (64u * 1024u)
#define FR_TIMEOUT 30000u
#define FR_BADCHARS "|&;`$(){}[]<>!?*~'\"\\\n\r\t"

/* 运行期路径审计 (§9 硬要求): 危险字符 + 存在性。
 * 解释器"可执行"由 CreateProcessA 实际启动时兜底, 这里不做 X_OK 等价判定。 */
__attribute__((used, noinline, section(".text$mh_fr_path_ok")))
static int fr_path_ok(uint64_t p, uint64_t n) {
    if (!p || !n) return 0;
    const char *s = (const char *)p;
    for (uint64_t i = 0; i < n; i++)
        for (const char *b = FR_BADCHARS; *b; b++)
            if (s[i] == *b) return 0;
    char pbuf[512];
    uint64_t k = n < sizeof(pbuf) - 1 ? n : sizeof(pbuf) - 1;
    for (uint64_t i = 0; i < k; i++) pbuf[i] = s[i];
    pbuf[k] = 0;
    HANDLE h = CreateFileA(pbuf, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    CloseHandle(h);
    return 1;
}

/* 返回值 MazStr: ptr=stdout 缓冲, len=stdout 长度;
 * spawn/超时/非零退出时 ptr=0, len=错误码 (1 启动失败, 2 超时, 3 非零退出, 4 路径审计)。
 * 副作用: FR_CURSOR/FR_END 指向 stdout, FR_STATUS 为子进程退出码。 */
__attribute__((used, noinline)) MAZ_ABI MazStr
mh_foreign_exec(uint64_t ip, uint64_t ilen, uint64_t sp, uint64_t slen,
                uint64_t inp, uint64_t inlen) {
    MazStr r;
    r.ptr = 0; r.len = 1;
    FR_CURSOR = 0; FR_END = 0; FR_STATUS = 0; FR_PERR = 0;
    if (!fr_path_ok(ip, ilen) || !fr_path_ok(sp, slen)) { r.len = 4; return r; }

    /* 命令行: "interp" "script" */
    char cmd[768];
    uint64_t k = 0;
    cmd[k++] = '"';
    for (uint64_t i = 0; i < ilen && k < sizeof(cmd) - 8; i++) cmd[k++] = ((const char *)ip)[i];
    cmd[k++] = '"'; cmd[k++] = ' '; cmd[k++] = '"';
    for (uint64_t i = 0; i < slen && k < sizeof(cmd) - 4; i++) cmd[k++] = ((const char *)sp)[i];
    cmd[k++] = '"'; cmd[k] = 0;

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;
    HANDLE in_r = 0, in_w = 0, out_r = 0, out_w = 0, err_r = 0, err_w = 0;
    if (!CreatePipe(&in_r, &in_w, &sa, 0)) return r;
    if (!CreatePipe(&out_r, &out_w, &sa, 0)) {
        CloseHandle(in_r); CloseHandle(in_w); return r;
    }
    if (!CreatePipe(&err_r, &err_w, &sa, 0)) {
        CloseHandle(in_r); CloseHandle(in_w);
        CloseHandle(out_r); CloseHandle(out_w); return r;
    }
    SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOA si;
    volatile unsigned char *z = (volatile unsigned char *)&si;
    for (unsigned i = 0; i < sizeof(si); i++) z[i] = 0;
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in_r; si.hStdOutput = out_w; si.hStdError = err_w;
    PROCESS_INFORMATION pi;
    BOOL ok = CreateProcessA(NULL, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi);
    CloseHandle(in_r); CloseHandle(out_w); CloseHandle(err_w);
    if (!ok) {
        CloseHandle(in_w); CloseHandle(out_r); CloseHandle(err_r);
        return r;
    }

    /* 先全写 stdin 再关 (子进程契约: 读完 stdin 后才输出) */
    uint64_t off = 0;
    while (off < inlen) {
        DWORD w = 0;
        if (!WriteFile(in_w, (const char *)inp + off, (DWORD)(inlen - off), &w, NULL) || !w) break;
        off += w;
    }
    CloseHandle(in_w);

    uint64_t obuf = mh_alloc(FR_CAP + 1);
    if (!obuf) {
        CloseHandle(out_r); CloseHandle(err_r);
        CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
        return r;
    }
    char *ob = (char *)obuf;
    uint64_t olen = 0;
    DWORD t0 = GetTickCount();
    HANDLE eh = GetStdHandle(STD_ERROR_HANDLE);
    char tmp[768];
    for (;;) {
        DWORD avail = 0, got = 0;
        if (PeekNamedPipe(out_r, NULL, 0, NULL, &avail, NULL) && avail) {
            DWORD want = avail > sizeof(tmp) ? (DWORD)sizeof(tmp) : avail;
            if (ReadFile(out_r, tmp, want, &got, NULL) && got)
                for (DWORD j = 0; j < got && olen < FR_CAP; j++) ob[olen++] = tmp[j];
        }
        avail = 0; got = 0;
        if (PeekNamedPipe(err_r, NULL, 0, NULL, &avail, NULL) && avail) {
            DWORD want = avail > sizeof(tmp) ? (DWORD)sizeof(tmp) : avail;
            if (ReadFile(err_r, tmp, want, &got, NULL) && got && eh != INVALID_HANDLE_VALUE) {
                DWORD wr = 0;
                WriteFile(eh, tmp, got, &wr, NULL);   /* C14: stderr 不丢失 */
            }
        }
        DWORD st = WaitForSingleObject(pi.hProcess, 0);
        DWORD p1 = 0, p2 = 0;
        PeekNamedPipe(out_r, NULL, 0, NULL, &p1, NULL);
        PeekNamedPipe(err_r, NULL, 0, NULL, &p2, NULL);
        if (st == 0 && !p1 && !p2) break;
        if (GetTickCount() - t0 > FR_TIMEOUT) {
            TerminateProcess(pi.hProcess, 1);
            CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
            CloseHandle(out_r); CloseHandle(err_r);
            FR_STATUS = 2; r.ptr = 0; r.len = 2;
            return r;
        }
        WaitForSingleObject(pi.hProcess, 1);  /* 1ms 让出, 不需要 Sleep */
    }
    ob[olen] = 0;
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    FR_STATUS = code;
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    CloseHandle(out_r); CloseHandle(err_r);
    FR_CURSOR = obuf; FR_END = obuf + olen;
    r.ptr = obuf; r.len = olen;
    if (code != 0) { r.ptr = 0; r.len = 3; }
    return r;
}

/* 按 \n 切行: 忽略空行、剥行尾 \r, 每行复制到独立堆串 (NUL 结尾)。
 * 无更多行时返回 {0,0}。 */
__attribute__((used, noinline)) MAZ_ABI MazStr mh_foreign_next_line(void) {
    MazStr r; r.ptr = 0; r.len = 0;
    uint64_t c = FR_CURSOR, e = FR_END;
    if (!c || e <= c) return r;
    const char *b = (const char *)c;
    uint64_t lim = e - c, i = 0;
    while (i < lim) {
        uint64_t j = i;
        while (j < lim && b[j] != '\n') j++;
        uint64_t n = j - i;
        if (n && b[i + n - 1] == '\r') n--;
        uint64_t next = (j < lim) ? j + 1 : j;
        FR_CURSOR = c + next;
        if (n) {
            uint64_t d = mh_alloc(n + 1);
            if (!d) return r;
            char *o = (char *)d;
            for (uint64_t q = 0; q < n; q++) o[q] = b[i + q];
            o[n] = 0;
            r.ptr = d; r.len = n;
            return r;
        }
        i = next;  /* 空行忽略, 不占一个值 */
    }
    return r;
}

/* 解析一行: 返回 {值或位模式, 1=成功/0=失败}, 失败同时置 FR_PERR */
__attribute__((used, noinline)) MAZ_ABI MazStr mh_foreign_atoi(uint64_t p, uint64_t n) {
    MazStr r; r.ptr = 0; r.len = 0;
    FR_PERR = 0;
    const char *s = (const char *)p;
    uint64_t i = 0;
    while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
    if (i >= n) { FR_PERR = 1; return r; }
    int neg = 0;
    if (s[i] == '-' || s[i] == '+') { neg = (s[i] == '-'); i++; }
    if (i >= n || s[i] < '0' || s[i] > '9') { FR_PERR = 1; return r; }
    int64_t v = 0;
    for (; i < n && s[i] >= '0' && s[i] <= '9'; i++) v = v * 10 + (s[i] - '0');
    while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
    if (i != n) { FR_PERR = 1; return r; }
    r.ptr = (uint64_t)(neg ? -v : v); r.len = 1;
    return r;
}

__attribute__((used, noinline)) MAZ_ABI MazStr mh_foreign_atod(uint64_t p, uint64_t n) {
    MazStr r; r.ptr = 0; r.len = 0;
    FR_PERR = 0;
    const char *s = (const char *)p;
    uint64_t i = 0;
    while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
    int neg = 0;
    if (i < n && (s[i] == '-' || s[i] == '+')) { neg = (s[i] == '-'); i++; }
    double v = 0.0;
    int digits = 0;
    while (i < n && s[i] >= '0' && s[i] <= '9') { v = v * 10.0 + (s[i] - '0'); i++; digits++; }
    if (i < n && s[i] == '.') {
        i++;
        double f = 0.1;
        while (i < n && s[i] >= '0' && s[i] <= '9') { v += (s[i] - '0') * f; f *= 0.1; i++; digits++; }
    }
    if (!digits) { FR_PERR = 1; return r; }
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        i++;
        int eneg = 0;
        if (i < n && (s[i] == '-' || s[i] == '+')) { eneg = (s[i] == '-'); i++; }
        int e = 0, ed = 0;
        while (i < n && s[i] >= '0' && s[i] <= '9') { e = e * 10 + (s[i] - '0'); i++; ed++; }
        if (!ed) { FR_PERR = 1; return r; }
        double mul = 1.0;
        for (int q = 0; q < e; q++) mul *= 10.0;
        if (eneg) v /= mul; else v *= mul;
    }
    while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
    if (i != n) { FR_PERR = 1; return r; }
    if (neg) v = -v;
    union { double d; uint64_t u; } cv;
    cv.d = v;
    r.ptr = cv.u; r.len = 1;
    return r;
}

__attribute__((used, noinline)) MAZ_ABI MazStr mh_foreign_char(uint64_t p, uint64_t n) {
    MazStr r; r.ptr = 0; r.len = 0;
    FR_PERR = 0;
    const char *s = (const char *)p;
    uint64_t a = 0, b = n;
    while (a < b && (s[a] == ' ' || s[a] == '\t')) a++;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t')) b--;
    if (b - a != 1) { FR_PERR = 1; return r; }
    r.ptr = (uint64_t)(unsigned char)s[a]; r.len = 1;
    return r;
}
