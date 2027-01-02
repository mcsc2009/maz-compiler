#ifndef MAZ_NATIVE_H
#define MAZ_NATIVE_H

/* ============================================================
 * maz 直接代码生成后端 (主力后端)
 *
 * maz AST → 直接生成机器码/字节码, 不依赖任何外部工具链:
 *   - MAZ_NATIVE_ELF  : x86-64 机器码 + ELF64 可执行文件 (Linux)
 *   - MAZ_NATIVE_PE   : x86-64 机器码 + PE32+ 可执行文件 (Windows .exe)
 *   - MAZ_NATIVE_WASM : WebAssembly 二进制 (浏览器 / 任何 WASM 运行时)
 *
 * 支持的语言子集 (v1):
 *   int/long 变量与算术 (+ - * / % 比较 ! 负号)、赋值、create、
 *   if/else、while、for、break/continue、函数 (整数参数/返回值)、
 *   main、out ==> 输出 (数字/字符串/next)。
 *   -goto/标签 仅 ELF/PE 支持 (WASM 无任意跳转)。
 * 不支持的构造返回错误, 由上层自动回退到 C 工具链路径 (备选)。
 *
 * 布局约定 (激进但稳定的固定地址方案):
 *   镜像基址 0x400000; 代码段基址固定 (上限 ~11KB); 数据段 0x404000
 *   (字符串/缓冲)。PE 的 IAT 固定在 .text 头部, 无需重定位表。
 * ============================================================ */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#  include <sys/stat.h>
#endif

/* ========== M1S1: 三类诊断之「内部编译器错误」 ==========
 * 用户代码错误由 mazc.c 的语义分析 pass 在前置阶段报出 (E1042/E1043/E1090-1092);
 * 「后端不支持」是 E2001; 走到这里的只能是编译器自身断言被击穿 (E1099)。
 * 统一带 [行:列] + 断言位置 + 最小复现提示, 不再输出裸的「内部错误」字样,
 * 也不被上层当成"可回退 C 的不支持构造"。 */
static int g_sem_diag_line = 1, g_sem_diag_col = 1;
#define MAZ_SEM_BUG(err, errsz, ...) do { \
    int _k = snprintf(err, errsz, "[E1099][%d:%d]: 内部编译器错误 (断言 maz_native.h:%d: ", \
                      g_sem_diag_line, g_sem_diag_col, __LINE__); \
    int _n = (_k > 0 && _k < (int)(errsz)) ? snprintf(err + _k, errsz - (size_t)_k, __VA_ARGS__) : 0; \
    if (_k > 0 && _n > 0 && _k + _n < (int)(errsz)) \
        snprintf(err + _k + _n, errsz - (size_t)(_k + _n), \
                 "), 这不是用户代码错误, 请附最小复现提交 issue"); \
} while (0)
#include "maz_native_helpers.h"
#include "maz_native_helpers_win.h"

typedef enum { MAZ_NATIVE_ELF, MAZ_NATIVE_PE, MAZ_NATIVE_WASM } MazNativeKind;

#define NC_IMAGE_BASE    0x400000ull
#define NC_ELF_CODE_ADDR 0x400100ull
/* P3/R3 重布局: 导入区从 0x1000 扩到 0x1400 (0x400 字节), 代码段起点后移 */
#define NC_PE_CODE_ADDR  0x401400ull
#define NC_PE_CODE_RVA   0x1400u       /* 代码段起始 RVA; helper blob 从此处发射 */
#define NC_PE_IMP_SIZE   0x400u        /* 导入区总尺寸 (0x1000..0x1400) */
#define NC_DATA_ADDR     0x404000ull
/* PE kernel32.dll 导入表: 导入描述符/名称/hint-name 在 0x1000..0x1200,
 * ILT @ 0x1200, IAT @ 0x1300 (间距 0x100 = 32 项容量, 分离符合 PE 规范), 代码从 0x1400 起。 */
#define NC_PE_ILT_RVA    0x1200u
#define NC_PE_IAT_RVA    0x1300u
enum {
    PE_GetStdHandle = 0, PE_WriteFile, PE_ExitProcess,
    PE_ReadFile, PE_CreateFileA, PE_GetFileSize, PE_CloseHandle,
    /* P3: 外部运行时编排 (spawn/双管道/等待) 所需 kernel32 项 */
    PE_CreatePipe, PE_SetHandleInformation, PE_CreateProcessA,
    PE_PeekNamedPipe, PE_WaitForSingleObject, PE_GetExitCodeProcess,
    PE_TerminateProcess, PE_GetTickCount,
    /* S8+: 堆增长 (BSS 初始预留耗尽时申请独立映射段) */
    PE_VirtualAlloc, PE_VirtualFree,
    PE_IMPORT_COUNT
};
#define NC_PE_IAT(n) (NC_IMAGE_BASE + NC_PE_IAT_RVA + (uint64_t)(n) * 8)
/* P3/P4: ELF 与 Win32 两份 helper blob 的 ORDER 完全一致 (37 项),
 * 因此共用 maz_native_helpers.h 的 MH_IDX_FOREIGN_* 索引即可:
 * ng_call_h 会按 c->is_pe 选对应的 maz_helper_offs[] / maz_helper_win_offs[]。 */
/* 档 0 (紧凑档): 代码紧接文件头, 数据段固定在 RVA 0x4000, 二者间距即上限
 * (R3 连带核对: PE 从 0x1400 起, ELF 从 0x100 起, 按目标分别取上限)。 */
#define NC_MAX_CODE_SIZE_PE  (0x4000u - NC_PE_CODE_RVA)   /* 0x2C00 = 11264B */
#define NC_MAX_CODE_SIZE_ELF (0x4000u - 0x100u)            /* 0x3F00 = 16128B */
/* S7 档 1 (扩展档): 代码整体搬到堆之后 (RVA 0x2014000), 数据段与堆的绝对
 * 地址保持不变, helper blob 的 0x404000 / 0x414100 / 0x2414000 硬编码仍有效。
 * ELF 加第 2 个 PT_LOAD, PE 加第 3 个 .text2 节; PE helper blob 内指向 IAT
 * 槽位的 REL32 由 nc_emit_helpers 按新代码基址 patch (导出表见
 * maz_native_helpers_win.h 的 maz_helper_win_iat_patch_*)。 */
#define NC_EXT_CODE_RVA      0x2014000u
#define NC_ELF_CODE_ADDR_EXT (NC_IMAGE_BASE + NC_EXT_CODE_RVA)
#define NC_PE_CODE_ADDR_EXT  (NC_IMAGE_BASE + NC_EXT_CODE_RVA)
#define NC_MAX_CODE_SIZE      (8u * 1024u * 1024u)  /* 绝对保护上限 8MB */
#define NC_MAX_DATA_SIZE (64 * 1024)   /* 文件内实际数据段大小 (字符串常量 + 缓冲) */
/* 数据段布局 (与 maz_native_helpers.c 一致):
 *   0x404000        : heap_ptr
 *   +0x8..+0x98     : itoa/ftoa/written/nl 缓冲
 *   +0x98           : 堆越界保护开关
 *   +0xA0..+0xC0    : P3 foreign 运行时 scratch (cursor/end/status/parse_err)
 *   +0xC0..+0x10000 : 字符串常量区 (~64KB)
 *   +0x10000        : S8 堆元数据 (0x414000, 256B, BSS 零填充)
 *   +0x10100        : 堆块起点 0x414100, 堆上限 0x2414000 (32MB, BSS 零填充)
 * 堆放在文件数据之后, 由 ELF p_memsz / PE VirtualSize 声明为 BSS,
 * 因此 32MB 堆不会撑大输出文件; 越界时 mh_alloc 返回 0, 不会写空指针。 */
#define NC_HEAP_PTR_ADDR NC_DATA_ADDR
#define NC_ITOA_BUF_OFF  0x8ull
#define NC_FTOA_BUF_OFF  0x48ull
/* P3: 原生 PE 的 foreign 运行时状态, 与 maz_native_helpers_win.c 的 FR_* 一致 */
#define NC_FR_CURSOR     (NC_DATA_ADDR + 0xA0ull)
#define NC_FR_END        (NC_DATA_ADDR + 0xA8ull)
#define NC_FR_STATUS     (NC_DATA_ADDR + 0xB0ull)
#define NC_FR_PERR       (NC_DATA_ADDR + 0xB8ull)
#define NC_STR_BASE      (NC_DATA_ADDR + 0xC0ull)
#define NC_HEAP_META     (NC_DATA_ADDR + 0x10000ull)  /* 0x414000: S8 元数据保留区 */
#define NC_HEAP_BASE     (NC_DATA_ADDR + 0x10100ull)  /* 0x414100: 实际块起点 */
#define NC_HEAP_LIMIT    (NC_DATA_ADDR + 0x2010000ull)
#define NC_DATA_FILE_END NC_HEAP_META  /* 文件内数据到常量区末; 其余全 BSS */
/* 以下为编译器内部表容量, 均堆分配 (见 NC), 提高上限不会撑爆栈 */
#define NC_MAX_LOCALS    2048
#define NC_MAX_FUNCS     256
#define NC_MAX_STRS      1024
#define NC_MAX_FIX       16384
#define NC_MAX_LABELS    8192
#define NC_MAX_LOOPDEPTH 128

/* ========== 字节缓冲 ========== */
typedef struct {
    unsigned char *buf;
    size_t len, cap;
} NCBuf;

static void ncb_init(NCBuf *b) { b->buf = NULL; b->len = 0; b->cap = 0; }

static void ncb_need(NCBuf *b, size_t n) {
    if (b->len + n > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 4096;
        while (nc < b->len + n) nc *= 2;
        b->buf = (unsigned char *)realloc(b->buf, nc);
        if (!b->buf) { fprintf(stderr, "maz_native: OOM\n"); exit(1); }
        b->cap = nc;
    }
}
static void ncb_put8(NCBuf *b, unsigned v)  { ncb_need(b, 1); b->buf[b->len++] = (unsigned char)(v & 0xFF); }
static void ncb_put16(NCBuf *b, unsigned v) { ncb_put8(b, v); ncb_put8(b, v >> 8); }
static void ncb_put32(NCBuf *b, uint32_t v) { ncb_put16(b, v & 0xFFFF); ncb_put16(b, v >> 16); }
static void ncb_put64(NCBuf *b, uint64_t v) { ncb_put32(b, (uint32_t)v); ncb_put32(b, (uint32_t)(v >> 32)); }
static void ncb_write(NCBuf *b, const void *p, size_t n) {
    ncb_need(b, n); memcpy(b->buf + b->len, p, n); b->len += n;
}
static void ncb_fix32(NCBuf *b, size_t pos, uint32_t v) {
    b->buf[pos] = v & 0xFF; b->buf[pos+1] = (v >> 8) & 0xFF;
    b->buf[pos+2] = (v >> 16) & 0xFF; b->buf[pos+3] = (v >> 24) & 0xFF;
}

/* ========== x86 标签 (前向引用, 绑定时回填 rel32) ========== */
typedef struct { size_t pos; int label; } NCFix;

typedef struct { const char *s; int len; uint64_t addr; } NCStr;
typedef struct { const char *name; int label; int nparams; int narg_slots; Stmt *stmt; } NCFunc;
typedef struct { const char *name; int off; VarType type; const char *struct_name; int buf_len; } NCLocal;
typedef struct { const char *name; int label; } NCGoto;

typedef struct {
    NCBuf code, data;
    NCFix *fix; int nfix;
    size_t *label_pos; int nlabels;
    int is_pe;
    uint64_t code_addr;

    NCStr *strs; int nstrs;
    uint64_t itoa_buf_addr, ftoa_buf_addr, written_addr, nl_addr;
    uint64_t heap_ptr_addr, heap_base; /* S8: [bump 堆顶][freelist+块堆] */

    NCFunc *funcs; int nfuncs;
    int helper_pi, helper_ps, helper_base;
    int h_fn[MH_COUNT]; /* 各 maz_helper_code 函数入口标签, 索引为 MH_IDX_* 枚举 */

    NCLocal *locals; int nlocals;
    int next_slot;   /* 下一个可用栈槽号(从1起); 字符串变量占2槽 */
    int push_depth;
    int break_stack[NC_MAX_LOOPDEPTH], cont_stack[NC_MAX_LOOPDEPTH];
    int loop_depth;
    NCGoto *goto_labels; int ngoto;
    int reject_goto;   /* WASM: 不支持任意跳转 */
    int goto_seen;
    VarType cur_ret_type; /* 当前函数的返回类型 (STMT_RETURN 截断用) */
    int opt_level; /* 优化档位: >=2 启用生成期激进优化 (严格等价) */
} NC;

static void nc_init(NC *c, int is_pe, uint64_t code_addr) {
    memset(c, 0, sizeof(NC));
    ncb_init(&c->code); ncb_init(&c->data);
    c->is_pe = is_pe; c->code_addr = code_addr;
    /* 内部表堆分配: 提高上限不会撑爆调用栈 (GUI/CLI 均可安全调用) */
    c->fix = (NCFix *)calloc(NC_MAX_FIX, sizeof(NCFix));
    c->label_pos = (size_t *)calloc(NC_MAX_LABELS, sizeof(size_t));
    c->strs = (NCStr *)calloc(NC_MAX_STRS, sizeof(NCStr));
    c->funcs = (NCFunc *)calloc(NC_MAX_FUNCS, sizeof(NCFunc));
    c->locals = (NCLocal *)calloc(NC_MAX_LOCALS, sizeof(NCLocal));
    c->goto_labels = (NCGoto *)calloc(NC_MAX_LABELS, sizeof(NCGoto));
    if (!c->fix || !c->label_pos || !c->strs || !c->funcs || !c->locals || !c->goto_labels) {
        fprintf(stderr, "maz_native: OOM\n"); exit(1);
    }
}
/* 释放内部表; 成功路径上 code/data 的所有权已转交调用方, 用 keep_buf=0 一并释放 */
static void nc_free(NC *c, int keep_buf) {
    free(c->fix); free(c->label_pos); free(c->strs);
    free(c->funcs); free(c->locals); free(c->goto_labels);
    if (!keep_buf) { free(c->code.buf); free(c->data.buf); }
    memset(c, 0, sizeof(NC));
}
static int nc_new_label(NC *c) {
    if (c->nlabels >= NC_MAX_LABELS) return -1;
    c->label_pos[c->nlabels] = (size_t)-1;
    return c->nlabels++;
}
static void nc_add_fix(NC *c, size_t pos, int label) {
    if (c->nfix >= NC_MAX_FIX) { fprintf(stderr, "maz_native: 标签引用过多\n"); exit(1); }
    c->fix[c->nfix].pos = pos; c->fix[c->nfix].label = label; c->nfix++;
}
static void nc_bind(NC *c, int label) {
    c->label_pos[label] = c->code.len;
    for (int i = 0; i < c->nfix; i++) {
        if (c->fix[i].label == label) {
            int64_t rel = (int64_t)c->label_pos[label] - (int64_t)(c->fix[i].pos + 4);
            ncb_fix32(&c->code, c->fix[i].pos, (uint32_t)rel);
            c->fix[i].label = -1;
        }
    }
}
/* 把 label 绑定到代码段内指定偏移, 并回填前向引用 */
static void nc_bind_at(NC *c, int label, size_t pos) {
    c->label_pos[label] = pos;
    for (int i = 0; i < c->nfix; i++) {
        if (c->fix[i].label == label) {
            int64_t rel = (int64_t)pos - (int64_t)(c->fix[i].pos + 4);
            ncb_fix32(&c->code, c->fix[i].pos, (uint32_t)rel);
            c->fix[i].label = -1;
        }
    }
}

/* ========== x86-64 指令发射 ========== */
enum { X_RAX=0, X_RCX=1, X_RDX=2, X_RBX=3, X_RSP=4, X_RBP=5, X_RSI=6, X_RDI=7, X_R8=8, X_R9=9, X_R10=10, X_R12=12, X_R13=13 };

static void x_emit_rel32(NC *c, int label);

static void x_mov_rax_imm64(NC *c, uint64_t v) { ncb_put8(&c->code,0x48); ncb_put8(&c->code,0xB8); ncb_put64(&c->code,v); }
static void x_mov_r_imm32(NC *c, int r, int32_t v) {
    if (r >= 8) ncb_put8(&c->code, 0x41);
    ncb_put8(&c->code, 0xB8 + (r & 7)); ncb_put32(&c->code, (uint32_t)v);
}
static void x_mov_r64_rm64(NC *c, int dst, int base, int32_t disp) {
    int rex = 0x48; if (dst >= 8) rex |= 0x44; if (base >= 8) rex |= 0x41;
    ncb_put8(&c->code, rex); ncb_put8(&c->code, 0x8B);
    if (disp >= -128 && disp <= 127)
        { ncb_put8(&c->code, 0x40 | ((dst&7)<<3) | (base&7)); ncb_put8(&c->code, disp & 0xFF); }
    else { ncb_put8(&c->code, 0x80 | ((dst&7)<<3) | (base&7)); ncb_put32(&c->code, (uint32_t)disp); }
}
static void x_mov_rm64_r64(NC *c, int base, int32_t disp, int src) {
    int rex = 0x48; if (src >= 8) rex |= 0x44; if (base >= 8) rex |= 0x41;
    ncb_put8(&c->code, rex); ncb_put8(&c->code, 0x89);
    if (disp >= -128 && disp <= 127)
        { ncb_put8(&c->code, 0x40 | ((src&7)<<3) | (base&7)); ncb_put8(&c->code, disp & 0xFF); }
    else { ncb_put8(&c->code, 0x80 | ((src&7)<<3) | (base&7)); ncb_put32(&c->code, (uint32_t)disp); }
}
static void x_mov_r64_r64(NC *c, int dst, int src) {
    /* 0x89 /r: reg=src(需 REX.R), rm=dst(需 REX.B) */
    int rex = 0x48; if (src >= 8) rex |= 0x44; if (dst >= 8) rex |= 0x41;
    ncb_put8(&c->code, rex); ncb_put8(&c->code, 0x89);
    ncb_put8(&c->code, 0xC0 | ((src&7)<<3) | (dst&7));
}
/* 发射 modrm + disp (disp8 优先, 超范围自动 disp32)。
 * 局部槽超过 16 个后 [rbp+disp] 会超出 ±128, 硬编码 disp8 会写错槽位。 */
static void x_emit_modrm_disp(NC *c, int reg, int base, int32_t disp) {
    if (disp >= -128 && disp <= 127) {
        ncb_put8(&c->code, 0x40 | ((reg & 7) << 3) | (base & 7));
        ncb_put8(&c->code, disp & 0xFF);
    } else {
        ncb_put8(&c->code, 0x80 | ((reg & 7) << 3) | (base & 7));
        ncb_put32(&c->code, (uint32_t)disp);
    }
}
/* 按位宽存储 rax 到 [rbp+disp]（截断） */
static void nc_store_width(NC *c, int32_t disp, int bits) {
    if (bits == 64 || bits == 0) { x_mov_rm64_r64(c, X_RBP, disp, X_RAX); return; }
    if (bits == 32) {
        /* mov [rbp+disp], eax : 89 /r, 无 REX.W */
        ncb_put8(&c->code, 0x89); x_emit_modrm_disp(c, X_RAX, X_RBP, disp);
    } else if (bits == 16) {
        /* mov [rbp+disp], ax : 66 89 /r */
        ncb_put8(&c->code, 0x66); ncb_put8(&c->code, 0x89); x_emit_modrm_disp(c, X_RAX, X_RBP, disp);
    } else if (bits == 8) {
        /* mov [rbp+disp], al : 88 /r */
        ncb_put8(&c->code, 0x88); x_emit_modrm_disp(c, X_RAX, X_RBP, disp);
    }
}
/* 按位宽从 [rbp+disp] 加载到 rax（扩展） */
static void nc_load_width(NC *c, int32_t disp, int bits, int unsign) {
    if (bits == 64 || bits == 0) { x_mov_r64_rm64(c, X_RAX, X_RBP, disp); return; }
    if (bits == 32) {
        if (unsign) { /* mov eax, [rbp+disp] : 8B /r 无 REX.W, 零扩展 */
            ncb_put8(&c->code, 0x8B); x_emit_modrm_disp(c, X_RAX, X_RBP, disp);
        } else { /* movsxd rax, dword [rbp+disp] : 48 63 /r */
            ncb_put8(&c->code, 0x48); ncb_put8(&c->code, 0x63); x_emit_modrm_disp(c, X_RAX, X_RBP, disp);
        }
    } else if (bits == 16) {
        ncb_put8(&c->code, 0x48); /* REX.W */
        if (unsign) { ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, 0xB7); } /* movzx rax, word */
        else { ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, 0xBF); }        /* movsx rax, word */
        x_emit_modrm_disp(c, X_RAX, X_RBP, disp);
    } else if (bits == 8) {
        ncb_put8(&c->code, 0x48); /* REX.W */
        if (unsign) { ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, 0xB6); } /* movzx rax, byte */
        else { ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, 0xBE); }        /* movsx rax, byte */
        x_emit_modrm_disp(c, X_RAX, X_RBP, disp);
    }
}
/* 把 rax 按 32 位有符号截断并符号扩展到 64 位: movsxd rax, eax (48 63 C0) */
static void x_ext32_rax(NC *c) {
    ncb_put8(&c->code, 0x48); ncb_put8(&c->code, 0x63); ncb_put8(&c->code, 0xC0);
}
/* 把任意寄存器 r 按 32 位有符号截断: movsxd r64, r32 (REX.W 63 /r) */
static void x_ext32_reg(NC *c, int r) {
    int rex = 0x48; if (r >= 8) rex |= 0x41;
    ncb_put8(&c->code, rex); ncb_put8(&c->code, 0x63);
    ncb_put8(&c->code, 0xC0 | ((r&7)<<3) | (r&7));
}
static void x_push(NC *c, int r) { if (r >= 8) ncb_put8(&c->code, 0x41); ncb_put8(&c->code, 0x50 + (r&7)); }
static void x_pop(NC *c, int r)  { if (r >= 8) ncb_put8(&c->code, 0x41); ncb_put8(&c->code, 0x58 + (r&7)); }
static void x_add_r64_r64(NC *c, int dst, int src) {
    int rex = 0x48; if (dst >= 8) rex |= 0x41; if (src >= 8) rex |= 0x44;
    ncb_put8(&c->code, rex); ncb_put8(&c->code, 0x01);
    ncb_put8(&c->code, 0xC0 | ((src&7)<<3) | (dst&7));
}
static void x_sub_r64_r64(NC *c, int dst, int src) {
    int rex = 0x48; if (dst >= 8) rex |= 0x41; if (src >= 8) rex |= 0x44;
    ncb_put8(&c->code, rex); ncb_put8(&c->code, 0x29);
    ncb_put8(&c->code, 0xC0 | ((src&7)<<3) | (dst&7));
}
static void x_imul_r64_r64(NC *c, int dst, int src) {
    /* 0F AF /r: dst = reg (目标), src = rm */
    int rex = 0x48; if (dst >= 8) rex |= 0x44; if (src >= 8) rex |= 0x41;
    ncb_put8(&c->code, rex); ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, 0xAF);
    ncb_put8(&c->code, 0xC0 | ((dst&7)<<3) | (src&7));
}
static void x_cmp_r64_r64(NC *c, int a, int b) {
    int rex = 0x48; if (a >= 8) rex |= 0x41; if (b >= 8) rex |= 0x44;
    ncb_put8(&c->code, rex); ncb_put8(&c->code, 0x39);
    ncb_put8(&c->code, 0xC0 | ((b&7)<<3) | (a&7));
}
static void x_test_r64_r64(NC *c, int a, int b) {
    int rex = 0x48; if (a >= 8) rex |= 0x41; if (b >= 8) rex |= 0x44;
    ncb_put8(&c->code, rex); ncb_put8(&c->code, 0x85);
    ncb_put8(&c->code, 0xC0 | ((b&7)<<3) | (a&7));
}
/* cc: 0=e 1=ne 2=l 3=g 4=le 5=ge 6=ns 7=s */
static void x_setcc(NC *c, int cc) {
    static const unsigned char ops[8] = {0x94,0x95,0x9C,0x9F,0x9E,0x9D,0x99,0x98};
    ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, ops[cc]); ncb_put8(&c->code, 0xC0);
}
static void x_movzx_rax_al(NC *c) { ncb_put8(&c->code,0x48); ncb_put8(&c->code,0x0F); ncb_put8(&c->code,0xB6); ncb_put8(&c->code,0xC0); }
static void x_neg_rax(NC *c) { ncb_put8(&c->code,0x48); ncb_put8(&c->code,0xF7); ncb_put8(&c->code,0xD8); }
/* 按位取反 rax: REX.W F7 /2  (ModRM 0xD0 = 11 010 000, /2) */
static void x_not_rax(NC *c) { ncb_put8(&c->code,0x48); ncb_put8(&c->code,0xF7); ncb_put8(&c->code,0xD0); }
/* 位运算: rax op= rcx, 结果写回 rax。0x21=AND 0x09=OR 0x31=XOR (reg=rcx=1, rm=rax=0 → ModRM 0xC8) */
static void x_and_rax_rcx(NC *c) { ncb_put8(&c->code,0x48); ncb_put8(&c->code,0x21); ncb_put8(&c->code,0xC8); }
static void x_or_rax_rcx(NC *c)  { ncb_put8(&c->code,0x48); ncb_put8(&c->code,0x09); ncb_put8(&c->code,0xC8); }
static void x_xor_rax_rcx(NC *c) { ncb_put8(&c->code,0x48); ncb_put8(&c->code,0x31); ncb_put8(&c->code,0xC8); }
/* xchg rax, rcx: 48 87 /r (reg=rcx=1, rm=rax=0 → 0xC8)。移位前交换操作数顺序 */
static void x_xchg_rax_rcx(NC *c) { ncb_put8(&c->code,0x48); ncb_put8(&c->code,0x87); ncb_put8(&c->code,0xC8); }
/* 移位: rax <<= cl / rax >>= cl (算术右移)。D3 /4=SHL, D3 /7=SAR; reg=4/7, rm=rax(0) → ModRM 0xE0/0xF8 */
static void x_shl_rax_cl(NC *c) { ncb_put8(&c->code,0x48); ncb_put8(&c->code,0xD3); ncb_put8(&c->code,0xE0); }
static void x_sar_rax_cl(NC *c) { ncb_put8(&c->code,0x48); ncb_put8(&c->code,0xD3); ncb_put8(&c->code,0xF8); }
static void x_cqo(NC *c)  { ncb_put8(&c->code,0x48); ncb_put8(&c->code,0x99); }
static void x_idiv_r(NC *c, int r) {
    int rex = 0x48; if (r >= 8) rex |= 0x41;
    ncb_put8(&c->code, rex); ncb_put8(&c->code, 0xF7);
    ncb_put8(&c->code, 0xF8 | (r&7));
}
static void x_jcc(NC *c, int cc, int label) {
    static const unsigned char ops[8] = {0x84,0x85,0x8C,0x8F,0x8E,0x8D,0x89,0x88};
    ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, ops[cc]);
    x_emit_rel32(c, label);
}
static void x_jmp(NC *c, int label) {
    ncb_put8(&c->code, 0xE9);
    x_emit_rel32(c, label);
}
static void x_call_label(NC *c, int label) {
    ncb_put8(&c->code, 0xE8);
    x_emit_rel32(c, label);
}
static void x_call_iat(NC *c, uint64_t iat_addr) {
    ncb_put8(&c->code,0x49); ncb_put8(&c->code,0xBA); ncb_put64(&c->code, iat_addr);
    /* call qword [r10] = 41 FF 12 (D2 是 call r10 寄存器调用, 会跳进 IAT 数据区) */
    ncb_put8(&c->code,0x41); ncb_put8(&c->code,0xFF); ncb_put8(&c->code,0x12);
}
/* mov byte [base+disp], imm8 — base 为 rbp/r13 时必须用 mod01+disp8 */
static void x_mov_byte_rm(NC *c, int base, int32_t disp, unsigned char v) {
    if ((base & 7) == 5) { /* rbp / r13: mod00 的 rm=5 表示 rip 相对, 必须用 mod01 */
        ncb_put8(&c->code, (base >= 8) ? 0x41 : 0x40);
        ncb_put8(&c->code, 0xC6);
        ncb_put8(&c->code, 0x45); ncb_put8(&c->code, disp & 0xFF);
    } else if (disp >= -128 && disp <= 127) {
        if (base >= 8) ncb_put8(&c->code, 0x41);
        ncb_put8(&c->code, 0xC6);
        ncb_put8(&c->code, 0x40 | (base&7)); ncb_put8(&c->code, disp & 0xFF);
    } else {
        if (base >= 8) ncb_put8(&c->code, 0x41);
        ncb_put8(&c->code, 0xC6);
        ncb_put8(&c->code, 0x80 | (base&7)); ncb_put32(&c->code, (uint32_t)disp);
    }
    ncb_put8(&c->code, v);
}
/* sub rsp, imm8 */
static void x_sub_rsp(NC *c, int n)  { ncb_put8(&c->code,0x48); ncb_put8(&c->code,0x83); ncb_put8(&c->code,0xEC); ncb_put8(&c->code,n); }
/* add rsp, imm8 */
static void x_add_rsp(NC *c, int n)  { ncb_put8(&c->code,0x48); ncb_put8(&c->code,0x83); ncb_put8(&c->code,0xC4); ncb_put8(&c->code,n); }
static void x_ret_like(NC *c) { ncb_put8(&c->code,0xC9); ncb_put8(&c->code,0xC3); } /* leave; ret */

/* lea rax, [rbp+disp] */
static void x_lea_rax_rbp(NC *c, int32_t disp) {
    ncb_put8(&c->code, 0x48); ncb_put8(&c->code, 0x8D);
    if (disp >= -128 && disp <= 127) {
        ncb_put8(&c->code, 0x45); ncb_put8(&c->code, disp & 0xFF);
    } else {
        ncb_put8(&c->code, 0x85); ncb_put32(&c->code, (uint32_t)disp);
    }
}
/* movq xmmN, rax : 66 48 0F 6E /r */
static void x_movq_xmm_rax(NC *c, int xmm) {
    ncb_put8(&c->code, 0x66); ncb_put8(&c->code, 0x48);
    ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, 0x6E);
    ncb_put8(&c->code, 0xC0 | ((xmm & 7) << 3));
}
/* movq rax, xmmN : 66 48 0F 7E /r */
static void x_movq_rax_xmm(NC *c, int xmm) {
    ncb_put8(&c->code, 0x66); ncb_put8(&c->code, 0x48);
    ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, 0x7E);
    ncb_put8(&c->code, 0xC0 | ((xmm & 7) << 3));
}
/* movq xmm0, [base+disp] : 66 48 0F 6E /r (modrm/mem) */
static void x_movq_xmm_mem(NC *c, int base, int32_t disp) {
    ncb_put8(&c->code, 0x66); ncb_put8(&c->code, 0x48);
    ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, 0x6E);
    if ((base & 7) == 5 || !(disp >= -128 && disp <= 127)) {
        ncb_put8(&c->code, 0x80 | (base & 7)); ncb_put32(&c->code, (uint32_t)disp);
    } else {
        ncb_put8(&c->code, 0x40 | (base & 7)); ncb_put8(&c->code, disp & 0xFF);
    }
}
/* movq [base+disp], xmm0 : 66 48 0F 7E /r */
static void x_movq_mem_xmm(NC *c, int base, int32_t disp) {
    ncb_put8(&c->code, 0x66); ncb_put8(&c->code, 0x48);
    ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, 0x7E);
    if ((base & 7) == 5 || !(disp >= -128 && disp <= 127)) {
        ncb_put8(&c->code, 0x80 | (base & 7)); ncb_put32(&c->code, (uint32_t)disp);
    } else {
        ncb_put8(&c->code, 0x40 | (base & 7)); ncb_put8(&c->code, disp & 0xFF);
    }
}
/* SSE2 scalar double 运算: xmm0 = xmm0 op xmm1 */
static void x_sd_op(NC *c, unsigned char op) {
    ncb_put8(&c->code, 0xF2); ncb_put8(&c->code, 0x0F);
    ncb_put8(&c->code, op); ncb_put8(&c->code, 0xC1); /* xmm0, xmm1 */
}
/* ucomisd xmm0, xmm1 : 66 0F 2E C1 */
static void x_ucomisd(NC *c) {
    ncb_put8(&c->code, 0x66); ncb_put8(&c->code, 0x0F);
    ncb_put8(&c->code, 0x2E); ncb_put8(&c->code, 0xC1);
}
/* ucomisd 之后的 setcc: 用 CF/ZF (不是 SF/OF), 并处理 NaN (PF=1) */
static void x_fsetcc(NC *c, int cc) {
    static const unsigned char ops[6] = {0x94,0x95,0x92,0x97,0x96,0x93}; /* e,ne,b,a,be,ae */
    int l_nan = nc_new_label(c), l_done = nc_new_label(c);
    ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, 0x8A); x_emit_rel32(c, l_nan); /* jp unordered */
    ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, ops[cc]); ncb_put8(&c->code, 0xC0); /* setcc al */
    x_jmp(c, l_done);
    nc_bind(c, l_nan);
    if (cc == 1) { ncb_put8(&c->code, 0xB0); ncb_put8(&c->code, 1); } /* mov al,1: NaN != x */
    else { ncb_put8(&c->code, 0x30); ncb_put8(&c->code, 0xC0); }      /* xor al,al */
    nc_bind(c, l_done);
    x_movzx_rax_al(c);
}
/* cvtsi2sd xmmN, rax : F2 48 0F 2A /r */
static void x_cvtsi2sd_rax(NC *c, int xmm) {
    ncb_put8(&c->code, 0xF2); ncb_put8(&c->code, 0x48);
    ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, 0x2A);
    ncb_put8(&c->code, 0xC0 | ((xmm & 7) << 3));
}
/* 若 rax 中的值是整数而目标是 double, 转成 IEEE754 位模式放回 rax */
static void x_int_to_double_bits(NC *c) {
    x_cvtsi2sd_rax(c, 0);
    x_movq_rax_xmm(c, 0);
}
/* cvttsd2si rax, xmm0 : F2 48 0F 2C C0 */
static void x_cvttsd2si_rax(NC *c) {
    ncb_put8(&c->code, 0xF2); ncb_put8(&c->code, 0x48);
    ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, 0x2C); ncb_put8(&c->code, 0xC0);
}
/* 从 [rax+0] 按位宽/符号加载整数到 rax (用于指针解引用) */
static void x_load_from_rax(NC *c, int bits, int unsign) {
    /* 结果放 rcx, 再 mov rax, rcx, 避免覆盖基址 rax */
    if (bits == 64 || bits == 0) {
        ncb_put8(&c->code, 0x48); ncb_put8(&c->code, 0x8B); ncb_put8(&c->code, 0x08); /* mov rcx, [rax] */
    } else if (bits == 32) {
        if (unsign) { ncb_put8(&c->code, 0x8B); ncb_put8(&c->code, 0x08); } /* mov ecx, [rax] */
        else { ncb_put8(&c->code, 0x48); ncb_put8(&c->code, 0x63); ncb_put8(&c->code, 0x08); } /* movsxd rcx, dword [rax] */
    } else if (bits == 16) {
        ncb_put8(&c->code, 0x48);
        if (unsign) { ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, 0xB7); }
        else { ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, 0xBF); }
        ncb_put8(&c->code, 0x08);
    } else if (bits == 8) {
        ncb_put8(&c->code, 0x48);
        if (unsign) { ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, 0xB6); }
        else { ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, 0xBE); }
        ncb_put8(&c->code, 0x08);
    }
    x_mov_r64_r64(c, X_RAX, X_RCX);
}
/* 把 rdx 按位宽存到 [rax] (用于解引用赋值; rdi 保存目标地址) */
/* movzx eax, byte [rdi+rcx] —— buf 整体扫描用 (不破坏 rdi/rcx) */
static void x_movzx_eax_byte_rdi_rcx(NC *c) {
    ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, 0xB6);
    ncb_put8(&c->code, 0x04); ncb_put8(&c->code, 0x0F);
}
static void x_store_to_rdi(NC *c, int bits) {
    if (bits == 64 || bits == 0) { ncb_put8(&c->code, 0x48); ncb_put8(&c->code, 0x89); ncb_put8(&c->code, 0x17); } /* mov [rdi], rdx */
    else if (bits == 32) { ncb_put8(&c->code, 0x89); ncb_put8(&c->code, 0x17); } /* mov [rdi], edx */
    else if (bits == 16) { ncb_put8(&c->code, 0x66); ncb_put8(&c->code, 0x89); ncb_put8(&c->code, 0x17); }
    else if (bits == 8)  { ncb_put8(&c->code, 0x88); ncb_put8(&c->code, 0x17); }
}

/* mov r/m64, imm32 (sign-extended) */
static void x_mov_r_imm32_se(NC *c, int r, int32_t v) {
    ncb_put8(&c->code, (r >= 8) ? 0x49 : 0x48); /* REX.W (|B) */
    ncb_put8(&c->code, 0xC7); ncb_put8(&c->code, 0xC0 | (r&7)); ncb_put32(&c->code, (uint32_t)v);
}

/* 发射 rel32 跳转/调用: 前向引用挂 fixup, 后向引用直接计算 */
static void x_emit_rel32(NC *c, int label) {
    size_t pos = c->code.len;
    if (c->label_pos[label] != (size_t)-1) {
        int64_t rel = (int64_t)c->label_pos[label] - (int64_t)(pos + 4);
        ncb_put32(&c->code, (uint32_t)rel);
    } else {
        nc_add_fix(c, pos, label);
        ncb_put32(&c->code, 0);
    }
}

/* ========== 字符串池 ========== */
static int nc_add_string(NC *c, const char *s) {
    for (int i = 0; i < c->nstrs; i++)
        if (strcmp(c->strs[i].s, s) == 0) return i;
    if (c->nstrs >= NC_MAX_STRS) return -1;
    c->strs[c->nstrs].s = s;
    c->strs[c->nstrs].len = (int)strlen(s);
    c->nstrs++;
    return c->nstrs - 1;
}

