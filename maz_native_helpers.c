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
 *   0x404000              : heap_ptr (uint64, 当前 bump 堆顶)
 *   0x404008 .. 0x404098  : itoa/ftoa/written/nl 缓冲
 *   0x404098              : HEAP_CHECK 开关
 *   0x4040A0 .. 0x4040C0  : P3 foreign 运行时 scratch
 *   0x4040C0 .. 0x414000  : 字符串常量区 (~64KB, 写在文件里)
 *   0x414000 .. 0x414100  : S8 堆元数据 (BSS 零填充, 256B)
 *   0x414100 .. 0x2414000 : 堆空间 (32MB, BSS 零填充, 不撑大输出文件)
 * S8: 堆不再是单调 bump —— 每个块带 8B 头 [size|USED], 释放后进入
 * 单向 freelist, mh_alloc 先 first-fit + 切分复用, 未命中才推进 bump 顶。
 * S8+: 32MB BSS 降级为「初始预留」, 预留不足时由 mh_heap_map 向宿主申请
 * 独立映射段 (ELF 裸 SYS_mmap / PE VirtualAlloc IAT), 块头标 BLK_MAPPED,
 * mh_free 走 mh_heap_unmap 归还。越界或映射失败时 mh_alloc 返回 0,
 * 各 helper 安全退化而不写空指针。
 * S11 统一空指针契约: ELF/PE 字符串常量区起于 0x4040C0, WASM 线性
 * 内存地址 0 保留为哨兵 (常量从 1 起), 因此 ptr==0 在三目标一律表示
 * "空/分配失败", helper 可以放心用 if(!p) 判空, 不必按后端分叉。
 * 新增 helper 只要遵守「不写地址 0」, 判空语义即自动与三目标对齐。
 * ============================================================ */
#include <stdint.h>

/* P3/P4 foreign 运行时状态: 数据段固定 scratch (与 maz_native.h 的 NC_FR_* 一致),
 * 避免给机器码生成层引入可变游标参数; ELF 与 Win32 两侧共用。 */
#define FR_CURSOR  (*(volatile uint64_t *)0x4040A0ull)
#define FR_END     (*(volatile uint64_t *)0x4040A8ull)
#define FR_STATUS  (*(volatile uint64_t *)0x4040B0ull)
#define FR_PERR    (*(volatile uint64_t *)0x4040B8ull)
#define FR_CAP     (64u * 1024u)
#define FR_TIMEOUT 30000u
/* 危险字符判定写成内联比较, 避免 -fno-pic 下 gcc 生成
 * R_X86_64_32 绝对 rodata 引用 (gen_helpers.py 只处理 PC32/PLT32)。 */
static inline int fr_bad_char(char ch) {
    return ch=='|'||ch=='&'||ch==';'||ch=='`'||ch=='$'||ch=='('||ch==')'
        ||ch=='{'||ch=='}'||ch=='['||ch==']'||ch=='<'||ch=='>'||ch=='!'
        ||ch=='?'||ch=='*'||ch=='~'||ch=='\''||ch=='"'||ch=='\\'
        ||ch=='\n'||ch=='\r'||ch=='\t';
}

/* Win32 版编译时由 maz_native_helpers_win.c 定义为 sysv_abi, 以对接直译后端 */
#ifndef MAZ_ABI
#define MAZ_ABI
#endif

#define HEAP_PTR_ADDR  (*(uint64_t *)0x404000ull)
#define HEAP_CHECK     (*(uint8_t *)0x404098ull) /* 1=启用堆越界保护, 0=信任程序员(不检查) */
#define HEAP_META      0x414000ull              /* S8 元数据保留区 (BSS 零填充) */
#define HEAP_BASE      0x414100ull              /* 实际块分配起点 */
#define HEAP_LIMIT     0x2414000ull             /* 32MB 堆上限 (BSS) */

