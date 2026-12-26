/* ============================================================
 * maz_native_helpers.c
 *
 * 直译后端的运行时 helper 源码。此文件用 gcc 编译为 x86-64 机器码后,
 * 提取 .text 作为字节数组嵌入 maz_native.h, 由直译后端直接发射到代码段。
 * 因此最终用户运行时零工具链依赖 (不调用 libc / clang / gcc)。
 *
 * 约束 (必须保持, 否则无法安全嵌入):
 *   - 不得调用任何外部函数 (含 memcpy/memset/printf/libgcc)
 *   - 不得引用全局变量/符号 (绝对数据地址用宏编译时写死)
 *   - 仅允许 Linux x86-64 syscall 内联汇编 (ELF 侧 I/O; PE 侧用 IAT 覆盖)
 *   - 编译选项: -O2 -fno-builtin -fno-stack-protector -fno-pic -mno-red-zone
 *   - 编译后目标文件必须无重定位 (objdump -r 为空)
 *
 * 数据段布局 (ELF/PE 均为 NC_DATA_ADDR = 0x404000):
 *   0x404000              : heap_ptr (uint64, 当前堆顶)
 *   0x404008 .. 0x404098  : itoa/ftoa/written/nl 缓冲
 *   0x4040A0 .. 0x414000  : 字符串常量区 (~64KB, 写在文件里)
 *   0x414000 .. 0x2414000 : 堆空间 (32MB, BSS 零填充, 不撑大输出文件)
 * 堆从常量区之后开始, 越界时 mh_alloc 返回 0, 各 helper 安全退化而不写空指针。
 * ============================================================ */
#include <stdint.h>

/* Win32 版编译时由 maz_native_helpers_win.c 定义为 sysv_abi, 以对接直译后端 */
#ifndef MAZ_ABI
#define MAZ_ABI
#endif

#define HEAP_PTR_ADDR  (*(uint64_t *)0x404000ull)
#define HEAP_CHECK     (*(uint8_t *)0x404098ull) /* 1=启用堆越界保护, 0=信任程序员(不检查) */
#define HEAP_BASE      0x414000ull
#define HEAP_LIMIT     0x2414000ull  /* HEAP_BASE + 32MB */

typedef struct { uint64_t ptr, len; } MazStr;
typedef struct { int64_t *items; int64_t size; int64_t cap; } MazBox;

/* 8 字节对齐的 bump 分配; 越界或溢出返回 0 (调用方必须检查) */
__attribute__((used, noinline)) MAZ_ABI uint64_t mh_alloc(uint64_t size) {
    uint64_t p = HEAP_PTR_ADDR;
    uint64_t n = (p + size + 7ull) & ~7ull;
    if (HEAP_CHECK && (p < HEAP_BASE || n < p || n > HEAP_LIMIT)) return 0;
    HEAP_PTR_ADDR = n;
    return p;
}

/* ---- 字符串 ---- */
__attribute__((used, noinline)) MAZ_ABI MazStr mh_str_concat(uint64_t a, uint64_t alen, uint64_t b, uint64_t blen) {
    uint64_t total = alen + blen;
    uint64_t p = mh_alloc(total + 1);
    if (!p) { MazStr r; r.ptr = 0; r.len = 0; return r; }
    char *d = (char *)p;
    const char *sa = (const char *)a, *sb = (const char *)b;
    for (uint64_t i = 0; i < alen; i++) d[i] = sa[i];
    for (uint64_t i = 0; i < blen; i++) d[alen + i] = sb[i];
    d[total] = 0;
    MazStr r; r.ptr = p; r.len = total;
    return r;
}

__attribute__((used, noinline)) MAZ_ABI int64_t mh_str_cmp(uint64_t a, uint64_t alen, uint64_t b, uint64_t blen) {
    const unsigned char *sa = (const unsigned char *)a, *sb = (const unsigned char *)b;
    uint64_t n = alen < blen ? alen : blen;
    for (uint64_t i = 0; i < n; i++) {
        if (sa[i] < sb[i]) return -1;
        if (sa[i] > sb[i]) return 1;
    }
    if (alen < blen) return -1;
    if (alen > blen) return 1;
    return 0;
}

__attribute__((used, noinline)) MAZ_ABI int64_t mh_str_at(uint64_t a, uint64_t alen, int64_t idx) {
    if (idx < 0 || (uint64_t)idx >= alen) return 0;
    return (int64_t)((const unsigned char *)a)[idx];
}