static void nc_layout_data(NC *c) {
    /* 与 maz_native_helpers.c 共享的固定布局 */
    c->heap_ptr_addr = NC_HEAP_PTR_ADDR;
    c->heap_base = NC_HEAP_BASE;
    c->itoa_buf_addr = NC_DATA_ADDR + NC_ITOA_BUF_OFF;
    c->ftoa_buf_addr = NC_DATA_ADDR + NC_FTOA_BUF_OFF;
    /* itoa 占 64B, ftoa 占 64B (最长 1+19+1+6=27B);
     * written / nl 必须放在 ftoa 之后, 否则长浮点输出会踩坏换行符缓冲 */
    c->written_addr = NC_DATA_ADDR + NC_ITOA_BUF_OFF + 128;
    c->nl_addr = NC_DATA_ADDR + NC_ITOA_BUF_OFF + 136;
    /* 偏移 0: 堆顶指针初值 = 堆基址 */
    unsigned char hp[8]; uint64_t hb = c->heap_base;
    for (int i = 0; i < 8; i++) hp[i] = (unsigned char)(hb >> (i*8));
    ncb_write(&c->data, hp, 8);
    /* itoa / ftoa / written / newline 缓冲 (偏移 8..0x98, 索引 136 为 '\n') */
    unsigned char scratch[144]; memset(scratch, 0, sizeof(scratch)); scratch[136] = '\n';
    ncb_write(&c->data, scratch, sizeof(scratch));
    /* 偏移 0x98: 堆越界保护开关 (1=保护, 0=信任程序员), 与 maz_native_helpers.c 的 HEAP_CHECK 一致 */
    ncb_put8(&c->data, g_maz_trust_programmer ? 0 : 1);
    /* 字符串常量从 NC_STR_BASE 开始 */
    size_t str_start = (size_t)(NC_STR_BASE - NC_DATA_ADDR);
    while (c->data.len < str_start) ncb_put8(&c->data, 0);
    size_t off = 0;
    for (int i = 0; i < c->nstrs; i++) {
        c->strs[i].addr = NC_STR_BASE + off;
        off += (size_t)c->strs[i].len;
        ncb_write(&c->data, c->strs[i].s, (size_t)c->strs[i].len);
    }
    /* 补齐到堆基址: 文件内不含 32MB 堆, 其余由 OS 零填充为 BSS */
    size_t file_end = (size_t)(NC_DATA_FILE_END - NC_DATA_ADDR);
    while (c->data.len < file_end) ncb_put8(&c->data, 0);
}

/* 预扫描收集字符串 */
static void nc_collect_stmt_one(NC *c, Stmt *s);
static void nc_collect_stmt(NC *c, Stmt *s) { for (; s; s = s->next) nc_collect_stmt_one(c, s); }

static void nc_collect_expr(NC *c, Expr *e) {
    if (!e) return;
    if (e->type == EXPR_STRING) { nc_add_string(c, e->u.str.s); return; }
    if (e->type == EXPR_BINARY) { nc_collect_expr(c, e->u.binary.left); nc_collect_expr(c, e->u.binary.right); }
    else if (e->type == EXPR_UNARY) nc_collect_expr(c, e->u.unary.operand);
    else if (e->type == EXPR_INDEX) { nc_collect_expr(c, e->u.index.base); nc_collect_expr(c, e->u.index.index); }
    else if (e->type == EXPR_LEN) nc_collect_expr(c, e->u.len.expr);
    else if (e->type == EXPR_DEREF) nc_collect_expr(c, e->u.deref.ptr);
    else if (e->type == EXPR_FIELD) nc_collect_expr(c, e->u.field.base);
    else if (e->type == EXPR_CALL) { for (int i = 0; i < e->u.call.argc; i++) nc_collect_expr(c, e->u.call.args[i]); }
}

/* §8: 自定义进位遇负数的运行期诊断文案, 预扫描与生成层共用, 防止两处漂移 */
#define LET8_NEG_DIAG "自定义进位 (§8) 遇到负数源值, 编译器小姐拒绝处理"

static void nc_collect_stmt_one(NC *c, Stmt *s) {
    if (!s) return;
    switch (s->type) {
    case STMT_OUT:
        for (int i = 0; i < s->u.io.count; i++) {
            if (s->u.io.items[i].kind == OUT_STRING) nc_add_string(c, s->u.io.items[i].str);
            else if (io_has_expr(&s->u.io.items[i])) nc_collect_expr(c, s->u.io.items[i].expr);
        }
        break;
    case STMT_LET_TRANSFORM:
        /* §8: E1080 诊断文案必须在 nc_layout_data 之前登记, 否则 strs[].addr=0 (B1 同类坑) */
        if (s->u.let_transform.has_rule) {
            char diag[256];
            snprintf(diag, sizeof(diag), "编译器小姐[E1080][%d:%d]: %s\n",
                     s->line, s->col, LET8_NEG_DIAG);
            nc_add_string(c, arena_strdup(&g_arena, diag));
        }
        break;
    case STMT_SET_RUNTIME:
        /* P3: 字面量形式登记编译期别名表里的解释器路径 */
        if (!s->u.set_runtime.path_is_var && s->u.set_runtime.path)
            nc_add_string(c, s->u.set_runtime.path);
        break;
    case STMT_RUN_BLOCK: {
        /* P3: 脚本路径 / 解释器字面量 / 换行符 / 诊断文案 / 块内 I/O 字符串
         * 都必须在 nc_layout_data 之前登记, 否则 strs[].addr 为 0 (B1 同类坑)。 */
        if (!s->u.run_block.script_is_var && s->u.run_block.script)
            nc_add_string(c, s->u.run_block.script);
        int ai = runtime_alias_find_scoped(s->u.run_block.alias, NULL);
        if (ai >= 0 && !g_runtime_aliases[ai].is_var && g_runtime_aliases[ai].path)
            nc_add_string(c, g_runtime_aliases[ai].path);
        nc_add_string(c, "\n");
        nc_collect_stmt(c, s->u.run_block.body);
        char diag[256];
        snprintf(diag, sizeof(diag),
                 "编译器小姐[E1074][%d:%d]: 外部运行时执行失败 / 子进程非零退出\n",
                 s->line, s->col);
        nc_add_string(c, arena_strdup(&g_arena, diag));
        snprintf(diag, sizeof(diag),
                 "编译器小姐[E1075][%d:%d]: 解释器或脚本路径不存在 / 不可执行 / 含危险字符\n",
                 s->line, s->col);
        nc_add_string(c, arena_strdup(&g_arena, diag));
        snprintf(diag, sizeof(diag),
                 "编译器小姐[E1072][%d:%d]: stdout 行数不足\n", s->line, s->col);
        nc_add_string(c, arena_strdup(&g_arena, diag));
        snprintf(diag, sizeof(diag),
                 "编译器小姐[E1071][%d:%d]: 值解析失败\n", s->line, s->col);
        nc_add_string(c, arena_strdup(&g_arena, diag));
        snprintf(diag, sizeof(diag),
                 "编译器小姐[E1073][%d:%d]: stdout 多余行, 尾部忽略\n", s->line, s->col);
        nc_add_string(c, arena_strdup(&g_arena, diag));
        break;
    }
    case STMT_ASSIGN: nc_collect_expr(c, s->u.assign.value); break;
    case STMT_INDEX_ASSIGN:
        nc_collect_expr(c, s->u.index_assign.index);
        nc_collect_expr(c, s->u.index_assign.value);
        break;
    case STMT_DEREF_ASSIGN:
        nc_collect_expr(c, s->u.deref_assign.ptr);
        nc_collect_expr(c, s->u.deref_assign.value);
        break;
    case STMT_FIELD_ASSIGN:
        nc_collect_expr(c, s->u.field_assign.value);
        break;
    case STMT_RETURN: if (s->u.ret.value) nc_collect_expr(c, s->u.ret.value); break;
    case STMT_IF:
        nc_collect_expr(c, s->u.iff.cond);
        nc_collect_stmt(c, s->u.iff.body);
        if (s->u.iff.else_body && s->u.iff.else_body->type == STMT_IF) nc_collect_stmt_one(c, s->u.iff.else_body);
        else nc_collect_stmt(c, s->u.iff.else_body);
        break;
    case STMT_WHILE: nc_collect_expr(c, s->u.whil.cond); nc_collect_stmt(c, s->u.whil.body); break;
    case STMT_FOR:
        if (s->u.forr.init) nc_collect_stmt_one(c, s->u.forr.init);
        if (s->u.forr.cond) nc_collect_expr(c, s->u.forr.cond);
        if (s->u.forr.step) nc_collect_stmt_one(c, s->u.forr.step);
        nc_collect_stmt(c, s->u.forr.body);
        break;
    case STMT_EXPR: nc_collect_expr(c, s->u.expr.expr); break;
    case STMT_BLOCK: nc_collect_stmt(c, s->u.block.body); break;
    case STMT_READFILE:
    case STMT_HTTPS_GET:
    case STMT_HTTPS_POST: nc_add_string(c, s->u.io.arg); break;
    case STMT_WRITEFILE:
        nc_add_string(c, s->u.io.arg);
        for (int i = 0; i < s->u.io.count; i++) {
            IOItem *it = &s->u.io.items[i];
            if (it->kind == OUT_STRING) nc_add_string(c, it->str);
            else if (io_has_expr(it)) nc_collect_expr(c, it->expr);
        }
        break;
    default: break;
    }
}

/* ========== 局部变量表 ==========
 * P5: 复合键 (name, type), 与 mazc.c 的 scope_lookup 语义一致:
 *   create a(int),a(long),a(double). 三个同名不同型各占独立栈槽, 互不覆盖。
 * type == TYPE_UNKNOWN 时匹配任意同名项 (返回第一个), 供无类型后缀的
 * 语句 (index_assign / field_assign / addressof) 沿用既有消歧行为。 */
static int nl_find_ex(NC *c, const char *name, VarType type) {
    for (int i = 0; i < c->nlocals; i++)
        if (strcmp(c->locals[i].name, name) == 0 &&
            (type == TYPE_UNKNOWN || c->locals[i].type == type)) return i;
    return -1;
}
static int nl_find(NC *c, const char *name) {
    return nl_find_ex(c, name, TYPE_UNKNOWN);
}
/* 生成层读取表达式结果类型时的口径: 使用点若声明了目标类型提示
 * (coerce_type, 由 infer_stmt 的 index/field/deref 赋值写入), 按目标类型
 * 处理截断/浮点转换; 否则用真实推断类型 value_type。
 * nl_find_ident 刻意**不**走这里: 查变量槽必须用真实类型, 避免被使用点
 * 的目标类型误导 (P5 复合键)。 */
static inline VarType nc_expr_type(const Expr *e) {
    return (e && e->coerce_type != TYPE_UNKNOWN) ? e->coerce_type : (e ? e->value_type : TYPE_UNKNOWN);
}
/* EXPR_IDENT 的查表键: 优先类型后置, 退化到语义检查推断出的真实类型。
 * 与 C 后端 c_gen_expr 的 scope_lookup(...)+c_var_name(name, v->type) 消歧一致:
 * infer_expr 已把 e->value_type 设为 scope_lookup 命中的那个变量的类型。 */
static int nl_find_ident(NC *c, const Expr *e) {
    VarType t = e->u.ident.explicit_type.type;
    if (t == TYPE_UNKNOWN) t = e->value_type;
    return nl_find_ex(c, e->u.ident.name, t);
}
static int nl_add_ex(NC *c, const char *name, VarType type, int nslots) {
    int ex = nl_find_ex(c, name, type);
    if (ex >= 0) return ex;
    if (c->nlocals >= NC_MAX_LOCALS) return -1;
    c->locals[c->nlocals].name = name;
    /* off 必须从 -8 开始: off=0 会写 [rbp+0], 覆盖调用者保存的 rbp (参见 prologue) */
    c->locals[c->nlocals].off = -((c->next_slot + 1) * 8);
    c->locals[c->nlocals].type = type;
    c->locals[c->nlocals].struct_name = NULL;
    c->locals[c->nlocals].buf_len = 0;
    if (nslots < 1) nslots = 1;
    c->next_slot += nslots;
    return c->nlocals++;
}
/* buf(N) 专用: 占 ceil(N/8) 个 8 字节槽, 并登记容量 */
static int nl_add_buf(NC *c, const char *name, int blen) {
    if (blen < 1) blen = 1;
    int idx = nl_add_ex(c, name, TYPE_BUF, (blen + 7) / 8);
    if (idx >= 0) c->locals[idx].buf_len = blen;
    return idx;
}
static int nl_add(NC *c, const char *name, VarType type) {
    int nsl = (type == TYPE_TXT) ? 2 : 1;
    return nl_add_ex(c, name, type, nsl);
}
/* 结构体变量占 nfields 个 8 字节槽, 字段 i 位于 [off - 8*i] */
static int nc_struct_slots(const char *sname) {
    StructDef *sd = sname ? struct_lookup(sname) : NULL;
    return sd && sd->count > 0 ? sd->count : 1;
}
/* 8 字节槽线性布局仅支持标量字段; txt 占双槽, 暂回退 C */
static int nc_struct_ok(const char *sname) {
    StructDef *sd = sname ? struct_lookup(sname) : NULL;
    if (!sd || sd->count <= 0) return 0;
    for (int i = 0; i < sd->count; i++) {
        VarType ft = (VarType)sd->fields[i].type;
        /* txt 占双槽, struct 嵌套暂不支持, 均回退 C */
        if (ft == TYPE_TXT || ft == TYPE_STRUCT) return 0;
        if (!(ft >= TYPE_INT && ft <= TYPE_S64)) return 0;
    }
    return 1;
}
/* 给定局部变量槽位与字段名, 返回字段在栈帧中的偏移和类型; 失败返回 -1 */
static int nc_field_offset(NC *c, int lidx, const char *field, int32_t *out_off, VarType *out_fty) {
    const char *sname = c->locals[lidx].struct_name;
    VarType fty = TYPE_INT;
    int fidx = struct_field_lookup(sname, field, &fty);
    if (fidx < 0) return -1;
    if (out_off) *out_off = c->locals[lidx].off - 8 * fidx;
    if (out_fty) *out_fty = fty;
    return fidx;
}
static int nc_is_strtype(VarType t) { return t == TYPE_TXT; }
/* buf(N): 固定长度内联字符缓冲区, 占用 ceil(N/8) 个 8 字节栈槽 */
static int nc_is_buf(VarType t) { return t == TYPE_BUF; }
static int nc_is_f64(VarType t) { return t == TYPE_DOUBLE; }
/* 固定宽度整数的位宽（0 表示平台默认 64 位）。
 * int 与 s32 一致按 32 位有符号处理, 与语言文档、C 回退 int、LLVM IR i32 对齐,
 * 避免同一份 maz 在直译后端与 C 回退产生不同的整数溢出结果。 */
static int nc_type_bits(VarType t) {
    switch (t) {
    case TYPE_U8: case TYPE_S8: case TYPE_CHAR: return 8;
    case TYPE_U16: case TYPE_S16: return 16;
    case TYPE_INT: case TYPE_U32: case TYPE_S32: return 32;
    default: return 0; /* long/u64/s64/double/box/pointer/unknown: 64 位 */
    }
}
/* 是否无符号类型 */
static int nc_type_unsigned(VarType t) {
    return t == TYPE_U8 || t == TYPE_U16 || t == TYPE_U32 || t == TYPE_U64;
}
/* 按 VarType 存储/加载（源/目标固定 rax） */
static void nc_store_typed(NC *c, int32_t off, VarType t) {
    nc_store_width(c, off, nc_type_bits(t));
}
static void nc_load_typed(NC *c, int32_t off, VarType t) {
    nc_load_width(c, off, nc_type_bits(t), nc_type_unsigned(t));
}

/* ========== 支持性预检 ========== */
static int nc_type_ok(VarType t) {
    return t == TYPE_INT || t == TYPE_LONG_LONG || t == TYPE_UNKNOWN ||
           t == TYPE_U8 || t == TYPE_U16 || t == TYPE_U32 || t == TYPE_U64 ||
           t == TYPE_S8 || t == TYPE_S16 || t == TYPE_S32 || t == TYPE_S64 ||
           t == TYPE_CHAR || t == TYPE_DOUBLE || t == TYPE_BOX || t == TYPE_POINTER ||
           t == TYPE_TXT || t == TYPE_BUF || t == TYPE_STRUCT;
}

static int nc_check_expr(NC *c, Expr *e, char *err, int errsz);
static int nc_check_stmt(NC *c, Stmt *s, char *err, int errsz);

static int nc_is_builtin_method(const char *name) {
    return strncmp(name, "__maz_method_", 13) == 0 &&
           (strcmp(name, "__maz_method_push") == 0 ||
            strcmp(name, "__maz_method_pop") == 0 ||
            strcmp(name, "__maz_method_clear") == 0 ||
            strcmp(name, "__maz_method_sum") == 0 ||
            strcmp(name, "__maz_method_reverse") == 0 ||
            strcmp(name, "__maz_method_find") == 0);
}

static int nc_check_expr(NC *c, Expr *e, char *err, int errsz) {
    if (!e) return 0;
    switch (e->type) {
    case EXPR_NUMBER:
        return 0; /* 整数与浮点字面量都支持 */
    case EXPR_STRING:
        return 0;
    case EXPR_IDENT:
        if (!nc_type_ok(e->value_type)) {
            snprintf(err, errsz, "变量 '%s' 的类型对直译后端来说太超前了 → 走 C 模式 (备选)", e->u.ident.name);
            return 1;
        }
        return 0;
    case EXPR_BINARY:
        /* 字符串拼接/比较已支持, 由 ng_expr/nw_expr 分派到运行时 helper */
        if (nc_check_expr(c, e->u.binary.left, err, errsz)) return 1;
        if (nc_check_expr(c, e->u.binary.right, err, errsz)) return 1;
        return 0;
    case EXPR_UNARY:
        return nc_check_expr(c, e->u.unary.operand, err, errsz);
    case EXPR_INDEX:
        if (nc_check_expr(c, e->u.index.base, err, errsz)) return 1;
        return nc_check_expr(c, e->u.index.index, err, errsz);
    case EXPR_LEN:
        return nc_check_expr(c, e->u.len.expr, err, errsz);
    case EXPR_ADDRESSOF:
        return 0;
    case EXPR_DEREF:
        return nc_check_expr(c, e->u.deref.ptr, err, errsz);
    case EXPR_FIELD:
        /* 字段访问: 仅支持 p.x 形式(基为标识符), 字段类型需直译后端支持 */
        if (e->u.field.base->type != EXPR_IDENT ||
            e->u.field.idx < 0 || !e->u.field.struct_name ||
            !nc_type_ok(e->value_type)) {
            snprintf(err, errsz, "字段 '%s' 的构造直译后端还没学会 → 走 C 模式 (备选)", e->u.field.name);
            return 1;
        }
        return 0;
    case EXPR_CALL: {
        if (nc_is_builtin_method(e->u.call.name)) {
            for (int i = 0; i < e->u.call.argc; i++)
                if (nc_check_expr(c, e->u.call.args[i], err, errsz)) return 1;
            return 0;
        }
        int found = 0;
        for (int i = 0; i < c->nfuncs; i++)
            if (strcmp(c->funcs[i].name, e->u.call.name) == 0) { found = 1; break; }
        if (!found) {
            snprintf(err, errsz, "函数 '%s' 不是直译后端认识的自定义函数 → 走 C 模式 (备选)", e->u.call.name);
            return 1;
        }
        for (int i = 0; i < e->u.call.argc; i++)
            if (nc_check_expr(c, e->u.call.args[i], err, errsz)) return 1;
        return 0;
    }
    default:
        snprintf(err, errsz, "这个表达式构造直译后端没学过 (选修课没选上) → 走 C 模式 (备选)");
        return 1;
    }
}

/* inner: 真正的检查实现, 只处理单条语句, 消息不带位置; 外层 wrapper 补 [E码][行:列] */
static int nc_check_stmt_inner(NC *c, Stmt *s, char *err, int errsz);
/* wrapper: 逐条语句包装, 失败时补上该语句的 [E2001][行:列] 前缀 */
static int nc_check_stmt(NC *c, Stmt *s, char *err, int errsz) {
    for (Stmt *p = s; p; p = p->next) {
        g_sem_diag_line = p->line > 0 ? p->line : 1;
        g_sem_diag_col  = p->col  > 0 ? p->col  : 1;
        char one[512];
        one[0] = 0;
        if (nc_check_stmt_inner(c, p, one, sizeof(one))) {
            if (one[0] && one[0] != '[')
                snprintf(err, errsz, "[E2001][%d:%d]: %s", p->line > 0 ? p->line : 1, p->col > 0 ? p->col : 1, one);
            else
                snprintf(err, errsz, "%s", one);
            return 1;
        }
    }
    return 0;
}

static int nc_check_stmt_inner(NC *c, Stmt *s, char *err, int errsz) {
    if (!s) return 0;
    {
        switch (s->type) {
        case STMT_CREATE:
            for (int i = 0; i < s->u.create.count; i++) {
                VarType vt = s->u.create.vars[i].ts.type;
                if (!nc_type_ok(vt) && vt != TYPE_UNKNOWN) {
                    snprintf(err, errsz, "这个类型直译后端不认识 (通讯录里没这人) → 走 C 模式 (备选)");
                    return 1;
                }
                if (vt == TYPE_STRUCT && !nc_struct_ok(s->u.create.vars[i].ts.struct_name)) {
                    snprintf(err, errsz, "结构体 %s 含直译后端暂不支持的字段(字符串/嵌套) → 走 C 模式 (备选)",
                             s->u.create.vars[i].ts.struct_name ? s->u.create.vars[i].ts.struct_name : "?");
                    return 1;
                }
            }
            break;
        case STMT_ASSIGN:
            if (nc_check_expr(c, s->u.assign.value, err, errsz)) return 1;
            break;
        case STMT_INDEX_ASSIGN:
            if (nc_check_expr(c, s->u.index_assign.index, err, errsz)) return 1;
            if (nc_check_expr(c, s->u.index_assign.value, err, errsz)) return 1;
            break;
        case STMT_DEREF_ASSIGN:
            if (nc_check_expr(c, s->u.deref_assign.ptr, err, errsz)) return 1;
            if (nc_check_expr(c, s->u.deref_assign.value, err, errsz)) return 1;
            break;
        case STMT_FIELD_ASSIGN:
            if (nc_check_expr(c, s->u.field_assign.value, err, errsz)) return 1;
            break;
        case STMT_RETURN:
            if (s->u.ret.value && nc_check_expr(c, s->u.ret.value, err, errsz)) return 1;
            break;
        case STMT_OUT:
            for (int i = 0; i < s->u.io.count; i++)
                if (io_has_expr(&s->u.io.items[i]) &&
                    nc_check_expr(c, s->u.io.items[i].expr, err, errsz)) return 1;
            break;
        case STMT_IF:
            if (nc_check_expr(c, s->u.iff.cond, err, errsz)) return 1;
            if (nc_check_stmt(c, s->u.iff.body, err, errsz)) return 1;
            if (s->u.iff.else_body) {
                if (nc_check_stmt(c, s->u.iff.else_body, err, errsz)) return 1;
            }
            break;
        case STMT_WHILE:
            if (nc_check_expr(c, s->u.whil.cond, err, errsz)) return 1;
            if (nc_check_stmt(c, s->u.whil.body, err, errsz)) return 1;
            break;
        case STMT_FOR:
            if (s->u.forr.init && nc_check_stmt(c, s->u.forr.init, err, errsz)) return 1;
            if (s->u.forr.cond && nc_check_expr(c, s->u.forr.cond, err, errsz)) return 1;
            if (s->u.forr.step && nc_check_stmt(c, s->u.forr.step, err, errsz)) return 1;
            if (nc_check_stmt(c, s->u.forr.body, err, errsz)) return 1;
            break;
        case STMT_EXPR:
            if (nc_check_expr(c, s->u.expr.expr, err, errsz)) return 1;
            break;
        case STMT_BLOCK:
            if (nc_check_stmt(c, s->u.block.body, err, errsz)) return 1;
            break;
        case STMT_BREAK: case STMT_CONTINUE: break;
        case STMT_IN: case STMT_READFILE: case STMT_WRITEFILE:
        case STMT_HTTPS_GET: case STMT_HTTPS_POST:
            /* https_* 禁长链后由 mh_https 原生直译完成 (ELF 裸 syscall 明文 HTTP,
             * PE 复用已有 Win32 IAT 调系统 curl.exe), 不再回退 C 工具链。
             * ELF 用 Linux syscall helper, PE 用 Win32 API helper (maz_native_helpers_win.c),
             * 两者语义一致, Windows 目标不再回退 C 工具链。
             * mh_writefile 支持「链首截断 + 逐项追加」, 长链同样原生直译完成。 */
            if (s->type == STMT_WRITEFILE) {
                for (int i = 0; i < s->u.io.count; i++) {
                    IOItem *it = &s->u.io.items[i];
                    if (io_has_expr(it) &&
                        nc_check_expr(c, it->expr, err, errsz)) return 1;
                }
            }
            break;
        case STMT_GOTO: case STMT_LABEL:
            if (c->reject_goto) {
                snprintf(err, errsz, "WASM 后端不认识 -goto/标签 (它在异世界) → 走 C 模式 (备选)");
                return 1;
            }
            break;
        case STMT_LET_TRANSFORM:
            /* §8: 槽存在性/方向已由 infer_stmt 的 E1082/E1086 精查, 不因此回退 */
            break;
        case STMT_SET_RUNTIME:
            /* P1: 编译期别名表登记, 不产生目标代码, 不因此回退 */
            break;
        case STMT_RUN_BLOCK:
            /* P3: PE 直译后端已扩 IAT 并内嵌 spawn helper, 不再回退 C。
             * WASM 沙箱天然干不了 spawn 进程; ELF syscall 路径留 P4。 */
            if (c->reject_goto) {
                snprintf(err, errsz, "外部运行时编排要 spawn 进程, WASM 沙箱装不下");
                return 1;
            }
            /* P3 PE IAT / P4 ELF syscall 均已接入; 花括号是子进程 stdin/stdout
             * 通道, 天然只收 in/out (语法统一, 场所分工)。 */
            {
                Stmt *inner = (s->u.run_block.body && s->u.run_block.body->type == STMT_BLOCK)
                              ? s->u.run_block.body->u.block.body : s->u.run_block.body;
                for (Stmt *p = inner; p; p = p->next) {
                    if (p->type != STMT_IN && p->type != STMT_OUT) {
                        snprintf(err, errsz, "子进程通道花括号里只收 in / out");
                        return 1;
                    }
                    if (nc_check_stmt(c, p, err, errsz)) return 1;
                }
            }
            break;
        default:
            snprintf(err, errsz, "这条语句直译后端没学过 (逃课了) → 走 C 模式 (备选)");
            return 1;
        }
    }
    return 0;
}

/* ========== x86 表达式/语句生成 (结果在 rax) ========== */
static int ng_expr(NC *c, Expr *e, char *err, int errsz);
static int ng_stmt(NC *c, Stmt *s, char *err, int errsz);

/* callee 入口 rsp 必须是 ≡8 (mod 16), 亦即 call 前 rsp 16 对齐。
 * 函数体起始 rsp ≡ 8 (mod 16): 入口存根 call main → ≡0, prologue
 * push rbp → ≡8, 再 sub 16 倍数的帧大小仍 ≡8。push_depth 每 +1
 * 让 rsp 再减 8, 故**偶数** push_depth 时需补 8 字节才对齐
 * (旧实现按奇数补, 基准反了: Win64 API/helper 里的 movaps 会崩)。
 * ng_call_unpad 必须用同一判据恢复, 否则栈会错乱。 */
static void ng_call_pad(NC *c, int shadow) {
    int pad = (c->push_depth & 1) ? 0 : 8;
    if (pad) { ncb_put8(&c->code,0x48); ncb_put8(&c->code,0x83); ncb_put8(&c->code,0xEC); ncb_put8(&c->code,0x08); }
    if (shadow) x_sub_rsp(c, 32);
}
static void ng_call_unpad(NC *c, int shadow) {
    if (shadow) x_add_rsp(c, 32);
    if (!(c->push_depth & 1)) x_add_rsp(c, 8);
}

static void ng_emit_cmp(NC *c, int cc) {
    x_cmp_r64_r64(c, X_RCX, X_RAX);
    x_setcc(c, cc);
    x_movzx_rax_al(c);
}

/* 调用预编译运行时 helper (参数已放好), 自动处理栈对齐 */
static void ng_call_h(NC *c, int hidx) {
    ng_call_pad(c, 0);
    x_call_label(c, c->h_fn[hidx]);
    ng_call_unpad(c, 0);
}

/* 求值一组表达式并把结果按 System V 参数寄存器顺序放好 (先压栈避免相互破坏) */
static int ng_setup_args(NC *c, Expr **args, int n, char *err, int errsz) {
    static const int regs[6] = { X_RDI, X_RSI, X_RDX, X_RCX, X_R8, X_R9 };
    if (n > 6) { snprintf(err, errsz, "运行时调用参数太多, 寄存器窗口坐不下"); return 1; }
    for (int i = 0; i < n; i++) {
        if (ng_expr(c, args[i], err, errsz)) return 1;
        x_push(c, X_RAX); c->push_depth++;
    }
    for (int i = n - 1; i >= 0; i--) {
        x_pop(c, regs[i]); c->push_depth--;
    }
    return 0;
}

/* 字符串值表达式: 结果 rax = ptr, rdx = len */
static int ng_str_expr(NC *c, Expr *e, char *err, int errsz) {
    if (!e) { x_mov_r_imm32(c, X_RAX, 0); x_mov_r_imm32(c, X_RDX, 0); return 0; }
    switch (e->type) {
    case EXPR_STRING: {
        int si = nc_add_string(c, e->u.str.s);
        if (si < 0) { snprintf(err, errsz, "字符串常量太多, 数据区的小纸条写不下了"); return 1; }
        x_mov_rax_imm64(c, c->strs[si].addr);
        x_mov_r_imm32(c, X_RDX, c->strs[si].len);
        return 0;
    }
    case EXPR_IDENT: {
        int idx = nl_find_ident(c, e);
        if (idx < 0) { MAZ_SEM_BUG(err, errsz, "EXPR_IDENT 查槽落空: %s", e->u.ident.name); return 1; }
        x_mov_r64_rm64(c, X_RAX, X_RBP, c->locals[idx].off);
        x_mov_r64_rm64(c, X_RDX, X_RBP, c->locals[idx].off - 8);
        return 0;
    }
    case EXPR_BINARY: {
        if (e->u.binary.op != TOK_PLUS) {
            snprintf(err, errsz, "这个字符串运算直译后端还没学会 (她只会拼和比)");
            return 1;
        }
        if (ng_str_expr(c, e->u.binary.left, err, errsz)) return 1;
        x_push(c, X_RAX); c->push_depth++;
        x_push(c, X_RDX); c->push_depth++;
        if (ng_str_expr(c, e->u.binary.right, err, errsz)) return 1;
        /* 右: rax=bptr, rdx=blen; 栈: alen, aptr */
        x_mov_r64_r64(c, X_RCX, X_RDX); /* rcx = blen */
        x_mov_r64_r64(c, X_RDX, X_RAX); /* rdx = bptr */
        x_pop(c, X_RSI); c->push_depth--; /* rsi = alen */
        x_pop(c, X_RDI); c->push_depth--; /* rdi = aptr */
        ng_call_h(c, MH_IDX_STR_CONCAT);
        return 0;
    }
    default:
        snprintf(err, errsz, "这个字符串表达式直译后端没见过 (翻遍了菜谱也没有)");
        return 1;
    }
}

/* 纯叶子整数表达式: 求值只写 rax、不碰 rcx、不产生栈操作、不调用 helper。
 * 用于 -O2+ 消除二元运算的 push/pop 栈往返 (严格等价)。 */
static int ng_int_leaf(NC *c, Expr *e) {
    if (!e) return 1;
    switch (e->type) {
    case EXPR_NUMBER:
        return e->u.num.is_int; /* 浮点立即数走 movabs rax, 也不碰 rcx, 但仅用于整数路径 */
    case EXPR_IDENT: {
        int idx = nl_find_ident(c, e);
        if (idx < 0) return 0;
        VarType t = c->locals[idx].type;
        return !nc_is_strtype(t) && !nc_is_f64(t);
    }
    case EXPR_ADDRESSOF: {
        int idx = nl_find(c, e->u.addr.name); /* P5: 取地址无类型后缀, 沿用 UNKNOWN 匹配任意 */
        return idx >= 0; /* lea rax, [rbp+off] */
    }
    case EXPR_FIELD:
        if (e->u.field.base->type != EXPR_IDENT) return 0;
        return nl_find_ident(c, e->u.field.base) >= 0;
    case EXPR_UNARY:
        if (nc_is_f64(e->value_type) || nc_is_f64(e->u.unary.operand->value_type)) return 0;
        if (e->u.unary.op == TOK_NOT || e->u.unary.op == TOK_BIT_NOT || e->u.unary.op == TOK_MINUS)
            return ng_int_leaf(c, e->u.unary.operand);
        return 0;
    default:
        return 0;
    }
}