/* S8 堆元数据: freelist 头 + 三个可观测计数器 (供基准/断言读) */
#define HM_FREE_HEAD   (*(volatile uint64_t *)(HEAP_META + 0))
#define HM_USED        (*(volatile uint64_t *)(HEAP_META + 8))   /* bump 累计字节 */
#define HM_REUSED      (*(volatile uint64_t *)(HEAP_META + 16))  /* freelist 复用字节 */
#define HM_PEAK        (*(volatile uint64_t *)(HEAP_META + 24))  /* bump 顶峰值(绝对地址) */
#define HM_MAP_BYTES   (*(volatile uint64_t *)(HEAP_META + 32))  /* S8+: 当前映射字节 */
#define HM_MAP_BLOCKS  (*(volatile uint64_t *)(HEAP_META + 40))  /* S8+: 当前活跃映射块 */
#define BLK_USED       1ull                                      /* 块头 size 低位 */
#define BLK_MAPPED     2ull                                      /* S8+: 独立映射段 */
#define BLK_SIZE(h)    ((h) & ~7ull)
#define SYS_MMAP       9
#define SYS_MUNMAP     11
/* 平台相关: ELF 侧裸 syscall / PE 侧 kernel32 IAT, 定义见文件后部 */
__attribute__((used, noinline)) MAZ_ABI uint64_t mh_heap_map(uint64_t bytes);
__attribute__((used, noinline)) MAZ_ABI void mh_heap_unmap(uint64_t addr, uint64_t bytes);

typedef struct { uint64_t ptr, len; } MazStr;
typedef struct { int64_t *items; int64_t size; int64_t cap; } MazBox;
typedef struct { uint64_t ptr, len, cap; } MazSB;  /* S8 字符串 builder */

/* S8: first-fit 复用 freelist, 未命中才推进 bump 顶。
 * 块布局: [p-8]=size|USED, [p..p+size-8)=数据; 空闲块 [p]=next。
 * 返回数据指针 p+8 (8 对齐); 越界/溢出返回 0 (调用方必须检查)。 */
__attribute__((used, noinline)) MAZ_ABI uint64_t mh_alloc(uint64_t size) {
    uint64_t payload = (size + 7ull) & ~7ull;
    if (payload < size) return 0;                 /* 加法溢出 */
    uint64_t need = payload + 8ull;              /* 块头 8B */
    uint64_t prev = 0, cur = HM_FREE_HEAD;
    while (cur) {
        uint64_t blk = cur - 8ull;
        uint64_t csz = BLK_SIZE(*(volatile uint64_t *)blk);
        uint64_t nxt = *(volatile uint64_t *)cur;
        if (csz >= need) {
            if (csz - need >= 16ull) {            /* 切分: 剩余块仍可容纳头+8B */
                uint64_t rest = cur + need;
                *(volatile uint64_t *)(rest - 8ull) = csz - need;
                *(volatile uint64_t *)rest = nxt;
                if (prev) *(volatile uint64_t *)prev = rest;
                else HM_FREE_HEAD = rest;
                *(volatile uint64_t *)blk = need | BLK_USED;
            } else {
                if (prev) *(volatile uint64_t *)prev = nxt;
                else HM_FREE_HEAD = nxt;
                *(volatile uint64_t *)blk = csz | BLK_USED;
            }
            HM_REUSED += csz;
            return cur;
        }
        prev = cur;
        cur = nxt;
    }
    uint64_t p = HEAP_PTR_ADDR;
    if (p < HEAP_BASE) p = HEAP_BASE;
    uint64_t n = p + need;
    if (n < p || (HEAP_CHECK && n > HEAP_LIMIT)) {
        /* S8+: 初始预留耗尽 → 向宿主申请独立映射段。
         * 布局: [mbase]=total(供归还), [mbase+8]=块头, 数据从 mbase+16 起,
         * 于是数据指针的 blk=ptr-8 仍指向块头, 与 BSS 块完全同构。 */
        uint64_t total = (need + 8ull + 4095ull) & ~4095ull;
        if (total < need) return 0;
        uint64_t mb = mh_heap_map(total);
        if (!mb) return 0;
        *(volatile uint64_t *)mb = total;
        *(volatile uint64_t *)(mb + 8ull) = need | BLK_USED | BLK_MAPPED;
        HM_MAP_BYTES += total;
        HM_MAP_BLOCKS += 1;
        return mb + 16ull;
    }
    if (HEAP_CHECK && p < HEAP_BASE) return 0;
    *(volatile uint64_t *)p = need | BLK_USED;
    HEAP_PTR_ADDR = n;
    HM_USED += need;
    if (n > HM_PEAK) HM_PEAK = n;
    return p + 8ull;
}

/* S8: 基本释放 —— 校验块头与范围后插回 freelist 头 (double free 安全)。
 * 不合并相邻块 (first-fit + 切分已能覆盖拼接/box 扩容的复用场景)。 */