__attribute__((used, noinline)) MAZ_ABI MazStr mh_str_set_at(uint64_t a, uint64_t alen, int64_t idx, int64_t ch) {
    if (idx < 0) { MazStr r; r.ptr = a; r.len = alen; return r; }
    uint64_t i = (uint64_t)idx;
    uint64_t nlen = (i >= alen) ? (i + 1) : alen;
    uint64_t p = mh_alloc(nlen + 1);
    if (!p) { MazStr r; r.ptr = 0; r.len = 0; return r; }
    char *d = (char *)p;
    const char *sa = (const char *)a;
    for (uint64_t k = 0; k < alen; k++) d[k] = sa[k];
    for (uint64_t k = alen; k < nlen; k++) d[k] = 0;
    d[i] = (char)ch;
    d[nlen] = 0;
    MazStr r; r.ptr = p; r.len = nlen;
    return r;
}

__attribute__((used, noinline)) MAZ_ABI MazStr mh_str_dup_n(uint64_t a, uint64_t alen) {
    uint64_t p = mh_alloc(alen + 1);
    if (!p) { MazStr r; r.ptr = 0; r.len = 0; return r; }
    char *d = (char *)p;
    const char *sa = (const char *)a;
    for (uint64_t i = 0; i < alen; i++) d[i] = sa[i];
    d[alen] = 0;
    MazStr r; r.ptr = p; r.len = alen;
    return r;
}

/* ---- Box (动态列表) ---- */
__attribute__((used, noinline)) MAZ_ABI uint64_t mh_box_create(void) {
    uint64_t p = mh_alloc(24);
    if (!p) return 0;
    MazBox *b = (MazBox *)p;
    b->items = 0; b->size = 0; b->cap = 0;
    return p;
}

__attribute__((used, noinline)) MAZ_ABI int64_t mh_box_len(uint64_t box) {
    if (!box) return 0;
    return ((MazBox *)box)->size;
}

__attribute__((used, noinline)) MAZ_ABI int64_t mh_box_at(uint64_t box, int64_t idx) {
    if (!box) return 0;
    MazBox *b = (MazBox *)box;
    if (idx < 0 || idx >= b->size) return 0;
    return b->items[idx];
}

__attribute__((used, noinline)) MAZ_ABI void mh_box_set(uint64_t box, int64_t idx, int64_t val) {
    if (!box) return;
    MazBox *b = (MazBox *)box;
    if (idx < 0 || idx >= b->size) return;
    b->items[idx] = val;
}

__attribute__((used, noinline)) MAZ_ABI void mh_box_push(uint64_t box, int64_t val) {
    if (!box) return;
    MazBox *b = (MazBox *)box;
    if (b->size >= b->cap) {
        int64_t ncap = b->cap ? b->cap * 2 : 8;
        int64_t *ni = (int64_t *)mh_alloc((uint64_t)ncap * 8ull);
        if (!ni) return;
        for (int64_t i = 0; i < b->size; i++) ni[i] = b->items[i];
        b->items = ni; b->cap = ncap;
    }
    b->items[b->size++] = val;
}

__attribute__((used, noinline)) MAZ_ABI void mh_box_pop(uint64_t box) {
    if (!box) return;
    MazBox *b = (MazBox *)box;
    if (b->size > 0) b->size--;
}

__attribute__((used, noinline)) MAZ_ABI void mh_box_clear(uint64_t box) {
    if (!box) return;
    ((MazBox *)box)->size = 0;
}

/* ---- 浮点转字符串 (类 %g/%f, 6 位小数, 去尾零) ---- */
__attribute__((used, noinline)) MAZ_ABI uint64_t mh_ftoa(double v, uint64_t buf_addr) {
    char *out = (char *)buf_addr;
    int p = 0;
    if (v != v) { out[0]='n'; out[1]='a'; out[2]='n'; return 3; }
    if (v < 0.0) { out[p++] = '-'; v = -v; }
    if (v > 1e18) { out[p++]='i'; out[p++]='n'; out[p++]='f'; return (uint64_t)p; }
    uint64_t ip = (uint64_t)v;
    double frac = v - (double)ip;
    char tmp[24]; int t = 0;
    if (ip == 0) tmp[t++] = '0';
    while (ip > 0) { tmp[t++] = (char)('0' + (int)(ip % 10)); ip /= 10; }
    while (t > 0) out[p++] = tmp[--t];
    uint64_t fp = (uint64_t)(frac * 1000000.0 + 0.5);
    if (fp >= 1000000ull) fp -= 1000000ull;
    if (fp > 0) {
        out[p++] = '.';
        char fbuf[6];
        for (int i = 0; i < 6; i++) { fbuf[5 - i] = (char)('0' + (int)(fp % 10)); fp /= 10; }
        int k = 6;
        while (k > 0 && fbuf[k - 1] == '0') k--;
        for (int i = 0; i < k; i++) out[p++] = fbuf[i];
    }
    return (uint64_t)p;
}