static int ng_expr(NC *c, Expr *e, char *err, int errsz) {
    if (!e) { x_mov_r_imm32(c, X_RAX, 0); return 0; }
    switch (e->type) {
    case EXPR_NUMBER:
        if (!e->u.num.is_int) {
            uint64_t bits; double d = e->u.num.dval;
            memcpy(&bits, &d, 8);
            x_mov_rax_imm64(c, bits);
        } else x_mov_rax_imm64(c, (uint64_t)e->u.num.ival);
        return 0;
    case EXPR_IDENT: {
        int idx = nl_find_ident(c, e);
        if (idx < 0) { MAZ_SEM_BUG(err, errsz, "EXPR_IDENT 查槽落空: %s", e->u.ident.name); return 1; }
        nc_load_typed(c, c->locals[idx].off, c->locals[idx].type);
        return 0;
    }
    case EXPR_INDEX: {
        /* EXPR_INDEX: base 为 box → mh_box_at, buf → 内联字节, 字符串 → mh_str_at */
        VarType bt = e->u.index.base->value_type;
        if (bt == TYPE_BOX) {
            /* mh_box_at(box, idx): rdi=box, rsi=idx */
            if (ng_expr(c, e->u.index.base, err, errsz)) return 1;
            x_push(c, X_RAX); c->push_depth++;
            if (ng_expr(c, e->u.index.index, err, errsz)) return 1;
            x_mov_r64_r64(c, X_RSI, X_RAX);
            x_pop(c, X_RDI); c->push_depth--;
            ng_call_h(c, MH_IDX_BOX_AT);
            return 0;
        }
        /* buf 索引: 内联数组字节读取 (零扩展) */
        if (bt == TYPE_BUF) {
            Expr *base = e->u.index.base;
            if (base->type != EXPR_IDENT) {
                snprintf(err, errsz, "buf 下标只支持直接变量引用 → 走 C 模式 (备选)"); return 1;
            }
            int bi = nl_find_ident(c, base);
            if (bi < 0 || c->locals[bi].type != TYPE_BUF) {
                snprintf(err, errsz, "buf 变量未登记 → 走 C 模式 (备选)"); return 1;
            }
            if (ng_expr(c, e->u.index.index, err, errsz)) return 1;
            x_push(c, X_RAX); c->push_depth++;
            x_lea_rax_rbp(c, c->locals[bi].off);
            x_pop(c, X_RCX); c->push_depth--;
            x_add_r64_r64(c, X_RAX, X_RCX);
            x_load_from_rax(c, 8, 1);   /* 零扩展字节 → rax */
            return 0;
        }
        /* 字符串索引: rdi=ptr, rsi=len, rdx=idx */
        if (ng_str_expr(c, e->u.index.base, err, errsz)) return 1;
        x_push(c, X_RAX); c->push_depth++;
        x_push(c, X_RDX); c->push_depth++;
        if (ng_expr(c, e->u.index.index, err, errsz)) return 1;
        x_mov_r64_r64(c, X_RDX, X_RAX);
        x_pop(c, X_RSI); c->push_depth--;
        x_pop(c, X_RDI); c->push_depth--;
        ng_call_h(c, MH_IDX_STR_AT);
        return 0;
    }
    case EXPR_LEN: {
        VarType bt = e->u.len.expr->value_type;
        if (bt == TYPE_BUF) {
            if (e->u.len.expr->type != EXPR_IDENT) {
                snprintf(err, errsz, "len(buf) 只支持直接变量引用 → 走 C 模式 (备选)"); return 1;
            }
            int bi = nl_find_ident(c, e->u.len.expr);
            if (bi < 0 || c->locals[bi].type != TYPE_BUF) {
                snprintf(err, errsz, "buf 变量未登记 → 走 C 模式 (备选)"); return 1;
            }
            x_mov_r_imm32(c, X_RAX, c->locals[bi].buf_len);
            return 0;
        }
        if (bt == TYPE_BOX) {
            if (ng_expr(c, e->u.len.expr, err, errsz)) return 1;
            x_mov_r64_r64(c, X_RDI, X_RAX);
            ng_call_h(c, MH_IDX_BOX_LEN);
            return 0;
        }
        /* 字符串长度: 取 [ptr,len] 的 len 进 rax */
        if (ng_str_expr(c, e->u.len.expr, err, errsz)) return 1;
        x_mov_r64_r64(c, X_RAX, X_RDX);
        return 0;
    }
    case EXPR_ADDRESSOF: {
        int idx = nl_find(c, e->u.addr.name); /* P5: 取地址无类型后缀, 沿用 UNKNOWN 匹配任意 */
        if (idx < 0) { snprintf(err, errsz, "变量 '%s' 未登记 (取地址时找不到人)", e->u.addr.name); return 1; }
        x_lea_rax_rbp(c, c->locals[idx].off);
        return 0;
    }
    case EXPR_FIELD: {
        if (e->u.field.base->type != EXPR_IDENT) {
            snprintf(err, errsz, "字段访问只支持 p.x 形式 (编译器小姐还没学会套娃)");
            return 1;
        }
        int idx = nl_find_ident(c, e->u.field.base);
        if (idx < 0) { snprintf(err, errsz, "变量 '%s' 未登记 (字段访问找不到人)", e->u.field.base->u.ident.name); return 1; }
        int32_t foff; VarType fty;
        if (nc_field_offset(c, idx, e->u.field.name, &foff, &fty) < 0) {
            snprintf(err, errsz, "结构体里找不到字段 '%s'", e->u.field.name); return 1;
        }
        nc_load_typed(c, foff, fty);
        return 0;
    }
    case EXPR_DEREF: {
        if (ng_expr(c, e->u.deref.ptr, err, errsz)) return 1;
        VarType base = nc_expr_type(e);
        if (base == TYPE_UNKNOWN || base == 0) base = e->ptr_base;
        if (base == TYPE_UNKNOWN || base == 0) base = TYPE_INT;
        x_load_from_rax(c, nc_type_bits(base), nc_type_unsigned(base));
        return 0;
    }
    case EXPR_BINARY: {
        /* 字符串拼接 / 比较 */
        {
            VarType lt = e->u.binary.left ? e->u.binary.left->value_type : TYPE_UNKNOWN;
            VarType rt = e->u.binary.right ? e->u.binary.right->value_type : TYPE_UNKNOWN;
            int is_str = (nc_is_strtype(lt) || nc_is_strtype(rt));
            if (is_str) {
                TokenType op = e->u.binary.op;
                if (op == TOK_PLUS) return ng_str_expr(c, e, err, errsz);
                int cc = -1;
                switch (op) {
                case TOK_EQ: cc = 0; break; case TOK_NE: cc = 1; break;
                case TOK_LT_OP: cc = 2; break; case TOK_GT_OP: cc = 3; break;
                case TOK_LE: cc = 4; break; case TOK_GE: cc = 5; break;
                default: snprintf(err, errsz, "字符串只支持拼接和比较, 编译器小姐拒绝做这道算术题"); return 1;
                }
                if (ng_str_expr(c, e->u.binary.left, err, errsz)) return 1;
                x_push(c, X_RAX); c->push_depth++;
                x_push(c, X_RDX); c->push_depth++;
                if (ng_str_expr(c, e->u.binary.right, err, errsz)) return 1;
                x_mov_r64_r64(c, X_RCX, X_RDX); /* rcx = blen */
                x_mov_r64_r64(c, X_RDX, X_RAX); /* rdx = bptr */
                x_pop(c, X_RSI); c->push_depth--;
                x_pop(c, X_RDI); c->push_depth--;
                ng_call_h(c, MH_IDX_STR_CMP); /* rax = -1/0/1 */
                x_mov_r_imm32(c, X_RCX, 0);
                x_cmp_r64_r64(c, X_RAX, X_RCX); /* cmp rax, 0 */
                x_setcc(c, cc);
                x_movzx_rax_al(c);
                return 0;
            }
        }
        /* 双精度浮点运算 (SSE2) */
        if (nc_is_f64(e->value_type) || nc_is_f64(e->u.binary.left->value_type) ||
            nc_is_f64(e->u.binary.right->value_type)) {
            TokenType op = e->u.binary.op;
            int cc = -1, sdop = -1;
            switch (op) {
            case TOK_PLUS: sdop = 0x58; break; /* addsd */
            case TOK_MINUS: case TOK_MINUS_OP: sdop = 0x5C; break; /* subsd */
            case TOK_MUL: sdop = 0x59; break; /* mulsd */
            case TOK_DIV: sdop = 0x5E; break; /* divsd */
            case TOK_EQ: cc = 0; break; case TOK_NE: cc = 1; break;
            case TOK_LT_OP: cc = 2; break; case TOK_GT_OP: cc = 3; break;
            case TOK_LE: cc = 4; break; case TOK_GE: cc = 5; break;
            default: snprintf(err, errsz, "浮点数不支持这个运算符 (位运算对小数没意义)"); return 1;
            }
            /* 左值先算并压栈 (位模式), 求右值时可能调用函数破坏 xmm;
             * 整数操作数需 cvtsi2sd 转为 double */
            if (ng_expr(c, e->u.binary.left, err, errsz)) return 1;
            if (!nc_is_f64(e->u.binary.left->value_type)) x_int_to_double_bits(c);
            x_push(c, X_RAX); c->push_depth++;
            if (ng_expr(c, e->u.binary.right, err, errsz)) return 1;
            if (!nc_is_f64(e->u.binary.right->value_type)) x_int_to_double_bits(c);
            x_movq_xmm_rax(c, 1); /* xmm1 = 右 */
            x_pop(c, X_RAX); c->push_depth--;
            x_movq_xmm_rax(c, 0); /* xmm0 = 左 */
            if (sdop >= 0) {
                x_sd_op(c, (unsigned char)sdop);
                x_movq_rax_xmm(c, 0);
            } else {
                x_ucomisd(c); /* xmm0 - xmm1 */
                x_fsetcc(c, cc);
            }
            return 0;
        }
        /* 逻辑运算: 短路求值, 结果规整为 0/1
         * &&: 左为 0 → 结果 0 (不求值右侧); 否则结果 = (右!=0)
         * ||: 左非 0 → 结果 1 (不求值右侧); 否则结果 = (右!=0) */
        if (e->u.binary.op == TOK_LAND || e->u.binary.op == TOK_LOR) {
            int is_and = (e->u.binary.op == TOK_LAND);
            int l_short = nc_new_label(c); /* 短路结果: &&→0, ||→1 */
            int l_end = nc_new_label(c);
            if (l_short < 0 || l_end < 0) { snprintf(err,errsz,"跳转标签用光了, 程序的路比编译器小姐能记的还多"); return 1; }
            /* 求左操作数 */
            if (ng_expr(c, e->u.binary.left, err, errsz)) return 1;
            x_test_r64_r64(c, X_RAX, X_RAX);
            /* &&: 左为 0(jz) → 短路; ||: 左非 0(jnz) → 短路 */
            x_jcc(c, is_and ? 0 : 1, l_short);
            /* 未短路: 求右操作数, 结果规整为 0/1 */
            if (ng_expr(c, e->u.binary.right, err, errsz)) return 1;
            x_test_r64_r64(c, X_RAX, X_RAX);
            x_setcc(c, 1); /* setne al */
            x_movzx_rax_al(c);
            x_jmp(c, l_end);
            /* 短路分支 */
            nc_bind(c, l_short);
            x_mov_r_imm32(c, X_RAX, is_and ? 0 : 1);
            nc_bind(c, l_end);
            return 0;
        }
        int cc = -1, arith = -1;
        switch (e->u.binary.op) {
        case TOK_PLUS: arith = 0; break;
        case TOK_MINUS: case TOK_MINUS_OP: arith = 1; break;
        case TOK_MUL: arith = 2; break;
        case TOK_DIV: arith = 3; break;
        case TOK_MOD: arith = 4; break;
        case TOK_AMPERSAND: arith = 5; break; /* & 位与 */
        case TOK_BIT_OR:  arith = 6; break;
        case TOK_BIT_XOR: arith = 7; break;
        case TOK_SHL: arith = 8; break;
        case TOK_SHR: arith = 9; break; /* 算术右移 */
        case TOK_EQ: cc = 0; break;
        case TOK_NE: cc = 1; break;
        case TOK_LT_OP: cc = 2; break;
        case TOK_GT_OP: cc = 3; break;
        case TOK_LE: cc = 4; break;
        case TOK_GE: cc = 5; break;
        default: snprintf(err, errsz, "这个二元运算符直译后端没配对成功 → 走 C 模式 (备选)"); return 1;
        }
        /* 激进优化 (-O2+): 右操作数为纯叶子时, 用 mov rcx,rax 替代 push/pop 栈往返。
         * 叶子求值只写 rax、不碰 rcx、不产生栈操作, 故进入运算时仍是 rcx=左、rax=右,
         * 与栈机路径完全等价, 三路径输出逐字一致。 */
        int leaf_right = (c->opt_level >= 2 && ng_int_leaf(c, e->u.binary.right));
        if (ng_expr(c, e->u.binary.left, err, errsz)) return 1;
        if (leaf_right) {
            x_mov_r64_r64(c, X_RCX, X_RAX);
            if (ng_expr(c, e->u.binary.right, err, errsz)) return 1;
        } else {
            x_push(c, X_RAX); c->push_depth++;
            if (ng_expr(c, e->u.binary.right, err, errsz)) return 1;
            x_pop(c, X_RCX); c->push_depth--;
        }
        if (arith == 0) x_add_r64_r64(c, X_RAX, X_RCX);
        else if (arith == 1) { x_sub_r64_r64(c, X_RCX, X_RAX); x_mov_r64_r64(c, X_RAX, X_RCX); }
        else if (arith == 2) x_imul_r64_r64(c, X_RAX, X_RCX);
        else if (arith == 3) { ncb_put8(&c->code,0x48); ncb_put8(&c->code,0x91); x_cqo(c); x_idiv_r(c, X_RCX); }
        else if (arith == 4) { ncb_put8(&c->code,0x48); ncb_put8(&c->code,0x91); x_cqo(c); x_idiv_r(c, X_RCX); x_mov_r64_r64(c, X_RAX, X_RDX); }
        /* 位与/或/异或: 操作数顺序无影响 (RAX=右, RCX=左) */
        else if (arith == 5) x_and_rax_rcx(c);
        else if (arith == 6) x_or_rax_rcx(c);
        else if (arith == 7) x_xor_rax_rcx(c);
        /* 移位: 需要 RAX=被移位数(左), CL=移位量(右)。当前 RAX=右, RCX=左, 先 xchg */
        else if (arith == 8) { x_xchg_rax_rcx(c); x_shl_rax_cl(c); }
        else if (arith == 9) { x_xchg_rax_rcx(c); x_sar_rax_cl(c); }
        else ng_emit_cmp(c, cc);
        /* int 为 32 位有符号: 算术结果须按结果类型截断, 与 C 回退 int 一致 */
        if (nc_type_bits(nc_expr_type(e)) == 32) x_ext32_rax(c);
        return 0;
    }
    case EXPR_UNARY:
        if (ng_expr(c, e->u.unary.operand, err, errsz)) return 1;
        if (nc_is_f64(nc_expr_type(e)) || nc_is_f64(e->u.unary.operand->value_type)) {
            if (!nc_is_f64(e->u.unary.operand->value_type)) x_int_to_double_bits(c);
            if (e->u.unary.op == TOK_NOT) {
                /* !x ⇔ x == 0.0 */
                x_movq_xmm_rax(c, 0);
                ncb_put8(&c->code, 0x66); ncb_put8(&c->code, 0x0F);
                ncb_put8(&c->code, 0x57); ncb_put8(&c->code, 0xC9); /* xorpd xmm1,xmm1 */
                x_ucomisd(c);
                x_fsetcc(c, 0);
            } else if (e->u.unary.op == TOK_BIT_NOT) {
                snprintf(err, errsz, "浮点数和 ~ 是两码事, 编译器小姐拒绝按位取反小数");
                return 1;
            } else {
                /* 翻转 IEEE754 符号位 */
                x_mov_r64_r64(c, X_RCX, X_RAX);
                x_mov_rax_imm64(c, 0x8000000000000000ull);
                ncb_put8(&c->code, 0x48); ncb_put8(&c->code, 0x31);
                ncb_put8(&c->code, 0xC8); /* xor rax, rcx */
            }
            return 0;
        }
        if (e->u.unary.op == TOK_NOT) { x_test_r64_r64(c, X_RAX, X_RAX); x_setcc(c, 0); x_movzx_rax_al(c); }
        else if (e->u.unary.op == TOK_BIT_NOT) x_not_rax(c);
        else x_neg_rax(c);
        if (nc_type_bits(nc_expr_type(e)) == 32) x_ext32_rax(c);
        return 0;
    case EXPR_CALL: {
        if (nc_is_builtin_method(e->u.call.name)) {
            /* M2S10: find 是 txt 参数, 需展开成 (a,alen,b,blen) 四槽,
             * 与 mh_str_concat 的装配同构; 返回 rax 即下标 (不是 MazStr)。 */
            if (strcmp(e->u.call.name, "__maz_method_find") == 0) {
                if (e->u.call.argc != 2) { snprintf(err, errsz, "find 要 2 个参数"); return 1; }
                if (ng_str_expr(c, e->u.call.args[0], err, errsz)) return 1;
                x_push(c, X_RAX); c->push_depth++;
                x_push(c, X_RDX); c->push_depth++;
                if (ng_str_expr(c, e->u.call.args[1], err, errsz)) return 1;
                x_mov_r64_r64(c, X_RCX, X_RDX);
                x_mov_r64_r64(c, X_RDX, X_RAX);
                x_pop(c, X_RSI); c->push_depth--;
                x_pop(c, X_RDI); c->push_depth--;
                ng_call_h(c, MH_IDX_STR_FIND);
                return 0;
            }
            int hidx = -1;
            if (strcmp(e->u.call.name, "__maz_method_push") == 0) hidx = MH_IDX_BOX_PUSH;
            else if (strcmp(e->u.call.name, "__maz_method_pop") == 0) hidx = MH_IDX_BOX_POP;
            else if (strcmp(e->u.call.name, "__maz_method_clear") == 0) hidx = MH_IDX_BOX_CLEAR;
            else if (strcmp(e->u.call.name, "__maz_method_sum") == 0) hidx = MH_IDX_BOX_SUM;
            else if (strcmp(e->u.call.name, "__maz_method_reverse") == 0) hidx = MH_IDX_BOX_REVERSE;
            if (ng_setup_args(c, e->u.call.args, e->u.call.argc, err, errsz)) return 1;
            ng_call_h(c, hidx);
            return 0;
        }
        int fi = -1;
        for (int i = 0; i < c->nfuncs; i++)
            if (strcmp(c->funcs[i].name, e->u.call.name) == 0) { fi = i; break; }
        if (fi < 0) { MAZ_SEM_BUG(err, errsz, "EXPR_CALL 查函数落空: %s", e->u.call.name); return 1; }
        Stmt *fs = c->funcs[fi].stmt;
        int nslots = c->funcs[fi].narg_slots;
        if (c->is_pe && nslots > 4) { snprintf(err, errsz, "Windows ABI 的传参窗口只有 4 个座位, 客满了 → 走 C 模式 (备选)"); return 1; }
        if (!c->is_pe && nslots > 6) { snprintf(err, errsz, "SysV ABI 的传参窗口只有 6 个座位, 客满了 → 走 C 模式 (备选)"); return 1; }
        /* 按形参槽展开: txt 占 2 槽 (ptr, len), 其余占 1 槽; 先全部求值压栈再逆序装入参数寄存器 */
        for (int i = 0; i < e->u.call.argc; i++) {
            VarType pt = (i < fs->u.func.param_count) ? fs->u.func.params[i].ts.type : TYPE_UNKNOWN;
            if (nc_is_strtype(pt)) {
                if (ng_str_expr(c, e->u.call.args[i], err, errsz)) return 1; /* rax=ptr, rdx=len */
                x_push(c, X_RAX); c->push_depth++;
                x_push(c, X_RDX); c->push_depth++;
            } else {
                if (ng_expr(c, e->u.call.args[i], err, errsz)) return 1;
                x_push(c, X_RAX); c->push_depth++;
            }
        }
        if (c->is_pe) {
            static const int wregs[4] = { X_RCX, X_RDX, X_R8, X_R9 };
            for (int i = nslots - 1; i >= 0; i--) { x_pop(c, wregs[i]); c->push_depth--; }
            ng_call_pad(c, 1);
            x_call_label(c, c->funcs[fi].label);
            ng_call_unpad(c, 1);
        } else {
            static const int lregs[6] = { X_RDI, X_RSI, X_RDX, X_RCX, X_R8, X_R9 };
            for (int i = nslots - 1; i >= 0; i--) { x_pop(c, lregs[i]); c->push_depth--; }
            ng_call_pad(c, 0);
            x_call_label(c, c->funcs[fi].label);
            ng_call_unpad(c, 0);
        }
        if (nc_type_bits(c->funcs[fi].stmt->u.func.ret_type.type) == 32) x_ext32_rax(c);
        return 0;
    }
    default:
        MAZ_SEM_BUG(err, errsz, "ng_expr 未覆盖的表达式类型");
        return 1;
    }
}

static int ng_out_item(NC *c, int kind, char *str, Expr *ex, char *err, int errsz) {
    if (kind == OUT_STRING) {
        int si = nc_add_string(c, str);
        if (si < 0) { snprintf(err, errsz, "字符串常量太多, 数据区的小纸条写不下了"); return 1; }
        x_mov_rax_imm64(c, c->strs[si].addr); x_mov_r64_r64(c, X_RDI, X_RAX);
        x_mov_r_imm32(c, X_RSI, c->strs[si].len);
    } else if (kind == OUT_NEXT) {
        x_mov_rax_imm64(c, c->nl_addr); x_mov_r64_r64(c, X_RDI, X_RAX);
        x_mov_r_imm32(c, X_RSI, 1);
    } else {
        if (ng_expr(c, ex, err, errsz)) return 1;
        x_mov_r64_r64(c, X_RDI, X_RAX);
    }
    x_call_label(c, c->helper_ps); /* 占位: 下面统一改为 helper_ps/helper_pi */
    return 0;
}

/* ==================================================================
 * P3: 原生 PE 外部运行时编排的代码生成
 * ------------------------------------------------------------------
 * 运行期核心在 maz_native_helpers_win.c 的 mh_foreign_* (kernel32 IAT, 无 CRT)。
 * 这里按 maz 类型把花括号内 out 链格式化成一行一值, 调用 spawn helper,
 * 再按 in 链顺序解析回填; next 为 no-op; 诊断走 helper_ps + ExitProcess。
 * ================================================================== */
static int ng_foreign_str(NC *c, const char *varname, const char *lit,
                          char *err, int errsz) {
    /* 结果: rax=ptr, rdx=len */
    if (varname) {
        int idx = nl_find_ex(c, varname, TYPE_TXT);
        if (idx < 0) {
            snprintf(err, errsz, "foreign 路径变量 '%s' 没登记 (作用域检查放水了)", varname);
            return 1;
        }
        x_mov_r64_rm64(c, X_RAX, X_RBP, c->locals[idx].off);
        x_mov_r64_rm64(c, X_RDX, X_RBP, c->locals[idx].off - 8);
    } else {
        int si = nc_add_string(c, lit ? lit : "");
        if (si < 0) { snprintf(err, errsz, "foreign 字符串常量太多, 数据区写不下了"); return 1; }
        x_mov_rax_imm64(c, c->strs[si].addr);
        x_mov_r_imm32_se(c, X_RDX, (int32_t)c->strs[si].len);
    }
    return 0;
}

/* 诊断文本写 stderr (rdi=ptr, rsi=len): 与 P2 的 maz_foreign_fail 一致,
 * 不混进 stdout 的值流; PE 走 GetStdHandle/WriteFile IAT, ELF 走裸 write(2)。 */
static void ng_foreign_eprint(NC *c) {
    if (!c->is_pe) {
        x_mov_r64_r64(c, X_RDX, X_RSI);  /* len */
        x_mov_r64_r64(c, X_RSI, X_RDI);  /* buf */
        x_mov_r_imm32_se(c, X_RDI, 2);   /* fd = stderr */
        x_mov_r_imm32_se(c, X_RAX, 1);   /* sys_write */
        ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, 0x05);
        return;
    }
    /* Win64 ABI: 调用前 rsp 16 字节对齐 + 32B shadow space + 第 5 参槽 */
    ng_call_pad(c, 0);
    x_sub_rsp(c, 48);
    x_mov_r_imm32_se(c, X_RCX, -12);     /* STD_ERROR_HANDLE */
    x_call_iat(c, NC_PE_IAT(PE_GetStdHandle));
    x_mov_r64_r64(c, X_RCX, X_RAX);
    x_mov_r64_r64(c, X_RDX, X_RDI);      /* rdi/rsi 在 Win64 是 callee-saved */
    x_mov_r64_r64(c, X_R8, X_RSI);
    x_mov_rax_imm64(c, c->written_addr);
    x_mov_r64_r64(c, X_R9, X_RAX);
    ncb_put8(&c->code, 0x48); ncb_put8(&c->code, 0xC7);
    ncb_put8(&c->code, 0x44); ncb_put8(&c->code, 0x24);
    ncb_put8(&c->code, 32); ncb_put32(&c->code, 0);
    x_call_iat(c, NC_PE_IAT(PE_WriteFile));
    x_add_rsp(c, 48);
    ng_call_unpad(c, 0);
}

/* 打一条 E码 + [行:列] 诊断并退出(1) (不返回):
 * PE 走 ExitProcess IAT, ELF 走 SYS_exit 裸 syscall, 都不链 CRT。 */
static void ng_foreign_diag_exit(NC *c, Stmt *s, int ecode, const char *what) {
    char buf[256];
    snprintf(buf, sizeof(buf), "编译器小姐[E%d][%d:%d]: %s\n",
             ecode, s->line, s->col, what);
    int si = nc_add_string(c, arena_strdup(&g_arena, buf));
    x_mov_rax_imm64(c, c->strs[si].addr);
    x_mov_r64_r64(c, X_RDI, X_RAX);
    x_mov_r_imm32_se(c, X_RSI, (int32_t)c->strs[si].len);
    ng_foreign_eprint(c);
    if (c->is_pe) {
        x_mov_r_imm32_se(c, X_RCX, 1);
        /* Win64 ABI: rsp 16 字节对齐 + 32B shadow space */
        ncb_put8(&c->code, 0x48); ncb_put8(&c->code, 0x83);
        ncb_put8(&c->code, 0xE4); ncb_put8(&c->code, 0xF0);
        x_sub_rsp(c, 32);
        x_call_iat(c, NC_PE_IAT(PE_ExitProcess));
    } else {
        x_mov_r_imm32_se(c, X_RDI, 1);
        x_mov_r_imm32_se(c, X_RAX, 60);  /* SYS_exit */
        ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, 0x05);
    }
}

/* 打印一条警告 (E1073), 不退出 */
static void ng_foreign_warn(NC *c, Stmt *s, int ecode, const char *what) {
    char buf[256];
    snprintf(buf, sizeof(buf), "编译器小姐[E%d][%d:%d]: %s\n",
             ecode, s->line, s->col, what);
    int si = nc_add_string(c, arena_strdup(&g_arena, buf));
    x_mov_rax_imm64(c, c->strs[si].addr);
    x_mov_r64_r64(c, X_RDI, X_RAX);
    x_mov_r_imm32_se(c, X_RSI, (int32_t)c->strs[si].len);
    ng_foreign_eprint(c);
}

static int ng_foreign_run(NC *c, Stmt *s, char *err, int errsz) {
    if (c->reject_goto) {
        snprintf(err, errsz, "外部运行时编排要 spawn 进程, WASM 沙箱装不下");
        return 1;
    }
    Stmt *body = s->u.run_block.body;
    Stmt *inner = (body && body->type == STMT_BLOCK) ? body->u.block.body : body;

    /* S8: builder 取代 acc = concat(acc, item) 的逐次复制 (O(n^2) → 摊销线性)。
     * 仍占 2 个栈槽以保持 push_depth 奇偶 (Win64 ng_call_pad 栈对齐契约):
     * [rsp]=占位, [rsp+8]=sb handle。 */
    ng_call_h(c, MH_IDX_SB_NEW);         /* rax = sb */
    x_mov_r64_r64(c, X_R12, X_RAX);     /* callee-saved: helper 调用后仍持有 sb */
    x_push(c, X_RAX); c->push_depth++;
    x_mov_r_imm32(c, X_RAX, 0);
    x_push(c, X_RAX); c->push_depth++;   /* 占位 */

    /* ---- 写侧: out 链每个值 item 各占一行; next 为 no-op ---- */
    for (Stmt *p = inner; p; p = p->next) {
        if (p->type != STMT_OUT) continue;
        for (int i = 0; i < p->u.io.count; i++) {
            IOItem *it = &p->u.io.items[i];
            if (it->kind == OUT_NEXT) continue;  /* 块内 no-op, 不占值行 */
            if (it->kind == OUT_STRING) {
                int si = nc_add_string(c, it->str);
                if (si < 0) { snprintf(err, errsz, "foreign 字符串常量太多"); return 1; }
                x_mov_rax_imm64(c, c->strs[si].addr);
                x_mov_r_imm32_se(c, X_RDX, (int32_t)c->strs[si].len);
            } else if (io_has_expr(it)) {
                Expr *ex = it->expr;
                if (nc_is_strtype(ex->value_type)) {
                    if (ng_str_expr(c, ex, err, errsz)) return 1;
                } else if (nc_is_f64(ex->value_type)) {
                    if (ng_expr(c, ex, err, errsz)) return 1;  /* xmm0 = double */
                    x_mov_rax_imm64(c, c->ftoa_buf_addr);
                    x_mov_r64_r64(c, X_RDI, X_RAX);
                    ng_call_h(c, MH_IDX_FTOA);                  /* rax = len */
                    x_mov_r64_r64(c, X_RDX, X_RAX);
                    x_mov_rax_imm64(c, c->ftoa_buf_addr);
                } else {
                    if (ng_expr(c, ex, err, errsz)) return 1;
                    if (nc_type_bits(ex->value_type) == 32) x_ext32_rax(c);
                    x_push(c, X_RAX); c->push_depth++;
                    x_mov_rax_imm64(c, c->itoa_buf_addr);
                    x_mov_r64_r64(c, X_RSI, X_RAX);
                    x_pop(c, X_RDI); c->push_depth--;
                    ng_call_h(c, MH_IDX_ITOA);                   /* rax=ptr, rdx=len */
                }
            } else continue;

            /* S8: sb.append(item) —— rdi=sb, rsi=iptr, rdx=ilen */
            x_mov_r64_r64(c, X_RCX, X_RDX);          /* 暂存 ilen */
            x_mov_r64_r64(c, X_RSI, X_RAX);          /* iptr */
            x_mov_r64_r64(c, X_RDI, X_R12);          /* sb (callee-saved r12) */
            x_mov_r64_r64(c, X_RDX, X_RCX);
            ng_call_h(c, MH_IDX_SB_APPEND);
            /* sb.append("\n"): 每个值一行 */
            x_mov_r64_r64(c, X_RDI, X_R12);
            int si = nc_add_string(c, "\n");
            x_mov_rax_imm64(c, c->strs[si].addr);
            x_mov_r64_r64(c, X_RSI, X_RAX);
            x_mov_r_imm32_se(c, X_RDX, 1);
            ng_call_h(c, MH_IDX_SB_APPEND);
        }
    }

    /* S8: 冻结 builder → MazStr (rax=ptr, rdx=len), 放回原 acc 栈布局 */
    x_pop(c, X_RAX); c->push_depth--;   /* 丢弃占位 */
    x_pop(c, X_RDI); c->push_depth--;   /* sb */
    ng_call_h(c, MH_IDX_SB_FINISH);
    x_push(c, X_RDX); c->push_depth++;   /* len */
    x_push(c, X_RAX); c->push_depth++;   /* ptr */

    /* ---- 六个参数: rdi=ip, rsi=ilen, rdx=sp, rcx=slen, r8=input, r9=inlen ---- */
    char alias_nm[256];
    snprintf(alias_nm, sizeof(alias_nm), "__maz_rt_%s", s->u.run_block.alias);
    int alias_local = nl_find_ex(c, alias_nm, TYPE_TXT);
    if (alias_local >= 0) {
        if (ng_foreign_str(c, alias_nm, NULL, err, errsz)) return 1;
    } else {
        int ai = runtime_alias_find_scoped(s->u.run_block.alias, NULL);
        if (ai < 0 || g_runtime_aliases[ai].is_var) {
            snprintf(err, errsz, "运行时别名 '%s' 未以字面量形式 set 过 (跨函数不可见)",
                     s->u.run_block.alias);
            return 1;
        }
        if (ng_foreign_str(c, NULL, g_runtime_aliases[ai].path, err, errsz)) return 1;
    }
    x_push(c, X_RDX); c->push_depth++;   /* ilen */
    x_push(c, X_RAX); c->push_depth++;   /* iptr */
    if (s->u.run_block.script_is_var) {
        if (ng_foreign_str(c, s->u.run_block.script_var, NULL, err, errsz)) return 1;
    } else {
        if (ng_foreign_str(c, NULL, s->u.run_block.script, err, errsz)) return 1;
    }
    x_push(c, X_RDX); c->push_depth++;   /* slen */
    x_push(c, X_RAX); c->push_depth++;   /* sptr */
    x_pop(c, X_RDX); c->push_depth--;    /* sptr */
    x_pop(c, X_RCX); c->push_depth--;    /* slen */
    x_pop(c, X_RDI); c->push_depth--;    /* iptr */
    x_pop(c, X_RSI); c->push_depth--;    /* ilen */
    x_pop(c, X_R8);  c->push_depth--;    /* input ptr */
    x_pop(c, X_R9);  c->push_depth--;    /* input len */
    ng_call_h(c, MH_IDX_FOREIGN_EXEC);

    /* 失败: rax==0; rdx 是 helper 给的细分错误码
     * (1 启动失败 / 2 超时 / 3 非零退出 / 4 运行期路径审计)。
     * 4 单独归 E1075 (§9 硬要求), 其余归 E1074 + 退出码 1。 */
    int exec_ok_l = nc_new_label(c), path_l = nc_new_label(c);
    x_test_r64_r64(c, X_RAX, X_RAX);
    x_jcc(c, 1, exec_ok_l);  /* ne */
    x_mov_r_imm32_se(c, X_RCX, 4);
    x_cmp_r64_r64(c, X_RDX, X_RCX);
    x_jcc(c, 0, path_l);     /* je: 路径审计失败 */
    ng_foreign_diag_exit(c, s, 1074, "外部运行时执行失败 / 子进程非零退出");
    nc_bind(c, path_l);
    ng_foreign_diag_exit(c, s, 1075, "解释器或脚本路径不存在 / 不可执行 / 含危险字符");
    nc_bind(c, exec_ok_l);

    /* ---- 读侧: in 链每个变量消费一行, 按类型回填。
     * E1072/E1071 的退出诊断发射成公共段 (每项只留一个 jmp), 否则长链会
     * 把代码段撑爆 0x3F00 上限而误回退 C。 ---- */
    int eof_diag_l = nc_new_label(c), parse_diag_l = nc_new_label(c);
    for (Stmt *p = inner; p; p = p->next) {
        if (p->type != STMT_IN) continue;
        for (int i = 0; i < p->u.io.count; i++) {
            IOItem *it = &p->u.io.items[i];
            if (it->kind != OUT_VAR) continue;
            int idx = nl_find_ex(c, it->str, it->ts.type);
            if (idx < 0) {
                snprintf(err, errsz, "foreign in 项 '%s' 没登记 (作用域检查放水了)", it->str);
                return 1;
            }
            VarType vt = c->locals[idx].type;
            int have_l = nc_new_label(c);
            ng_call_h(c, MH_IDX_FOREIGN_NEXT_LINE);   /* rax=ptr, rdx=len */
            x_test_r64_r64(c, X_RAX, X_RAX);
            x_jcc(c, 1, have_l);
            x_jmp(c, eof_diag_l);
            nc_bind(c, have_l);
            if (nc_is_strtype(vt)) {
                x_mov_rm64_r64(c, X_RBP, c->locals[idx].off, X_RAX);
                x_mov_rm64_r64(c, X_RBP, c->locals[idx].off - 8, X_RDX);
                continue;
            }
            x_mov_r64_r64(c, X_RDI, X_RAX);
            x_mov_r64_r64(c, X_RSI, X_RDX);
            int h = (vt == TYPE_DOUBLE) ? MH_IDX_FOREIGN_ATOD :
                    (vt == TYPE_CHAR) ? MH_IDX_FOREIGN_CHAR : MH_IDX_FOREIGN_ATOI;
            ng_call_h(c, h);   /* rax=值/位模式, rdx=1成功/0失败 */
            int parse_ok_l = nc_new_label(c);
            x_test_r64_r64(c, X_RDX, X_RDX);
            x_jcc(c, 1, parse_ok_l);
            x_jmp(c, parse_diag_l);
            nc_bind(c, parse_ok_l);
            nc_store_typed(c, c->locals[idx].off, vt);
        }
    }

    /* ---- 多余行: E1073 警告, 尾部忽略, 退出码仍 0 ---- */
    int warn_l = nc_new_label(c), done_l = nc_new_label(c);
    ng_call_h(c, MH_IDX_FOREIGN_NEXT_LINE);
    x_test_r64_r64(c, X_RAX, X_RAX);
    x_jcc(c, 1, warn_l);
    x_jmp(c, done_l);
    nc_bind(c, warn_l);
    ng_foreign_warn(c, s, 1073, "stdout 多余行, 尾部忽略");
    nc_bind(c, done_l);
    /* 公共诊断段 (正常路径已跳过) */
    int after_all_l = nc_new_label(c);
    x_jmp(c, after_all_l);
    nc_bind(c, eof_diag_l);
    ng_foreign_diag_exit(c, s, 1072, "stdout 行数不足");
    nc_bind(c, parse_diag_l);
    ng_foreign_diag_exit(c, s, 1071, "值解析失败");
    nc_bind(c, after_all_l);
    return 0;
}