__attribute__((used, noinline)) MAZ_ABI void mh_free(uint64_t ptr) {
    if (!ptr) return;
    uint64_t blk = ptr - 8ull;
    uint64_t hdr = *(volatile uint64_t *)blk;
    if (!(hdr & BLK_USED)) return;               /* 重复释放, 直接忽略 */
    if (hdr & BLK_MAPPED) {
        /* S8+: 独立映射段整段归还, 不进 freelist */
        uint64_t mb = ptr - 16ull;
        uint64_t total = *(volatile uint64_t *)mb;
        if (total >= 4096ull && total < (1ull << 40)) {
            mh_heap_unmap(mb, total);
            if (HM_MAP_BYTES >= total) HM_MAP_BYTES -= total;
            else HM_MAP_BYTES = 0;
            if (HM_MAP_BLOCKS) HM_MAP_BLOCKS -= 1;
        }
        return;
    }
    if (blk < HEAP_BASE || blk + 8ull > HEAP_LIMIT) return;
    uint64_t sz = BLK_SIZE(hdr);
    if (sz < 16ull || blk + sz > HEAP_LIMIT) return;
    *(volatile uint64_t *)blk = sz;
    *(volatile uint64_t *)ptr = HM_FREE_HEAD;
    HM_FREE_HEAD = ptr;
}

/* S8: 堆统计 (供基准/回归断言): 0=used 1=reused 2=peak 3=free_blocks */
__attribute__((used, noinline)) MAZ_ABI uint64_t mh_heap_stat(uint64_t which) {
    if (which == 0) return HM_USED;
    if (which == 1) return HM_REUSED;
    if (which == 2) return (HM_PEAK > HEAP_BASE) ? (HM_PEAK - HEAP_BASE) : 0;
    if (which == 3) {
        uint64_t n = 0, cur = HM_FREE_HEAD;
        while (cur && n < 0x100000ull) { n++; cur = *(volatile uint64_t *)cur; }
        return n;
    }
    if (which == 4) return HM_MAP_BYTES;        /* S8+: 当前映射字节 */
    if (which == 5) return HM_MAP_BLOCKS;       /* S8+: 活跃映射块数 */
    return 0;
}

/* ---- S8 字符串 builder: 2 倍摊销增长, 旧缓冲 mh_free 回收 ---- */
__attribute__((used, noinline)) MAZ_ABI uint64_t mh_sb_new(void) {
    uint64_t p = mh_alloc(24);
    if (!p) return 0;
    MazSB *b = (MazSB *)p;
    b->ptr = 0; b->len = 0; b->cap = 0;
    return p;
}

__attribute__((used, noinline)) MAZ_ABI uint64_t mh_sb_append(uint64_t sb, uint64_t data, uint64_t len) {
    if (!sb || !len || !data) return sb;
    MazSB *b = (MazSB *)sb;
    uint64_t need = b->len + len + 1ull;
    if (need < b->len) return sb;
    if (need > b->cap) {
        uint64_t ncap = b->cap ? b->cap : 64ull;
        while (ncap < need) {
            uint64_t t = ncap * 2ull;
            if (t < ncap) { ncap = need; break; }
            ncap = t;
        }
        if (ncap > HEAP_LIMIT - HEAP_BASE) ncap = need;
        uint64_t np = mh_alloc(ncap);
        if (!np) return sb;
        for (uint64_t i = 0; i < b->len; i++) ((char *)np)[i] = ((const char *)b->ptr)[i];
        ((char *)np)[b->len] = 0;
        if (b->ptr) mh_free(b->ptr);
        b->ptr = np; b->cap = ncap;
    }
    const char *src = (const char *)data;
    for (uint64_t i = 0; i < len; i++) ((char *)b->ptr)[b->len + i] = src[i];
    b->len += len;
    ((char *)b->ptr)[b->len] = 0;
    return sb;
}