/* 整数转字符串, 写入 buf_addr 起的 32 字节缓冲, 返回 [ptr,len] */
__attribute__((used, noinline)) MAZ_ABI MazStr mh_itoa(int64_t v, uint64_t buf_addr) {
    char *end = (char *)buf_addr + 32;
    char *p = end;
    uint64_t uv = (v < 0) ? (uint64_t)(-(v + 1)) + 1ull : (uint64_t)v;
    do { *--p = (char)('0' + (int)(uv % 10)); uv /= 10; } while (uv);
    if (v < 0) *--p = '-';
    MazStr r; r.ptr = (uint64_t)p; r.len = (uint64_t)(end - p);
    return r;
}

/* ---- I/O (Linux x86-64 syscall, 零 libc; PE 侧由 maz_native_helpers_win.c 提供 Win32 版) ---- */
#ifndef MAZ_HELPER_WIN32
#define SYS_READ  0
#define SYS_WRITE 1
#define SYS_OPEN  2
#define SYS_CLOSE 3
#define SYS_LSEEK 8

static inline long mh_sys3(long n, long a, long b, long c) {
    long ret;
    __asm__ volatile ("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c)
                      : "rcx", "r11", "memory");
    return ret;
}

/* 从 stdin 读一行 (去掉 \r\n), 堆分配, 返回 [ptr,len] */
__attribute__((used, noinline)) MAZ_ABI MazStr mh_scan_str(void) {
    char buf[1024];
    uint64_t n = 0;
    while (n < sizeof(buf) - 1) {
        char ch;
        long r = mh_sys3(SYS_READ, 0, (long)&ch, 1);
        if (r <= 0) break;
        if (ch == '\n') break;
        buf[n++] = ch;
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
    long fd = mh_sys3(SYS_OPEN, (long)pbuf, 0, 0);
    if (fd < 0) { MazStr r; r.ptr = 0; r.len = 0; return r; }
    long sz = mh_sys3(SYS_LSEEK, fd, 0, 2); /* SEEK_END */
    if (sz < 0) sz = 0;
    mh_sys3(SYS_LSEEK, fd, 0, 0);           /* SEEK_SET */
    uint64_t p = mh_alloc((uint64_t)sz + 1);
    if (!p) { mh_sys3(SYS_CLOSE, fd, 0, 0); MazStr r; r.ptr = 0; r.len = 0; return r; }
    char *d = (char *)p;
    uint64_t got = 0;
    while (got < (uint64_t)sz) {
        long r = mh_sys3(SYS_READ, fd, (long)(d + got), (long)((uint64_t)sz - got));
        if (r <= 0) break;
        got += (uint64_t)r;
    }
    d[got] = 0;
    mh_sys3(SYS_CLOSE, fd, 0, 0);
    MazStr r; r.ptr = p; r.len = got;
    return r;
}

/* 写字符串到文件 (writefile 长链的运行时底座):
 * vlen == (uint64_t)-1 → 链首调用, 只截断/创建文件, 不写内容;
 * 其余调用 → O_APPEND 追加, 使「==> a ==> b.」依次写入各项, 与 out 一致。 */
__attribute__((used, noinline)) MAZ_ABI void mh_writefile(uint64_t path, uint64_t plen,
                                                  uint64_t val, uint64_t vlen) {
    char pbuf[512];
    uint64_t n = plen < sizeof(pbuf) - 1 ? plen : sizeof(pbuf) - 1;
    const char *src = (const char *)path;
    for (uint64_t i = 0; i < n; i++) pbuf[i] = src[i];
    pbuf[n] = 0;
    int trunc = (vlen == ~(uint64_t)0);
    /* trunc : O_WRONLY|O_CREAT|O_TRUNC = 1|0x40|0x200 = 0x241
       append: O_WRONLY|O_CREAT|O_APPEND = 1|0x40|0x400 = 0x441
       mode 0644 = 0x1A4 */
    long fd = mh_sys3(SYS_OPEN, (long)pbuf, trunc ? 0x241 : 0x441, 0x1A4);
    if (fd < 0) return;
    if (!trunc) {
        const char *d = (const char *)val;
        uint64_t off = 0;
        while (off < vlen) {
            long r = mh_sys3(SYS_WRITE, fd, (long)(d + off), (long)(vlen - off));
            if (r <= 0) break;
            off += (uint64_t)r;
        }
    }
    mh_sys3(SYS_CLOSE, fd, 0, 0);
}

#endif /* !MAZ_HELPER_WIN32 */