static int ng_stmt(NC *c, Stmt *s, char *err, int errsz) {
    for (; s; s = s->next) {
        g_sem_diag_line = s->line > 0 ? s->line : 1;
        g_sem_diag_col  = s->col  > 0 ? s->col  : 1;
        if (!s) break;
        switch (s->type) {
        case STMT_CREATE:
            for (int i = 0; i < s->u.create.count; i++) {
                VarType vt = s->u.create.vars[i].ts.type;
                int idx;
                if (vt == TYPE_STRUCT) {
                    idx = nl_add_ex(c, s->u.create.vars[i].name, vt,
                                    nc_struct_slots(s->u.create.vars[i].ts.struct_name));
                    if (idx >= 0) c->locals[idx].struct_name = s->u.create.vars[i].ts.struct_name;
                } else if (vt == TYPE_BUF) {
                    idx = nl_add_buf(c, s->u.create.vars[i].name,
                                     s->u.create.vars[i].ts.buf_len);
                } else
                    idx = nl_add(c, s->u.create.vars[i].name, vt);
                if (idx < 0) { snprintf(err, errsz, "局部变量塞太多了, 栈帧表示已经爆仓"); return 1; }
                if (vt == TYPE_BUF) {
                    /* 初始化: 把 ceil(N/8) 个栈槽清零, 保证 NUL 结尾 */
                    int nsl = (c->locals[idx].buf_len + 7) / 8;
                    x_mov_r_imm32(c, X_RAX, 0);
                    for (int k = 0; k < nsl; k++)
                        x_mov_rm64_r64(c, X_RBP, c->locals[idx].off - 8 * k, X_RAX);
                } else if (vt == TYPE_BOX) {
                    ng_call_h(c, MH_IDX_BOX_CREATE);
                    x_mov_rm64_r64(c, X_RBP, c->locals[idx].off, X_RAX);
                } else if (nc_is_strtype(vt)) {
                    /* 空串: ptr 指向数据段只读字节, len=0 */
                    x_mov_rax_imm64(c, c->nl_addr);
                    x_mov_rm64_r64(c, X_RBP, c->locals[idx].off, X_RAX);
                    x_mov_r_imm32(c, X_RAX, 0);
                    x_mov_rm64_r64(c, X_RBP, c->locals[idx].off - 8, X_RAX);
                } else if (vt == TYPE_DOUBLE) {
                    x_mov_r_imm32(c, X_RAX, 0); /* 0.0 位模式 */
                    x_mov_rm64_r64(c, X_RBP, c->locals[idx].off, X_RAX);
                }
            }
            break;
        case STMT_LET_TRANSFORM: {
            /* §8: 值转换/拷贝 + 舍入策略。源槽值 → 变换 → 写目标槽。 */
            TypeSpec *sts = &s->u.let_transform.src_ts;
            TypeSpec *dts = &s->u.let_transform.dst_ts;
            int si = nl_find_ex(c, s->u.let_transform.src_name, sts->type);
            int di = nl_find_ex(c, s->u.let_transform.dst_name, dts->type);
            if (si < 0 || di < 0) {
                snprintf(err, errsz, "let 变换的槽未登记 (作用域检查放水了)");
                return 1;
            }
            VarType svt = c->locals[si].type, dvt = c->locals[di].type;
            if (nc_is_f64(svt) && !nc_is_f64(dvt)) {
                /* 浮点→整型: 调 mh_round(x, mode, N, d)。
                 * sysv_abi: x=xmm0, mode=rdi, N=rsi, d=rdx */
                nc_load_typed(c, c->locals[si].off, svt); /* 按源类型位宽加载, 避免高位残留 */ /* double 位模式 */
                x_movq_xmm_rax(c, 0);
                x_mov_r_imm32_se(c, X_RDI, s->u.let_transform.has_rule
                                 ? s->u.let_transform.cmp_kind : 0);
                x_mov_r_imm32_se(c, X_RSI, s->u.let_transform.frac_digits);
                x_mov_r_imm32_se(c, X_RDX, s->u.let_transform.digit);
                ng_call_h(c, MH_IDX_ROUND);
                if (s->u.let_transform.has_rule) {
                    /* 自定义进位路径 x>=0 ⇒ 结果必 >=0; 负数即 INT64_MIN 哨兵 → E1080 */
                    int bad = nc_new_label(c), ok = nc_new_label(c);
                    x_test_r64_r64(c, X_RAX, X_RAX);
                    x_jcc(c, 7, bad);              /* js bad */
                    x_jmp(c, ok);
                    nc_bind(c, bad);
                    ng_foreign_diag_exit(c, s, 1080, LET8_NEG_DIAG);
                    nc_bind(c, ok);
                }
            } else if (!nc_is_f64(svt) && nc_is_f64(dvt)) {
                /* 整数→浮点: 加宽, 无舍入 */
                nc_load_typed(c, c->locals[si].off, svt); /* 按源类型位宽加载, 避免高位残留 */
                x_cvtsi2sd_rax(c, 0);
                x_movq_rax_xmm(c, 0);
            } else if (!nc_is_f64(svt) && !nc_is_f64(dvt)) {
                /* 整数→整数: 拷贝 (按目标类型位宽截断) */
                nc_load_typed(c, c->locals[si].off, svt); /* 按源类型位宽加载, 避免高位残留 */
            } else {
                /* 浮点→浮点: 拷贝位模式 */
                nc_load_typed(c, c->locals[si].off, svt); /* 按源类型位宽加载, 避免高位残留 */
            }
            nc_store_typed(c, c->locals[di].off, dvt);
            break;
        }
        case STMT_ASSIGN: {
            /* P5: 先用同一类型键精确查, 避免同名不同型时误命中别人的槽 */
            VarType vt = s->u.assign.explicit_type.type;
            if (vt == TYPE_UNKNOWN && s->u.assign.value) vt = s->u.assign.value->value_type;
            int idx = nl_find_ex(c, s->u.assign.name, vt);
            if (idx < 0) {
                idx = nl_add(c, s->u.assign.name, vt);
                if (idx < 0) { snprintf(err, errsz, "局部变量塞太多了, 栈帧表示已经爆仓"); return 1; }
            }
            Expr *val = s->u.assign.value;
            /* 字符串变量赋值: 存 ptr 和 len 到两个槽 */
            if (nc_is_strtype(c->locals[idx].type)) {
                if (ng_str_expr(c, val, err, errsz)) return 1;
                x_mov_rm64_r64(c, X_RBP, c->locals[idx].off, X_RAX);       /* ptr */
                x_mov_rm64_r64(c, X_RBP, c->locals[idx].off - 8, X_RDX);   /* len */
                break;
            }
            if (ng_expr(c, val, err, errsz)) return 1;
            /* 整数赋给 double 变量: 转成 IEEE754 位模式 */
            if (nc_is_f64(c->locals[idx].type) && val && !nc_is_f64(val->value_type) &&
                !(val->type == EXPR_NUMBER && !val->u.num.is_int))
                x_int_to_double_bits(c);
            /* 按变量声明位宽截断存储 */
            nc_store_typed(c, c->locals[idx].off, c->locals[idx].type);
            break;
        }
        case STMT_INDEX_ASSIGN: {
            int idx = nl_find(c, s->u.index_assign.name);
            if (idx < 0) { snprintf(err, errsz, "变量 '%s' 未登记 (索引赋值找不到人)", s->u.index_assign.name); return 1; }
            VarType vt = c->locals[idx].type;
            if (vt == TYPE_BOX) {
                /* mh_box_set(box, idx, val) */
                if (ng_expr(c, s->u.index_assign.index, err, errsz)) return 1;
                x_push(c, X_RAX); c->push_depth++;
                if (ng_expr(c, s->u.index_assign.value, err, errsz)) return 1;
                x_mov_r64_r64(c, X_RDX, X_RAX);
                x_pop(c, X_RSI); c->push_depth--;
                x_mov_r64_rm64(c, X_RDI, X_RBP, c->locals[idx].off);
                ng_call_h(c, MH_IDX_BOX_SET);
            } else if (vt == TYPE_BUF) {
                /* buf 下标赋值: rax = &buf[0] + idx, 写低 8 位 */
                if (ng_expr(c, s->u.index_assign.index, err, errsz)) return 1;
                x_push(c, X_RAX); c->push_depth++;
                if (ng_expr(c, s->u.index_assign.value, err, errsz)) return 1;
                x_push(c, X_RAX); c->push_depth++;
                x_lea_rax_rbp(c, c->locals[idx].off);
                x_pop(c, X_RDX); c->push_depth--;   /* value */
                x_pop(c, X_RCX); c->push_depth--;   /* index */
                x_add_r64_r64(c, X_RAX, X_RCX);
                x_mov_r64_r64(c, X_RDI, X_RAX);
                x_store_to_rdi(c, 8);
            } else if (nc_is_strtype(vt)) {
                /* mh_str_set_at(ptr, len, idx, ch) → 新 [ptr,len] 存回两槽 */
                x_mov_r64_rm64(c, X_RDI, X_RBP, c->locals[idx].off);
                x_mov_r64_rm64(c, X_RSI, X_RBP, c->locals[idx].off - 8);
                x_push(c, X_RDI); c->push_depth++;
                x_push(c, X_RSI); c->push_depth++;
                if (ng_expr(c, s->u.index_assign.index, err, errsz)) return 1;
                x_mov_r64_r64(c, X_RDX, X_RAX);
                if (ng_expr(c, s->u.index_assign.value, err, errsz)) return 1;
                x_mov_r64_r64(c, X_RCX, X_RAX);
                x_pop(c, X_RSI); c->push_depth--;
                x_pop(c, X_RDI); c->push_depth--;
                ng_call_h(c, MH_IDX_STR_SET_AT);
                x_mov_rm64_r64(c, X_RBP, c->locals[idx].off, X_RAX);
                x_mov_rm64_r64(c, X_RBP, c->locals[idx].off - 8, X_RDX);
            } else {
                snprintf(err, errsz, "这个类型不支持下标赋值 (编译器小姐耸了耸肩)");
                return 1;
            }
            break;
        }
        case STMT_DEREF_ASSIGN: {
            /* *(type)(ptr) <== val */
            if (ng_expr(c, s->u.deref_assign.ptr, err, errsz)) return 1;
            x_push(c, X_RAX); c->push_depth++;
            if (ng_expr(c, s->u.deref_assign.value, err, errsz)) return 1;
            x_mov_r64_r64(c, X_RDX, X_RAX);
            x_pop(c, X_RDI); c->push_depth--;
            VarType base = s->u.deref_assign.explicit_base;
            if (base == TYPE_UNKNOWN || base == 0) base = s->u.deref_assign.ptr->ptr_base;
            if (base == TYPE_UNKNOWN || base == 0) base = TYPE_INT;
            x_store_to_rdi(c, nc_type_bits(base));
            break;
        }
        case STMT_FIELD_ASSIGN: {
            int idx = nl_find(c, s->u.field_assign.base);
            if (idx < 0) { snprintf(err, errsz, "变量 '%s' 未登记 (字段赋值找不到人)", s->u.field_assign.base); return 1; }
            int32_t foff; VarType fty;
            if (nc_field_offset(c, idx, s->u.field_assign.field, &foff, &fty) < 0) {
                snprintf(err, errsz, "结构体里找不到字段 '%s'", s->u.field_assign.field); return 1;
            }
            if (ng_expr(c, s->u.field_assign.value, err, errsz)) return 1;
            /* double 字段: 整数值需转 IEEE754 位模式 */
            if (nc_is_f64(fty) && s->u.field_assign.value &&
                !nc_is_f64(s->u.field_assign.value->value_type) &&
                !(s->u.field_assign.value->type == EXPR_NUMBER && !s->u.field_assign.value->u.num.is_int))
                x_int_to_double_bits(c);
            nc_store_typed(c, foff, fty);
            break;
        }
        case STMT_RETURN:
            if (s->u.ret.value) {
                if (ng_expr(c, s->u.ret.value, err, errsz)) return 1;
                if (nc_type_bits(c->cur_ret_type) == 32) x_ext32_rax(c);
            }
            else x_mov_r_imm32(c, X_RAX, 0);
            x_ret_like(c);
            break;
        case STMT_OUT: {
            for (int i = 0; i < s->u.io.count; i++) {
                int kind = s->u.io.items[i].kind;
                if (kind == OUT_STRING) {
                    int si = nc_add_string(c, s->u.io.items[i].str);
                    if (si < 0) { snprintf(err, errsz, "字符串常量太多, 数据区的小纸条写不下了"); return 1; }
                    x_mov_rax_imm64(c, c->strs[si].addr); x_mov_r64_r64(c, X_RDI, X_RAX);
                    x_mov_r_imm32(c, X_RSI, c->strs[si].len);
                } else if (kind == OUT_NEXT) {
                    x_mov_rax_imm64(c, c->nl_addr); x_mov_r64_r64(c, X_RDI, X_RAX);
                    x_mov_r_imm32(c, X_RSI, 1);
                } else {
                    Expr *oe = s->u.io.items[i].expr;
                    /* buf 整体输出: 扫描到 NUL 或容量, 再 print_str(ptr, len) */
                    if (oe && oe->value_type == TYPE_BUF) {
                        if (oe->type != EXPR_IDENT) {
                            snprintf(err, errsz, "buf 整体输出只支持直接变量引用"); return 1;
                        }
                        int bi = nl_find_ident(c, oe);
                        if (bi < 0 || c->locals[bi].type != TYPE_BUF) {
                            snprintf(err, errsz, "buf 变量未登记 (作用域检查放水了)"); return 1;
                        }
                        int bl = c->locals[bi].buf_len;
                        x_lea_rax_rbp(c, c->locals[bi].off);
                        x_mov_r64_r64(c, X_RDI, X_RAX);   /* rdi = base */
                        x_mov_r_imm32(c, X_RCX, 0);       /* i = 0 */
                        int lp = nc_new_label(c), dn = nc_new_label(c);
                        nc_bind(c, lp);
                        x_mov_r_imm32(c, X_RAX, bl);
                        x_cmp_r64_r64(c, X_RCX, X_RAX);
                        x_jcc(c, 5, dn);                  /* i >= cap → done */
                        x_movzx_eax_byte_rdi_rcx(c);
                        x_test_r64_r64(c, X_RAX, X_RAX);
                        x_jcc(c, 0, dn);                  /* 遇 NUL → done */
                        x_mov_r_imm32(c, X_RAX, 1);
                        x_add_r64_r64(c, X_RCX, X_RAX);
                        x_jmp(c, lp);
                        nc_bind(c, dn);
                        x_mov_r64_r64(c, X_RSI, X_RCX);   /* len */
                        x_call_label(c, c->helper_ps);
                        continue;
                    }
                    /* 字符串值输出: 变量 / 字面量 / 拼接 → print_str */
                    if (oe && (nc_is_strtype(oe->value_type) || oe->type == EXPR_STRING)) {
                        if (ng_str_expr(c, oe, err, errsz)) return 1;
                        x_mov_r64_r64(c, X_RDI, X_RAX);
                        x_mov_r64_r64(c, X_RSI, X_RDX);
                        x_call_label(c, c->helper_ps);
                        continue;
                    }
                    /* 浮点输出: mh_ftoa(xmm0, buf) → print_str */
                    if (oe && (nc_is_f64(oe->value_type) ||
                               (oe->type == EXPR_NUMBER && !oe->u.num.is_int))) {
                        if (ng_expr(c, oe, err, errsz)) return 1;
                        x_movq_xmm_rax(c, 0);
                        x_mov_rax_imm64(c, c->ftoa_buf_addr);
                        x_mov_r64_r64(c, X_RDI, X_RAX);
                        ng_call_h(c, MH_IDX_FTOA);
                        x_push(c, X_RAX); c->push_depth++; /* len */
                        x_mov_rax_imm64(c, c->ftoa_buf_addr);
                        x_mov_r64_r64(c, X_RDI, X_RAX);
                        x_pop(c, X_RSI); c->push_depth--;
                        x_call_label(c, c->helper_ps);
                        continue;
                    }
                    if (ng_expr(c, oe, err, errsz)) return 1;
                    /* int 是 32 位: 直接输出表达式也要截断, 与 C 回退 maz_print_int(int) 一致 */
                    if (oe && nc_type_bits(oe->value_type) == 32) x_ext32_rax(c);
                    x_mov_r64_r64(c, X_RDI, X_RAX);
                }
                x_call_label(c, io_has_expr(&s->u.io.items[i]) ? c->helper_pi : c->helper_ps);
            }
            break;
        }
        case STMT_IN: {
            /* P0.5 长链: 每个 <== 项各读一次, 按类型选 scan_str/scan_int */
            for (int i = 0; i < s->u.io.count; i++) {
                IOItem *it = &s->u.io.items[i];
                if (it->kind != OUT_VAR) continue;
                int idx = nl_find_ex(c, it->str, it->ts.type);
                VarType vt = idx >= 0 ? c->locals[idx].type :
                             (it->ts.type != TYPE_UNKNOWN ? it->ts.type : TYPE_TXT);
                if (idx < 0) {
                    idx = nl_add(c, it->str, vt);
                    if (idx < 0) { snprintf(err, errsz, "局部变量塞太多了, 栈帧表示已经爆仓"); return 1; }
                }
                if (nc_is_strtype(vt)) {
                    ng_call_h(c, MH_IDX_SCAN_STR); /* rax=ptr, rdx=len */
                    x_mov_rm64_r64(c, X_RBP, c->locals[idx].off, X_RAX);
                    x_mov_rm64_r64(c, X_RBP, c->locals[idx].off - 8, X_RDX);
                } else {
                    ng_call_h(c, MH_IDX_SCAN_INT); /* rax=int64 */
                    x_mov_rm64_r64(c, X_RBP, c->locals[idx].off, X_RAX);
                }
            }
            break;
        }
        case STMT_HTTPS_GET:
        case STMT_HTTPS_POST: {
            /* 前端 E1087 已保证恰好一个 txt 变量项; 调用 mh_https 后回填槽。
             * rdi=url_ptr, rsi=url_len, rdx=is_post; 返回 MazStr (rax=ptr,rdx=len)。 */
            int si = nc_add_string(c, s->u.io.arg);
            if (si < 0) { snprintf(err, errsz, "字符串常量太多, 数据区的小纸条写不下了"); return 1; }
            x_mov_rax_imm64(c, c->strs[si].addr); x_mov_r64_r64(c, X_RDI, X_RAX);
            x_mov_r_imm32(c, X_RSI, c->strs[si].len);
            x_mov_r_imm32(c, X_RDX, s->type == STMT_HTTPS_POST ? 1 : 0);
            ng_call_h(c, MH_IDX_HTTPS);
            IOItem *it = &s->u.io.items[0];
            int idx = nl_find_ex(c, it->str, TYPE_TXT);
            if (idx < 0) {
                snprintf(err, errsz, "https 回流变量 '%s' 没登记 (作用域检查放水了)", it->str);
                return 1;
            }
            x_mov_rm64_r64(c, X_RBP, c->locals[idx].off, X_RAX);
            x_mov_rm64_r64(c, X_RBP, c->locals[idx].off - 8, X_RDX);
            break;
        }
        case STMT_READFILE: {
            /* P0.5 长链语义: 同一份读入内容依次赋给链上每个变量 */
            int si = nc_add_string(c, s->u.io.arg);
            if (si < 0) { snprintf(err, errsz, "字符串常量太多, 数据区的小纸条写不下了"); return 1; }
            x_mov_rax_imm64(c, c->strs[si].addr); x_mov_r64_r64(c, X_RDI, X_RAX);
            x_mov_r_imm32(c, X_RSI, c->strs[si].len);
            ng_call_h(c, MH_IDX_READFILE); /* rax=ptr, rdx=len */
            /* 结果在 rax(ptr)/rdx(len); 逐项写槽时先推后取, 保持栈平衡 */
            for (int i = 0; i < s->u.io.count; i++) {
                IOItem *it = &s->u.io.items[i];
                if (it->kind != OUT_VAR) continue;
                int idx = nl_find_ex(c, it->str, it->ts.type);
                if (idx < 0) {
                    VarType nt = it->ts.type != TYPE_UNKNOWN ? it->ts.type : TYPE_TXT;
                    idx = nl_add(c, it->str, nt);
                    if (idx < 0) { snprintf(err, errsz, "局部变量塞太多了, 栈帧表示已经爆仓"); return 1; }
                }
                if (nc_is_strtype(c->locals[idx].type)) {
                    x_mov_rm64_r64(c, X_RBP, c->locals[idx].off, X_RAX);
                    x_mov_rm64_r64(c, X_RBP, c->locals[idx].off - 8, X_RDX);
                } else {
                    x_mov_rm64_r64(c, X_RBP, c->locals[idx].off, X_RAX);
                }
            }
            break;
        }
        case STMT_WRITEFILE: {
            int si = nc_add_string(c, s->u.io.arg);
            if (si < 0) { snprintf(err, errsz, "字符串常量太多, 数据区的小纸条写不下了"); return 1; }
            /* 链首: mh_writefile(path, plen, 0, (uint64_t)-1) 只截断/创建文件 */
            x_mov_rax_imm64(c, c->strs[si].addr); x_mov_r64_r64(c, X_RDI, X_RAX);
            x_mov_r_imm32(c, X_RSI, c->strs[si].len);
            x_mov_r_imm32(c, X_RDX, 0);
            x_mov_rax_imm64(c, ~(uint64_t)0); x_mov_r64_r64(c, X_RCX, X_RAX);
            ng_call_h(c, MH_IDX_WRITEFILE);
            /* 逐项追加写: 与 out 链语义一致 (next 写换行, 字符串/表达式照旧) */
            for (int i = 0; i < s->u.io.count; i++) {
                IOItem *it = &s->u.io.items[i];
                x_mov_rax_imm64(c, c->strs[si].addr);
                x_push(c, X_RAX); c->push_depth++; /* [rsp+8] = path ptr */
                x_mov_r_imm32(c, X_RAX, c->strs[si].len);
                x_push(c, X_RAX); c->push_depth++; /* [rsp]   = path len */
                if (it->kind == OUT_NEXT) {
                    x_mov_rax_imm64(c, c->nl_addr);
                    x_mov_r_imm32(c, X_RDX, 1);
                } else if (it->kind == OUT_STRING) {
                    int si2 = nc_add_string(c, it->str);
                    if (si2 < 0) { snprintf(err, errsz, "字符串常量太多, 数据区的小纸条写不下了"); return 1; }
                    x_mov_rax_imm64(c, c->strs[si2].addr);
                    x_mov_r_imm32(c, X_RDX, c->strs[si2].len);
                } else {
                    if (!io_has_expr(it)) continue;
                    Expr *ve = it->expr;
                    VarType vt = ve ? ve->value_type : TYPE_UNKNOWN;
                    if (ve && (nc_is_strtype(vt) || ve->type == EXPR_STRING)) {
                        if (ng_str_expr(c, ve, err, errsz)) return 1; /* rax=ptr, rdx=len */
                    } else if (ve && (nc_is_f64(vt) || (ve->type == EXPR_NUMBER && !ve->u.num.is_int))) {
                        if (ng_expr(c, ve, err, errsz)) return 1;
                        x_movq_xmm_rax(c, 0);
                        x_mov_rax_imm64(c, c->ftoa_buf_addr);
                        x_mov_r64_r64(c, X_RDI, X_RAX);
                        ng_call_h(c, MH_IDX_FTOA);
                        x_mov_r64_r64(c, X_RDX, X_RAX); /* len */
                        x_mov_rax_imm64(c, c->ftoa_buf_addr); /* ptr */
                    } else {
                        if (ng_expr(c, ve, err, errsz)) return 1;
                        x_push(c, X_RAX); c->push_depth++; /* 暂存整数值 */
                        x_mov_rax_imm64(c, c->itoa_buf_addr);
                        x_mov_r64_r64(c, X_RSI, X_RAX);
                        x_pop(c, X_RDI); c->push_depth--;
                        ng_call_h(c, MH_IDX_ITOA); /* rax=ptr, rdx=len */
                    }
                }
                /* 栈: [rsp]=path_len, [rsp+8]=path_ptr; rdi=path, rsi=plen, rdx=val, rcx=vlen */
                x_push(c, X_RDX); c->push_depth++; /* vlen */
                x_push(c, X_RAX); c->push_depth++; /* val ptr */
                x_pop(c, X_RDI); c->push_depth--;  /* rdi = val ptr */
                x_pop(c, X_RCX); c->push_depth--;  /* rcx = vlen */
                x_pop(c, X_RSI); c->push_depth--;  /* rsi = path len */
                x_pop(c, X_R8);  c->push_depth--;  /* r8  = path ptr */
                x_mov_r64_r64(c, X_RDX, X_RDI);    /* rdx = val ptr */
                x_mov_r64_r64(c, X_RDI, X_R8);     /* rdi = path ptr */
                ng_call_h(c, MH_IDX_WRITEFILE);
            }
            break;
        }
        case STMT_IF: {
            int else_l = nc_new_label(c), end_l = nc_new_label(c);
            if (ng_expr(c, s->u.iff.cond, err, errsz)) return 1;
            x_test_r64_r64(c, X_RAX, X_RAX);
            if (s->u.iff.else_body) x_jcc(c, 0, else_l);
            else x_jcc(c, 0, end_l);
            if (ng_stmt(c, s->u.iff.body, err, errsz)) return 1;
            if (s->u.iff.else_body) {
                x_jmp(c, end_l);
                nc_bind(c, else_l);
                if (ng_stmt(c, s->u.iff.else_body, err, errsz)) return 1;
            }
            nc_bind(c, end_l);
            break;
        }
        case STMT_WHILE: {
            int top = nc_new_label(c), cont = nc_new_label(c), brk = nc_new_label(c);
            nc_bind(c, top);
            if (ng_expr(c, s->u.whil.cond, err, errsz)) return 1;
            x_test_r64_r64(c, X_RAX, X_RAX);
            x_jcc(c, 0, brk);
            if (c->loop_depth >= NC_MAX_LOOPDEPTH) { snprintf(err, errsz, "循环套循环套循环... 编译器小姐已经晕头转向"); return 1; }
            c->break_stack[c->loop_depth] = brk; c->cont_stack[c->loop_depth] = cont; c->loop_depth++;
            if (ng_stmt(c, s->u.whil.body, err, errsz)) return 1;
            c->loop_depth--;
            nc_bind(c, cont);
            x_jmp(c, top);
            nc_bind(c, brk);
            break;
        }
        case STMT_FOR: {
            int top = nc_new_label(c), cont = nc_new_label(c), brk = nc_new_label(c);
            if (s->u.forr.init && ng_stmt(c, s->u.forr.init, err, errsz)) return 1;
            nc_bind(c, top);
            if (s->u.forr.cond) {
                if (ng_expr(c, s->u.forr.cond, err, errsz)) return 1;
                x_test_r64_r64(c, X_RAX, X_RAX);
                x_jcc(c, 0, brk);
            }
            if (c->loop_depth >= NC_MAX_LOOPDEPTH) { snprintf(err, errsz, "循环套循环套循环... 编译器小姐已经晕头转向"); return 1; }
            c->break_stack[c->loop_depth] = brk; c->cont_stack[c->loop_depth] = cont; c->loop_depth++;
            if (ng_stmt(c, s->u.forr.body, err, errsz)) return 1;
            c->loop_depth--;
            nc_bind(c, cont);
            if (s->u.forr.step && ng_stmt(c, s->u.forr.step, err, errsz)) return 1;
            x_jmp(c, top);
            nc_bind(c, brk);
            break;
        }
        case STMT_BREAK:
            if (c->loop_depth <= 0) { snprintf(err, errsz, "break 在循环外流浪, 它不属于任何循环"); return 1; }
            x_jmp(c, c->break_stack[c->loop_depth - 1]);
            break;
        case STMT_CONTINUE:
            if (c->loop_depth <= 0) { snprintf(err, errsz, "continue 在循环外瞎逛, 编译器小姐认不出它"); return 1; }
            x_jmp(c, c->cont_stack[c->loop_depth - 1]);
            break;
        case STMT_GOTO: case STMT_LABEL: {
            int lbl = -1;
            for (int i = 0; i < c->ngoto; i++)
                if (strcmp(c->goto_labels[i].name, s->u.jump.name) == 0) { lbl = c->goto_labels[i].label; break; }
            if (lbl < 0) {
                lbl = nc_new_label(c);
                c->goto_labels[c->ngoto].name = s->u.jump.name;
                c->goto_labels[c->ngoto].label = lbl;
                c->ngoto++;
            }
            if (s->type == STMT_GOTO) x_jmp(c, lbl);
            else nc_bind(c, lbl);
            break;
        }
        case STMT_EXPR:
            if (ng_expr(c, s->u.expr.expr, err, errsz)) return 1;
            break;
        case STMT_BLOCK:
            if (ng_stmt(c, s->u.block.body, err, errsz)) return 1;
            break;
        case STMT_SET_RUNTIME:
            /* §9: 变量形式发射函数内隐藏槽 (native 等价的"隐藏 C 变量"),
             * 因此别名跨函数不可见; 字面量形式仍走编译期全局表, 无目标代码。 */
            if (s->u.set_runtime.path_is_var) {
                char nm[256];
                snprintf(nm, sizeof(nm), "__maz_rt_%s", s->u.set_runtime.alias);
                int dst = nl_find_ex(c, nm, TYPE_TXT);
                if (dst < 0) {
                    dst = nl_add(c, arena_strdup(&g_arena, nm), TYPE_TXT);
                    if (dst < 0) { snprintf(err, errsz, "foreign 别名局部槽塞不下"); return 1; }
                }
                int src = nl_find_ex(c, s->u.set_runtime.path_var, TYPE_TXT);
                if (src < 0) {
                    snprintf(err, errsz, "foreign 路径变量 '%s' 没登记",
                             s->u.set_runtime.path_var);
                    return 1;
                }
                x_mov_r64_rm64(c, X_RAX, X_RBP, c->locals[src].off);
                x_mov_r64_rm64(c, X_RDX, X_RBP, c->locals[src].off - 8);
                x_mov_rm64_r64(c, X_RBP, c->locals[dst].off, X_RAX);
                x_mov_rm64_r64(c, X_RBP, c->locals[dst].off - 8, X_RDX);
            }
            break;
        case STMT_RUN_BLOCK:
            /* P3/P4: PE 走 kernel32 IAT, ELF 走裸 syscall, 都不链 CRT */
            if (ng_foreign_run(c, s, err, errsz)) return 1;
            break;
        default:
            MAZ_SEM_BUG(err, errsz, "语句生成 switch 未覆盖的语句类型");
            return 1;
        }
    }
    return 0;
}

/* 序言 + 参数存储 + 体 + 默认结尾; 返回帧大小占位位置 */
static void ng_prologue(NC *c, size_t *sub_pos) {
    x_push(c, X_RBP); x_mov_r64_r64(c, X_RBP, X_RSP);
    *sub_pos = c->code.len;
    ncb_put8(&c->code, 0x48); ncb_put8(&c->code, 0x81); ncb_put8(&c->code, 0xEC); ncb_put32(&c->code, 0);
}

/* ========== 运行时辅助 (机器码内嵌 print_i64 / print_str) ========== */
static void nc_emit_helpers(NC *c) {
    c->helper_pi = nc_new_label(c);
    c->helper_ps = nc_new_label(c);
    /* 嵌入预编译运行时 helper (堆/box/字符串/dtoa), 零外部依赖 */
    c->helper_base = nc_new_label(c);
    nc_bind(c, c->helper_base);
    size_t hbase_pos = c->code.len;
    /* PE 的 Win32 helper blob 必须从代码段偏移 0 起发射: 其 IAT 调用的重定位
     * 按 NC_PE_CODE_ADDR 静态算好, 偏移错了 IAT 地址就会错位 */
    const unsigned char *hcode = c->is_pe ? maz_helper_win_code : maz_helper_code;
    const uint32_t *hoffs = c->is_pe ? maz_helper_win_offs : maz_helper_offs;
    size_t hsize = c->is_pe ? MAZ_HELPER_WIN_CODE_SIZE : MAZ_HELPER_CODE_SIZE;
    ncb_write(&c->code, hcode, hsize);
    /* S7: 扩展档把 blob 搬到 RVA NC_EXT_CODE_RVA, 而 blob 内对 PE IAT 槽位的
     * REL32 是按 NC_PE_CODE_ADDR 静态算好的, 这里按实际代码基址重算一遍。 */
    if (c->is_pe && c->code_addr != NC_PE_CODE_ADDR) {
        for (int i = 0; i < MAZ_HELPER_WIN_IAT_PATCH_COUNT; i++) {
            size_t p = hbase_pos + maz_helper_win_iat_patch_offs[i];
            uint64_t tgt = NC_IMAGE_BASE + NC_PE_IAT_RVA
                           + (uint64_t)maz_helper_win_iat_patch_idx[i] * 8;
            int64_t rel = (int64_t)tgt - (int64_t)(c->code_addr + p + 4);
            ncb_fix32(&c->code, p, (uint32_t)rel);
        }
    }
    /* 两侧 ORDER 必须严格等长, 否则 h_fn 索引契约会错位 (C99 编译期断言) */
    typedef char maz_helper_order_len_check[(MAZ_HELPER_WIN_COUNT == MH_COUNT) ? 1 : -1];
    (void)sizeof(maz_helper_order_len_check);
    int nh = c->is_pe ? MAZ_HELPER_WIN_COUNT : MH_COUNT;
    for (int i = 0; i < nh; i++) {
        c->h_fn[i] = nc_new_label(c);
        nc_bind_at(c, c->h_fn[i], hbase_pos + hoffs[i]);
    }

    /* ---- print_i64 (rdi = 值) ---- */
    nc_bind(c, c->helper_pi);
    x_push(c, X_RBP); x_mov_r64_r64(c, X_RBP, X_RSP);
    x_push(c, X_RBX); x_push(c, X_R12); x_push(c, X_R13);
    x_mov_rax_imm64(c, c->itoa_buf_addr + 40); x_mov_r64_r64(c, X_R13, X_RAX); /* r13 = buf end */
    x_mov_r_imm32_se(c, X_R12, 10);                                            /* r12 = 10 */
    /* rbx = 0: 负数标志 */
    ncb_put8(&c->code, 0x48); ncb_put8(&c->code, 0x31); ncb_put8(&c->code, 0xDB);
    x_mov_r64_r64(c, X_RAX, X_RDI);
    x_test_r64_r64(c, X_RAX, X_RAX);
    {
        int pos_l = nc_new_label(c);
        x_jcc(c, 6, pos_l); /* jns */
        /* 负数: 记标志 + 取绝对值 (负号在数字生成后写, 保证顺序正确) */
        x_mov_r_imm32_se(c, X_RBX, 1);
        x_neg_rax(c);
        nc_bind(c, pos_l);
    }
    {
        int loop_l = nc_new_label(c);
        nc_bind(c, loop_l);
        /* dec r13 */
        ncb_put8(&c->code, 0x49); ncb_put8(&c->code, 0xFF); ncb_put8(&c->code, 0xCD);
        /* xor edx, edx */
        ncb_put8(&c->code, 0x48); ncb_put8(&c->code, 0x31); ncb_put8(&c->code, 0xD2);
        x_idiv_r(c, X_R12);
        /* add dl, '0' */
        ncb_put8(&c->code, 0x80); ncb_put8(&c->code, 0xC2); ncb_put8(&c->code, '0');
        /* mov [r13], dl : 41 88 55 00 */
        ncb_put8(&c->code, 0x41); ncb_put8(&c->code, 0x88); ncb_put8(&c->code, 0x55); ncb_put8(&c->code, 0x00);
        x_test_r64_r64(c, X_RAX, X_RAX);
        x_jcc(c, 1, loop_l); /* jnz */
    }
    {
        /* 负号: dec r13; mov byte [r13], '-' (跳过正数) */
        int neg_l = nc_new_label(c), done_l = nc_new_label(c);
        x_test_r64_r64(c, X_RBX, X_RBX);
        x_jcc(c, 0, done_l); /* je done */
        ncb_put8(&c->code, 0x49); ncb_put8(&c->code, 0xFF); ncb_put8(&c->code, 0xCD); /* dec r13 */
        x_mov_byte_rm(c, X_R13, 0, '-');
        x_jmp(c, neg_l);
        nc_bind(c, done_l);
        nc_bind(c, neg_l);
    }
    if (!c->is_pe) {
        /* write(1, r13, bufend - r13) */
        x_mov_r64_r64(c, X_RSI, X_R13); /* rsi = buf (数字起始) */
        x_mov_rax_imm64(c, c->itoa_buf_addr + 40); x_mov_r64_r64(c, X_RDX, X_RAX);
        x_sub_r64_r64(c, X_RDX, X_RSI);
        x_mov_r_imm32_se(c, X_RDI, 1);  /* fd = stdout */
        x_mov_r_imm32_se(c, X_RAX, 1);  /* sys_write */
        ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, 0x05);
    } else {
        /* Win64 ABI: helper_pi 有 4 次 push (rbp/rbx/r12/r13), 预留 48
         * (32B shadow + 8B 第 5 参槽 + 8B 补齐) 使 API 调用点 rsp ≡ 0。
         * helper_ps 只有 1 次 push, 需 56; 两者差 3 次 push = 24B (≡8 mod 16),
         * 用同一个预留值必然有一个错位 (P5 用 IAT 桩实跑暴露)。 */
        x_sub_rsp(c, 48);
        x_mov_r_imm32_se(c, X_RCX, -11);
        x_call_iat(c, NC_PE_IAT(PE_GetStdHandle)); /* GetStdHandle */
        x_mov_r64_r64(c, X_RCX, X_RAX);
        x_mov_r64_r64(c, X_RDX, X_R13);
        x_mov_rax_imm64(c, c->itoa_buf_addr + 40); x_mov_r64_r64(c, X_R8, X_RAX);
        x_sub_r64_r64(c, X_R8, X_RDX);
        x_mov_rax_imm64(c, c->written_addr); x_mov_r64_r64(c, X_R9, X_RAX);
        /* mov qword [rsp+32], 0 */
        ncb_put8(&c->code, 0x48); ncb_put8(&c->code, 0xC7); ncb_put8(&c->code, 0x44);
        ncb_put8(&c->code, 0x24); ncb_put8(&c->code, 32); ncb_put32(&c->code, 0);
        x_call_iat(c, NC_PE_IAT(PE_WriteFile)); /* WriteFile */
        x_add_rsp(c, 48);
    }
    x_pop(c, X_R13); x_pop(c, X_R12); x_pop(c, X_RBX);
    x_ret_like(c);

    /* ---- print_str (rdi = ptr, rsi = len) ---- */
    nc_bind(c, c->helper_ps);
    x_push(c, X_RBP); x_mov_r64_r64(c, X_RBP, X_RSP);
    if (!c->is_pe) {
        /* write(fd=1, buf=ptr, len=len): 先移参数再覆写 rdi/rax */
        x_mov_r64_r64(c, X_RDX, X_RSI); /* rdx = len */
        x_mov_r64_r64(c, X_RSI, X_RDI); /* rsi = buf */
        x_mov_r_imm32_se(c, X_RDI, 1);  /* fd = stdout */
        x_mov_r_imm32_se(c, X_RAX, 1);  /* sys_write */
        ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, 0x05);
    } else {
        x_sub_rsp(c, 56);   /* 同上: helper_ps 只 push rbp, 比 helper_pi 少 24B, 故预留多 8B */
        x_mov_r_imm32_se(c, X_RCX, -11);
        x_call_iat(c, NC_PE_IAT(PE_GetStdHandle));
        x_mov_r64_r64(c, X_RCX, X_RAX);
        x_mov_r64_r64(c, X_RDX, X_RDI);
        x_mov_r64_r64(c, X_R8, X_RSI);
        x_mov_rax_imm64(c, c->written_addr); x_mov_r64_r64(c, X_R9, X_RAX);
        ncb_put8(&c->code, 0x48); ncb_put8(&c->code, 0xC7); ncb_put8(&c->code, 0x44);
        ncb_put8(&c->code, 0x24); ncb_put8(&c->code, 32); ncb_put32(&c->code, 0);
        x_call_iat(c, NC_PE_IAT(PE_WriteFile));
        x_add_rsp(c, 56);
    }
    x_ret_like(c);
}

static int nc_find_func(NC *c, const char *name) {
    for (int i = 0; i < c->nfuncs; i++)
        if (strcmp(c->funcs[i].name, name) == 0) return i;
    return -1;
}

/* 预检 + 登记 (ELF/PE/WASM 共用; WASM 置 reject_goto) */
static int nc_prepare(NC *c, Stmt *prog, char *err, int errsz) {
    for (Stmt *s = prog; s; s = s->next) {
        if (s->type == STMT_FUNCTION) {
            if (c->nfuncs >= NC_MAX_FUNCS) { snprintf(err, errsz, "函数太多, 编译器小姐的通讯录爆了"); return 1; }
            for (int i = 0; i < s->u.func.param_count; i++)
                if (!nc_type_ok(s->u.func.params[i].ts.type) && s->u.func.params[i].ts.type != TYPE_UNKNOWN) {
                    snprintf(err, errsz, "函数 %s 的参数类型直译后端不认识 (结构体等暂不支持) → 走 C 模式 (备选)", s->u.func.name);
                    return 1;
                }
            if (nc_is_strtype(s->u.func.ret_type.type)) {
                snprintf(err, errsz, "函数 %s 返回字符串直译后端玩不转 (多值返回太绕) → 走 C 模式 (备选)", s->u.func.name);
                return 1;
            }
            int slots = 0;
            for (int i = 0; i < s->u.func.param_count; i++)
                slots += nc_is_strtype(s->u.func.params[i].ts.type) ? 2 : 1;
            if (!c->reject_goto && slots > (c->is_pe ? 4 : 6)) {
                snprintf(err, errsz, "函数 %s 的参数槽太多, 寄存器窗口坐不下 → 走 C 模式 (备选)", s->u.func.name);
                return 1;
            }
            c->funcs[c->nfuncs].name = s->u.func.name;
            c->funcs[c->nfuncs].label = nc_new_label(c);
            c->funcs[c->nfuncs].nparams = s->u.func.param_count;
            c->funcs[c->nfuncs].narg_slots = slots;
            c->funcs[c->nfuncs].stmt = s;
            c->nfuncs++;
        }
    }
    for (Stmt *s = prog; s; s = s->next) {
        if (s->type == STMT_FUNCTION) { if (nc_check_stmt(c, s->u.func.body, err, errsz)) return 1; }
        else if (s->type == STMT_MAIN) { if (nc_check_stmt(c, s->u.mainn.body, err, errsz)) return 1; }
    }
    int has_main = 0;
    for (Stmt *s = prog; s; s = s->next) if (s->type == STMT_MAIN) has_main = 1;
    if (!has_main) { snprintf(err, errsz, "没找到 main, 程序没有主心骨 → 补一个 main { ... }"); return 1; }
    return 0;
}