/* 冻结 builder: 返回 MazStr (rax=ptr, rdx=len), 与 mh_str_concat ABI 一致 */
__attribute__((used, noinline)) MAZ_ABI MazStr mh_sb_finish(uint64_t sb) {
    MazStr r; r.ptr = 0; r.len = 0;
    if (!sb) return r;
    MazSB *b = (MazSB *)sb;
    r.ptr = b->ptr; r.len = b->len;
    return r;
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

/* 与 maz_runtime.c 的 maz_box_set 语义对齐: idx >= size 时按 2 的幂扩容,
 * 并把 [size, idx) 补零, 令 size = idx+1。因此空 box 上 b[0] <== v. 也能生效
 * (旧实现 idx >= size 直接 return, 静默吞掉赋值, 与 C 回退路径输出不一致)。
 * bump 堆不能 realloc, 扩容时另分配新数组并拷贝 (旧数组留在堆里, 与 mh_box_push 一致);
 * mh_alloc 越界返回 0 时安全退化。 */
__attribute__((used, noinline)) MAZ_ABI void mh_box_set(uint64_t box, int64_t idx, int64_t val) {
    if (!box || idx < 0) return;
    MazBox *b = (MazBox *)box;
    if (b->size < 0 || b->cap < 0 || b->size > b->cap) return;
    uint64_t uidx = (uint64_t)idx;
    if (uidx >= (uint64_t)b->cap) {
        uint64_t ncap = b->cap ? (uint64_t)b->cap : 4;
        /* 上限防 ncap 溢出成 0 导致死循环; 实际分配由 mh_alloc 的 32MB 堆检查兜底 */
        while (ncap <= uidx && ncap < (1ull << 40)) ncap *= 2ull;
        if (ncap <= uidx) return;
        int64_t *ni = (int64_t *)mh_alloc(ncap * 8ull);
        if (!ni) return;
        for (int64_t i = 0; i < b->size; i++) ni[i] = b->items[i];
        b->items = ni;
        b->cap = (int64_t)ncap;
    }
    if (idx >= b->size) {
        for (int64_t i = b->size; i < idx; i++) b->items[i] = 0;
        b->size = idx + 1;
    }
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

/* ---- M2S10: core 层扩展 helper (数学归约 / 容器 / 字符串) ----
 * 三个都是纯计算, 不碰 I/O 与 IAT, 因此 ELF 与 PE 两份 blob 共享同一份源码
 * (maz_native_helpers_win.c 直接 include 本文件); WASM 侧由 WH_* 手写字节码
 * 对应实现。全部按「边界安全退化」约定: 空指针/越界返回 0 或 -1, 不写空地址。 */

/* 数学归约: box 元素求和 (i64 回绕, 与 maz 的 int/long 算术一致) */
__attribute__((used, noinline)) MAZ_ABI int64_t mh_box_sum(uint64_t box) {
    if (!box) return 0;
    MazBox *b = (MazBox *)box;
    if (!b->items || b->size <= 0) return 0;
    int64_t s = 0;
    for (int64_t i = 0; i < b->size; i++) s += b->items[i];
    return s;
}

/* 容器扩展: 原地逆序, 返回同一个 box (便于链式/表达式使用) */
__attribute__((used, noinline)) MAZ_ABI uint64_t mh_box_reverse(uint64_t box) {
    if (!box) return 0;
    MazBox *b = (MazBox *)box;
    if (!b->items || b->size <= 1) return box;
    int64_t i = 0, j = b->size - 1;
    while (i < j) {
        int64_t t = b->items[i];
        b->items[i] = b->items[j];
        b->items[j] = t;
        i++; j--;
    }
    return box;
}

/* 字符串扩展: 首次出现下标, 找不到返回 -1; 空 needle 返回 0 (与 C 的 strstr 口径一致) */
__attribute__((used, noinline)) MAZ_ABI int64_t mh_str_find(
        uint64_t a, uint64_t alen, uint64_t b, uint64_t blen) {
    if (blen == 0) return 0;
    if (!a || !b || blen > alen) return -1;
    const unsigned char *sa = (const unsigned char *)a;
    const unsigned char *sb = (const unsigned char *)b;
    for (uint64_t i = 0; i + blen <= alen; i++) {
        uint64_t k = 0;
        while (k < blen && sa[i + k] == sb[k]) k++;
        if (k == blen) return (int64_t)i;
    }
    return -1;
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

/* P4: 六参 syscall (syscall 第 4/5/6 参走 r10/r8/r9, 不是 rcx) */
static inline long mh_sys6(long n, long a, long b, long c, long d, long e, long f) {
    long ret;
    register long r10 __asm__("r10") = d;
    register long r8  __asm__("r8")  = e;
    register long r9  __asm__("r9")  = f;
    __asm__ volatile ("syscall" : "=a"(ret)
                      : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                      : "rcx", "r11", "memory");
    return ret;
}

/* S8+: ELF 侧堆增长走裸 syscall (零 libc, 六参 mmap / 二参 munmap) */
#define MAP_PROT       7                       /* PROT_READ|WRITE|EXEC */
#define MAP_PRIV_ANON  0x22                    /* MAP_PRIVATE|MAP_ANONYMOUS */
uint64_t mh_heap_map(uint64_t bytes) {
    long r = mh_sys6(SYS_MMAP, 0, (long)bytes, MAP_PROT, MAP_PRIV_ANON, -1, 0);
    if (r < 0 && r > -4096) return 0;          /* -errno */
    return (uint64_t)r;
}
void mh_heap_unmap(uint64_t addr, uint64_t bytes) {
    mh_sys3(SYS_MUNMAP, (long)addr, (long)bytes, 0);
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


/* ==================================================================
 * P4: 原生 ELF 外部运行时编排 (裸 Linux x86-64 syscall, 零 libc)
 * ------------------------------------------------------------------
 * 与 P3 的 mh_foreign_exec 等价: pipe2 x3 + fork + dup2 + execve,
 * 先全写 stdin 再全读 stdout/stderr, 30s 超时, wait4 归一化退出码。
 * 不调任何 CRT / libgcc; 栈缓冲 < 4KB; 状态放数据段固定 scratch。
 * ================================================================== */
#define SYS_DUP2      33
#define SYS_FORK      57
#define SYS_EXECVE    59
#define SYS_EXIT      60
#define SYS_WAIT4     61
#define SYS_KILL      62
#define SYS_POLL      7
#define SYS_GETTIMEOFDAY 96
#define SYS_PIPE2     293

/* 运行期路径审计 (§9): 危险字符 + open(O_RDONLY) 存在性;
 * 解释器"可执行"由 execve 实际启动时兜底。 */
__attribute__((used, noinline, section(".text.mh_fr_path_ok")))
static int mh_fr_path_ok(uint64_t p, uint64_t n) {
    if (!p || !n) return 0;
    const char *s = (const char *)p;
    for (uint64_t i = 0; i < n; i++)
        if (fr_bad_char(s[i])) return 0;
    char pbuf[512];
    uint64_t k = n < sizeof(pbuf) - 1 ? n : sizeof(pbuf) - 1;
    for (uint64_t i = 0; i < k; i++) pbuf[i] = s[i];
    pbuf[k] = 0;
    long fd = mh_sys3(SYS_OPEN, (long)pbuf, 0, 0);
    if (fd < 0) return 0;
    mh_sys3(SYS_CLOSE, fd, 0, 0);
    return 1;
}

static uint64_t mh_now_ms(void) {
    struct { long tv_sec, tv_usec; } tv;
    if (mh_sys3(SYS_GETTIMEOFDAY, (long)&tv, 0, 0) < 0) return 0;
    return (uint64_t)tv.tv_sec * 1000ull + (uint64_t)tv.tv_usec / 1000ull;
}

/* 返回值同 PE 版: ptr=stdout 缓冲 / len=stdout 长度;
 * 失败 ptr=0, len=1 启动失败 / 2 超时 / 3 非零退出 / 4 路径审计。 */
__attribute__((used, noinline)) MAZ_ABI MazStr
mh_foreign_exec(uint64_t ip, uint64_t ilen, uint64_t sp, uint64_t slen,
                uint64_t inp, uint64_t inlen) {
    MazStr r;
    r.ptr = 0; r.len = 1;
    FR_CURSOR = 0; FR_END = 0; FR_STATUS = 0; FR_PERR = 0;
    if (!mh_fr_path_ok(ip, ilen) || !mh_fr_path_ok(sp, slen)) { r.len = 4; return r; }

    /* execve 需要 NUL 结尾的路径与 argv 数组; maz 字符串只有 [ptr,len] */
    char ipbuf[512], spbuf[512];
    uint64_t ik = ilen < sizeof(ipbuf) - 1 ? ilen : sizeof(ipbuf) - 1;
    uint64_t sk = slen < sizeof(spbuf) - 1 ? slen : sizeof(spbuf) - 1;
    for (uint64_t i = 0; i < ik; i++) ipbuf[i] = ((const char *)ip)[i];
    for (uint64_t i = 0; i < sk; i++) spbuf[i] = ((const char *)sp)[i];
    ipbuf[ik] = 0; spbuf[sk] = 0;
    char *argv[3]; argv[0] = ipbuf; argv[1] = spbuf; argv[2] = 0;
    char *envp[1]; envp[0] = 0;

    int inpipe[2], outpipe[2], errpipe[2];
    if (mh_sys3(SYS_PIPE2, (long)inpipe, 0, 0) < 0) return r;
    if (mh_sys3(SYS_PIPE2, (long)outpipe, 0, 0) < 0) {
        mh_sys3(SYS_CLOSE, inpipe[0], 0, 0); mh_sys3(SYS_CLOSE, inpipe[1], 0, 0);
        return r;
    }
    if (mh_sys3(SYS_PIPE2, (long)errpipe, 0, 0) < 0) {
        mh_sys3(SYS_CLOSE, inpipe[0], 0, 0); mh_sys3(SYS_CLOSE, inpipe[1], 0, 0);
        mh_sys3(SYS_CLOSE, outpipe[0], 0, 0); mh_sys3(SYS_CLOSE, outpipe[1], 0, 0);
        return r;
    }
    long pid = mh_sys3(SYS_FORK, 0, 0, 0);
    if (pid == 0) {
        /* 子进程: 三路 dup2 后 execve; 失败直接 _exit(127) */
        mh_sys3(SYS_CLOSE, inpipe[1], 0, 0);
        mh_sys3(SYS_CLOSE, outpipe[0], 0, 0);
        mh_sys3(SYS_CLOSE, errpipe[0], 0, 0);
        mh_sys3(SYS_DUP2, inpipe[0], 0, 0);
        mh_sys3(SYS_DUP2, outpipe[1], 1, 0);
        mh_sys3(SYS_DUP2, errpipe[1], 2, 0);
        mh_sys3(SYS_CLOSE, inpipe[0], 0, 0);
        mh_sys3(SYS_CLOSE, outpipe[1], 0, 0);
        mh_sys3(SYS_CLOSE, errpipe[1], 0, 0);
        mh_sys6(SYS_EXECVE, (long)ipbuf, (long)argv, (long)envp, 0, 0, 0);
        mh_sys3(SYS_EXIT, 127, 0, 0);
        for (;;) {}
    }
    mh_sys3(SYS_CLOSE, inpipe[0], 0, 0);
    mh_sys3(SYS_CLOSE, outpipe[1], 0, 0);
    mh_sys3(SYS_CLOSE, errpipe[1], 0, 0);
    if (pid < 0) {
        mh_sys3(SYS_CLOSE, inpipe[1], 0, 0);
        mh_sys3(SYS_CLOSE, outpipe[0], 0, 0);
        mh_sys3(SYS_CLOSE, errpipe[0], 0, 0);
        return r;
    }

    /* 先全写 stdin 再关 (子进程契约: 读完 stdin 后才输出) */
    uint64_t off = 0;
    while (off < inlen) {
        long w = mh_sys3(SYS_WRITE, inpipe[1], (long)((const char *)inp + off),
                         (long)(inlen - off));
        if (w <= 0) break;
        off += (uint64_t)w;
    }
    mh_sys3(SYS_CLOSE, inpipe[1], 0, 0);

    uint64_t obuf = mh_alloc(FR_CAP + 1);
    if (!obuf) {
        mh_sys3(SYS_KILL, pid, 9, 0);
        mh_sys6(SYS_WAIT4, pid, 0, 0, 0, 0, 0);
        mh_sys3(SYS_CLOSE, outpipe[0], 0, 0); mh_sys3(SYS_CLOSE, errpipe[0], 0, 0);
        return r;
    }
    char *ob = (char *)obuf;
    uint64_t olen = 0;
    uint64_t t0 = mh_now_ms();
    char tmp[768];
    int exited = 0, exit_status = 0;
    /* poll 双工泵: 同时收 stdout/stderr, 契约要求子进程读完 stdin 才输出,
     * 因此不会与"先全写"阶段互锁; stderr 原样回显到 fd 2 (C14)。 */
    for (;;) {
        struct { int fd; short events; short revents; } pfds[2];
        pfds[0].fd = (int)outpipe[0]; pfds[0].events = 1; pfds[0].revents = 0;  /* POLLIN */
        pfds[1].fd = (int)errpipe[0]; pfds[1].events = 1; pfds[1].revents = 0;
        mh_sys3(SYS_POLL, (long)pfds, 2, 1);   /* 1ms 超时, 兼作让出 */
        if (pfds[0].revents & 1) {
            long got = mh_sys3(SYS_READ, outpipe[0], (long)tmp, (long)sizeof(tmp));
            if (got > 0)
                for (long j = 0; j < got && olen < FR_CAP; j++) ob[olen++] = tmp[j];
        }
        if (pfds[1].revents & 1) {
            long got = mh_sys3(SYS_READ, errpipe[0], (long)tmp, (long)sizeof(tmp));
            if (got > 0) {
                long wo = 0;
                while (wo < got) {
                    long w = mh_sys3(SYS_WRITE, 2, (long)(tmp + wo), got - wo);
                    if (w <= 0) break;
                    wo += w;
                }
            }
        }
        int status = 0;
        long w = mh_sys6(SYS_WAIT4, pid, (long)&status, 1 /* WNOHANG */, 0, 0, 0);
        /* wait4(WNOHANG) 只在子进程刚退出那一轮返回 pid; 若同一轮恰好也读到了
         * stdout/stderr 数据, 旧写法会因 revents 非零跳过成功分支, 之后 wait4
         * 只会返回 -ECHILD, 永远等不到下一次 w==pid → 30s 超时误报 E1074。
         * 故把"已退出"状态单独记下, 只要后续某轮管道无残留即可收尾。 */
        if (w == pid) { exited = 1; exit_status = status; }
        if (exited && !(pfds[0].revents & 1) && !(pfds[1].revents & 1)) {
            ob[olen] = 0;
            int code = (exit_status >> 8) & 0xff;
            FR_STATUS = (uint64_t)code;
            mh_sys3(SYS_CLOSE, outpipe[0], 0, 0); mh_sys3(SYS_CLOSE, errpipe[0], 0, 0);
            FR_CURSOR = obuf; FR_END = obuf + olen;
            r.ptr = obuf; r.len = olen;
            if (code != 0) { r.ptr = 0; r.len = 3; }
            return r;
        }
        if (mh_now_ms() - t0 > FR_TIMEOUT) {
            mh_sys3(SYS_KILL, pid, 9, 0);
            mh_sys6(SYS_WAIT4, pid, 0, 0, 0, 0, 0);
            mh_sys3(SYS_CLOSE, outpipe[0], 0, 0); mh_sys3(SYS_CLOSE, errpipe[0], 0, 0);
            FR_STATUS = 2; r.ptr = 0; r.len = 2;
            return r;
        }
    }
}


/* ========== https_* 直译后端 (ELF): 明文 HTTP GET/POST, 裸 syscall ==========
 * 一次请求只回填一个 txt 变量 (前端 E1087 禁止长链)。
 * rdi=url, rsi=ulen, rdx=is_post (0=GET, 1=POST, body 为空, 与 C 回退一致)。
 * 返回 MazStr: rax=ptr, rdx=len; 失败返回空串。
 * 只支持 http:// + 点分 IPv4 字面量; TLS 不由裸 syscall 直译负责。 */
#define SYS_SOCKET  41
#define SYS_CONNECT 42

__attribute__((always_inline)) static inline uint32_t https_ipv4(const char *h, uint64_t n) {
    uint32_t v = 0; int part = 0, cur = 0, ok = 0;
    for (uint64_t i = 0; i <= n; i++) {
        char c = i < n ? h[i] : '.';
        if (c >= '0' && c <= '9') { cur = cur * 10 + (c - '0'); ok = 1; }
        else if (c == '.') {
            if (!ok || cur > 255 || part >= 4) return 0;
            v |= (uint32_t)cur << (part * 8); part++; cur = 0; ok = 0;
        } else return 0;
    }
    return part == 4 ? v : 0;
}

static void https_append(char *b, uint64_t *k, uint64_t cap, const char *s, uint64_t n) {
    for (uint64_t i = 0; i < n && *k < cap - 1; i++) b[(*k)++] = s[i];
}

__attribute__((used, noinline)) MAZ_ABI MazStr
mh_https(uint64_t url, uint64_t ulen, uint64_t is_post) {
    MazStr r; r.ptr = 0; r.len = 0;
    const char *u = (const char *)url;
    if (!u || ulen < 8) return r;
    uint64_t st = 0;
    if (u[0]=='h'&&u[1]=='t'&&u[2]=='t'&&u[3]=='p'&&u[4]==':'&&u[5]=='/'&&u[6]=='/') st = 7;
    else return r;  /* https:// 无 TLS 栈, 明确不支持 */
    uint64_t slash = st;
    while (slash < ulen && u[slash] != '/') slash++;
    uint64_t hp = st, colon = hp;
    while (colon < slash && u[colon] != ':') colon++;
    uint64_t hostn = (colon < slash) ? colon - hp : slash - hp;
    int port = 80;
    if (colon < slash) {
        port = 0;
        for (uint64_t i = colon + 1; i < slash; i++) {
            if (u[i] < '0' || u[i] > '9') return r;
            port = port * 10 + (u[i] - '0');
        }
        if (port <= 0 || port > 65535) return r;
    }
    uint32_t addr = https_ipv4(u + hp, hostn);
    if (!addr) return r;
    const char *path = (slash < ulen) ? u + slash : "/";
    uint64_t plen = (slash < ulen) ? ulen - slash : 1;
    struct { uint16_t fam, port; uint32_t addr; uint32_t zero[2]; } sa;
    sa.fam = 2; sa.port = (uint16_t)((port & 0xff) << 8 | (port >> 8));
    sa.addr = addr; sa.zero[0] = 0; sa.zero[1] = 0;
    long fd = mh_sys3(SYS_SOCKET, 2, 1, 0);
    if (fd < 0) return r;
    if (mh_sys3(SYS_CONNECT, fd, (long)&sa, 16) < 0) { mh_sys3(SYS_CLOSE, fd, 0, 0); return r; }
    char req[1024]; uint64_t k = 0;
    https_append(req, &k, sizeof(req), is_post ? "POST " : "GET ", 5);
    https_append(req, &k, sizeof(req), path, plen);
    https_append(req, &k, sizeof(req), " HTTP/1.0\r\nHost: ", 17);
    https_append(req, &k, sizeof(req), u + hp, hostn);
    https_append(req, &k, sizeof(req), "\r\nConnection: close\r\n", 21);
    if (is_post) https_append(req, &k, sizeof(req), "Content-Length: 0\r\n", 19);
    https_append(req, &k, sizeof(req), "\r\n", 2);
    req[k] = 0;
    if (mh_sys3(SYS_WRITE, fd, (long)req, (long)k) != (long)k) {
        mh_sys3(SYS_CLOSE, fd, 0, 0); return r;
    }
    const uint64_t cap = 64u * 1024u;
    uint64_t buf = mh_alloc(cap + 1);
    if (!buf) { mh_sys3(SYS_CLOSE, fd, 0, 0); return r; }
    char *b = (char *)buf; uint64_t n = 0;
    for (;;) {
        long g = mh_sys3(SYS_READ, fd, (long)(b + n), (long)(cap - n));
        if (g <= 0) break;
        n += (uint64_t)g;
        if (n >= cap) break;
    }
    b[n] = 0;
    mh_sys3(SYS_CLOSE, fd, 0, 0);
    /* 剥掉响应头, 只把 body 交给 txt 变量 */
    uint64_t body = 0;
    for (uint64_t i = 0; i + 3 < n; i++)
        if (b[i]=='\r' && b[i+1]=='\n' && b[i+2]=='\r' && b[i+3]=='\n') { body = i + 4; break; }
    r.ptr = buf + body; r.len = n - body;
    return r;
}

#endif /* !MAZ_HELPER_WIN32 */

/* ==================================================================
 * P3/P4 共用: foreign 运行时状态与纯计算解析 helper
 * ------------------------------------------------------------------
 * 状态放数据段固定 scratch (与 maz_native.h 的 NC_FR_* 一致),
 * 避免给机器码生成层引入可变游标参数; 只依赖 mh_alloc, 不调 CRT。
 * ================================================================== */

/* 按 \n 切行: 忽略空行、剥行尾 \r, 每行复制到独立堆串 (NUL 结尾) */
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
        i = next;
    }
    return r;
}

/* 解析一行: 返回 {值或位模式, 1=成功/0=失败}, 失败置 FR_PERR */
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

/* ============================================================
 * §8 let 变换: 浮点→整型舍入 / 自定义进位 (纯计算, 无 libc / libgcc)。
 * x: 源 double; mode: 0=默认四舍五入, 1='>', 2='>=', 3='<', 4='<=';
 * N: 阈值小数位数 1..15; d: 门槛数字 0..9。
 * 返回 int64 结果。自定义进位路径遇 x < 0 返回 INT64_MIN 哨兵,
 * 由生成层检测后打 E1080 并退出 (负数直接报错, 不做进位)。
 * 默认四舍五入为 half away from zero; 用 ±0.5 + 向零截断展开,
 * 避免 floor/ceil/round 落到 libm 调用 (会破坏零依赖)。
 * ============================================================ */
__attribute__((used, noinline)) MAZ_ABI int64_t mh_round(double x, int64_t mode, int64_t N, int64_t d) {
    if (mode == 0) {
        if (x >= 0) return (int64_t)(x + 0.5);
        return -((int64_t)(-x + 0.5));
    }
    if (x < 0) return INT64_MIN;
    double b = (double)(int64_t)x;          /* floor(x), x>=0 且在 int64 范围内 */
    double frac = x - b;
    double pw = 1.0;
    for (int64_t i = 0; i < N; i++) pw *= 10.0;
    int64_t digit = ((int64_t)(frac * pw)) % 10;
    int carry;
    switch (mode) {
    case 1:  carry = digit >  d; break;
    case 2:  carry = digit >= d; break;
    case 3:  carry = digit <  d; break;
    default: carry = digit <= d; break;
    }
    /* 严格比较且 digit == d: 不触发自定义进位, 回落默认四舍五入 */
    if (!carry && digit == d && (mode == 1 || mode == 3))
        return (int64_t)(x + 0.5);
    return (int64_t)b + (carry ? 1 : 0);
}