/* ========== ELF / PE 生成 ========== */
static int nc_gen_native(Stmt *prog, MazNativeKind kind, NCBuf *code, NCBuf *data,
                         size_t *entry_pos, int opt_level, uint64_t code_addr,
                         char *err, int errsz) {
    NC c;
    int is_pe = (kind == MAZ_NATIVE_PE);
    nc_init(&c, is_pe, code_addr);
    c.opt_level = opt_level;
    if (nc_prepare(&c, prog, err, errsz)) { nc_free(&c, 0); return 1; }
    for (Stmt *s = prog; s; s = s->next) {
        if (s->type == STMT_FUNCTION) nc_collect_stmt_one(&c, s->u.func.body);
        else if (s->type == STMT_MAIN) nc_collect_stmt_one(&c, s->u.mainn.body);
    }
    nc_layout_data(&c);
    nc_emit_helpers(&c);

    int main_label = -1;
    for (Stmt *s = prog; s; s = s->next) {
        if (s->type == STMT_FUNCTION) {
            int fi = nc_find_func(&c, s->u.func.name);
            nc_bind(&c, c.funcs[fi].label);
            c.cur_ret_type = s->u.func.ret_type.type;
            size_t sub_pos;
            ng_prologue(&c, &sub_pos);
            int nparams = s->u.func.param_count;
            /* 参数槽: 与局部变量一致, 放 rbp 负偏移 (正偏移会写进调用者栈帧!)
             * txt 形参占 2 槽 (ptr=off, len=off-8), 与调用侧展开一致 */
            c.nlocals = 0; c.next_slot = 0;
            int slot = 0;
            for (int i = 0; i < nparams; i++) {
                VarType pt = s->u.func.params[i].ts.type;
                int idx = nl_add(&c, s->u.func.params[i].name, pt);
                int nsl = nc_is_strtype(pt) ? 2 : 1;
                for (int k = 0; k < nsl; k++) {
                    int32_t off = c.locals[idx].off - 8 * k;
                    if (is_pe) {
                        static const int wregs[4] = { X_RCX, X_RDX, X_R8, X_R9 };
                        int reg = wregs[slot + k];
                        if (k == 0 && nc_type_bits(pt) == 32) x_ext32_reg(&c, reg);
                        x_mov_rm64_r64(&c, X_RBP, off, reg);
                    } else {
                        static const int lregs[6] = { X_RDI, X_RSI, X_RDX, X_RCX, X_R8, X_R9 };
                        int reg = lregs[slot + k];
                        if (k == 0 && nc_type_bits(pt) == 32) x_ext32_reg(&c, reg);
                        x_mov_rm64_r64(&c, X_RBP, off, reg);
                    }
                }
                slot += nsl;
            }
            if (ng_stmt(&c, s->u.func.body, err, errsz)) { nc_free(&c, 0); return 1; }
            ncb_put8(&c.code, 0x31); ncb_put8(&c.code, 0xC0);
            x_ret_like(&c);
            int frame = (c.next_slot * 8 + 15) & ~15;
            ncb_fix32(&c.code, sub_pos + 3, (uint32_t)frame);
        } else if (s->type == STMT_MAIN) {
            main_label = nc_new_label(&c);
            nc_bind(&c, main_label);
            c.nlocals = 0; c.next_slot = 0; c.push_depth = 0; c.loop_depth = 0; c.ngoto = 0;
            size_t sub_pos;
            ng_prologue(&c, &sub_pos);
            if (ng_stmt(&c, s->u.mainn.body, err, errsz)) { nc_free(&c, 0); return 1; }
            ncb_put8(&c.code, 0x31); ncb_put8(&c.code, 0xC0);
            x_ret_like(&c);
            int frame = (c.next_slot * 8 + 15) & ~15;
            ncb_fix32(&c.code, sub_pos + 3, (uint32_t)frame);
        }
    }

    /* 入口存根 */
    *entry_pos = c.code.len;
    x_call_label(&c, main_label);
    if (kind == MAZ_NATIVE_ELF) {
        x_mov_r64_r64(&c, X_RDI, X_RAX);
        x_mov_r_imm32_se(&c, X_RAX, 60);
        ncb_put8(&c.code, 0x0F); ncb_put8(&c.code, 0x05);
    } else {
        x_mov_r64_r64(&c, X_RCX, X_RAX);
        /* Win64 ABI: 调用前 rsp 须 16 字节对齐并预留 32B shadow space */
        ncb_put8(&c.code, 0x48); ncb_put8(&c.code, 0x83);
        ncb_put8(&c.code, 0xE4); ncb_put8(&c.code, 0xF0); /* and rsp, -16 */
        x_sub_rsp(&c, 32);
        x_call_iat(&c, NC_PE_IAT(PE_ExitProcess)); /* ExitProcess */
    }

    /* S7: 档 0 的间距不再是硬上限 (超限由调用方切到扩展档重新生成);
     * 这里只保留一个绝对保护上限, 防止失控的输入把内存吃光。 */
    if (c.code.len > NC_MAX_CODE_SIZE) {
        snprintf(err, errsz, "代码超过 %zuMB, 直译后端的胃装不下了 → 走 C 模式 (备选)",
                 (size_t)NC_MAX_CODE_SIZE / (1024 * 1024));
        nc_free(&c, 0); return 1;
    }
    *code = c.code; *data = c.data;
    nc_free(&c, 1); /* code/data 所有权已转移, 仅释放内部表 */
    return 0;
}

static int nc_write_elf(const NCBuf *code, const NCBuf *data, size_t entry_pos,
                        int ext, const char *out_path, char *err, int errsz) {
    FILE *out = fopen(out_path, "wb");
    if (!out) { snprintf(err, errsz, "写 %s 时翻了车 (磁盘: 你礼貌吗)", out_path); return 1; }
    uint64_t data_off = 0x4000;
    uint64_t code_vaddr = ext ? NC_ELF_CODE_ADDR_EXT : NC_ELF_CODE_ADDR;
    /* 扩展档: 代码写在数据段之后, 文件偏移按 0x1000 对齐 (p_vaddr ≡ p_offset mod align) */
    uint64_t code_off2 = (data_off + data->len + 0xFFF) & ~(uint64_t)0xFFF;
    uint64_t entry = code_vaddr + entry_pos;
    unsigned char eh[64]; memset(eh, 0, 64);
    memcpy(eh, "\x7f""ELF", 4);
    eh[4] = 2; eh[5] = 1; eh[6] = 1;
    uint16_t e_type = 2, e_machine = 0x3E;
    uint32_t e_version = 1;
    memcpy(eh + 16, &e_type, 2); memcpy(eh + 18, &e_machine, 2);
    memcpy(eh + 20, &e_version, 4);
    memcpy(eh + 24, &entry, 8);
    uint64_t phoff = 64; memcpy(eh + 32, &phoff, 8);
    uint32_t ehsize = 64; memcpy(eh + 52, &ehsize, 4);
    uint32_t phentsize = 56; uint16_t phnum = ext ? 2 : 1;
    memcpy(eh + 54, &phentsize, 2); memcpy(eh + 56, &phnum, 2);
    fwrite(eh, 1, 64, out);
    /* 第 1 段: 0x400000 起, 文件内到数据段结束, 内存里覆盖 32MB 堆 (BSS) */
    unsigned char ph[56]; memset(ph, 0, 56);
    uint32_t ptype = 1, pflags = 7;
    memcpy(ph + 0, &ptype, 4); memcpy(ph + 4, &pflags, 4);
    uint64_t vaddr = NC_IMAGE_BASE;
    uint64_t filesz = data_off + data->len;
    uint64_t memsz = NC_HEAP_LIMIT - NC_IMAGE_BASE;
    memcpy(ph + 16, &vaddr, 8); memcpy(ph + 24, &vaddr, 8);
    memcpy(ph + 32, &filesz, 8); memcpy(ph + 40, &memsz, 8);
    uint64_t align = 0x1000; memcpy(ph + 48, &align, 8);
    fwrite(ph, 1, 56, out);
    if (ext) {
        /* 第 2 段: 代码段在堆之后, R-X; 文件偏移紧凑 (不写 32MB 空洞) */
        memset(ph, 0, 56);
        uint32_t pt1 = 1, fl = 5; memcpy(ph + 0, &pt1, 4); memcpy(ph + 4, &fl, 4);
        memcpy(ph + 8, &code_off2, 8);              /* p_offset */
        memcpy(ph + 16, &code_vaddr, 8);            /* p_vaddr */
        memcpy(ph + 24, &code_vaddr, 8);            /* p_paddr */
        uint64_t csz = code->len;
        memcpy(ph + 32, &csz, 8); memcpy(ph + 40, &csz, 8);
        memcpy(ph + 48, &align, 8);
        fwrite(ph, 1, 56, out);
    }
    uint64_t hdr_end = 64 + 56 * (uint64_t)phnum;
    uint64_t code_off = 0x100;
    for (uint64_t i = hdr_end; i < code_off; i++) fputc(0, out);
    if (!ext) {
        fwrite(code->buf, 1, code->len, out);
        for (uint64_t i = code_off + code->len; i < data_off; i++) fputc(0, out);
    } else {
        for (uint64_t i = code_off; i < data_off; i++) fputc(0, out);
    }
    fwrite(data->buf, 1, data->len, out);
    if (ext) {
        for (uint64_t i = data_off + data->len; i < code_off2; i++) fputc(0, out);
        fwrite(code->buf, 1, code->len, out);
    }
    fclose(out);
#if !defined(_WIN32)
    chmod(out_path, 0755);
#endif
    return 0;
}


static int nc_write_pe(const NCBuf *code, const NCBuf *data, size_t entry_pos,
                       int ext, const char *out_path, char *err, int errsz) {
    FILE *out = fopen(out_path, "wb");
    if (!out) { snprintf(err, errsz, "写 %s 时翻了车 (磁盘: 你礼貌吗)", out_path); return 1; }
    size_t code_raw = (code->len + 0x1FF) & ~(size_t)0x1FF;
    size_t text_raw = (ext ? NC_PE_IMP_SIZE : code->len + NC_PE_IMP_SIZE);
    text_raw = (text_raw + 0x1FF) & ~(size_t)0x1FF;
    size_t data_raw = (data->len + 0x1FF) & ~(size_t)0x1FF;
    /* .data VirtualSize 覆盖 32MB 堆 (BSS), SizeOfRawData 只含实际数据段 */
    uint32_t data_vsize = (uint32_t)(NC_HEAP_LIMIT - NC_DATA_ADDR);
    uint32_t ext_vsize = ext ? (uint32_t)((code->len + 0xFFF) & ~(size_t)0xFFF) : 0;
    uint32_t size_of_image = (uint32_t)(((ext ? NC_EXT_CODE_RVA + ext_vsize
                                             : 0x4000 + data_vsize) + 0xFFF) & ~0xFFF);
    uint32_t ep_rva = (uint32_t)((ext ? NC_EXT_CODE_RVA : NC_PE_CODE_RVA) + entry_pos);

    unsigned char dos[64]; memset(dos, 0, 64);
    dos[0] = 'M'; dos[1] = 'Z';
    uint32_t lfanew = 0x40; memcpy(dos + 60, &lfanew, 4);
    fwrite(dos, 1, 64, out);
    fwrite("PE\0\0", 1, 4, out);
    unsigned char coff[20]; memset(coff, 0, 20);
    uint16_t machine = 0x8664; memcpy(coff + 0, &machine, 2);
    uint16_t nsec = ext ? 3 : 2; memcpy(coff + 2, &nsec, 2);
    uint16_t opt_size = 240; memcpy(coff + 16, &opt_size, 2);
    uint16_t chars = 0x0022; memcpy(coff + 18, &chars, 2);
    fwrite(coff, 1, 20, out);
    unsigned char opt[240]; memset(opt, 0, 240);
    uint16_t magic = 0x20B; memcpy(opt + 0, &magic, 2);
    uint32_t size_code = (uint32_t)(text_raw + (ext ? code_raw : 0));
    memcpy(opt + 12, &size_code, 4);
    memcpy(opt + 16, &ep_rva, 4);
    uint32_t base_code_rva = ext ? NC_EXT_CODE_RVA : NC_PE_CODE_RVA;
    memcpy(opt + 20, &base_code_rva, 4);
    uint64_t image_base = NC_IMAGE_BASE; memcpy(opt + 24, &image_base, 8);
    uint32_t sec_align = 0x1000; memcpy(opt + 32, &sec_align, 4);
    uint32_t file_align = 0x200; memcpy(opt + 36, &file_align, 4);
    opt[40] = 6; opt[42] = 0; opt[44] = 6; opt[46] = 0;
    memcpy(opt + 56, &size_of_image, 4);
    uint32_t size_hdr = 0x200; memcpy(opt + 60, &size_hdr, 4);
    uint16_t subsys = 3; memcpy(opt + 68, &subsys, 2);
    uint64_t stack_res = 0x100000, stack_com = 0x10000;
    memcpy(opt + 72, &stack_res, 8); memcpy(opt + 80, &stack_com, 8);
    uint32_t nrva = 16; memcpy(opt + 108, &nrva, 4);
    uint32_t imp_rva = 0x1000, imp_sz = 40;
    memcpy(opt + 120, &imp_rva, 4); memcpy(opt + 124, &imp_sz, 4);
    uint32_t iat_rva = NC_PE_IAT_RVA, iat_sz = (PE_IMPORT_COUNT + 1) * 8;
    memcpy(opt + 112 + 12 * 8, &iat_rva, 4); memcpy(opt + 112 + 12 * 8 + 4, &iat_sz, 4);
    fwrite(opt, 1, 240, out);
    unsigned char sh[40]; memset(sh, 0, 40);
    memcpy(sh + 0, ".text\0\0\0", 8);
    uint32_t vsize = 0x3000, vaddr = 0x1000;
    uint32_t rsize = (uint32_t)text_raw, roff = 0x200;
    memcpy(sh + 8, &vsize, 4); memcpy(sh + 12, &vaddr, 4);
    memcpy(sh + 16, &rsize, 4); memcpy(sh + 20, &roff, 4);
    uint32_t schars = 0x60000020; memcpy(sh + 36, &schars, 4);
    fwrite(sh, 1, 40, out);
    memset(sh, 0, 40);
    memcpy(sh + 0, ".data\0\0\0", 8);
    vsize = data_vsize; vaddr = 0x4000;
    rsize = (uint32_t)data_raw; roff = 0x200 + (uint32_t)text_raw;
    memcpy(sh + 8, &vsize, 4); memcpy(sh + 12, &vaddr, 4);
    memcpy(sh + 16, &rsize, 4); memcpy(sh + 20, &roff, 4);
    schars = 0xC0000040; memcpy(sh + 36, &schars, 4);
    fwrite(sh, 1, 40, out);
    if (ext) {
        memset(sh, 0, 40);
        memcpy(sh + 0, ".text2\0\0", 8);
        vsize = ext_vsize; vaddr = NC_EXT_CODE_RVA;
        rsize = (uint32_t)code_raw;
        roff = 0x200 + (uint32_t)text_raw + (uint32_t)data_raw;
        memcpy(sh + 8, &vsize, 4); memcpy(sh + 12, &vaddr, 4);
        memcpy(sh + 16, &rsize, 4); memcpy(sh + 20, &roff, 4);
        schars = 0x60000020; memcpy(sh + 36, &schars, 4);
        fwrite(sh, 1, 40, out);
    }
    for (size_t i = 64 + 4 + 20 + 240 + 40 * nsec; i < 0x200; i++) fputc(0, out);
    unsigned char imp[NC_PE_IMP_SIZE]; memset(imp, 0, NC_PE_IMP_SIZE);
    uint32_t oft = NC_PE_ILT_RVA, name_rva = 0x1030, ft = NC_PE_IAT_RVA;
    memcpy(imp + 0, &oft, 4); memcpy(imp + 12, &name_rva, 4); memcpy(imp + 16, &ft, 4);
    memcpy(imp + 0x30, "kernel32.dll", 13);
    static const char *imp_names[PE_IMPORT_COUNT] = {
        "GetStdHandle", "WriteFile", "ExitProcess",
        "ReadFile", "CreateFileA", "GetFileSize", "CloseHandle",
        "CreatePipe", "SetHandleInformation", "CreateProcessA",
        "PeekNamedPipe", "WaitForSingleObject", "GetExitCodeProcess",
        "TerminateProcess", "GetTickCount",
        "VirtualAlloc", "VirtualFree"
    };
    int hoff = 0x40;
    for (int i = 0; i < PE_IMPORT_COUNT; i++) {
        uint32_t hnrva = 0x1000 + (uint32_t)hoff;
        memcpy(imp + NC_PE_ILT_RVA - 0x1000 + i * 8, &hnrva, 4);
        memcpy(imp + NC_PE_IAT_RVA - 0x1000 + i * 8, &hnrva, 4);
        int nlen = (int)strlen(imp_names[i]) + 1;
        imp[hoff] = 0; imp[hoff + 1] = 0;
        memcpy(imp + hoff + 2, imp_names[i], (size_t)nlen);
        hoff += (2 + nlen + 1) & ~1;
    }
    if ((size_t)hoff > NC_PE_ILT_RVA - 0x1000 ||
        (NC_PE_IAT_RVA - 0x1000) + PE_IMPORT_COUNT * 8 > NC_PE_IMP_SIZE) {
        fclose(out);
        snprintf(err, errsz, "PE 导入区重布局越界 (hint=%d, 项数=%d)", hoff, PE_IMPORT_COUNT);
        return 1;
    }
    fwrite(imp, 1, NC_PE_IMP_SIZE, out);
    if (!ext) {
        fwrite(code->buf, 1, code->len, out);
        for (size_t i = NC_PE_IMP_SIZE + code->len; i < text_raw; i++) fputc(0, out);
        fwrite(data->buf, 1, data->len, out);
        for (size_t i = data->len; i < data_raw; i++) fputc(0, out);
    } else {
        for (size_t i = NC_PE_IMP_SIZE; i < text_raw; i++) fputc(0, out);
        fwrite(data->buf, 1, data->len, out);
        for (size_t i = data->len; i < data_raw; i++) fputc(0, out);
        fwrite(code->buf, 1, code->len, out);
        for (size_t i = code->len; i < code_raw; i++) fputc(0, out);
    }
    fclose(out);
    return 0;
}


/* ========== WASM 发射器 ========== */
/* WASM 运行时 helper 索引 (内部函数, 位于 import 之后) */
enum {
    WH_ALLOC = 0, WH_STR_CONCAT, WH_STR_CMP, WH_STR_AT, WH_STR_SET_AT,
    WH_BOX_CREATE, WH_BOX_LEN, WH_BOX_AT, WH_BOX_SET, WH_BOX_PUSH,
    WH_BOX_POP, WH_BOX_CLEAR, WH_ROUND,
    /* M2S10: core 层扩展 (数学归约 / 容器 / 字符串) */
    WH_BOX_SUM, WH_BOX_REVERSE, WH_STR_FIND, WH_COUNT
};
#define NW_IMPORTS 13  /* 0..3 print; 4 scan_str, 5 scan_int, 6 readfile,
                        * 7 writefile, 8 itoa, 9 ftoa, 10 filesize,
                        * 11 https_get, 12 https_post */
/* M2S11: wasm32-wasi 时函数索引整体平移; helper 发射层没有 w 上下文, 用全局基址。 */
static int g_nw_wasi_mode = 0;
static uint32_t g_nw_hbase = NW_IMPORTS;
#define NW_HEAP_LIMIT (8 * 1024 * 1024)  /* WASM 堆上限 8MB, 之上留给帧栈; 越界返回 0 */

typedef struct {
    NCBuf w;                     /* 整个模块 */
    const char *strs[NC_MAX_STRS]; int str_off[NC_MAX_STRS]; int nstrs;
    int data_len;
    struct {
        const char *name;
        int nparams;      /* MAZ 形参个数 */
        int nparam_slots; /* 展开后的 WASM 参数槽数 (txt 占 2) */
        int fidx;         /* WASM 函数索引 */
        Stmt *stmt;       /* 指向 STMT_FUNCTION, 供查参数/返回类型 */
    } funcs[NC_MAX_FUNCS];
    int nfuncs;
    VarType cur_ret_type; /* 当前生成函数的返回类型 */
    int frame_mode;       /* 当前函数含指针操作 → 局部变量放线性内存帧 (有地址) */
    int frame_size;       /* 帧字节数 */
    int mem_size;         /* 线性内存总字节数 (= 页数 * 65536) */
    int base_local, saved_local, tmp_local; /* 帧模式下附加 local: 帧基(i32)/旧sp(i32)/暂存(i64) */
    struct { const char *name; int idx; VarType type; const char *struct_name; int buf_len; } locals[NC_MAX_LOCALS];
    int nlocals;
    int next_slot;   /* 逻辑槽号; 字符串变量占2个, 代码生成前重排为真实 local 索引 */
    int i64_count, f64_count;
    int brk_stack[NC_MAX_LOOPDEPTH], cnt_stack[NC_MAX_LOOPDEPTH];
    int loop_depth;
    int depth;                   /* 当前 block/loop/if 嵌套深度 */
    int opt_level;               /* 优化档位 */
    int wasi_mode;               /* M2S11: 1 = 只 import wasi_snapshot_preview1 */
    uint32_t shim_base;         /* 13 个 shim 的起始函数索引 (env 模式为 0) */
    uint32_t scratch;           /* WASI scratch 基址 */
    uint32_t msg_addr, msg_len; /* 拒绝文案在 data 段中的地址与长度 */
    char errx[1];
} NW;

static void w_u32(NCBuf *b, uint32_t v) {
    do { unsigned char c = v & 0x7F; v >>= 7; if (v) c |= 0x80; ncb_put8(b, c); } while (v);
}
static void w_s64(NCBuf *b, int64_t v) {
    int more = 1;
    while (more) {
        unsigned char c = v & 0x7F;
        v >>= 7;
        if ((v == 0 && !(c & 0x40)) || (v == -1 && (c & 0x40))) more = 0;
        else c |= 0x80;
        ncb_put8(b, c);
    }
}
static void w_name(NCBuf *b, const char *s) { w_u32(b, (uint32_t)strlen(s)); ncb_write(b, s, strlen(s)); }
/* f64.const: 0x44 + 8 字节 IEEE754 小端 */
static void w_f64(NCBuf *b, double v) {
    uint64_t bits; memcpy(&bits, &v, 8);
    ncb_put8(b, 0x44);
    for (int i = 0; i < 8; i++) ncb_put8(b, (unsigned)((bits >> (i * 8)) & 0xFF));
}
static void w_f64_0(NCBuf *b) { ncb_put8(b, 0x44); for (int i = 0; i < 8; i++) ncb_put8(b, 0); }
/* ---- WASM 指令快捷发射 ---- */
static void wi_i64c(NCBuf *b, int64_t v)   { ncb_put8(b, 0x42); w_s64(b, v); }
static void wi_i32c(NCBuf *b, int32_t v)   { ncb_put8(b, 0x41); w_s64(b, v); }
static void wi_get(NCBuf *b, uint32_t i)   { ncb_put8(b, 0x20); w_u32(b, i); }
static void wi_set(NCBuf *b, uint32_t i)   { ncb_put8(b, 0x21); w_u32(b, i); }
static void wi_tee(NCBuf *b, uint32_t i)   { ncb_put8(b, 0x22); w_u32(b, i); }
static void wi_gget(NCBuf *b, uint32_t i)  { ncb_put8(b, 0x23); w_u32(b, i); }
static void wi_gset(NCBuf *b, uint32_t i)  { ncb_put8(b, 0x24); w_u32(b, i); }
static void wi_call(NCBuf *b, uint32_t i)  { ncb_put8(b, 0x10); w_u32(b, i); }
static void wi_op(NCBuf *b, unsigned char op) { ncb_put8(b, op); }
static void wi_i64load(NCBuf *b, uint32_t off)  { ncb_put8(b,0x29); w_u32(b,3); w_u32(b,off); }
static void wi_i64store(NCBuf *b, uint32_t off) { ncb_put8(b,0x37); w_u32(b,3); w_u32(b,off); }
static void wi_i32store(NCBuf *b, uint32_t off) { ncb_put8(b,0x36); w_u32(b,2); w_u32(b,off); }
static void wi_u8load(NCBuf *b, uint32_t off)   { ncb_put8(b,0x31); w_u32(b,0); w_u32(b,off); } /* i64.load8_u */
static void wi_u8store(NCBuf *b, uint32_t off)  { ncb_put8(b,0x3C); w_u32(b,0); w_u32(b,off); } /* i64.store8 */
/* 地址转换: 栈顶 i64 指针 → i32 */
static void wi_addr32(NCBuf *b) { wi_op(b, 0xA7); } /* i32.wrap_i64 */

static int nw_add_string(NW *w, const char *s) {
    for (int i = 0; i < w->nstrs; i++)
        if (strcmp(w->strs[i], s) == 0) return i;
    if (w->nstrs >= NC_MAX_STRS) return -1;
    w->strs[w->nstrs] = s;
    w->str_off[w->nstrs] = w->data_len;
    w->data_len += (int)strlen(s);
    return w->nstrs++;
}
static int nw_find_func(NW *w, const char *name) {
    for (int i = 0; i < w->nfuncs; i++)
        if (strcmp(w->funcs[i].name, name) == 0) return i;
    return -1;
}
/* P5 延伸 (WASM): 与 nc_* 的 nl_find_ex 一致, 按 (name, type) 复合键查;
 * type=TYPE_UNKNOWN 匹配任意类型 (无类型后缀语句沿用既有消歧)。
 * 返回数组下标; 槽号/帧偏移用 locals[idx].idx。 */
static int nw_find_ex(NW *w, const char *name, VarType type) {
    for (int i = 0; i < w->nlocals; i++)
        if (strcmp(w->locals[i].name, name) == 0 &&
            (type == TYPE_UNKNOWN || w->locals[i].type == type)) return i;
    return -1;
}
/* EXPR_IDENT 查表键: 优先类型后置, 退化到 infer_expr 推断出的真实类型。
 * 刻意不用 nc_expr_type: 使用点的 coerce_type 只是生成层目标类型提示,
 * 不能参与变量槽查找 (与 nl_find_ident 完全同一口径)。 */
static inline VarType nw_ident_type(const Expr *e) {
    VarType t = e->u.ident.explicit_type.type;
    return t == TYPE_UNKNOWN ? e->value_type : t;
}
static int nw_local_ex(NW *w, const char *name, VarType type, const char *sname, int blen) {
    int ex = nw_find_ex(w, name, type);
    if (ex >= 0) return ex;
    if (w->nlocals >= NC_MAX_LOCALS) return -1;
    if (type == TYPE_BUF && blen < 1) blen = 1;
    w->locals[w->nlocals].name = name;
    w->locals[w->nlocals].type = type;
    w->locals[w->nlocals].struct_name = sname;
    w->locals[w->nlocals].buf_len = (type == TYPE_BUF) ? blen : 0;
    if (w->frame_mode) {
        /* 帧模式: idx 为帧内字节偏移 (8 字节对齐), str 占 16 字节,
         * struct 占 nfields*8 字节, buf(N) 占 ceil(N/8)*8 字节 */
        w->locals[w->nlocals].idx = w->next_slot;
        w->next_slot += nc_is_strtype(type) ? 16 :
                        (type == TYPE_BUF ? ((blen + 7) / 8) * 8 :
                         (type == TYPE_STRUCT ? nc_struct_slots(sname) * 8 : 8));
    } else {
        w->locals[w->nlocals].idx = w->next_slot;
        w->next_slot += (nc_is_strtype(type) || nc_is_f64(type)) ? 2 : 1;
    }
    return w->nlocals++;
}
static int nw_local(NW *w, const char *name, VarType type) {
    return nw_local_ex(w, name, type, NULL, 0);
}
static int nw_local_buf(NW *w, const char *name, int blen) {
    return nw_local_ex(w, name, TYPE_BUF, NULL, blen);
}
static int nw_local_ident(NW *w, const Expr *e) {
    return nw_local_ex(w, e->u.ident.name, nw_ident_type(e), NULL, 0);
}
/* 预扫描函数/块内所有局部变量, 使类型已知后再分配真实 local 索引 (i64 组在前, f64 组在后) */
static int nw_collect_locals_stmt(NW *w, Stmt *s);
static void nw_collect_locals(NW *w, Stmt *s) {
    for (; s; s = s->next) {
        if (!s) break;
        switch (s->type) {
        case STMT_CREATE:
            for (int i = 0; i < s->u.create.count; i++)
                nw_local_ex(w, s->u.create.vars[i].name, s->u.create.vars[i].ts.type,
                            s->u.create.vars[i].ts.struct_name,
                            s->u.create.vars[i].ts.buf_len);
            break;
        case STMT_LET_TRANSFORM: break;  /* §8: 两侧槽都由 create 收集 */
        case STMT_ASSIGN: {
            VarType vt = s->u.assign.explicit_type.type;
            if (vt == TYPE_UNKNOWN && s->u.assign.value) vt = s->u.assign.value->value_type;
            nw_local(w, s->u.assign.name, vt);
            break;
        }
        case STMT_IF:
            nw_collect_locals(w, s->u.iff.body);
            nw_collect_locals(w, s->u.iff.else_body);
            break;
        case STMT_WHILE: nw_collect_locals(w, s->u.whil.body); break;
        case STMT_FOR:
            nw_collect_locals(w, s->u.forr.init);
            nw_collect_locals(w, s->u.forr.step);
            nw_collect_locals(w, s->u.forr.body);
            break;
        case STMT_BLOCK: nw_collect_locals(w, s->u.block.body); break;
        case STMT_IN:
        case STMT_READFILE:
        case STMT_HTTPS_GET:
        case STMT_HTTPS_POST:
            /* P0.5: 流入侧长链, 每个 name(type) 项都登记局部变量 */
            for (int i = 0; i < s->u.io.count; i++) {
                IOItem *it = &s->u.io.items[i];
                if (it->kind != OUT_VAR) continue;
                VarType ity = it->ts.type != TYPE_UNKNOWN ? it->ts.type : TYPE_TXT;
                if (nw_find_ex(w, it->str, ity) < 0) nw_local(w, it->str, ity);
            }
            break;
        default: break;
        }
    }
}
static int nw_collect_locals_stmt(NW *w, Stmt *s) { nw_collect_locals(w, s); return 0; }
/* 重排 locals[i].idx: 参数占 0..nparam_slots-1 (按类型分布);
 * 其余 i64 组紧随, f64 组在最后. nparams 为形参个数 (locals 数组下标起点) */
static void nw_finalize_locals(NW *w, int nparams, int nparam_slots) {
    if (w->frame_mode) {
        /* 帧模式: locals[i].idx 已是帧内字节偏移, 只需算帧大小;
         * 附加 WASM local: base_local(i32), tmp_local(i64) 紧随参数槽之后 */
        w->frame_size = (w->next_slot + 7) & ~7;
        if (w->frame_size < 8) w->frame_size = 8;
        w->base_local = nparam_slots;
        w->tmp_local = nparam_slots + 1;
        w->i64_count = 0; w->f64_count = 0;
        return;
    }
    int ni = nparam_slots, nf = 0;
    for (int i = nparams; i < w->nlocals; i++) {
        if (nc_is_f64(w->locals[i].type)) nf++;
        else ni += nc_is_strtype(w->locals[i].type) ? 2 : 1;
    }
    int i64_next = nparam_slots, f64_next = ni;
    for (int i = nparams; i < w->nlocals; i++) {
        if (nc_is_f64(w->locals[i].type)) w->locals[i].idx = f64_next++;
        else {
            w->locals[i].idx = i64_next;
            i64_next += nc_is_strtype(w->locals[i].type) ? 2 : 1;
        }
    }
    w->i64_count = i64_next - nparam_slots;
    w->f64_count = nf;
}
/* WASM 值类型 (0x7E=i64, 0x7C=f64); txt 展开为 2 个 i64 槽 (ptr,len) */
static uint32_t nw_valtype(VarType t) { return nc_is_f64(t) ? 0x7C : 0x7E; }
static int nw_param_slots(VarType t) { return nc_is_strtype(t) ? 2 : 1; }
/* WASM: 按 VarType 对栈顶 i64 值做符号/零扩展（模拟固定宽度读取）。
 * s8/s16/s32: i64.extend8_s/16_s/32_s (0xC0/0xC1/0xC2)
 * u8/u16/u32: i64.and 掩码 */
static void nw_extend_type(NW *w, VarType t) {
    int bits = nc_type_bits(t);
    if (bits == 0 || bits == 64) return;
    if (nc_type_unsigned(t)) {
        uint64_t mask = (bits == 8) ? 0xFFULL : (bits == 16) ? 0xFFFFULL : 0xFFFFFFFFULL;
        ncb_put8(&w->w, 0x42); w_s64(&w->w, (int64_t)mask);
        ncb_put8(&w->w, 0x83); /* i64.and */
    } else {
        /* i64.extend8_s=0xC2, i64.extend16_s=0xC3, i64.extend32_s=0xC4 */
        ncb_put8(&w->w, (bits == 8) ? 0xC2 : (bits == 16) ? 0xC3 : 0xC4);
    }
}
/* WASM: 存储前按 VarType 截断（有符号: 符号扩展; 无符号: 掩码） */
static void nw_trunc_type(NW *w, VarType t) { nw_extend_type(w, t); }

/* 类型索引: 0=(i64)->(), 1=(i32,i32)->(), 2=()->(), 3+k=(i64^k)->i64 (k=0..6), 10=()->i32 */
static int w_type_for(int nparams) { return 3 + nparams; }

/* ---- 指针函数预扫描: 仅含取地址/解引用的函数启用线性内存帧 ---- */
static int nw_ptr_expr(Expr *e) {
    if (!e) return 0;
    switch (e->type) {
    case EXPR_ADDRESSOF: case EXPR_DEREF: return 1;
    case EXPR_UNARY: return nw_ptr_expr(e->u.unary.operand);
    case EXPR_BINARY: return nw_ptr_expr(e->u.binary.left) || nw_ptr_expr(e->u.binary.right);
    case EXPR_CALL: {
        for (int i = 0; i < e->u.call.argc; i++)
            if (nw_ptr_expr(e->u.call.args[i])) return 1;
        return 0;
    }
    case EXPR_INDEX: return nw_ptr_expr(e->u.index.base) || nw_ptr_expr(e->u.index.index);
    case EXPR_LEN: return nw_ptr_expr(e->u.len.expr);
    case EXPR_FIELD: return 1; /* 结构体字段访问需要线性内存帧 */
    default: return 0;
    }
}
static int nw_ptr_stmt(Stmt *s) {
    for (; s; s = s->next) {
        if (!s) break;
        switch (s->type) {
        case STMT_DEREF_ASSIGN: return 1;
        case STMT_FIELD_ASSIGN: return 1; /* 结构体字段赋值需要线性内存帧 */
        case STMT_CREATE:
            for (int i = 0; i < s->u.create.count; i++)
                if (s->u.create.vars[i].ts.type == TYPE_STRUCT ||
                    s->u.create.vars[i].ts.type == TYPE_BUF) return 1; /* buf 是内联字节数组, 必须有地址 */
            break;
        case STMT_LET_TRANSFORM: break;  /* §8: 不引入指针操作 */
        case STMT_ASSIGN: if (nw_ptr_expr(s->u.assign.value)) return 1; break;
        case STMT_INDEX_ASSIGN:
            if (nw_ptr_expr(s->u.index_assign.index) || nw_ptr_expr(s->u.index_assign.value)) return 1;
            break;
        case STMT_RETURN: if (nw_ptr_expr(s->u.ret.value)) return 1; break;
        case STMT_OUT:
            for (int i = 0; i < s->u.io.count; i++)
                if (io_has_expr(&s->u.io.items[i]) && nw_ptr_expr(s->u.io.items[i].expr)) return 1;
            break;
        case STMT_IF:
            if (nw_ptr_expr(s->u.iff.cond) || nw_ptr_stmt(s->u.iff.body) || nw_ptr_stmt(s->u.iff.else_body)) return 1;
            break;
        case STMT_WHILE:
            if (nw_ptr_expr(s->u.whil.cond) || nw_ptr_stmt(s->u.whil.body)) return 1;
            break;
        case STMT_FOR:
            if (nw_ptr_stmt(s->u.forr.init) || nw_ptr_expr(s->u.forr.cond) ||
                nw_ptr_stmt(s->u.forr.step) || nw_ptr_stmt(s->u.forr.body)) return 1;
            break;
        case STMT_EXPR: if (nw_ptr_expr(s->u.expr.expr)) return 1; break;
        case STMT_BLOCK: if (nw_ptr_stmt(s->u.block.body)) return 1; break;
        default: break;
        }
    }
    return 0;
}
#define NW_FRAME_PTR_GLOBAL 3  /* i32 mutable: 帧栈指针, 初值=内存顶, 向下增长 */

/* ---- 帧模式变量访问 (所有槽以 64 位位模式存储, f64 借 reinterpret 互转) ---- */
/* 读帧槽 → 栈顶 i64 值 */
static void nw_fload(NW *w, uint32_t off) {
    wi_get(&w->w, (uint32_t)w->base_local);
    ncb_put8(&w->w, 0x29); w_u32(&w->w, 3); w_u32(&w->w, off); /* i64.load align=3 offset=off */
}
/* 写帧槽: 栈顶为值, 借 tmp_local 中转构造 [addr, val] 顺序 */
static void nw_fstore(NW *w, uint32_t off) {
    wi_set(&w->w, (uint32_t)w->tmp_local);
    wi_get(&w->w, (uint32_t)w->base_local);
    wi_get(&w->w, (uint32_t)w->tmp_local);
    ncb_put8(&w->w, 0x37); w_u32(&w->w, 3); w_u32(&w->w, off); /* i64.store align=3 offset=off */
}
/* 序言: 分配帧并保存帧基; 尾声: 归还帧 (不影响栈顶返回值) */
static void nw_frame_enter(NW *w) {
    wi_gget(&w->w, NW_FRAME_PTR_GLOBAL);
    wi_i32c(&w->w, w->frame_size);
    wi_op(&w->w, 0x6B); /* i32.sub */
    wi_tee(&w->w, (uint32_t)w->base_local);
    wi_gset(&w->w, NW_FRAME_PTR_GLOBAL);
}
static void nw_frame_leave(NW *w) {
    wi_get(&w->w, (uint32_t)w->base_local);
    wi_i32c(&w->w, w->frame_size);
    wi_op(&w->w, 0x6A); /* i32.add */
    wi_gset(&w->w, NW_FRAME_PTR_GLOBAL);
}
/* 统一局部变量读写: 帧模式走内存槽, 普通模式走 WASM local.
 * slot=0 为主槽, slot=1 为字符串 len 的次槽 (普通模式 li+1, 帧模式 off+8) */
static void nw_vget(NW *w, int idx, int slot) {
    if (w->frame_mode) nw_fload(w, (uint32_t)(w->locals[idx].idx + slot * 8));
    else wi_get(&w->w, (uint32_t)(w->locals[idx].idx + slot));
}
static void nw_vset(NW *w, int idx, int slot) {
    if (w->frame_mode) nw_fstore(w, (uint32_t)(w->locals[idx].idx + slot * 8));
    else wi_set(&w->w, (uint32_t)(w->locals[idx].idx + slot));
}
/* buf(N) 字节读写: 栈顶是 i64 下标, 帧内偏移 off 作为 memarg offset。
 * i64.load8_u (0x31) / i64.store8 (0x3C), align=1 (memarg align 记 0)。 */
static void nw_buf_load8(NW *w, uint32_t off) {
    wi_addr32(&w->w);                       /* i32.wrap_i64: 下标 */
    wi_get(&w->w, (uint32_t)w->base_local);
    wi_op(&w->w, 0x6A);                     /* i32.add */
    ncb_put8(&w->w, 0x31); w_u32(&w->w, 0); w_u32(&w->w, off);
}
/* 栈序: [下标(i64), 值(i64)] */
static void nw_buf_store8(NW *w, uint32_t off) {
    wi_set(&w->w, (uint32_t)w->tmp_local);  /* tmp = 值 */
    wi_addr32(&w->w);
    wi_get(&w->w, (uint32_t)w->base_local);
    wi_op(&w->w, 0x6A);
    wi_get(&w->w, (uint32_t)w->tmp_local);
    ncb_put8(&w->w, 0x3C); w_u32(&w->w, 0); w_u32(&w->w, off); /* 0x3C = i64.store8 */
}
/* 结构体字段的帧内字节偏移; 返回 locals 下标, 失败返回 -1 */
static int nw_field_offset(NW *w, const char *var, const char *field, uint32_t *out_off, VarType *out_fty) {
    int idx = -1;
    for (int i = 0; i < w->nlocals; i++)
        if (strcmp(w->locals[i].name, var) == 0) { idx = i; break; }
    if (idx < 0) return -1;
    VarType fty = TYPE_INT;
    int fidx = struct_field_lookup(w->locals[idx].struct_name, field, &fty);
    if (fidx < 0) return -1;
    if (out_off) *out_off = (uint32_t)(w->locals[idx].idx + 8 * fidx);
    if (out_fty) *out_fty = fty;
    return idx;
}

/* ========== WASM 运行时 helper 字节码 ==========
 * 全部内部函数索引 g_nw_hbase + WH_*, 指针/长度用 i64 表示, 线性内存地址用 i32.wrap_i64.
 * global 0: heap_ptr (i32, mutable); global 1: last_len (i64, mutable) */
static void nw_emit_body_begin(NCBuf *b, int n_i64, int n_i32) {
    int groups = (n_i64 > 0) + (n_i32 > 0);
    w_u32(b, (uint32_t)groups);
    if (n_i64 > 0) { w_u32(b, (uint32_t)n_i64); ncb_put8(b, 0x7E); }
    if (n_i32 > 0) { w_u32(b, (uint32_t)n_i32); ncb_put8(b, 0x7F); }
}
#include "maz_wasi_shim.h"  /* M2S11: WASI shim 字节码发射层 */

/* 用户函数/main 的 locals: 声明的 i64 组在前, f64 组在后 (参数不计入) */
static void nw_emit_user_locals(NCBuf *b, int n_i64, int n_f64) {
    int groups = (n_i64 > 0) + (n_f64 > 0);
    w_u32(b, (uint32_t)groups);
    if (n_i64 > 0) { w_u32(b, (uint32_t)n_i64); ncb_put8(b, 0x7E); }
    if (n_f64 > 0) { w_u32(b, (uint32_t)n_f64); ncb_put8(b, 0x7C); }
}
/* 帧模式的 locals: 1 x i32 (base_local) + 1 x i64 (tmp_local), 位于参数槽之后 */
static void nw_emit_frame_locals(NCBuf *b) {
    w_u32(b, 2);
    w_u32(b, 1); ncb_put8(b, 0x7F); /* i32: base_local */
    w_u32(b, 1); ncb_put8(b, 0x7E); /* i64: tmp_local */
}
/* 追加一个 helper 函数体 (含 locals 声明与 end), 并写入外层 code section sec.
 * WASM locals 索引: 参数占 0..nparams-1, 声明的 locals 紧随其后. */
static void nw_emit_helper(NCBuf *sec, int idx) {
    NCBuf b; ncb_init(&b);
#define REP(op) wi_op(&b, op)
/* 复制循环: for (i=0; i<len; i++) dst[dst_off+i] = src[src_off+i]
 * I 为循环变量 local 索引 (i64), len 为长度参数索引 */
#define COPY_LOOP(DST, DST_OFF, SRC, SRC_OFF, LEN, I) \
    do { \
        wi_i64c(&b, 0); wi_set(&b, I); \
        REP(0x02); REP(0x40); REP(0x03); REP(0x40); \
        wi_get(&b, I); wi_get(&b, LEN); REP(0x59); wi_op(&b,0x0D); w_u32(&b,1); \
        DST; DST_OFF; wi_get(&b, I); REP(0x7C); REP(0x7C); wi_addr32(&b); \
        SRC; SRC_OFF; wi_get(&b, I); REP(0x7C); REP(0x7C); wi_addr32(&b); \
        wi_u8load(&b, 0); wi_u8store(&b, 0); \
        wi_get(&b, I); wi_i64c(&b, 1); REP(0x7C); wi_set(&b, I); \
        REP(0x0C); w_u32(&b, 0); \
        REP(0x0B); REP(0x0B); \
    } while (0)

    switch (idx) {
    case WH_ALLOC: { /* params: 0=size(i64); locals: 1=old(i32), 2=new(i32) */
        nw_emit_body_begin(&b, 0, 2);
        wi_gget(&b, 0); wi_set(&b, 1); /* old = heap_ptr */
        wi_gget(&b, 0); wi_get(&b, 0); wi_i64c(&b, 7); REP(0x7C); wi_i64c(&b, -8); REP(0x83);
        wi_addr32(&b); REP(0x6A); wi_set(&b, 2); /* new = (old + size + 7) & -8 */
        /* 越界或加法溢出 → 返回 0 (调用方必须检查, 绝不写空地址);
         * --trust-me 时跳过全部边界检查, 回归裸指针 UB 语义 */
        if (!g_maz_trust_programmer) {
            wi_get(&b, 2); wi_i32c(&b, NW_HEAP_LIMIT); REP(0x4B); /* i32.gt_u: new > limit */
            REP(0x04); REP(0x40); wi_i64c(&b, 0); REP(0x0F); REP(0x0B);
            wi_get(&b, 2); wi_get(&b, 1); REP(0x49); /* i32.lt_u: new < old → 溢出 */
            REP(0x04); REP(0x40); wi_i64c(&b, 0); REP(0x0F); REP(0x0B);
        }
        wi_get(&b, 2); wi_gset(&b, 0);
        wi_get(&b, 1); REP(0xAD);
        break;
    }
    case WH_BOX_CREATE: { /* locals: 0=p */
        nw_emit_body_begin(&b, 1, 0);
        wi_i64c(&b, 24); wi_call(&b, g_nw_hbase + WH_ALLOC); wi_set(&b, 0);
        wi_get(&b, 0); REP(0x50); REP(0x04); REP(0x40); wi_i64c(&b, 0); REP(0x0F); REP(0x0B);
        for (uint32_t off = 0; off <= 16; off += 8) {
            wi_get(&b, 0); wi_addr32(&b); wi_i64c(&b, 0); wi_i64store(&b, off);
        }
        wi_get(&b, 0);
        break;
    }
    case WH_BOX_LEN: /* param 0=box */
        nw_emit_body_begin(&b, 0, 0);
        wi_get(&b, 0); wi_addr32(&b); wi_i64load(&b, 8);
        break;
    case WH_BOX_AT: /* params 0=box 1=idx */
        nw_emit_body_begin(&b, 0, 0);
        wi_get(&b, 0); wi_addr32(&b); wi_i64load(&b, 0);
        wi_get(&b, 1); wi_i64c(&b, 3); REP(0x86); REP(0x7C); wi_addr32(&b); wi_i64load(&b, 0);
        break;
    case WH_BOX_SET: /* params 0=box 1=idx 2=val */
        nw_emit_body_begin(&b, 0, 0);
        wi_get(&b, 0); wi_addr32(&b); wi_i64load(&b, 0);
        wi_get(&b, 1); wi_i64c(&b, 3); REP(0x86); REP(0x7C); wi_addr32(&b);
        wi_get(&b, 2); wi_i64store(&b, 0);
        break;
    case WH_BOX_PUSH: { /* params 0=box 1=val; locals 2=size 3=cap 4=ncap 5=newitems 6=i */
        nw_emit_body_begin(&b, 5, 0);
        wi_get(&b, 0); wi_addr32(&b); wi_i64load(&b, 8); wi_set(&b, 2);
        wi_get(&b, 0); wi_addr32(&b); wi_i64load(&b, 16); wi_set(&b, 3);
        wi_get(&b, 2); wi_get(&b, 3); REP(0x59); /* size >= cap */
        REP(0x04); REP(0x40);
            wi_get(&b, 3); REP(0x50); /* cap == 0 ? */
            REP(0x04); REP(0x7E); wi_i64c(&b, 8);
            REP(0x05); wi_get(&b, 3); wi_i64c(&b, 1); REP(0x86);
            REP(0x0B); wi_set(&b, 4);
            wi_get(&b, 4); wi_i64c(&b, 3); REP(0x86); wi_call(&b, g_nw_hbase + WH_ALLOC); wi_set(&b, 5);
            wi_get(&b, 5); REP(0x50); REP(0x04); REP(0x40); REP(0x0F); REP(0x0B); /* 堆耗尽: 放弃扩容 */
            wi_i64c(&b, 0); wi_set(&b, 6);
            REP(0x02); REP(0x40); REP(0x03); REP(0x40);
                wi_get(&b, 6); wi_get(&b, 2); REP(0x59); wi_op(&b,0x0D); w_u32(&b,1);
                wi_get(&b, 5); wi_get(&b, 6); wi_i64c(&b, 3); REP(0x86); REP(0x7C); wi_addr32(&b);
                wi_get(&b, 0); wi_addr32(&b); wi_i64load(&b, 0);
                wi_get(&b, 6); wi_i64c(&b, 3); REP(0x86); REP(0x7C); wi_addr32(&b); wi_i64load(&b, 0);
                wi_i64store(&b, 0);
                wi_get(&b, 6); wi_i64c(&b, 1); REP(0x7C); wi_set(&b, 6);
                REP(0x0C); w_u32(&b, 0);
            REP(0x0B); REP(0x0B);
            wi_get(&b, 0); wi_addr32(&b); wi_get(&b, 5); wi_i64store(&b, 0);
            wi_get(&b, 0); wi_addr32(&b); wi_get(&b, 4); wi_i64store(&b, 16);
        REP(0x0B);
        wi_get(&b, 0); wi_addr32(&b); wi_i64load(&b, 0);
        wi_get(&b, 2); wi_i64c(&b, 3); REP(0x86); REP(0x7C); wi_addr32(&b);
        wi_get(&b, 1); wi_i64store(&b, 0);
        wi_get(&b, 0); wi_addr32(&b); wi_get(&b, 2); wi_i64c(&b, 1); REP(0x7C); wi_i64store(&b, 8);
        break;
    }
    case WH_BOX_POP: /* param 0=box */
        nw_emit_body_begin(&b, 0, 0);
        wi_get(&b, 0); wi_addr32(&b); wi_i64load(&b, 8); wi_i64c(&b, 0); REP(0x55); /* i64.gt_s: size > 0 */
        REP(0x04); REP(0x40);
            wi_get(&b, 0); wi_addr32(&b);
            wi_get(&b, 0); wi_addr32(&b); wi_i64load(&b, 8); wi_i64c(&b, 1); REP(0x7D);
            wi_i64store(&b, 8);
        REP(0x0B);
        break;
    case WH_BOX_CLEAR: /* param 0=box */
        nw_emit_body_begin(&b, 0, 0);
        wi_get(&b, 0); wi_addr32(&b); wi_i64c(&b, 0); wi_i64store(&b, 8);
        break;
    case WH_STR_CONCAT: { /* params 0=a 1=alen 2=b 3=blen; locals 4=total 5=p 6=i */
        nw_emit_body_begin(&b, 3, 0);
        wi_get(&b, 1); wi_get(&b, 3); REP(0x7C); wi_set(&b, 4);
        wi_get(&b, 4); wi_i64c(&b, 1); REP(0x7C); wi_call(&b, g_nw_hbase + WH_ALLOC); wi_set(&b, 5);
        wi_get(&b, 4); wi_gset(&b, 1);
        /* 堆耗尽: p==0 时安全返回空串 (len 已置 0), 不写线性内存 0 地址 */
        wi_get(&b, 5); REP(0x50); REP(0x04); REP(0x40);
            wi_i64c(&b, 0); wi_gset(&b, 1); wi_i64c(&b, 0); REP(0x0F); REP(0x0B);
        COPY_LOOP(wi_get(&b, 5), wi_i64c(&b, 0), wi_get(&b, 0), wi_i64c(&b, 0), 1, 6);
        COPY_LOOP(wi_get(&b, 5), wi_get(&b, 1), wi_get(&b, 2), wi_i64c(&b, 0), 3, 6);
        wi_get(&b, 5); wi_get(&b, 4); REP(0x7C); wi_addr32(&b); wi_i64c(&b, 0); wi_u8store(&b, 0);
        wi_get(&b, 5);
        break;
    }
    case WH_STR_CMP: { /* params 0=a 1=alen 2=b 3=blen; locals 4=n 5=i 6=ca 7=cb
         * 比较 opcode 的符号性按操作数分两类, 别只看缩写猜:
         *   长度/计数 (alen/blen/n/i, 非负 i64) → s 版: 0x53 i64.lt_s / 0x55 i64.gt_s
         *   字节值 (ca/cb 由 i64.load8_u 得 0..255) → u 版: 0x54 i64.lt_u / 0x56 i64.gt_u
         *   后者用 u 版更贴切 (s 版在 0..255 上等价), 注释一律写完整 opcode 名。 */
        nw_emit_body_begin(&b, 4, 0);
        wi_get(&b, 1); wi_get(&b, 3); REP(0x53); /* i64.lt_s: alen < blen */
        REP(0x04); REP(0x7E); wi_get(&b, 1); REP(0x05); wi_get(&b, 3); REP(0x0B); wi_set(&b, 4);
        wi_i64c(&b, 0); wi_set(&b, 5);
        REP(0x02); REP(0x40); REP(0x03); REP(0x40);
            wi_get(&b, 5); wi_get(&b, 4); REP(0x59); wi_op(&b,0x0D); w_u32(&b,1);
            wi_get(&b, 0); wi_get(&b, 5); REP(0x7C); wi_addr32(&b); wi_u8load(&b, 0); wi_set(&b, 6);
            wi_get(&b, 2); wi_get(&b, 5); REP(0x7C); wi_addr32(&b); wi_u8load(&b, 0); wi_set(&b, 7);
            wi_get(&b, 6); wi_get(&b, 7); REP(0x54); /* i64.lt_u: ca < cb */
            REP(0x04); REP(0x40); wi_i64c(&b, -1); REP(0x0F); REP(0x0B); /* return -1 */
            wi_get(&b, 6); wi_get(&b, 7); REP(0x56); /* i64.gt_u: ca > cb */
            REP(0x04); REP(0x40); wi_i64c(&b, 1); REP(0x0F); REP(0x0B);  /* return 1 */
            wi_get(&b, 5); wi_i64c(&b, 1); REP(0x7C); wi_set(&b, 5);
            REP(0x0C); w_u32(&b, 0);
        REP(0x0B); REP(0x0B);
        wi_get(&b, 1); wi_get(&b, 3); REP(0x53); /* i64.lt_s: alen < blen */
        REP(0x04); REP(0x7E); wi_i64c(&b, -1); REP(0x05);
            wi_get(&b, 1); wi_get(&b, 3); REP(0x55); /* i64.gt_s: alen > blen */
            REP(0x04); REP(0x7E); wi_i64c(&b, 1); REP(0x05); wi_i64c(&b, 0); REP(0x0B);
        REP(0x0B);
        break;
    }
    case WH_STR_AT: /* params 0=a 1=alen 2=idx */
        nw_emit_body_begin(&b, 0, 0);
        wi_get(&b, 2); wi_i64c(&b, 0); REP(0x53);
        wi_get(&b, 2); wi_get(&b, 1); REP(0x59);
        REP(0x72); /* i32.or */
        REP(0x04); REP(0x7E); wi_i64c(&b, 0); REP(0x05);
            wi_get(&b, 0); wi_get(&b, 2); REP(0x7C); wi_addr32(&b); wi_u8load(&b, 0);
        REP(0x0B);
        break;
    case WH_STR_SET_AT: { /* params 0=a 1=alen 2=idx 3=ch; locals 4=nlen 5=p 6=i */
        nw_emit_body_begin(&b, 3, 0);
        wi_get(&b, 2); wi_i64c(&b, 0); REP(0x53);
        REP(0x04); REP(0x7E); wi_get(&b, 1); REP(0x05);
            wi_get(&b, 2); wi_get(&b, 1); REP(0x59);
            REP(0x04); REP(0x7E); wi_get(&b, 2); wi_i64c(&b, 1); REP(0x7C);
            REP(0x05); wi_get(&b, 1); REP(0x0B);
        REP(0x0B); wi_set(&b, 4);
        wi_get(&b, 4); wi_i64c(&b, 1); REP(0x7C); wi_call(&b, g_nw_hbase + WH_ALLOC); wi_set(&b, 5);
        wi_get(&b, 4); wi_gset(&b, 1);
        /* 堆耗尽: p==0 时安全返回空串 (len 已置 0), 不写线性内存 0 地址 */
        wi_get(&b, 5); REP(0x50); REP(0x04); REP(0x40);
            wi_i64c(&b, 0); wi_gset(&b, 1); wi_i64c(&b, 0); REP(0x0F); REP(0x0B);
        COPY_LOOP(wi_get(&b, 5), wi_i64c(&b, 0), wi_get(&b, 0), wi_i64c(&b, 0), 1, 6);
        wi_get(&b, 1); wi_set(&b, 6); /* i = alen, 填充 [alen, nlen) */
        REP(0x02); REP(0x40); REP(0x03); REP(0x40);
            wi_get(&b, 6); wi_get(&b, 4); REP(0x59); wi_op(&b,0x0D); w_u32(&b,1);
            wi_get(&b, 5); wi_get(&b, 6); REP(0x7C); wi_addr32(&b); wi_i64c(&b, 0); wi_u8store(&b, 0);
            wi_get(&b, 6); wi_i64c(&b, 1); REP(0x7C); wi_set(&b, 6);
            REP(0x0C); w_u32(&b, 0);
        REP(0x0B); REP(0x0B);
        wi_get(&b, 5); wi_get(&b, 2); REP(0x7C); wi_addr32(&b); wi_get(&b, 3); wi_u8store(&b, 0);
        wi_get(&b, 5); wi_get(&b, 4); REP(0x7C); wi_addr32(&b); wi_i64c(&b, 0); wi_u8store(&b, 0);
        wi_get(&b, 5);
        break;
    }
    case WH_ROUND: { /* §8 params: 0=x_bits 1=mode 2=N 3=d; locals 4=i 5=pw_bits 6=digit 7=carry */
        nw_emit_body_begin(&b, 4, 0);
        /* mode==0: 默认四舍五入 (half away from zero), 用 ±0.5 + 向零截断展开 */
        wi_get(&b, 1); REP(0x50);            /* i64.eqz -> i32 */
        REP(0x04); REP(0x40);               /* if (void) */
            wi_get(&b, 0); REP(0xBF);       /* x (f64) */
            w_f64_0(&b); REP(0x66);         /* f64.ge: x >= 0.0 */
            REP(0x04); REP(0x40);           /* if (void) */
                wi_get(&b, 0); REP(0xBF); w_f64(&b, 0.5); REP(0xA0); /* f64.add */
                REP(0xB0); REP(0x0F);       /* i64.trunc_f64_s; return */
            REP(0x05);                      /* else */
                wi_get(&b, 0); REP(0xBF); REP(0x9A); /* f64.neg */
                w_f64(&b, 0.5); REP(0xA0); REP(0xB0);
                wi_i64c(&b, -1); REP(0x7E); /* i64.mul → 取负 */
                REP(0x0F);                  /* return */
            REP(0x0B);                      /* end if */
        REP(0x0B);                          /* end outer if */

        /* 自定义进位: x < 0 → unreachable (等价运行期 E1080 报错) */
        wi_get(&b, 0); REP(0xBF); w_f64_0(&b); REP(0x63); /* f64.lt */
        REP(0x04); REP(0x40); REP(0x00); REP(0x0B);       /* if unreachable end */

        /* pw = 10^N: pw_bits 从 1.0 起循环 N 次乘 10.0 */
        wi_i64c(&b, 0x3FF0000000000000LL); wi_set(&b, 5); /* 1.0 位模式 */
        wi_i64c(&b, 0); wi_set(&b, 4);                    /* i = 0 */
        REP(0x02); REP(0x40); REP(0x03); REP(0x40);       /* block / loop */
            wi_get(&b, 4); wi_get(&b, 2); REP(0x53);      /* i64.lt_s: i < N */
            REP(0x45); REP(0x0D); w_u32(&b, 1);           /* eqz + br_if 1: 退出 */
            wi_get(&b, 5); REP(0xBF);                     /* f64.reinterpret_i64: pw */
            w_f64(&b, 10.0); REP(0xA2);                   /* f64.mul */
            REP(0xBD); wi_set(&b, 5);                     /* i64.reinterpret_f64 → pw_bits */
            wi_get(&b, 4); wi_i64c(&b, 1); REP(0x7C); wi_set(&b, 4);
            REP(0x0C); w_u32(&b, 0);                      /* br 0 */
        REP(0x0B); REP(0x0B);

        /* digit_N = ((i64)((x - floor(x)) * pw)) % 10 */
        wi_get(&b, 0); REP(0xBF);                  /* x */
        wi_get(&b, 0); REP(0xBF); REP(0x9C);       /* f64.floor(x) */
        REP(0xA1);                                 /* f64.sub → frac */
        wi_get(&b, 5); REP(0xBF);                  /* pw */
        REP(0xA2); REP(0xB0);                      /* f64.mul + i64.trunc_f64_s */
        wi_i64c(&b, 10); REP(0x81); wi_set(&b, 6); /* i64.rem_s → digit */

        /* carry = digit <cmp> d, 四种 mode 用 select 选 1/0 */
        wi_i64c(&b, 0); wi_set(&b, 7);
#define ROUND_CMP(SELF, CMPOP) \
        wi_get(&b, 1); wi_i64c(&b, SELF); REP(0x51); REP(0x04); REP(0x40); \
            wi_i64c(&b, 1); wi_i64c(&b, 0); \
            wi_get(&b, 6); wi_get(&b, 3); REP(CMPOP); \
            REP(0x1B); wi_set(&b, 7); \
        REP(0x0B);
        ROUND_CMP(1, 0x55);  /* >  : i64.gt_s */
        ROUND_CMP(2, 0x59);  /* >= : i64.ge_s */
        ROUND_CMP(3, 0x53);  /* <  : i64.lt_s */
        ROUND_CMP(4, 0x57);  /* <= : i64.le_s */
#undef ROUND_CMP

        /* 严格比较 (mode 1/3) 且 digit == d 且未进位 → 回落默认四舍五入 */
        wi_get(&b, 7); REP(0x50);                 /* carry == 0 */
        wi_get(&b, 6); wi_get(&b, 3); REP(0x51);  /* digit == d */
        REP(0x71);                                 /* i32.and */
        wi_get(&b, 1); wi_i64c(&b, 1); REP(0x51);
        wi_get(&b, 1); wi_i64c(&b, 3); REP(0x51);
        REP(0x72); REP(0x71);                      /* (mode==1 || mode==3) & ... */
        REP(0x04); REP(0x40);
            wi_get(&b, 0); REP(0xBF); w_f64(&b, 0.5); REP(0xA0); REP(0xB0);
            REP(0x0F);                              /* return floor(x+0.5) */
        REP(0x0B);

        /* 结果: floor(x) + carry */
        wi_get(&b, 0); REP(0xBF); REP(0x9C); REP(0xB0);
        wi_get(&b, 7); REP(0x7C);                 /* i64.add */
        break;
    }

    case WH_BOX_SUM: { /* param 0=box; locals 1=i 2=sum 3=size 4=items */
        nw_emit_body_begin(&b, 4, 0);
        wi_get(&b, 0); wi_addr32(&b); wi_i64load(&b, 8); wi_set(&b, 3);
        wi_get(&b, 0); wi_addr32(&b); wi_i64load(&b, 0); wi_set(&b, 4);
        wi_i64c(&b, 0); wi_set(&b, 2);
        wi_i64c(&b, 0); wi_set(&b, 1);
        REP(0x02); REP(0x40); REP(0x03); REP(0x40);
            wi_get(&b, 1); wi_get(&b, 3); REP(0x59); REP(0x0D); w_u32(&b, 1); /* i>=size → 出 */
            wi_get(&b, 2);
            wi_get(&b, 4); wi_get(&b, 1); wi_i64c(&b, 3); REP(0x86); REP(0x7C); wi_addr32(&b);
            wi_i64load(&b, 0);
            REP(0x7C); wi_set(&b, 2);
            wi_get(&b, 1); wi_i64c(&b, 1); REP(0x7C); wi_set(&b, 1);
            REP(0x0C); w_u32(&b, 0);
        REP(0x0B); REP(0x0B);
        wi_get(&b, 2);
        break;
    }
    case WH_BOX_REVERSE: { /* param 0=box; locals 1=i 2=j 3=t 4=items 5=size */
        nw_emit_body_begin(&b, 5, 0);
        wi_get(&b, 0); wi_addr32(&b); wi_i64load(&b, 8); wi_set(&b, 5);
        wi_get(&b, 0); wi_addr32(&b); wi_i64load(&b, 0); wi_set(&b, 4);
        wi_i64c(&b, 0); wi_set(&b, 1);
        wi_get(&b, 5); wi_i64c(&b, 1); REP(0x7D); wi_set(&b, 2); /* j = size-1 */
        REP(0x02); REP(0x40); REP(0x03); REP(0x40);
            wi_get(&b, 1); wi_get(&b, 2); REP(0x59); REP(0x0D); w_u32(&b, 1); /* i>=j → 出 */
            /* addr_i = items + i*8, addr_j = items + j*8 */
            wi_get(&b, 4); wi_get(&b, 1); wi_i64c(&b, 3); REP(0x86); REP(0x7C); wi_addr32(&b);
            wi_i64load(&b, 0); wi_set(&b, 3); /* t = items[i] */
            wi_get(&b, 4); wi_get(&b, 1); wi_i64c(&b, 3); REP(0x86); REP(0x7C); wi_addr32(&b);
            wi_get(&b, 4); wi_get(&b, 2); wi_i64c(&b, 3); REP(0x86); REP(0x7C); wi_addr32(&b);
            wi_i64load(&b, 0); wi_i64store(&b, 0);
            wi_get(&b, 4); wi_get(&b, 2); wi_i64c(&b, 3); REP(0x86); REP(0x7C); wi_addr32(&b);
            wi_get(&b, 3); wi_i64store(&b, 0);
            wi_get(&b, 1); wi_i64c(&b, 1); REP(0x7C); wi_set(&b, 1);
            wi_get(&b, 2); wi_i64c(&b, 1); REP(0x7D); wi_set(&b, 2);
            REP(0x0C); w_u32(&b, 0);
        REP(0x0B); REP(0x0B);
        wi_get(&b, 0);
        break;
    }
    case WH_STR_FIND: { /* params 0=a 1=alen 2=b 3=blen; local 4=i
         * 复用已验证的 WH_STR_CMP 逐段比较, 避免手写内层匹配循环。 */
        nw_emit_body_begin(&b, 1, 0);
        wi_get(&b, 3); REP(0x50); REP(0x04); REP(0x40);
            wi_i64c(&b, 0); REP(0x0F); REP(0x0B); /* blen==0 → 0 */
        /* 与 mh_str_find 同构: blen>alen / a==0 / b==0 → -1。
         * 三目标统一空指针语义后, WASM 侧不再需要特例。 */
        wi_get(&b, 3); wi_get(&b, 1); REP(0x55);
        wi_get(&b, 0); REP(0x50); REP(0x72);
        wi_get(&b, 2); REP(0x50); REP(0x72);
        REP(0x04); REP(0x40); wi_i64c(&b, -1); REP(0x0F); REP(0x0B);
        wi_i64c(&b, 0); wi_set(&b, 4); /* i=0 */
        REP(0x02); REP(0x40); REP(0x03); REP(0x40); /* B / L */
            wi_get(&b, 4); wi_get(&b, 3); REP(0x7C); wi_get(&b, 1); REP(0x55);
            REP(0x0D); w_u32(&b, 1);   /* i+blen>alen → 出 B */
            wi_get(&b, 0); wi_get(&b, 4); REP(0x7C); /* a+i */
            wi_get(&b, 3); wi_get(&b, 2); wi_get(&b, 3); /* blen, b, blen */
            wi_call(&b, g_nw_hbase + WH_STR_CMP);
            REP(0x50); /* 相等 → i32 1 */
            REP(0x04); REP(0x40); wi_get(&b, 4); REP(0x0F); REP(0x0B);
            wi_get(&b, 4); wi_i64c(&b, 1); REP(0x7C); wi_set(&b, 4);
            REP(0x0C); w_u32(&b, 0);
        REP(0x0B); REP(0x0B);
        wi_i64c(&b, -1);
        break;
    }
    default: break;
    }
    REP(0x0B);
#undef COPY_LOOP
#undef REP
    w_u32(sec, (uint32_t)b.len);
    ncb_write(sec, b.buf, b.len);
    free(b.buf);
}

static int nw_expr(NW *w, Expr *e, char *err, int errsz);
static int nw_stmt(NW *w, Stmt *s, char *err, int errsz);
static int nw_neg(NW *w, Expr *operand, char *err, int errsz);
/* 字符串值表达式: 栈顶压两个 i64 —— ptr, len (len 在栈顶) */
static int nw_str_expr(NW *w, Expr *e, char *err, int errsz) {
    if (!e) { wi_i64c(&w->w, 0); wi_i64c(&w->w, 0); return 0; }
    if (e->type == EXPR_STRING) {
        int si = nw_add_string(w, e->u.str.s);
        if (si < 0) { snprintf(err, errsz, "字符串常量太多, 数据区的小纸条写不下了"); return 1; }
        wi_i64c(&w->w, w->str_off[si]);
        wi_i64c(&w->w, (int64_t)strlen(e->u.str.s));
        return 0;
    }
    if (e->type == EXPR_IDENT) {
        int idx = nw_local_ident(w, e);
        if (idx < 0) { snprintf(err, errsz, "局部变量塞太多了, 栈帧表示已经爆仓"); return 1; }
        if (!nc_is_strtype(w->locals[idx].type)) {
            snprintf(err, errsz, "变量 '%s' 不是字符串, 字符串helper表示无能为力", e->u.ident.name);
            return 1;
        }
        nw_vget(w, idx, 0); /* ptr */
        nw_vget(w, idx, 1); /* len */
        return 0;
    }
    if (e->type == EXPR_BINARY && e->u.binary.op == TOK_PLUS) {
        if (nw_str_expr(w, e->u.binary.left, err, errsz)) return 1;
        if (nw_str_expr(w, e->u.binary.right, err, errsz)) return 1;
        wi_call(&w->w, g_nw_hbase + WH_STR_CONCAT); /* → ptr, global1 = len */
        wi_gget(&w->w, 1);                        /* → len */
        return 0;
    }
    snprintf(err, errsz, "这个字符串表达式直译后端没见过 (翻遍了菜谱也没有)");
    return 1;
}
/* 表达式结果是否为双精度浮点 */
static int nw_is_f64(Expr *e) {
    if (!e) return 0;
    if (e->type == EXPR_NUMBER) return !e->u.num.is_int;
    return nc_is_f64(e->value_type);
}
/* 求值为 f64 栈顶: 整数结果需 f64.convert_i64_s */
static int nw_f64_operand(NW *w, Expr *e, char *err, int errsz) {
    if (nw_expr(w, e, err, errsz)) return 1;
    if (!nw_is_f64(e)) wi_op(&w->w, 0xB9); /* f64.convert_i64_s */
    return 0;
}
static int nw_is_str_expr(Expr *e) {
    return e && (nc_is_strtype(e->value_type) || e->type == EXPR_STRING);
}
static int nw_cmp_op(TokenType op) {
    return op == TOK_EQ || op == TOK_NE || op == TOK_LT_OP ||
           op == TOK_GT_OP || op == TOK_LE || op == TOK_GE;
}

/* 条件: 栈顶压 i32 (1 = 真) */
static int nw_cond(NW *w, Expr *e, char *err, int errsz) {
    if (e->type == EXPR_BINARY && nw_cmp_op(e->u.binary.op)) {
        TokenType op = e->u.binary.op;
        /* 浮点比较 */
        if (nw_is_f64(e->u.binary.left) || nw_is_f64(e->u.binary.right)) {
            if (nw_f64_operand(w, e->u.binary.left, err, errsz)) return 1;
            if (nw_f64_operand(w, e->u.binary.right, err, errsz)) return 1;
            switch (op) {
            case TOK_EQ: wi_op(&w->w, 0x61); break;
            case TOK_NE: wi_op(&w->w, 0x62); break;
            case TOK_LT_OP: wi_op(&w->w, 0x63); break;
            case TOK_GT_OP: wi_op(&w->w, 0x64); break;
            case TOK_LE: wi_op(&w->w, 0x65); break;
            case TOK_GE: wi_op(&w->w, 0x66); break;
            }
            return 0;
        }
        /* 字符串比较: mh_str_cmp 返回 i64 (-1/0/1), 与 0 比较成 i32 条件 */
        if (nw_is_str_expr(e->u.binary.left) || nw_is_str_expr(e->u.binary.right)) {
            if (nw_str_expr(w, e->u.binary.left, err, errsz)) return 1;
            if (nw_str_expr(w, e->u.binary.right, err, errsz)) return 1;
            wi_call(&w->w, g_nw_hbase + WH_STR_CMP);
            wi_i64c(&w->w, 0);
            switch (op) {
            case TOK_EQ: wi_op(&w->w, 0x51); break; /* i64.eq */
            case TOK_NE: wi_op(&w->w, 0x52); break;
            case TOK_LT_OP: wi_op(&w->w, 0x53); break;
            case TOK_GT_OP: wi_op(&w->w, 0x55); break;
            case TOK_LE: wi_op(&w->w, 0x57); break;
            case TOK_GE: wi_op(&w->w, 0x59); break;
            }
            return 0;
        }
        if (nw_expr(w, e->u.binary.left, err, errsz)) return 1;
        if (nw_expr(w, e->u.binary.right, err, errsz)) return 1;
        switch (op) {
        case TOK_EQ: wi_op(&w->w, 0x51); break;
        case TOK_NE: wi_op(&w->w, 0x52); break;
        case TOK_LT_OP: wi_op(&w->w, 0x53); break;
        case TOK_GT_OP: wi_op(&w->w, 0x55); break;
        case TOK_LE: wi_op(&w->w, 0x57); break;
        case TOK_GE: wi_op(&w->w, 0x59); break;
        }
        return 0;
    }
    /* 浮点真值: x != 0.0 */
    if (nw_is_f64(e)) {
        if (nw_expr(w, e, err, errsz)) return 1;
        w_f64_0(&w->w);
        wi_op(&w->w, 0x62); /* f64.ne */
        return 0;
    }
    if (nw_expr(w, e, err, errsz)) return 1;
    wi_op(&w->w, 0x50); /* i64.eqz → i32 */
    wi_op(&w->w, 0x45); /* i32.eqz → 1 if nonzero */
    return 0;
}

static int nw_expr(NW *w, Expr *e, char *err, int errsz) {
    if (!e) { wi_i64c(&w->w, 0); return 0; }
    switch (e->type) {
    case EXPR_NUMBER:
        if (!e->u.num.is_int) w_f64(&w->w, e->u.num.dval);
        else wi_i64c(&w->w, e->u.num.ival);
        return 0;
    case EXPR_IDENT: {
        int idx = nw_local_ident(w, e);
        if (idx < 0) { snprintf(err, errsz, "局部变量塞太多了, 栈帧表示已经爆仓"); return 1; }
        if (w->frame_mode && nc_is_f64(w->locals[idx].type)) {
            nw_vget(w, idx, 0);
            wi_op(&w->w, 0xBF); /* f64.reinterpret_i64: 帧槽按 64 位位模式存 double */
            return 0;
        }
        nw_vget(w, idx, 0);
        if (!nc_is_f64(w->locals[idx].type)) nw_extend_type(w, w->locals[idx].type);
        return 0;
    }
    case EXPR_INDEX: {
        VarType bt = e->u.index.base->value_type;
        if (bt == TYPE_BUF) {
            if (!w->frame_mode) { MAZ_SEM_BUG(err, errsz, "WASM buf 构造未进入 frame_mode"); return 1; }
            Expr *base = e->u.index.base;
            if (base->type != EXPR_IDENT) { snprintf(err, errsz, "buf 下标只支持直接变量引用"); return 1; }
            int bi = nw_find_ex(w, base->u.ident.name, nw_ident_type(base));
            if (bi < 0 || w->locals[bi].type != TYPE_BUF) { snprintf(err, errsz, "buf 变量未登记"); return 1; }
            if (nw_expr(w, e->u.index.index, err, errsz)) return 1;
            nw_buf_load8(w, (uint32_t)w->locals[bi].idx);
            return 0;
        }
        if (bt == TYPE_BOX) {
            if (nw_expr(w, e->u.index.base, err, errsz)) return 1;
            if (nw_expr(w, e->u.index.index, err, errsz)) return 1;
            wi_call(&w->w, g_nw_hbase + WH_BOX_AT);
        } else {
            if (nw_str_expr(w, e->u.index.base, err, errsz)) return 1;
            if (nw_expr(w, e->u.index.index, err, errsz)) return 1;
            wi_call(&w->w, g_nw_hbase + WH_STR_AT);
        }
        return 0;
    }
    case EXPR_LEN: {
        VarType bt = e->u.len.expr->value_type;
        if (bt == TYPE_BUF) {
            Expr *be = e->u.len.expr;
            if (be->type != EXPR_IDENT) { snprintf(err, errsz, "len(buf) 只支持直接变量引用"); return 1; }
            int bi = nw_find_ex(w, be->u.ident.name, nw_ident_type(be));
            if (bi < 0 || w->locals[bi].type != TYPE_BUF) { snprintf(err, errsz, "buf 变量未登记"); return 1; }
            wi_i64c(&w->w, w->locals[bi].buf_len);
        } else if (bt == TYPE_BOX) {
            if (nw_expr(w, e->u.len.expr, err, errsz)) return 1;
            wi_call(&w->w, g_nw_hbase + WH_BOX_LEN);
        } else {
            /* nw_str_expr 压 [ptr, len] (len 在栈顶), 借 global 2 暂存 len 后丢掉 ptr */
            if (nw_str_expr(w, e->u.len.expr, err, errsz)) return 1;
            wi_gset(&w->w, 2); /* 弹出 len 暂存 */
            wi_op(&w->w, 0x1A); /* drop ptr */
            wi_gget(&w->w, 2); /* 压回 len */
        }
        return 0;
    }
    case EXPR_FIELD: {
        if (!w->frame_mode) { MAZ_SEM_BUG(err, errsz, "WASM struct 构造未进入 frame_mode"); return 1; }
        if (e->u.field.base->type != EXPR_IDENT) {
            snprintf(err, errsz, "字段访问只支持 p.x 形式 (编译器小姐还没学会套娃)");
            return 1;
        }
        uint32_t foff; VarType fty;
        if (nw_field_offset(w, e->u.field.base->u.ident.name, e->u.field.name, &foff, &fty) < 0) {
            snprintf(err, errsz, "结构体里找不到字段 '%s'", e->u.field.name); return 1;
        }
        nw_fload(w, foff);
        if (nc_is_f64(fty)) wi_op(&w->w, 0xBF); /* f64.reinterpret_i64 */
        else nw_extend_type(w, fty);
        return 0;
    }
    case EXPR_ADDRESSOF: {
        if (!w->frame_mode) { MAZ_SEM_BUG(err, errsz, "WASM pointer 构造未进入 frame_mode"); return 1; }
        int idx = -1;
        for (int i = 0; i < w->nlocals; i++)
            if (strcmp(w->locals[i].name, e->u.addr.name) == 0) { idx = i; break; }
        if (idx < 0) { snprintf(err, errsz, "变量 '%s' 未登记 (取地址时找不到人)", e->u.addr.name); return 1; }
        wi_get(&w->w, (uint32_t)w->base_local); /* i32 当前帧基 */
        wi_i32c(&w->w, w->locals[idx].idx);     /* 帧内偏移 */
        wi_op(&w->w, 0x6A);                     /* i32.add → 线性内存地址 */
        wi_op(&w->w, 0xAD);                     /* i64.extend_i32_u → i64 指针 */
        return 0;
    }
    case EXPR_DEREF: {
        if (nw_expr(w, e->u.deref.ptr, err, errsz)) return 1; /* i64 地址 */
        wi_addr32(&w->w); /* i32.wrap_i64 */
        VarType base = nc_expr_type(e);
        if (base == TYPE_UNKNOWN || base == 0) base = e->ptr_base;
        if (base == TYPE_UNKNOWN || base == 0) base = TYPE_INT;
        if (nc_is_f64(base)) {
            wi_i64load(&w->w, 0); wi_op(&w->w, 0xBF); /* i64.load + f64.reinterpret_i64 */
            return 0;
        }
        int bits = nc_type_bits(base);
        unsigned op = 0x29, align = 3; /* i64.load 默认 */
        if (bits == 8 || bits == 16 || bits == 32) {
            align = 0;
            op = nc_type_unsigned(base)
                ? (bits == 8 ? 0x31 : bits == 16 ? 0x33 : 0x35)
                : (bits == 8 ? 0x30 : bits == 16 ? 0x32 : 0x34);
        }
        ncb_put8(&w->w, op); w_u32(&w->w, align); w_u32(&w->w, 0);
        return 0;
    }
    case EXPR_BINARY: {
        TokenType op = e->u.binary.op;
        /* 字符串比较 */
        if (nw_is_str_expr(e->u.binary.left) || nw_is_str_expr(e->u.binary.right)) {
            if (!nw_cmp_op(op)) {
                snprintf(err, errsz, "字符串只支持拼接和比较, 编译器小姐拒绝做这道算术题");
                return 1;
            }
            if (nw_str_expr(w, e->u.binary.left, err, errsz)) return 1;
            if (nw_str_expr(w, e->u.binary.right, err, errsz)) return 1;
            wi_call(&w->w, g_nw_hbase + WH_STR_CMP);
            wi_i64c(&w->w, 0);
            switch (op) {
            case TOK_EQ: wi_op(&w->w, 0x51); break;
            case TOK_NE: wi_op(&w->w, 0x52); break;
            case TOK_LT_OP: wi_op(&w->w, 0x53); break;
            case TOK_GT_OP: wi_op(&w->w, 0x55); break;
            case TOK_LE: wi_op(&w->w, 0x57); break;
            case TOK_GE: wi_op(&w->w, 0x59); break;
            }
            wi_op(&w->w, 0xAD); /* i32 → i64 */
            return 0;
        }
        /* 浮点运算 */
        if (nw_is_f64(e) || nw_is_f64(e->u.binary.left) || nw_is_f64(e->u.binary.right)) {
            if (nw_f64_operand(w, e->u.binary.left, err, errsz)) return 1;
            if (nw_f64_operand(w, e->u.binary.right, err, errsz)) return 1;
            switch (op) {
            case TOK_PLUS: wi_op(&w->w, 0xA0); break; /* f64.add */
            case TOK_MINUS: case TOK_MINUS_OP: wi_op(&w->w, 0xA1); break;
            case TOK_MUL: wi_op(&w->w, 0xA2); break;
            case TOK_DIV: wi_op(&w->w, 0xA3); break;
            case TOK_EQ: wi_op(&w->w, 0x61); goto fextend;
            case TOK_NE: wi_op(&w->w, 0x62); goto fextend;
            case TOK_LT_OP: wi_op(&w->w, 0x63); goto fextend;
            case TOK_GT_OP: wi_op(&w->w, 0x64); goto fextend;
            case TOK_LE: wi_op(&w->w, 0x65); goto fextend;
            case TOK_GE: wi_op(&w->w, 0x66); goto fextend;
            default: snprintf(err, errsz, "浮点数不支持这个运算符 (位运算对小数没意义)"); return 1;
            }
            return 0;
        fextend:
            wi_op(&w->w, 0xAD);
            return 0;
        }
        /* 逻辑运算: 短路求值, 结果 i64 0/1 */
        if (op == TOK_LAND || op == TOK_LOR) {
            int is_and = (op == TOK_LAND);
            if (nw_expr(w, e->u.binary.left, err, errsz)) return 1;
            wi_op(&w->w, 0x50); wi_op(&w->w, 0x45);
            wi_op(&w->w, 0x04); wi_op(&w->w, 0x7E);
            if (is_and) {
                if (nw_expr(w, e->u.binary.right, err, errsz)) return 1;
                wi_op(&w->w, 0x50); wi_op(&w->w, 0x45); wi_op(&w->w, 0xAD);
                wi_op(&w->w, 0x05);
                wi_i64c(&w->w, 0);
            } else {
                wi_i64c(&w->w, 1);
                wi_op(&w->w, 0x05);
                if (nw_expr(w, e->u.binary.right, err, errsz)) return 1;
                wi_op(&w->w, 0x50); wi_op(&w->w, 0x45); wi_op(&w->w, 0xAD);
            }
            wi_op(&w->w, 0x0B);
            return 0;
        }
        /* 整数运算 */
        if (nw_expr(w, e->u.binary.left, err, errsz)) return 1;
        if (nw_expr(w, e->u.binary.right, err, errsz)) return 1;
        switch (op) {
        case TOK_PLUS: wi_op(&w->w, 0x7C); break;
        case TOK_MINUS: case TOK_MINUS_OP: wi_op(&w->w, 0x7D); break;
        case TOK_MUL: wi_op(&w->w, 0x7E); break;
        case TOK_DIV: wi_op(&w->w, 0x7F); break;
        case TOK_MOD: wi_op(&w->w, 0x81); break;
        case TOK_AMPERSAND: wi_op(&w->w, 0x83); break;
        case TOK_BIT_OR:  wi_op(&w->w, 0x84); break;
        case TOK_BIT_XOR: wi_op(&w->w, 0x85); break;
        case TOK_SHL: wi_op(&w->w, 0x86); break;
        case TOK_SHR: wi_op(&w->w, 0x87); break;
        case TOK_EQ: wi_op(&w->w, 0x51); goto iextend;
        case TOK_NE: wi_op(&w->w, 0x52); goto iextend;
        case TOK_LT_OP: wi_op(&w->w, 0x53); goto iextend;
        case TOK_GT_OP: wi_op(&w->w, 0x55); goto iextend;
        case TOK_LE: wi_op(&w->w, 0x57); goto iextend;
        case TOK_GE: wi_op(&w->w, 0x59); goto iextend;
        default: snprintf(err, errsz, "这个二元运算符直译后端没配对成功 → 走 C 模式 (备选)"); return 1;
        }
        /* int 为 32 位有符号: 整数运算结果按类型截断, 与 C 回退一致 */
        nw_trunc_type(w, nc_expr_type(e));
        return 0;
    iextend:
        wi_op(&w->w, 0xAD);
        return 0;
    }
    case EXPR_UNARY:
        if (nw_is_f64(e) || nw_is_f64(e->u.unary.operand)) {
            if (nw_f64_operand(w, e->u.unary.operand, err, errsz)) return 1;
            if (e->u.unary.op == TOK_NOT) {
                w_f64_0(&w->w); wi_op(&w->w, 0x62); /* f64.ne */
                wi_op(&w->w, 0xAD);
            } else if (e->u.unary.op == TOK_BIT_NOT) {
                snprintf(err, errsz, "浮点数和 ~ 是两码事, 编译器小姐拒绝按位取反小数");
                return 1;
            } else wi_op(&w->w, 0x9A); /* f64.neg */
            return 0;
        }
        if (e->u.unary.op == TOK_NOT) {
            if (nw_expr(w, e->u.unary.operand, err, errsz)) return 1;
            wi_op(&w->w, 0x50); wi_op(&w->w, 0x45); wi_op(&w->w, 0xAD);
            return 0;
        }
        if (e->u.unary.op == TOK_BIT_NOT) {
            if (nw_expr(w, e->u.unary.operand, err, errsz)) return 1;
            wi_i64c(&w->w, -1); wi_op(&w->w, 0x85);
            nw_trunc_type(w, nc_expr_type(e));
            return 0;
        }
        if (nw_neg(w, e->u.unary.operand, err, errsz)) return 1;
        nw_trunc_type(w, nc_expr_type(e));
        return 0;
    case EXPR_CALL: {
        if (nc_is_builtin_method(e->u.call.name)) {
            /* M2S10: find 的两个 txt 参数各展开为 (ptr,len) 两个 i64 槽 */
            if (strcmp(e->u.call.name, "__maz_method_find") == 0) {
                if (e->u.call.argc != 2) { snprintf(err, errsz, "find 要 2 个参数"); return 1; }
                if (nw_str_expr(w, e->u.call.args[0], err, errsz)) return 1;
                if (nw_str_expr(w, e->u.call.args[1], err, errsz)) return 1;
                wi_call(&w->w, g_nw_hbase + WH_STR_FIND);
                return 0;
            }
            int hidx = -1;
            if (strcmp(e->u.call.name, "__maz_method_push") == 0) hidx = WH_BOX_PUSH;
            else if (strcmp(e->u.call.name, "__maz_method_pop") == 0) hidx = WH_BOX_POP;
            else if (strcmp(e->u.call.name, "__maz_method_clear") == 0) hidx = WH_BOX_CLEAR;
            else if (strcmp(e->u.call.name, "__maz_method_sum") == 0) hidx = WH_BOX_SUM;
            else if (strcmp(e->u.call.name, "__maz_method_reverse") == 0) hidx = WH_BOX_REVERSE;
            for (int i = 0; i < e->u.call.argc; i++)
                if (nw_expr(w, e->u.call.args[i], err, errsz)) return 1;
            wi_call(&w->w, g_nw_hbase + hidx);
            /* 只有 WH_BOX_REVERSE 的签名带 i64 返回 (为复用 box 指针),
             * 语句形式需丢弃; push/pop/clear 本来就是 (i64..)->()。 */
            if (hidx == WH_BOX_REVERSE) wi_op(&w->w, 0x1A);
            return 0;
        }
        int fi = nw_find_func(w, e->u.call.name);
        if (fi < 0) { MAZ_SEM_BUG(err, errsz, "EXPR_CALL 查函数落空: %s", e->u.call.name); return 1; }
        Stmt *fs = w->funcs[fi].stmt;
        for (int i = 0; i < e->u.call.argc; i++) {
            VarType pt = (i < fs->u.func.param_count) ? fs->u.func.params[i].ts.type : TYPE_UNKNOWN;
            Expr *arg = e->u.call.args[i];
            if (nc_is_strtype(pt)) {
                if (nw_str_expr(w, arg, err, errsz)) return 1; /* ptr, len 两个 i64 槽 */
            } else if (nc_is_f64(pt)) {
                if (nw_f64_operand(w, arg, err, errsz)) return 1; /* f64 (整数实参自动 convert) */
            } else {
                if (nw_expr(w, arg, err, errsz)) return 1;
                if (nw_is_f64(arg)) wi_op(&w->w, 0xAA); /* i64.trunc_f64_s: f64 实参塞进整数形参 */
            }
        }
        wi_call(&w->w, (uint32_t)w->funcs[fi].fidx);
        return 0;
    }
    default:
        snprintf(err, errsz, "这个表达式构造直译后端没学过 (选修课没选上)");
        return 1;
    }
}
/* 一元负号: i64.const 0 先压栈, 再生成 x, 然后 sub (0-x) */
static int nw_neg(NW *w, Expr *operand, char *err, int errsz) {
    ncb_put8(&w->w, 0x42); w_s64(&w->w, 0);
    if (nw_expr(w, operand, err, errsz)) return 1;
    ncb_put8(&w->w, 0x7D); /* i64.sub: 0 - x */
    return 0;
}

static int nw_out_item(NW *w, int kind, char *str, Expr *ex, char *err, int errsz) {
    if (kind == OUT_STRING) {
        int si = nw_add_string(w, str);
        if (si < 0) { snprintf(err, errsz, "字符串常量太多, 数据区的小纸条写不下了"); return 1; }
        wi_i64c(&w->w, w->str_off[si]);
        wi_i64c(&w->w, (int64_t)strlen(str));
        wi_call(&w->w, w->shim_base + 1); /* print_str(i64,i64) */
    } else if (kind == OUT_NEXT) {
        wi_call(&w->w, w->shim_base + 2); /* newline */
    } else {
        /* buf 整体输出: 扫描到 NUL 或容量, print_str(base+off, len) */
        if (ex && ex->value_type == TYPE_BUF) {
            if (!w->frame_mode) { MAZ_SEM_BUG(err, errsz, "WASM buf 构造未进入 frame_mode"); return 1; }
            if (ex->type != EXPR_IDENT) { snprintf(err, errsz, "buf 整体输出只支持直接变量引用"); return 1; }
            int bi = nw_find_ex(w, ex->u.ident.name, nw_ident_type(ex));
            if (bi < 0 || w->locals[bi].type != TYPE_BUF) { snprintf(err, errsz, "buf 变量未登记"); return 1; }
            int bl = w->locals[bi].buf_len;
            uint32_t off = (uint32_t)w->locals[bi].idx;
            wi_i64c(&w->w, 0); wi_gset(&w->w, 2);       /* global 2 (len_tmp) 暂作扫描计数 */
            wi_op(&w->w, 0x02); wi_op(&w->w, 0x40);     /* block */
            wi_op(&w->w, 0x03); wi_op(&w->w, 0x40);     /* loop */
            wi_gget(&w->w, 2); wi_i64c(&w->w, bl); wi_op(&w->w, 0x53); /* i < cap */
            wi_op(&w->w, 0x45);                          /* i32.eqz */
            wi_op(&w->w, 0x0D); w_u32(&w->w, 1);        /* br_if 1: 退出 block */
            wi_gget(&w->w, 2);
            nw_buf_load8(w, off);
            wi_op(&w->w, 0x50);                          /* i64.eqz: 遇 NUL */
            wi_op(&w->w, 0x0D); w_u32(&w->w, 1);        /* br_if 1: 退出 block */
            wi_gget(&w->w, 2); wi_i64c(&w->w, 1); wi_op(&w->w, 0x7C); wi_gset(&w->w, 2);
            wi_op(&w->w, 0x0C); w_u32(&w->w, 0);        /* br 0: 继续 loop */
            wi_op(&w->w, 0x0B); wi_op(&w->w, 0x0B);     /* end loop, end block */
            wi_get(&w->w, (uint32_t)w->base_local);
            wi_op(&w->w, 0xAD);                          /* i64.extend_i32_u */
            wi_i64c(&w->w, (int64_t)off); wi_op(&w->w, 0x7C);
            wi_gget(&w->w, 2);                           /* len */
            wi_call(&w->w, w->shim_base + 1);
            return 0;
        }
        /* 字符串表达式输出: nw_str_expr → ptr, len → print_str(i64,i64) */
        if (nw_is_str_expr(ex)) {
            if (nw_str_expr(w, ex, err, errsz)) return 1;
            wi_call(&w->w, w->shim_base + 1);
            return 0;
        }
        if (nw_is_f64(ex)) {
            if (nw_expr(w, ex, err, errsz)) return 1;
            wi_call(&w->w, w->shim_base + 3);
            return 0;
        }
        if (nw_expr(w, ex, err, errsz)) return 1;
        /* int 为 32 位: 直接输出整数也要截断, 与 C 回退 maz_print_int(int) 一致 */
        if (ex) nw_trunc_type(w, ex->value_type);
        wi_call(&w->w, w->shim_base + 0);
    }
    return 0;
}

static int nw_stmt(NW *w, Stmt *s, char *err, int errsz) {
    for (; s; s = s->next) {
        g_sem_diag_line = s->line > 0 ? s->line : 1;
        g_sem_diag_col  = s->col  > 0 ? s->col  : 1;
        if (!s) break;
        switch (s->type) {
        case STMT_CREATE:
            for (int i = 0; i < s->u.create.count; i++) {
                VarType vt = s->u.create.vars[i].ts.type;
                int idx = (vt == TYPE_BUF)
                    ? nw_local_buf(w, s->u.create.vars[i].name, s->u.create.vars[i].ts.buf_len)
                    : nw_local(w, s->u.create.vars[i].name, vt);
                if (idx < 0) { snprintf(err, errsz, "局部变量塞太多了, 栈帧表示已经爆仓"); return 1; }
                if (vt == TYPE_BUF) {
                    if (!w->frame_mode) { MAZ_SEM_BUG(err, errsz, "WASM buf 构造未进入 frame_mode"); return 1; }
                    int nsl = (w->locals[idx].buf_len + 7) / 8;
                    for (int k = 0; k < nsl; k++) {
                        wi_i64c(&w->w, 0);
                        nw_fstore(w, (uint32_t)(w->locals[idx].idx + k * 8));
                    }
                } else if (vt == TYPE_BOX) {
                    wi_call(&w->w, g_nw_hbase + WH_BOX_CREATE);
                    nw_vset(w, idx, 0);
                } else if (nc_is_strtype(vt)) {
                    wi_i64c(&w->w, 0); nw_vset(w, idx, 0);
                    wi_i64c(&w->w, 0); nw_vset(w, idx, 1);
                } else if (nc_is_f64(vt)) {
                    if (w->frame_mode) wi_i64c(&w->w, 0); /* 0.0 的位模式即 0 */
                    else w_f64_0(&w->w);
                    nw_vset(w, idx, 0);
                }
            }
            break;
        case STMT_LET_TRANSFORM: {
            /* §8: 值转换/拷贝 + 舍入策略 (WASM 同等实现)。 */
            TypeSpec *sts = &s->u.let_transform.src_ts;
            TypeSpec *dts = &s->u.let_transform.dst_ts;
            int si = nw_find_ex(w, s->u.let_transform.src_name, sts->type);
            int di = nw_find_ex(w, s->u.let_transform.dst_name, dts->type);
            if (si < 0 || di < 0) { snprintf(err, errsz, "let 变换的槽未登记"); return 1; }
            VarType svt = w->locals[si].type, dvt = w->locals[di].type;
            if (nc_is_f64(svt) && !nc_is_f64(dvt)) {
                /* WH_ROUND(x_bits, mode, N, d) -> i64; 源 double 位模式 */
                nw_vget(w, si, 0);
                if (!w->frame_mode) wi_op(&w->w, 0xBD); /* i64.reinterpret_f64 */
                wi_i64c(&w->w, s->u.let_transform.has_rule
                                 ? s->u.let_transform.cmp_kind : 0);
                wi_i64c(&w->w, s->u.let_transform.frac_digits);
                wi_i64c(&w->w, s->u.let_transform.digit);
                wi_call(&w->w, g_nw_hbase + WH_ROUND);
                /* 自定义进位遇负数由 WH_ROUND 内部 unreachable (等价 E1080),
                 * 生成层不再做哨兵检查, 以免消费掉栈上的 helper 结果。 */
                nw_trunc_type(w, dvt);
                nw_vset(w, di, 0);
            } else if (!nc_is_f64(svt) && nc_is_f64(dvt)) {
                nw_vget(w, si, 0);
                if (!nc_is_f64(svt)) wi_op(&w->w, 0xB9);       /* f64.convert_i64_s */
                if (w->frame_mode) wi_op(&w->w, 0xBD);         /* i64.reinterpret_f64 */
                nw_vset(w, di, 0);
            } else {
                nw_vget(w, si, 0);
                nw_trunc_type(w, dvt);
                nw_vset(w, di, 0);
            }
            break;
        }
        case STMT_ASSIGN: {
            VarType vt = s->u.assign.explicit_type.type;
            if (vt == TYPE_UNKNOWN && s->u.assign.value) vt = s->u.assign.value->value_type;
            int idx = nw_local(w, s->u.assign.name, vt);
            if (idx < 0) { snprintf(err, errsz, "局部变量塞太多了, 栈帧表示已经爆仓"); return 1; }
            Expr *val = s->u.assign.value;
            if (nc_is_strtype(w->locals[idx].type)) {
                if (nw_str_expr(w, val, err, errsz)) return 1;
                nw_vset(w, idx, 1); nw_vset(w, idx, 0);
            } else if (nc_is_f64(w->locals[idx].type)) {
                if (nw_f64_operand(w, val, err, errsz)) return 1;
                if (w->frame_mode) wi_op(&w->w, 0xBD); /* i64.reinterpret_f64 */
                nw_vset(w, idx, 0);
            } else {
                if (nw_expr(w, val, err, errsz)) return 1;
                if (!nw_is_f64(val)) nw_trunc_type(w, w->locals[idx].type);
                nw_vset(w, idx, 0);
            }
            break;
        }
        case STMT_INDEX_ASSIGN: {
            int idx = -1;
            for (int i = 0; i < w->nlocals; i++)
                if (strcmp(w->locals[i].name, s->u.index_assign.name) == 0) { idx = i; break; }
            if (idx < 0) { snprintf(err, errsz, "变量 '%s' 未登记 (索引赋值找不到人)", s->u.index_assign.name); return 1; }
            if (w->locals[idx].type == TYPE_BUF) {
                if (!w->frame_mode) { MAZ_SEM_BUG(err, errsz, "WASM buf 构造未进入 frame_mode"); return 1; }
                if (nw_expr(w, s->u.index_assign.index, err, errsz)) return 1;
                if (nw_expr(w, s->u.index_assign.value, err, errsz)) return 1;
                nw_buf_store8(w, (uint32_t)w->locals[idx].idx);
            } else if (w->locals[idx].type == TYPE_BOX) {
                nw_vget(w, idx, 0);
                if (nw_expr(w, s->u.index_assign.index, err, errsz)) return 1;
                if (nw_expr(w, s->u.index_assign.value, err, errsz)) return 1;
                wi_call(&w->w, g_nw_hbase + WH_BOX_SET);
            } else if (nc_is_strtype(w->locals[idx].type)) {
                nw_vget(w, idx, 0); nw_vget(w, idx, 1);
                if (nw_expr(w, s->u.index_assign.index, err, errsz)) return 1;
                if (nw_expr(w, s->u.index_assign.value, err, errsz)) return 1;
                wi_call(&w->w, g_nw_hbase + WH_STR_SET_AT);
                wi_gget(&w->w, 1); nw_vset(w, idx, 1); nw_vset(w, idx, 0);
            } else {
                snprintf(err, errsz, "这个类型不支持下标赋值 (编译器小姐耸了耸肩)");
                return 1;
            }
            break;
        }
        case STMT_IN: {
            /* P0.5 长链: 每个 <== 项各读一次, 按类型选 scan_str/scan_int */
            for (int i = 0; i < s->u.io.count; i++) {
                IOItem *it = &s->u.io.items[i];
                if (it->kind != OUT_VAR) continue;
                VarType ity = it->ts.type != TYPE_UNKNOWN ? it->ts.type : TYPE_TXT;
                int idx = nw_find_ex(w, it->str, ity);
                VarType vt = idx >= 0 ? w->locals[idx].type : ity;
                if (idx < 0) {
                    idx = nw_local(w, it->str, vt);
                    if (idx < 0) { snprintf(err, errsz, "局部变量塞太多了, 栈帧表示已经爆仓"); return 1; }
                }
                if (nc_is_strtype(vt)) {
                    /* buf = WH_ALLOC(1024); len = scan_str(buf, 1024); g1=len,g2=buf → 变量 [ptr,len] */
                    wi_i64c(&w->w, 1024); wi_call(&w->w, g_nw_hbase + WH_ALLOC); wi_gset(&w->w, 2);
                    wi_gget(&w->w, 2); wi_i64c(&w->w, 1024); wi_call(&w->w, w->shim_base + 4); /* len */
                    wi_gset(&w->w, 1);
                    wi_gget(&w->w, 2); nw_vset(w, idx, 0);
                    wi_gget(&w->w, 1); nw_vset(w, idx, 1);
                } else {
                    wi_call(&w->w, w->shim_base + 5); /* scan_int -> i64 */
                    nw_vset(w, idx, 0);
                }
            }
            break;
        }
        case STMT_HTTPS_GET:
        case STMT_HTTPS_POST: {
            int si = nw_add_string(w, s->u.io.arg);
            if (si < 0) { snprintf(err, errsz, "字符串常量太多, 数据区的小纸条写不下了"); return 1; }
            /* buf = WH_ALLOC(64K); len = https_get/post(url,ulen,buf,cap); g1=len,g2=buf */
            wi_i64c(&w->w, 65536); wi_call(&w->w, g_nw_hbase + WH_ALLOC); wi_gset(&w->w, 2);
            wi_i64c(&w->w, w->str_off[si]);
            wi_i64c(&w->w, (int64_t)strlen(s->u.io.arg));
            wi_gget(&w->w, 2);
            wi_i64c(&w->w, 65536);
            wi_call(&w->w, w->shim_base + (s->type == STMT_HTTPS_POST ? 12 : 11));
            wi_gset(&w->w, 1);
            IOItem *it = &s->u.io.items[0];
            int idx = nw_find_ex(w, it->str, TYPE_TXT);
            if (idx < 0) {
                idx = nw_local(w, it->str, TYPE_TXT);
                if (idx < 0) { snprintf(err, errsz, "局部变量塞太多了, 栈帧表示已经爆仓"); return 1; }
            }
            wi_gget(&w->w, 2); nw_vset(w, idx, 0);
            wi_gget(&w->w, 1); nw_vset(w, idx, 1);
            break;
        }
        case STMT_READFILE: {
            int si = nw_add_string(w, s->u.io.arg);
            if (si < 0) { snprintf(err, errsz, "字符串常量太多, 数据区的小纸条写不下了"); return 1; }
            /* size = filesize(path,plen); buf = WH_ALLOC(size+1); len = readfile(...); g1=len,g2=buf */
            wi_i64c(&w->w, w->str_off[si]);
            wi_i64c(&w->w, (int64_t)strlen(s->u.io.arg));
            wi_call(&w->w, w->shim_base + 10);
            wi_gset(&w->w, 1);
            wi_gget(&w->w, 1); wi_i64c(&w->w, 1); wi_op(&w->w, 0x7C); /* size+1 */
            wi_call(&w->w, g_nw_hbase + WH_ALLOC); wi_gset(&w->w, 2);
            wi_i64c(&w->w, w->str_off[si]);
            wi_i64c(&w->w, (int64_t)strlen(s->u.io.arg));
            wi_gget(&w->w, 2);
            wi_gget(&w->w, 1);
            wi_call(&w->w, w->shim_base + 6);
            wi_gset(&w->w, 1);
            /* 长链语义: 同一份读入内容依次赋给链上每个变量 */
            for (int i = 0; i < s->u.io.count; i++) {
                IOItem *it = &s->u.io.items[i];
                if (it->kind != OUT_VAR) continue;
                VarType nt = it->ts.type != TYPE_UNKNOWN ? it->ts.type : TYPE_TXT;
                int idx = nw_find_ex(w, it->str, nt);
                if (idx < 0) {
                    idx = nw_local(w, it->str, nt);
                    if (idx < 0) { snprintf(err, errsz, "局部变量塞太多了, 栈帧表示已经爆仓"); return 1; }
                }
                if (nc_is_strtype(w->locals[idx].type)) {
                    wi_gget(&w->w, 2); nw_vset(w, idx, 0);
                    wi_gget(&w->w, 1); nw_vset(w, idx, 1);
                } else {
                    wi_gget(&w->w, 2); nw_vset(w, idx, 0);
                }
            }
            break;
        }
        case STMT_WRITEFILE: {
            int si = nw_add_string(w, s->u.io.arg);
            if (si < 0) { snprintf(err, errsz, "字符串常量太多, 数据区的小纸条写不下了"); return 1; }
            /* 链首截断: writefile(path, plen, 0, -1); host 侧 vlen==-1 表示截断 */
            wi_i64c(&w->w, w->str_off[si]);
            wi_i64c(&w->w, (int64_t)strlen(s->u.io.arg));
            wi_i64c(&w->w, 0);
            wi_i64c(&w->w, -1);
            wi_call(&w->w, w->shim_base + 7);
            /* 依次写入各项 (host 侧 append), 与 out 一致 */
            for (int i = 0; i < s->u.io.count; i++) {
                IOItem *it = &s->u.io.items[i];
                /* 栈序: [path, plen, vptr, vlen] → writefile */
                wi_i64c(&w->w, w->str_off[si]);
                wi_i64c(&w->w, (int64_t)strlen(s->u.io.arg));
                if (it->kind == OUT_NEXT) {
                    int ni = nw_add_string(w, "\n");
                    if (ni < 0) { snprintf(err, errsz, "字符串常量太多, 数据区的小纸条写不下了"); return 1; }
                    wi_i64c(&w->w, w->str_off[ni]); wi_i64c(&w->w, 1);
                } else if (it->kind == OUT_STRING) {
                    int si2 = nw_add_string(w, it->str);
                    if (si2 < 0) { snprintf(err, errsz, "字符串常量太多, 数据区的小纸条写不下了"); return 1; }
                    wi_i64c(&w->w, w->str_off[si2]); wi_i64c(&w->w, (int64_t)strlen(it->str));
                } else {
                    if (!io_has_expr(it)) continue;
                    Expr *ve = it->expr;
                    VarType vt = ve ? ve->value_type : TYPE_UNKNOWN;
                    if (ve && (nc_is_strtype(vt) || ve->type == EXPR_STRING)) {
                        if (nw_str_expr(w, ve, err, errsz)) return 1; /* [vptr, vlen] */
                    } else {
                        /* 数值: WH_ALLOC/itoa/ftoa 不改栈高, 转字符串写入 g2=ptr,g1=len */
                        if (nw_expr(w, ve, err, errsz)) return 1;
                        wi_i64c(&w->w, 64); wi_call(&w->w, g_nw_hbase + WH_ALLOC); wi_gset(&w->w, 2);
                        wi_gget(&w->w, 2); wi_i64c(&w->w, 64);
                        wi_call(&w->w, w->shim_base + ((nc_is_f64(vt) || (ve->type == EXPR_NUMBER && !ve->u.num.is_int)) ? 9 : 8));
                        wi_gset(&w->w, 1);
                        wi_gget(&w->w, 2); wi_gget(&w->w, 1);
                    }
                }
                wi_call(&w->w, w->shim_base + 7);
            }
            break;
        }
        case STMT_DEREF_ASSIGN: {
            /* *(type)(ptr) <== val: 地址先压栈, 再求值, 再 store (栈序 [addr, val]) */
            if (nw_expr(w, s->u.deref_assign.ptr, err, errsz)) return 1;
            wi_addr32(&w->w); /* i32 地址 */
            VarType base = s->u.deref_assign.explicit_base;
            if (base == TYPE_UNKNOWN || base == 0) base = s->u.deref_assign.ptr->ptr_base;
            if (base == TYPE_UNKNOWN || base == 0) base = TYPE_INT;
            if (nc_is_f64(base)) {
                if (nw_f64_operand(w, s->u.deref_assign.value, err, errsz)) return 1;
                wi_op(&w->w, 0xBD); /* i64.reinterpret_f64 */
                wi_i64store(&w->w, 0);
            } else {
                if (nw_expr(w, s->u.deref_assign.value, err, errsz)) return 1;
                if (!nw_is_f64(s->u.deref_assign.value)) nw_trunc_type(w, base);
                else wi_op(&w->w, 0xAA); /* i64.trunc_f64_s */
                int bits = nc_type_bits(base);
                if (bits == 8) wi_u8store(&w->w, 0);       /* i64.store8  0x3C */
                else if (bits == 16) { ncb_put8(&w->w, 0x3D); w_u32(&w->w, 1); w_u32(&w->w, 0); }
                else if (bits == 32) { ncb_put8(&w->w, 0x3E); w_u32(&w->w, 2); w_u32(&w->w, 0); }
                else wi_i64store(&w->w, 0);
            }
            break;
        }
        case STMT_FIELD_ASSIGN: {
            if (!w->frame_mode) { MAZ_SEM_BUG(err, errsz, "WASM struct 构造未进入 frame_mode"); return 1; }
            uint32_t foff; VarType fty;
            if (nw_field_offset(w, s->u.field_assign.base, s->u.field_assign.field, &foff, &fty) < 0) {
                snprintf(err, errsz, "结构体里找不到字段 '%s'", s->u.field_assign.field); return 1;
            }
            if (nc_is_f64(fty)) {
                if (nw_f64_operand(w, s->u.field_assign.value, err, errsz)) return 1;
                wi_op(&w->w, 0xBD); /* i64.reinterpret_f64 */
                nw_fstore(w, foff);
            } else {
                if (nw_expr(w, s->u.field_assign.value, err, errsz)) return 1;
                if (!nw_is_f64(s->u.field_assign.value)) nw_trunc_type(w, fty);
                else wi_op(&w->w, 0xAA); /* i64.trunc_f64_s */
                nw_fstore(w, foff);
            }
            break;
        }
        case STMT_RETURN:
            if (nc_is_f64(w->cur_ret_type)) {
                /* 返回 f64: 整数表达式自动 convert, 无返回值补 0.0 */
                if (s->u.ret.value) { if (nw_f64_operand(w, s->u.ret.value, err, errsz)) return 1; }
                else w_f64_0(&w->w);
            } else {
                if (s->u.ret.value) {
                    if (nw_expr(w, s->u.ret.value, err, errsz)) return 1;
                    if (nw_is_f64(s->u.ret.value)) wi_op(&w->w, 0xAA); /* i64.trunc_f64_s */
                    else nw_trunc_type(w, w->cur_ret_type);
                } else wi_i64c(&w->w, 0);
            }
            if (w->frame_mode) nw_frame_leave(w); /* 归还帧栈, 不影响栈顶返回值 */
            ncb_put8(&w->w, 0x0F); /* return */
            break;
        case STMT_OUT:
            for (int i = 0; i < s->u.io.count; i++)
                if (nw_out_item(w, s->u.io.items[i].kind, s->u.io.items[i].str,
                                s->u.io.items[i].expr, err, errsz)) return 1;
            break;
        case STMT_IF: {
            if (nw_cond(w, s->u.iff.cond, err, errsz)) return 1;
            ncb_put8(&w->w, 0x04); ncb_put8(&w->w, 0x40); /* if (void) */
            w->depth++;
            if (nw_stmt(w, s->u.iff.body, err, errsz)) return 1;
            if (s->u.iff.else_body) {
                ncb_put8(&w->w, 0x05); /* else */
                if (nw_stmt(w, s->u.iff.else_body, err, errsz)) return 1;
            }
            ncb_put8(&w->w, 0x0B); /* end */
            w->depth--;
            break;
        }
        case STMT_WHILE: {
            /* block(exit) loop(top) cond br_if exit; body; br top; end end */
            if (w->loop_depth >= NC_MAX_LOOPDEPTH) { snprintf(err, errsz, "循环套循环套循环... 编译器小姐已经晕头转向"); return 1; }
            int D = w->depth;
            ncb_put8(&w->w, 0x02); ncb_put8(&w->w, 0x40); w->depth++; /* block */
            ncb_put8(&w->w, 0x03); ncb_put8(&w->w, 0x40); w->depth++; /* loop */
            w->brk_stack[w->loop_depth] = D + 1;
            w->cnt_stack[w->loop_depth] = D + 2;
            w->loop_depth++;
            if (nw_cond(w, s->u.whil.cond, err, errsz)) return 1;
            ncb_put8(&w->w, 0x45); /* i32.eqz: 条件为假才退出 */
            ncb_put8(&w->w, 0x0D); w_u32(&w->w, (uint32_t)(w->depth - (D + 1))); /* br_if exit */
            if (nw_stmt(w, s->u.whil.body, err, errsz)) return 1;
            w->loop_depth--;
            ncb_put8(&w->w, 0x0C); w_u32(&w->w, (uint32_t)(w->depth - (D + 2))); /* br top */
            ncb_put8(&w->w, 0x0B); w->depth--; /* end loop */
            ncb_put8(&w->w, 0x0B); w->depth--; /* end block */
            break;
        }
        case STMT_FOR: {
            if (w->loop_depth >= NC_MAX_LOOPDEPTH) { snprintf(err, errsz, "循环套循环套循环... 编译器小姐已经晕头转向"); return 1; }
            if (s->u.forr.init && nw_stmt(w, s->u.forr.init, err, errsz)) return 1;
            int D = w->depth;
            ncb_put8(&w->w, 0x02); ncb_put8(&w->w, 0x40); w->depth++; /* block $exit (break) */
            ncb_put8(&w->w, 0x03); ncb_put8(&w->w, 0x40); w->depth++; /* loop $top */
            w->brk_stack[w->loop_depth] = D + 1;
            w->cnt_stack[w->loop_depth] = D + 3; /* continue → $cont (跳过本次步进前的剩余体, 直达步进) */
            w->loop_depth++;
            if (s->u.forr.cond) {
                if (nw_cond(w, s->u.forr.cond, err, errsz)) return 1;
                ncb_put8(&w->w, 0x45); /* i32.eqz: 条件为假才退出 */
                ncb_put8(&w->w, 0x0D); w_u32(&w->w, (uint32_t)(w->depth - (D + 1)));
            }
            ncb_put8(&w->w, 0x02); ncb_put8(&w->w, 0x40); w->depth++; /* block $cont (continue 落点=步进前) */
            if (nw_stmt(w, s->u.forr.body, err, errsz)) return 1;
            ncb_put8(&w->w, 0x0B); w->depth--; /* end $cont */
            w->loop_depth--;
            if (s->u.forr.step && nw_stmt(w, s->u.forr.step, err, errsz)) return 1;
            ncb_put8(&w->w, 0x0C); w_u32(&w->w, (uint32_t)(w->depth - (D + 2))); /* br top */
            ncb_put8(&w->w, 0x0B); w->depth--; /* end loop */
            ncb_put8(&w->w, 0x0B); w->depth--; /* end block */
            break;
        }
        case STMT_BREAK: {
            if (w->loop_depth <= 0) { snprintf(err, errsz, "break 在循环外流浪, 它不属于任何循环"); return 1; }
            int target = w->brk_stack[w->loop_depth - 1];
            ncb_put8(&w->w, 0x0C); w_u32(&w->w, (uint32_t)(w->depth - target));
            break;
        }
        case STMT_CONTINUE: {
            if (w->loop_depth <= 0) { snprintf(err, errsz, "continue 在循环外瞎逛, 编译器小姐认不出它"); return 1; }
            int target = w->cnt_stack[w->loop_depth - 1];
            ncb_put8(&w->w, 0x0C); w_u32(&w->w, (uint32_t)(w->depth - target));
            break;
        }
        case STMT_EXPR:
            if (nw_expr(w, s->u.expr.expr, err, errsz)) return 1;
            /* 内建方法 (push/pop/clear) 无返回值, 不产生栈值 */
            if (!(s->u.expr.expr->type == EXPR_CALL &&
                  nc_is_builtin_method(s->u.expr.expr->u.call.name)))
                ncb_put8(&w->w, 0x1A); /* drop */
            break;
        case STMT_BLOCK:
            if (nw_stmt(w, s->u.block.body, err, errsz)) return 1;
            break;
        case STMT_SET_RUNTIME:
            break;  /* P1: 编译期别名表登记, 无目标代码 */
        case STMT_RUN_BLOCK:
            /* WASM 是沙箱字节码, 干不了 spawn 进程这种活: 明确拒绝, 不新增 import */
            snprintf(err, errsz, "外部运行时编排要 spawn 进程, WASM 沙箱装不下 (不在讨论范围内)");
            return 1;
        default:
            MAZ_SEM_BUG(err, errsz, "语句生成 switch 未覆盖的语句类型");
            return 1;
        }
    }
    return 0;
}

static int nw_collect_strings(NW *w, Stmt *s);

static void nw_collect_expr(NW *w, Expr *e) {
    if (!e) return;
    if (e->type == EXPR_STRING) { nw_add_string(w, e->u.str.s); return; }
    if (e->type == EXPR_BINARY) { nw_collect_expr(w, e->u.binary.left); nw_collect_expr(w, e->u.binary.right); }
    else if (e->type == EXPR_UNARY) nw_collect_expr(w, e->u.unary.operand);
    else if (e->type == EXPR_CALL) { for (int i = 0; i < e->u.call.argc; i++) nw_collect_expr(w, e->u.call.args[i]); }
}
static int nw_collect_strings(NW *w, Stmt *s) {
    for (; s; s = s->next) {
        if (!s) break;
        switch (s->type) {
        case STMT_OUT:
            for (int i = 0; i < s->u.io.count; i++) {
                if (s->u.io.items[i].kind == OUT_STRING) nw_add_string(w, s->u.io.items[i].str);
                else if (io_has_expr(&s->u.io.items[i])) nw_collect_expr(w, s->u.io.items[i].expr);
            }
            break;
        case STMT_LET_TRANSFORM: break;  /* §8: 无字符串常量 */
        case STMT_ASSIGN: nw_collect_expr(w, s->u.assign.value); break;
        case STMT_RETURN: if (s->u.ret.value) nw_collect_expr(w, s->u.ret.value); break;
        case STMT_IF:
            if (nw_collect_strings(w, s->u.iff.body)) return 1;
            if (s->u.iff.else_body && nw_collect_strings(w, s->u.iff.else_body)) return 1;
            break;
        case STMT_WHILE:
            if (nw_collect_strings(w, s->u.whil.body)) return 1;
            break;
        case STMT_FOR:
            if (s->u.forr.body && nw_collect_strings(w, s->u.forr.body)) return 1;
            break;
        case STMT_BLOCK:
            if (nw_collect_strings(w, s->u.block.body)) return 1;
            break;
        case STMT_READFILE:
        case STMT_HTTPS_GET:
        case STMT_HTTPS_POST: nw_add_string(w, s->u.io.arg); break;
        case STMT_WRITEFILE:
            nw_add_string(w, s->u.io.arg);
            for (int i = 0; i < s->u.io.count; i++) {
                IOItem *it = &s->u.io.items[i];
                if (it->kind == OUT_STRING) nw_add_string(w, it->str);
                else if (it->kind == OUT_NEXT) nw_add_string(w, "\n");
                else if (io_has_expr(it)) nw_collect_expr(w, it->expr);
            }
            break;
        default: break;
        }
    }
    return 0;
}

static int nc_write_wasm(Stmt *prog, const char *out_path, int opt_level, char *err, int errsz) {
    NW w; memset(&w, 0, sizeof(w));
    ncb_init(&w.w);
    w.opt_level = opt_level;
    w.wasi_mode = g_nw_wasi_mode;
    w.shim_base = w.wasi_mode ? NW_WASI_IMPORTS : 0;
    g_nw_hbase = w.shim_base + NW_SHIM_COUNT;
    /* 统一空指针契约 (S11): 线性内存地址 0 保留为哨兵字节, 字符串常量从
     * 地址 1 起 (str_off[i] >= 1)。ELF/PE 的字符串常量区在 NC_STR_BASE =
     * 0x4040C0, ptr==0 同样是空指针; 因此三目标 helper 可以共用同一套
     * "ptr==0 表示分配失败/空串" 的判空语义, 新 helper 无需逐后端审查。
     * 代价只有 1 字节, 堆起点由 global 0 自动 8 对齐到常量区之后。 */
    w.data_len = 1;

    /* 预检 (复用 NC) */
    {
        NC c; nc_init(&c, 0, 0);
        c.reject_goto = 1;
        int rc = nc_prepare(&c, prog, err, errsz);
        nc_free(&c, 0);
        if (rc) return 1;
    }
    /* 登记函数 (含参数槽数/返回类型) */
    for (Stmt *s = prog; s; s = s->next) {
        if (s->type == STMT_FUNCTION) {
            if (w.nfuncs >= NC_MAX_FUNCS) { snprintf(err, errsz, "函数太多, 编译器小姐的通讯录爆了"); return 1; }
            if (nc_is_strtype(s->u.func.ret_type.type)) {
                snprintf(err, errsz, "WASM 后端玩不转返回字符串的函数 (多值返回太绕) → 走 C 模式 (备选)");
                return 1;
            }
            int slots = 0;
            for (int i = 0; i < s->u.func.param_count; i++)
                slots += nw_param_slots(s->u.func.params[i].ts.type);
            w.funcs[w.nfuncs].name = s->u.func.name;
            w.funcs[w.nfuncs].nparams = s->u.func.param_count;
            w.funcs[w.nfuncs].nparam_slots = slots;
            w.funcs[w.nfuncs].stmt = s;
            w.funcs[w.nfuncs].fidx = w.shim_base + NW_SHIM_COUNT + WH_COUNT + w.nfuncs;
            w.nfuncs++;
        }
    }
    /* 收集字符串 */
    for (Stmt *s = prog; s; s = s->next) {
        if (s->type == STMT_FUNCTION) nw_collect_strings(&w, s->u.func.body);
        else if (s->type == STMT_MAIN) nw_collect_strings(&w, s->u.mainn.body);
    }

    /* wasi 模式: data 段末尾追加一条固定拒绝文案, 供 shim 写 stderr */
    static const char WASI_REJECT_MSG[] =
        "maz wasm32-wasi: 该能力在此目标暂不支持 (S11a); "
        "改用 wasm32 + 宿主运行器, 或 C 回退路径.\n";
    if (w.wasi_mode) {
        w.msg_addr = (uint32_t)w.data_len;
        w.msg_len = (uint32_t)(sizeof(WASI_REJECT_MSG) - 1);
        w.data_len += (int)w.msg_len;
    }
    /* scratch 必须在字符串常量与拒绝文案都登记完之后计算, 否则会覆盖常量区 */
    w.scratch = (uint32_t)((w.data_len + 15) & ~7);
    NCBuf *wasm = &w.w;
    ncb_write(wasm, "\0asm", 4);
    ncb_put32(wasm, 1); /* version */

    /* type section (id 1) */
    {
        NCBuf sec; ncb_init(&sec);
        w_u32(&sec, 27 + w.nfuncs + (w.wasi_mode ? NW_WASI_NTYPES : 0));
        ncb_put8(&sec,0x60); w_u32(&sec,1); ncb_put8(&sec,0x7E); w_u32(&sec,0); /* 0 (i64)->() */
        ncb_put8(&sec,0x60); w_u32(&sec,2); ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E); w_u32(&sec,0); /* 1 (i64,i64)->() print_str */
        ncb_put8(&sec,0x60); w_u32(&sec,0); w_u32(&sec,0); /* 2 ()->() */
        for (int k = 0; k <= 6; k++) { /* 3..9 (i64^k)->i64 */
            ncb_put8(&sec,0x60); w_u32(&sec,(uint32_t)k);
            for (int j = 0; j < k; j++) ncb_put8(&sec,0x7E);
            w_u32(&sec,1); ncb_put8(&sec,0x7E);
        }
        ncb_put8(&sec,0x60); w_u32(&sec,0); w_u32(&sec,1); ncb_put8(&sec,0x7F); /* 10 ()->i32 */
        ncb_put8(&sec,0x60); w_u32(&sec,1); ncb_put8(&sec,0x7C); w_u32(&sec,0); /* 11 (f64)->() */
        ncb_put8(&sec,0x60); w_u32(&sec,1); ncb_put8(&sec,0x7E); w_u32(&sec,1); ncb_put8(&sec,0x7E); /* 12 (i64)->i64 */
        ncb_put8(&sec,0x60); w_u32(&sec,4); ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E); w_u32(&sec,1); ncb_put8(&sec,0x7E); /* 13 */
        ncb_put8(&sec,0x60); w_u32(&sec,3); ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E); w_u32(&sec,1); ncb_put8(&sec,0x7E); /* 14 */
        ncb_put8(&sec,0x60); w_u32(&sec,0); w_u32(&sec,1); ncb_put8(&sec,0x7E); /* 15 ()->i64 */
        ncb_put8(&sec,0x60); w_u32(&sec,1); ncb_put8(&sec,0x7E); w_u32(&sec,0); /* 16 (i64)->() */
        ncb_put8(&sec,0x60); w_u32(&sec,2); ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E); w_u32(&sec,0); /* 17 (i64,i64)->() */
        /* 18: (i64,i64,i64)->() */
        ncb_put8(&sec,0x60); w_u32(&sec,3); ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E); w_u32(&sec,0);
        /* 19: (i64,i64,i64)->i64 */
        ncb_put8(&sec,0x60); w_u32(&sec,3); ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E); w_u32(&sec,1); ncb_put8(&sec,0x7E);
        /* 20: (i64,i64,i64,i64)->i64 */
        ncb_put8(&sec,0x60); w_u32(&sec,4); ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E); w_u32(&sec,1); ncb_put8(&sec,0x7E);
        /* 21: (i64,i64,i64,i64)->i64 (重复, 供 str_cmp 使用) */
        ncb_put8(&sec,0x60); w_u32(&sec,4); ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E); w_u32(&sec,1); ncb_put8(&sec,0x7E);
        /* 22: (i64,i64,i64,i64)->()  writefile: path,plen,val,vlen */
        ncb_put8(&sec,0x60); w_u32(&sec,4);
        ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E); w_u32(&sec,0);
        /* 23: (i64,i64)->i64  scan_str(buf,cap)->len */
        ncb_put8(&sec,0x60); w_u32(&sec,2); ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E); w_u32(&sec,1); ncb_put8(&sec,0x7E);
        /* 24: (i64,i64,i64,i64)->i64  readfile(path,plen,buf,cap)->len */
        ncb_put8(&sec,0x60); w_u32(&sec,4);
        ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E); w_u32(&sec,1); ncb_put8(&sec,0x7E);
        /* 25: (i64,i64,i64)->i64  itoa(val,buf,cap)->len */
        ncb_put8(&sec,0x60); w_u32(&sec,3);
        ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E); w_u32(&sec,1); ncb_put8(&sec,0x7E);
        /* 26: (f64,i64,i64)->i64  ftoa(val,buf,cap)->len */
        ncb_put8(&sec,0x60); w_u32(&sec,3);
        ncb_put8(&sec,0x7C); ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E); w_u32(&sec,1); ncb_put8(&sec,0x7E);
        /* 27+fi: 用户函数按形参类型生成的签名 (txt 展开为两个 i64, double 为 f64) */
        for (int i = 0; i < w.nfuncs; i++) {
            Stmt *fs = w.funcs[i].stmt;
            ncb_put8(&sec, 0x60);
            w_u32(&sec, (uint32_t)w.funcs[i].nparam_slots);
            for (int j = 0; j < fs->u.func.param_count; j++) {
                VarType pt = fs->u.func.params[j].ts.type;
                uint32_t vt = nw_valtype(pt);
                for (int k = 0; k < nw_param_slots(pt); k++) ncb_put8(&sec, vt);
            }
            w_u32(&sec, 1); ncb_put8(&sec, nw_valtype(fs->u.func.ret_type.type));
        }
        if (w.wasi_mode) {
            /* W0 (i32^4)->i32 [fd_write/fd_read] */
            ncb_put8(&sec,0x60); w_u32(&sec,4);
            for (int j=0;j<4;j++) ncb_put8(&sec,0x7F);
            w_u32(&sec,1); ncb_put8(&sec,0x7F);
            /* W1 path_open: (i32,i32,i32,i32,i32,i64,i64,i32,i32)->i32 */
            ncb_put8(&sec,0x60); w_u32(&sec,9);
            for (int j=0;j<5;j++) ncb_put8(&sec,0x7F);
            ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7E);
            ncb_put8(&sec,0x7F); ncb_put8(&sec,0x7F);
            w_u32(&sec,1); ncb_put8(&sec,0x7F);
            /* W2 (i32)->i32 [fd_close] */
            ncb_put8(&sec,0x60); w_u32(&sec,1); ncb_put8(&sec,0x7F); w_u32(&sec,1); ncb_put8(&sec,0x7F);
            /* W3 fd_seek: (i32,i64,i32,i32)->i32 */
            ncb_put8(&sec,0x60); w_u32(&sec,4);
            ncb_put8(&sec,0x7F); ncb_put8(&sec,0x7E); ncb_put8(&sec,0x7F); ncb_put8(&sec,0x7F);
            w_u32(&sec,1); ncb_put8(&sec,0x7F);
            /* W4 path_filestat_get: (i32^5)->i32 */
            ncb_put8(&sec,0x60); w_u32(&sec,5);
            for (int j=0;j<5;j++) ncb_put8(&sec,0x7F);
            w_u32(&sec,1); ncb_put8(&sec,0x7F);
            /* W5 (i32)->() [proc_exit] */
            ncb_put8(&sec,0x60); w_u32(&sec,1); ncb_put8(&sec,0x7F); w_u32(&sec,0);
        }
        ncb_put8(wasm,1); w_u32(wasm,(uint32_t)sec.len);
        ncb_write(wasm,sec.buf,sec.len); free(sec.buf);
    }
    /* helper 函数类型索引 (按 WH_* 枚举顺序):
     * alloc(i64)->i64, str_concat/cmp/set_at(i64^4)->i64, str_at(i64^3)->i64,
     * box_create()->i64, box_len(i64)->i64, box_at(i64,i64)->i64,
     * box_set(i64^3)->(), box_push(i64,i64)->(), box_pop/clear(i64)->() */
    static const uint32_t htype[WH_COUNT] = {
        12, 13, 13, 14, 13, 15, 12,  5, 18, 17, 16, 16,
        20,  /* §8 WH_ROUND: (i64 x_bits, i64 mode, i64 N, i64 d) -> i64 */
        12, 12, 13  /* M2S10: box_sum/box_reverse (i64)->i64; str_find (i64^4)->i64 */
    };
    /* import section: 0..3 print; 4 scan_str, 5 scan_int, 6 readfile, 7 writefile, 8 itoa, 9 ftoa */
    {
        NCBuf sec; ncb_init(&sec);
        /* M2S11: wasi 模式只 import 标准 preview1; env 模式保持仓库自带宿主 import */
        if (w.wasi_mode) {
            uint32_t wt = (uint32_t)(27 + w.nfuncs);
            w_u32(&sec, NW_WASI_IMPORTS);
            w_name(&sec,"wasi_snapshot_preview1"); w_name(&sec,"fd_write");           ncb_put8(&sec,0); w_u32(&sec,wt+0);
            w_name(&sec,"wasi_snapshot_preview1"); w_name(&sec,"fd_read");            ncb_put8(&sec,0); w_u32(&sec,wt+0);
            w_name(&sec,"wasi_snapshot_preview1"); w_name(&sec,"path_open");          ncb_put8(&sec,0); w_u32(&sec,wt+1);
            w_name(&sec,"wasi_snapshot_preview1"); w_name(&sec,"fd_close");           ncb_put8(&sec,0); w_u32(&sec,wt+2);
            w_name(&sec,"wasi_snapshot_preview1"); w_name(&sec,"fd_seek");            ncb_put8(&sec,0); w_u32(&sec,wt+3);
            w_name(&sec,"wasi_snapshot_preview1"); w_name(&sec,"path_filestat_get");  ncb_put8(&sec,0); w_u32(&sec,wt+4);
            w_name(&sec,"wasi_snapshot_preview1"); w_name(&sec,"proc_exit");          ncb_put8(&sec,0); w_u32(&sec,wt+5);
        } else {
        w_u32(&sec,13);
        w_name(&sec,"env"); w_name(&sec,"print_i64"); ncb_put8(&sec,0x00); w_u32(&sec,0);
        w_name(&sec,"env"); w_name(&sec,"print_str"); ncb_put8(&sec,0x00); w_u32(&sec,1);
        w_name(&sec,"env"); w_name(&sec,"newline"); ncb_put8(&sec,0x00); w_u32(&sec,2);
        w_name(&sec,"env"); w_name(&sec,"print_f64"); ncb_put8(&sec,0x00); w_u32(&sec,11);
        w_name(&sec,"env"); w_name(&sec,"scan_str");  ncb_put8(&sec,0x00); w_u32(&sec,23); /* (buf,cap)->len */
        w_name(&sec,"env"); w_name(&sec,"scan_int");  ncb_put8(&sec,0x00); w_u32(&sec,15); /* ()->i64 */
        w_name(&sec,"env"); w_name(&sec,"readfile");  ncb_put8(&sec,0x00); w_u32(&sec,24); /* (path,plen,buf,cap)->len */
        w_name(&sec,"env"); w_name(&sec,"writefile"); ncb_put8(&sec,0x00); w_u32(&sec,22); /* (path,plen,val,vlen)->() */
        w_name(&sec,"env"); w_name(&sec,"itoa");      ncb_put8(&sec,0x00); w_u32(&sec,25); /* (val,buf,cap)->len */
        w_name(&sec,"env"); w_name(&sec,"ftoa");      ncb_put8(&sec,0x00); w_u32(&sec,26); /* (f64,buf,cap)->len */
        w_name(&sec,"env"); w_name(&sec,"filesize");  ncb_put8(&sec,0x00); w_u32(&sec,23); /* (path,plen)->size */
        w_name(&sec,"env"); w_name(&sec,"https_get"); ncb_put8(&sec,0x00); w_u32(&sec,24); /* (url,ulen,buf,cap)->len */
        w_name(&sec,"env"); w_name(&sec,"https_post");ncb_put8(&sec,0x00); w_u32(&sec,24); /* 同上, body 为空 */
        }
        ncb_put8(wasm,2); w_u32(wasm,(uint32_t)sec.len);
        ncb_write(wasm,sec.buf,sec.len); free(sec.buf);
    }
    /* function section: helpers + 用户函数 + main + wrapper */
    {
        NCBuf sec; ncb_init(&sec);
        /* M2S11: wasi 模式先声明 13 个 shim (类型沿用原 env import 的 type 条目) */
        static const uint32_t shtype[NW_SHIM_COUNT] = {
            0, 1, 2, 11, 23, 15, 24, 22, 25, 26, 23, 24, 24
        };
        w_u32(&sec,(uint32_t)((w.wasi_mode ? NW_SHIM_COUNT : 0) + WH_COUNT + w.nfuncs + 2));
        if (w.wasi_mode)
            for (int i = 0; i < NW_SHIM_COUNT; i++) w_u32(&sec, shtype[i]);
        for (int i = 0; i < WH_COUNT; i++) w_u32(&sec, htype[i]);
        for (int i = 0; i < w.nfuncs; i++) w_u32(&sec, (uint32_t)(27 + i));
        w_u32(&sec, 15); /* main: ()->i64 */
        w_u32(&sec, 10); /* wrapper: ()->i32 */
        ncb_put8(wasm,3); w_u32(wasm,(uint32_t)sec.len);
        ncb_write(wasm,sec.buf,sec.len); free(sec.buf);
    }
    /* memory section: 8MB 堆 + 64KB 帧栈余量 + 字符串常量 */
    w.mem_size = (int)((((w.data_len + NW_HEAP_LIMIT + 65536) / 65536) + 1) * 65536);
    {
        NCBuf sec; ncb_init(&sec);
        w_u32(&sec,1);
        ncb_put8(&sec,0x00); /* 无上限 */
        w_u32(&sec, (uint32_t)(w.mem_size / 65536));
        ncb_put8(wasm,5); w_u32(wasm,(uint32_t)sec.len);
        ncb_write(wasm,sec.buf,sec.len); free(sec.buf);
    }
    /* global section: 0=heap_ptr(i32 mutable) 1=last_len(i64 mutable)
     * 2=len_tmp(i64 mutable) 3=frame_ptr(i32 mutable, 帧栈从内存顶向下增长) */
    {
        NCBuf sec; ncb_init(&sec);
        w_u32(&sec, 4);
        ncb_put8(&sec, 0x7F); ncb_put8(&sec, 0x01); /* i32 mutable */
        /* 堆起点: 字符串常量区之后, 8 字节对齐且至少为 8 (避免与空串 ptr=0 冲突) */
        ncb_put8(&sec, 0x41); w_s64(&sec, (int64_t)(((w.data_len + (w.wasi_mode ? NW_WASI_SCRATCH : 0) + 15) & ~7)));
        ncb_put8(&sec, 0x0B);
        ncb_put8(&sec, 0x7E); ncb_put8(&sec, 0x01); /* i64 mutable */
        wi_i64c(&sec, 0); ncb_put8(&sec, 0x0B);
        ncb_put8(&sec, 0x7E); ncb_put8(&sec, 0x01); /* i64 mutable */
        wi_i64c(&sec, 0); ncb_put8(&sec, 0x0B);
        ncb_put8(&sec, 0x7F); ncb_put8(&sec, 0x01); /* i32 mutable: frame_ptr */
        wi_i32c(&sec, (int32_t)(w.mem_size - 16)); ncb_put8(&sec, 0x0B);
        ncb_put8(wasm,6); w_u32(wasm,(uint32_t)sec.len);
        ncb_write(wasm,sec.buf,sec.len); free(sec.buf);
    }
    /* export section: "main" → wrapper; "memory" → mem 0 */
    {
        NCBuf sec; ncb_init(&sec);
        w_u32(&sec,2);
        w_name(&sec,"main"); ncb_put8(&sec,0x00); w_u32(&sec,(uint32_t)(w.shim_base + NW_SHIM_COUNT + WH_COUNT + w.nfuncs + 1));
        w_name(&sec,"memory"); ncb_put8(&sec,0x02); w_u32(&sec,0);
        ncb_put8(wasm,7); w_u32(wasm,(uint32_t)sec.len);
        ncb_write(wasm,sec.buf,sec.len); free(sec.buf);
    }
    /* code section */
    {
        NCBuf sec; ncb_init(&sec);
        w_u32(&sec,(uint32_t)((w.wasi_mode ? NW_SHIM_COUNT : 0) + WH_COUNT + w.nfuncs + 2));
        /* M2S11: 13 个 WASI shim 必须排在 helper 之前 (函数索引连续) */
        if (w.wasi_mode)
            for (int i = 0; i < NW_SHIM_COUNT; i++)
                nw_emit_wasi_shim(&sec, i, w.scratch, w.shim_base, w.msg_addr, w.msg_len);
        /* 运行时 helper */
        for (int i = 0; i < WH_COUNT; i++) nw_emit_helper(&sec, i);
        /* 用户函数 */
        for (Stmt *s = prog; s; s = s->next) {
            if (s->type != STMT_FUNCTION) continue;
            w.nlocals = 0; w.next_slot = 0; w.loop_depth = 0; w.depth = 0;
            w.cur_ret_type = s->u.func.ret_type.type;
            w.frame_mode = nw_ptr_stmt(s->u.func.body);
            int pslot = 0;
            for (int i = 0; i < s->u.func.param_count; i++) {
                if (w.nlocals >= NC_MAX_LOCALS) break;
                VarType pt = s->u.func.params[i].ts.type;
                w.locals[w.nlocals].name = s->u.func.params[i].name;
                w.locals[w.nlocals].idx = w.frame_mode ? w.next_slot : pslot;
                w.locals[w.nlocals].type = pt;
                w.next_slot += w.frame_mode ? (nc_is_strtype(pt) ? 16 : 8) : 0;
                pslot += nw_param_slots(pt);
                w.nlocals++;
            }
            nw_collect_locals(&w, s->u.func.body);
            nw_finalize_locals(&w, s->u.func.param_count, pslot);
            NCBuf body; ncb_init(&body);
            NCBuf codebody; ncb_init(&codebody);
            NCBuf saved = w.w; w.w = codebody;
            int rc = 0;
            if (w.frame_mode) {
                nw_frame_enter(&w);
                /* 把 WASM 参数槽转存到帧槽 (帧模式局部变量全部按帧内字节偏移寻址) */
                int src = 0;
                for (int i = 0; i < s->u.func.param_count; i++) {
                    VarType pt = s->u.func.params[i].ts.type;
                    int nsl = nw_param_slots(pt);
                    for (int k = 0; k < nsl; k++) {
                        wi_get(&w.w, (uint32_t)(src + k));
                        if (nc_is_f64(pt)) wi_op(&w.w, 0xBD); /* i64.reinterpret_f64 */
                        nw_fstore(&w, (uint32_t)(w.locals[i].idx + k * 8));
                    }
                    src += nsl;
                }
            }
            if (!rc) rc = nw_stmt(&w, s->u.func.body, err, errsz);
            if (!rc) {
                if (w.frame_mode) nw_frame_leave(&w);
                if (nc_is_f64(w.cur_ret_type)) w_f64_0(&w.w); else wi_i64c(&w.w, 0);
                wi_op(&w.w, 0x0B);
            }
            codebody = w.w; w.w = saved;
            if (rc) { free(body.buf); free(codebody.buf); free(sec.buf); return 1; }
            if (w.frame_mode) nw_emit_frame_locals(&body);
            else nw_emit_user_locals(&body, w.i64_count, w.f64_count);
            ncb_write(&body, codebody.buf, codebody.len);
            w_u32(&sec,(uint32_t)body.len); ncb_write(&sec,body.buf,body.len);
            free(body.buf); free(codebody.buf);
        }
        /* 内部 main */
        {
            int done = 0;
            for (Stmt *s = prog; s; s = s->next) {
                if (s->type != STMT_MAIN) continue;
                done = 1;
                w.nlocals = 0; w.next_slot = 0; w.loop_depth = 0; w.depth = 0;
                w.cur_ret_type = TYPE_INT; /* main 固定返回 i64 */
                w.frame_mode = nw_ptr_stmt(s->u.mainn.body);
                nw_collect_locals(&w, s->u.mainn.body);
                nw_finalize_locals(&w, 0, 0);
                NCBuf body; ncb_init(&body);
                NCBuf codebody; ncb_init(&codebody);
                NCBuf saved = w.w; w.w = codebody;
                if (w.frame_mode) nw_frame_enter(&w);
                int rc = nw_stmt(&w, s->u.mainn.body, err, errsz);
                if (!rc) {
                    if (w.frame_mode) nw_frame_leave(&w);
                    wi_i64c(&w.w, 0); wi_op(&w.w, 0x0B);
                }
                codebody = w.w; w.w = saved;
                if (rc) { free(body.buf); free(codebody.buf); free(sec.buf); return 1; }
                if (w.frame_mode) nw_emit_frame_locals(&body);
                else nw_emit_user_locals(&body, w.i64_count, w.f64_count);
                ncb_write(&body, codebody.buf, codebody.len);
                w_u32(&sec,(uint32_t)body.len); ncb_write(&sec,body.buf,body.len);
                free(body.buf); free(codebody.buf);
            }
            if (!done) { snprintf(err,errsz,"没找到 main, 程序没有主心骨 → 补一个 main { ... }"); free(sec.buf); return 1; }
        }
        /* 导出 wrapper: ()->i32 { call main; i32.wrap_i64; end } */
        {
            NCBuf body; ncb_init(&body);
            w_u32(&body, 0); /* no locals */
            wi_call(&body, w.shim_base + NW_SHIM_COUNT + WH_COUNT + w.nfuncs);
            wi_op(&body, 0xA7); /* i32.wrap_i64 */
            wi_op(&body, 0x0B);
            w_u32(&sec,(uint32_t)body.len); ncb_write(&sec,body.buf,body.len);
            free(body.buf);
        }
        ncb_put8(wasm,10); w_u32(wasm,(uint32_t)sec.len);
        ncb_write(wasm,sec.buf,sec.len); free(sec.buf);
    }
    /* data section: [0]=哨兵 + 字符串常量 (str_off 从 1 起, 与段内偏移一致) */
    {
        NCBuf sec; ncb_init(&sec);
        w_u32(&sec,1);
        ncb_put8(&sec,0); /* active segment, mem 0 */
        ncb_put8(&sec,0x41); w_s64(&sec,0); wi_op(&sec,0x0B); /* i32.const 0 */
        w_u32(&sec,(uint32_t)w.data_len);
        ncb_put8(&sec,0); /* 地址 0 的哨兵字节: 永不作为合法字符串指针 */
        for (int i = 0; i < w.nstrs; i++) ncb_write(&sec,w.strs[i],strlen(w.strs[i]));
        if (w.wasi_mode) ncb_write(&sec, WASI_REJECT_MSG, w.msg_len);
        ncb_put8(wasm,11); w_u32(wasm,(uint32_t)sec.len);
        ncb_write(wasm,sec.buf,sec.len); free(sec.buf);
    }
    /* custom section "maz_abi": ABI 版本号 + 模式, 供运行器校验 */
    {
        NCBuf sec; ncb_init(&sec);
        w_name(&sec, "maz_abi");
        ncb_put8(&sec, (unsigned char)NW_WASI_ABI_VERSION);
        const char *abi = w.wasi_mode ? "wasi_snapshot_preview1" : "env";
        ncb_write(&sec, abi, strlen(abi));
        ncb_put8(wasm,0); w_u32(wasm,(uint32_t)sec.len);
        ncb_write(wasm,sec.buf,sec.len); free(sec.buf);
    }

    FILE *out = fopen(out_path,"wb");
    if (!out) { snprintf(err,errsz,"写 %s 时翻了车 (磁盘: 你礼貌吗)",out_path); return 1; }
    fwrite(wasm->buf,1,wasm->len,out);
    fclose(out); free(wasm->buf);
    return 0;
}

/* ========== 统一入口 ========== */
static int maz_native_compile_program(Stmt *prog, const char *out_path, MazNativeKind kind,
                                      int opt_level, char *err, int errsz) {
    if (kind == MAZ_NATIVE_WASM)
        return nc_write_wasm(prog, out_path, opt_level, err, errsz);
    err[0] = '\0';
    NCBuf code, data; ncb_init(&code); ncb_init(&data);
    size_t entry_pos = 0;
    int is_pe = (kind == MAZ_NATIVE_PE);
    uint64_t base_addr = is_pe ? NC_PE_CODE_ADDR : NC_ELF_CODE_ADDR;
    uint64_t ext_addr  = is_pe ? NC_PE_CODE_ADDR_EXT : NC_ELF_CODE_ADDR_EXT;
    size_t base_limit  = is_pe ? NC_MAX_CODE_SIZE_PE : NC_MAX_CODE_SIZE_ELF;
    /* S7: 先按紧凑档生成; 超过代码→数据段固定间距就换扩展档重生成一遍。
     * 数据段/堆绝对地址不变, 只有代码基址与段布局切换。 */
    if (nc_gen_native(prog, kind, &code, &data, &entry_pos, opt_level,
                      base_addr, err, errsz)) {
        free(code.buf); free(data.buf);
        return 1;
    }
    int ext = 0;
    if (code.len > base_limit) {
        free(code.buf); free(data.buf);
        err[0] = '\0';
        if (nc_gen_native(prog, kind, &code, &data, &entry_pos, opt_level,
                          ext_addr, err, errsz)) {
            free(code.buf); free(data.buf);
            return 1;
        }
        ext = 1;
    }
    int rc;
    if (kind == MAZ_NATIVE_ELF)
        rc = nc_write_elf(&code, &data, entry_pos, ext, out_path, err, errsz);
    else
        rc = nc_write_pe(&code, &data, entry_pos, ext, out_path, err, errsz);
    free(code.buf); free(data.buf);
    return rc;
}

#endif /* MAZ_NATIVE_H */
