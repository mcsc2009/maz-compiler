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

typedef enum { MAZ_NATIVE_ELF, MAZ_NATIVE_PE, MAZ_NATIVE_WASM } MazNativeKind;

#define NC_IMAGE_BASE    0x400000ull
#define NC_ELF_CODE_ADDR 0x400100ull
#define NC_PE_CODE_ADDR  0x401100ull
#define NC_DATA_ADDR     0x404000ull
#define NC_MAX_CODE_SIZE (11 * 1024)
#define NC_MAX_DATA_SIZE (62 * 1024)
#define NC_MAX_LOCALS    512
#define NC_MAX_FUNCS     64
#define NC_MAX_STRS      256
#define NC_MAX_FIX       4096
#define NC_MAX_LABELS    2048
#define NC_MAX_LOOPDEPTH 64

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

typedef struct {
    NCBuf code, data;
    NCFix fix[NC_MAX_FIX]; int nfix;
    size_t label_pos[NC_MAX_LABELS]; int nlabels;
    int is_pe;
    uint64_t code_addr;

    struct { const char *s; int len; uint64_t addr; } strs[NC_MAX_STRS];
    int nstrs;
    uint64_t itoa_buf_addr, written_addr, nl_addr;
    uint64_t str_heap_ptr_addr, str_heap_base; /* 字符串拼接堆: [ptr变量][堆空间] */

    struct { const char *name; int label; int nparams; } funcs[NC_MAX_FUNCS];
    int nfuncs;
    int helper_pi, helper_ps;

    struct { const char *name; int off; VarType type; } locals[NC_MAX_LOCALS];
    int nlocals;
    int next_slot;   /* 下一个可用栈槽号(从1起); 字符串变量占2槽 */
    int push_depth;
    int break_stack[NC_MAX_LOOPDEPTH], cont_stack[NC_MAX_LOOPDEPTH];
    int loop_depth;
    struct { const char *name; int label; } goto_labels[NC_MAX_LABELS];
    int ngoto;
    int reject_goto;   /* WASM: 不支持任意跳转 */
    int goto_seen;
} NC;

static void nc_init(NC *c, int is_pe, uint64_t code_addr) {
    memset(c, 0, sizeof(NC));
    ncb_init(&c->code); ncb_init(&c->data);
    c->is_pe = is_pe; c->code_addr = code_addr;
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
/* 按位宽存储 rax 到 [rbp+disp8]（截断） */
static void nc_store_width(NC *c, int32_t disp, int bits) {
    if (bits == 64 || bits == 0) { x_mov_rm64_r64(c, X_RBP, disp, X_RAX); return; }
    if (bits == 32) {
        /* mov [rbp+disp], eax : 89 /r, 无 REX.W */
        ncb_put8(&c->code, 0x89); ncb_put8(&c->code, 0x40 | (X_RAX<<3) | (X_RBP&7)); ncb_put8(&c->code, disp & 0xFF);
    } else if (bits == 16) {
        /* mov [rbp+disp], ax : 66 89 /r */
        ncb_put8(&c->code, 0x66); ncb_put8(&c->code, 0x89); ncb_put8(&c->code, 0x40 | (X_RAX<<3) | (X_RBP&7)); ncb_put8(&c->code, disp & 0xFF);
    } else if (bits == 8) {
        /* mov [rbp+disp], al : 88 /r */
        ncb_put8(&c->code, 0x88); ncb_put8(&c->code, 0x40 | (X_RAX<<3) | (X_RBP&7)); ncb_put8(&c->code, disp & 0xFF);
    }
}
/* 按位宽从 [rbp+disp8] 加载到 rax（扩展） */
static void nc_load_width(NC *c, int32_t disp, int bits, int unsign) {
    if (bits == 64 || bits == 0) { x_mov_r64_rm64(c, X_RAX, X_RBP, disp); return; }
    if (bits == 32) {
        if (unsign) { /* mov eax, [rbp+disp] : 8B /r 无 REX.W, 零扩展 */
            ncb_put8(&c->code, 0x8B); ncb_put8(&c->code, 0x40 | (X_RAX<<3) | (X_RBP&7)); ncb_put8(&c->code, disp & 0xFF);
        } else { /* movsxd rax, dword [rbp+disp] : 48 63 /r */
            ncb_put8(&c->code, 0x48); ncb_put8(&c->code, 0x63); ncb_put8(&c->code, 0x40 | (X_RAX<<3) | (X_RBP&7)); ncb_put8(&c->code, disp & 0xFF);
        }
    } else if (bits == 16) {
        ncb_put8(&c->code, 0x48); /* REX.W */
        if (unsign) { ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, 0xB7); } /* movzx rax, word */
        else { ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, 0xBF); }        /* movsx rax, word */
        ncb_put8(&c->code, 0x40 | (X_RAX<<3) | (X_RBP&7)); ncb_put8(&c->code, disp & 0xFF);
    } else if (bits == 8) {
        ncb_put8(&c->code, 0x48); /* REX.W */
        if (unsign) { ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, 0xB6); } /* movzx rax, byte */
        else { ncb_put8(&c->code, 0x0F); ncb_put8(&c->code, 0xBE); }        /* movsx rax, byte */
        ncb_put8(&c->code, 0x40 | (X_RAX<<3) | (X_RBP&7)); ncb_put8(&c->code, disp & 0xFF);
    }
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
    ncb_put8(&c->code,0x41); ncb_put8(&c->code,0xFF); ncb_put8(&c->code,0xD2);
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
    size_t off = 0;
    for (int i = 0; i < c->nstrs; i++) {
        c->strs[i].addr = NC_DATA_ADDR + off;
        off += (size_t)c->strs[i].len;
    }
    c->written_addr = NC_DATA_ADDR + off; off += 8;
    c->nl_addr = NC_DATA_ADDR + off; off += 1;
    c->itoa_buf_addr = NC_DATA_ADDR + off; off += 40;
    c->str_heap_ptr_addr = NC_DATA_ADDR + off; off += 8;
    c->str_heap_base = NC_DATA_ADDR + off; off += 16 * 1024; /* 16KB 字符串堆 */
    for (int i = 0; i < c->nstrs; i++) ncb_write(&c->data, c->strs[i].s, (size_t)c->strs[i].len);
    unsigned char zero8[8] = {0}; ncb_write(&c->data, zero8, 8);
    ncb_put8(&c->data, '\n');
    unsigned char zeros[40]; memset(zeros, 0, 40);
    ncb_write(&c->data, zeros, 40);
    /* 堆指针初值 = 堆基址 */
    unsigned char hp[8]; uint64_t hb = c->str_heap_base;
    for (int i = 0; i < 8; i++) hp[i] = (unsigned char)(hb >> (i*8));
    ncb_write(&c->data, hp, 8);
    unsigned char heap_zeros[16*1024]; memset(heap_zeros, 0, sizeof(heap_zeros));
    ncb_write(&c->data, heap_zeros, sizeof(heap_zeros));
    (void)off;
}

/* 预扫描收集字符串 */
static void nc_collect_stmt_one(NC *c, Stmt *s);
static void nc_collect_stmt(NC *c, Stmt *s) { for (; s; s = s->next) nc_collect_stmt_one(c, s); }

static void nc_collect_expr(NC *c, Expr *e) {
    if (!e) return;
    if (e->type == EXPR_STRING) { nc_add_string(c, e->u.str.s); return; }
    if (e->type == EXPR_BINARY) { nc_collect_expr(c, e->u.binary.left); nc_collect_expr(c, e->u.binary.right); }
    else if (e->type == EXPR_UNARY) nc_collect_expr(c, e->u.unary.operand);
    else if (e->type == EXPR_CALL) { for (int i = 0; i < e->u.call.argc; i++) nc_collect_expr(c, e->u.call.args[i]); }
}

static void nc_collect_stmt_one(NC *c, Stmt *s) {
    if (!s) return;
    switch (s->type) {
    case STMT_OUT:
        for (int i = 0; i < s->u.out.count; i++) {
            if (s->u.out.items[i].kind == OUT_STRING) nc_add_string(c, s->u.out.items[i].str);
            else if (s->u.out.items[i].kind == OUT_EXPR) nc_collect_expr(c, s->u.out.items[i].expr);
        }
        break;
    case STMT_ASSIGN: nc_collect_expr(c, s->u.assign.value); break;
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
    default: break;
    }
}

/* ========== 局部变量表 ========== */
static int nl_find(NC *c, const char *name) {
    for (int i = 0; i < c->nlocals; i++)
        if (strcmp(c->locals[i].name, name) == 0) return i;
    return -1;
}
static int nl_add(NC *c, const char *name, VarType type) {
    int ex = nl_find(c, name);
    if (ex >= 0) return ex;
    if (c->nlocals >= NC_MAX_LOCALS) return -1;
    c->locals[c->nlocals].name = name;
    /* off 必须从 -8 开始: off=0 会写 [rbp+0], 覆盖调用者保存的 rbp (参见 prologue) */
    c->locals[c->nlocals].off = -((c->next_slot + 1) * 8);
    c->locals[c->nlocals].type = type;
    /* txt 字符串变量占 2 槽: [off]=ptr, [off-8]=len */
    c->next_slot += (type == TYPE_TXT || type == TYPE_DOCX) ? 2 : 1;
    return c->nlocals++;
}
static int nc_is_strtype(VarType t) { return t == TYPE_TXT || t == TYPE_DOCX; }
/* 固定宽度整数的位宽（0 表示平台默认 64 位） */
static int nc_type_bits(VarType t) {
    switch (t) {
    case TYPE_U8: case TYPE_S8: case TYPE_CHAR: return 8;
    case TYPE_U16: case TYPE_S16: return 16;
    case TYPE_U32: case TYPE_S32: return 32;
    default: return 0; /* int/long/u64/s64/unknown: 64 位 */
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
           t == TYPE_TXT || t == TYPE_DOCX;
}

static int nc_check_expr(NC *c, Expr *e, char *err, int errsz);
static int nc_check_stmt(NC *c, Stmt *s, char *err, int errsz);

static int nc_check_expr(NC *c, Expr *e, char *err, int errsz) {
    if (!e) return 0;
    switch (e->type) {
    case EXPR_NUMBER:
        if (!e->u.num.is_int) { snprintf(err, errsz, "浮点数不在直译后端的技能树上 (她只会掰手指头算整数) → 走 C 模式 (备选)"); return 1; }
        return 0;
    case EXPR_STRING:
        /* 字符串字面量: 仅赋值/那out 上下文由专门代码处理; 这里放行, 非法上下文由 ng_expr 拦截 */
        return 0;
    case EXPR_IDENT:
        if (!nc_type_ok(e->value_type)) {
            snprintf(err, errsz, "变量 '%s' 的类型对直译后端来说太超前了 → 走 C 模式 (备选)", e->u.ident.name);
            return 1;
        }
        return 0;
    case EXPR_BINARY:
        /* 字符串参与二元运算(拼接/比较)暂未实现, 回退 C 模式, 避免静默错误 */
        if ((e->u.binary.left && nc_is_strtype(e->u.binary.left->value_type)) ||
            (e->u.binary.right && nc_is_strtype(e->u.binary.right->value_type))) {
            snprintf(err, errsz, "字符串拼接/比较需要运行时搬砖, 直译后端表示这题超纲了 → 走 C 模式 (备选)");
            return 1;
        }
        if (nc_check_expr(c, e->u.binary.left, err, errsz)) return 1;
        if (nc_check_expr(c, e->u.binary.right, err, errsz)) return 1;
        return 0;
    case EXPR_UNARY:
        return nc_check_expr(c, e->u.unary.operand, err, errsz);
    case EXPR_CALL: {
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
            for (int i = 0; i < s->u.create.count; i++)
                if (!nc_type_ok(s->u.create.vars[i].ts.type) && s->u.create.vars[i].ts.type != TYPE_UNKNOWN) {
                    snprintf(err, errsz, "这个类型直译后端不认识 (通讯录里没这人) → 走 C 模式 (备选)");
                    return 1;
                }
            break;
        case STMT_ASSIGN:
            /* 字符串变量赋值仅支持字面量; 拼接/比较等运算回退 C 模式 */
            if (nc_is_strtype(s->u.assign.explicit_type.type) &&
                !(s->u.assign.value && s->u.assign.value->type == EXPR_STRING)) {
                snprintf(err, errsz, "字符串拼接/比较需要运行时搬砖, 直译后端表示这题超纲了 → 走 C 模式 (备选)");
                return 1;
            }
            if (nc_check_expr(c, s->u.assign.value, err, errsz)) return 1;
            break;
        case STMT_RETURN:
            if (s->u.ret.value && nc_check_expr(c, s->u.ret.value, err, errsz)) return 1;
            break;
        case STMT_OUT:
            for (int i = 0; i < s->u.out.count; i++)
                if (s->u.out.items[i].kind == OUT_EXPR &&
                    nc_check_expr(c, s->u.out.items[i].expr, err, errsz)) return 1;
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
        case STMT_GOTO: case STMT_LABEL:
            if (c->reject_goto) {
                snprintf(err, errsz, "WASM 后端不认识 -goto/标签 (它在异世界) → 走 C 模式 (备选)");
                return 1;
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

static void ng_call_pad(NC *c, int shadow) {
    int pad = (c->push_depth & 1) ? 8 : 0;
    if (pad) { ncb_put8(&c->code,0x48); ncb_put8(&c->code,0x83); ncb_put8(&c->code,0xEC); ncb_put8(&c->code,0x08); }
    if (shadow) x_sub_rsp(c, 32);
}
static void ng_call_unpad(NC *c, int shadow) {
    if (shadow) x_add_rsp(c, 32);
    if (c->push_depth & 1) x_add_rsp(c, 8);
}

static void ng_emit_cmp(NC *c, int cc) {
    x_cmp_r64_r64(c, X_RCX, X_RAX);
    x_setcc(c, cc);
    x_movzx_rax_al(c);
}

static int ng_expr(NC *c, Expr *e, char *err, int errsz) {
    if (!e) { x_mov_r_imm32(c, X_RAX, 0); return 0; }
    switch (e->type) {
    case EXPR_NUMBER:
        x_mov_rax_imm64(c, (uint64_t)e->u.num.ival);
        return 0;
    case EXPR_IDENT: {
        int idx = nl_find(c, e->u.ident.name);
        if (idx < 0) { snprintf(err, errsz, "变量 '%s' 未登记 (作用域检查竟然放水了, 内部错误)", e->u.ident.name); return 1; }
        nc_load_typed(c, c->locals[idx].off, c->locals[idx].type);
        return 0;
    }
    case EXPR_BINARY: {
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
        if (ng_expr(c, e->u.binary.left, err, errsz)) return 1;
        x_push(c, X_RAX); c->push_depth++;
        if (ng_expr(c, e->u.binary.right, err, errsz)) return 1;
        x_pop(c, X_RCX); c->push_depth--;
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
        return 0;
    }
    case EXPR_UNARY:
        if (ng_expr(c, e->u.unary.operand, err, errsz)) return 1;
        if (e->u.unary.op == TOK_NOT) { x_test_r64_r64(c, X_RAX, X_RAX); x_setcc(c, 0); x_movzx_rax_al(c); }
        else if (e->u.unary.op == TOK_BIT_NOT) x_not_rax(c);
        else x_neg_rax(c);
        return 0;
    case EXPR_CALL: {
        int fi = -1;
        for (int i = 0; i < c->nfuncs; i++)
            if (strcmp(c->funcs[i].name, e->u.call.name) == 0) { fi = i; break; }
        if (fi < 0) { snprintf(err, errsz, "函数 '%s' 未登记 (内部错误)", e->u.call.name); return 1; }
        int n = e->u.call.argc;
        if (c->is_pe && n > 4) { snprintf(err, errsz, "Windows ABI 的传参窗口只有 4 个座位, 客满了 → 走 C 模式 (备选)"); return 1; }
        if (!c->is_pe && n > 6) { snprintf(err, errsz, "SysV ABI 的传参窗口只有 6 个座位, 客满了 → 走 C 模式 (备选)"); return 1; }
        if (c->is_pe) {
            static const int wregs[4] = { X_RCX, X_RDX, X_R8, X_R9 };
            for (int i = 0; i < n; i++) {
                if (ng_expr(c, e->u.call.args[i], err, errsz)) return 1;
                x_mov_r64_r64(c, wregs[i], X_RAX);
            }
            ng_call_pad(c, 1);
            x_call_label(c, c->funcs[fi].label);
            ng_call_unpad(c, 1);
        } else {
            static const int lregs[6] = { X_RDI, X_RSI, X_RDX, X_RCX, X_R8, X_R9 };
            for (int i = 0; i < n; i++) {
                if (ng_expr(c, e->u.call.args[i], err, errsz)) return 1;
                x_push(c, X_RAX); c->push_depth++;
            }
            for (int i = n - 1; i >= 0; i--) { x_pop(c, lregs[i]); c->push_depth--; }
            ng_call_pad(c, 0);
            x_call_label(c, c->funcs[fi].label);
            ng_call_unpad(c, 0);
        }
        return 0;
    }
    default:
        snprintf(err, errsz, "这个表达式溜过了安检 (内部错误)");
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

static int ng_stmt(NC *c, Stmt *s, char *err, int errsz) {
    for (; s; s = s->next) {
        if (!s) break;
        switch (s->type) {
        case STMT_CREATE:
            for (int i = 0; i < s->u.create.count; i++)
                if (nl_add(c, s->u.create.vars[i].name, s->u.create.vars[i].ts.type) < 0) { snprintf(err, errsz, "局部变量塞太多了, 栈帧表示已经爆仓"); return 1; }
            break;
        case STMT_ASSIGN: {
            int idx = nl_find(c, s->u.assign.name);
            if (idx < 0) { idx = nl_add(c, s->u.assign.name, s->u.assign.value ? s->u.assign.value->value_type : TYPE_UNKNOWN); if (idx < 0) { snprintf(err, errsz, "局部变量塞太多了, 栈帧表示已经爆仓"); return 1; } }
            Expr *val = s->u.assign.value;
            /* 字符串变量赋值: 存 ptr 和 len 到两个槽 */
            if (nc_is_strtype(c->locals[idx].type) && val && val->type == EXPR_STRING) {
                int si = nc_add_string(c, val->u.str.s);
                if (si < 0) { snprintf(err, errsz, "字符串常量太多, 数据区的小纸条写不下了"); return 1; }
                x_mov_rax_imm64(c, c->strs[si].addr);
                x_mov_rm64_r64(c, X_RBP, c->locals[idx].off, X_RAX);       /* ptr */
                x_mov_r_imm32(c, X_RAX, c->strs[si].len);
                x_mov_rm64_r64(c, X_RBP, c->locals[idx].off - 8, X_RAX);   /* len */
                break;
            }
            if (ng_expr(c, val, err, errsz)) return 1;
            /* 按变量声明位宽截断存储 */
            nc_store_typed(c, c->locals[idx].off, c->locals[idx].type);
            break;
        }
        case STMT_RETURN:
            if (s->u.ret.value) { if (ng_expr(c, s->u.ret.value, err, errsz)) return 1; }
            else x_mov_r_imm32(c, X_RAX, 0);
            x_ret_like(c);
            break;
        case STMT_OUT: {
            for (int i = 0; i < s->u.out.count; i++) {
                int kind = s->u.out.items[i].kind;
                if (kind == OUT_STRING) {
                    int si = nc_add_string(c, s->u.out.items[i].str);
                    if (si < 0) { snprintf(err, errsz, "字符串常量太多, 数据区的小纸条写不下了"); return 1; }
                    x_mov_rax_imm64(c, c->strs[si].addr); x_mov_r64_r64(c, X_RDI, X_RAX);
                    x_mov_r_imm32(c, X_RSI, c->strs[si].len);
                } else if (kind == OUT_NEXT) {
                    x_mov_rax_imm64(c, c->nl_addr); x_mov_r64_r64(c, X_RDI, X_RAX);
                    x_mov_r_imm32(c, X_RSI, 1);
                } else {
                    Expr *oe = s->u.out.items[i].expr;
                    /* 字符串变量输出: 从 [ptr,len] 两槽读, 用 print_str */
                    if (oe && oe->type == EXPR_IDENT) {
                        int oi = nl_find(c, oe->u.ident.name);
                        if (oi >= 0 && nc_is_strtype(c->locals[oi].type)) {
                            x_mov_r64_rm64(c, X_RDI, X_RBP, c->locals[oi].off);     /* ptr */
                            x_mov_r64_rm64(c, X_RSI, X_RBP, c->locals[oi].off - 8); /* len */
                            x_call_label(c, c->helper_ps);
                            continue;
                        }
                    }
                    if (ng_expr(c, oe, err, errsz)) return 1;
                    x_mov_r64_r64(c, X_RDI, X_RAX);
                }
                x_call_label(c, kind == OUT_EXPR ? c->helper_pi : c->helper_ps);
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
        default:
            snprintf(err, errsz, "这条语句绕过了安检 (内部错误)");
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
        x_sub_rsp(c, 48);
        x_mov_r_imm32_se(c, X_RCX, -11);
        x_call_iat(c, NC_IMAGE_BASE + 0x1070); /* GetStdHandle */
        x_mov_r64_r64(c, X_RCX, X_RAX);
        x_mov_r64_r64(c, X_RDX, X_R13);
        x_mov_rax_imm64(c, c->itoa_buf_addr + 40); x_mov_r64_r64(c, X_R8, X_RAX);
        x_sub_r64_r64(c, X_R8, X_RDX);
        x_mov_rax_imm64(c, c->written_addr); x_mov_r64_r64(c, X_R9, X_RAX);
        /* mov qword [rsp+32], 0 */
        ncb_put8(&c->code, 0x48); ncb_put8(&c->code, 0xC7); ncb_put8(&c->code, 0x44);
        ncb_put8(&c->code, 0x24); ncb_put8(&c->code, 32); ncb_put32(&c->code, 0);
        x_call_iat(c, NC_IMAGE_BASE + 0x1078); /* WriteFile */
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
        x_sub_rsp(c, 48);
        x_mov_r_imm32_se(c, X_RCX, -11);
        x_call_iat(c, NC_IMAGE_BASE + 0x1070);
        x_mov_r64_r64(c, X_RCX, X_RAX);
        x_mov_r64_r64(c, X_RDX, X_RDI);
        x_mov_r64_r64(c, X_R8, X_RSI);
        x_mov_rax_imm64(c, c->written_addr); x_mov_r64_r64(c, X_R9, X_RAX);
        ncb_put8(&c->code, 0x48); ncb_put8(&c->code, 0xC7); ncb_put8(&c->code, 0x44);
        ncb_put8(&c->code, 0x24); ncb_put8(&c->code, 32); ncb_put32(&c->code, 0);
        x_call_iat(c, NC_IMAGE_BASE + 0x1078);
        x_add_rsp(c, 48);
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
                    snprintf(err, errsz, "函数 %s 的参数不是整数, 直译后端只会搬整数 → 走 C 模式 (备选)", s->u.func.name);
                    return 1;
                }
            c->funcs[c->nfuncs].name = s->u.func.name;
            c->funcs[c->nfuncs].label = nc_new_label(c);
            c->funcs[c->nfuncs].nparams = s->u.func.param_count;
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
                         size_t *entry_pos, char *err, int errsz) {
    NC c;
    int is_pe = (kind == MAZ_NATIVE_PE);
    nc_init(&c, is_pe, is_pe ? NC_PE_CODE_ADDR : NC_ELF_CODE_ADDR);
    if (nc_prepare(&c, prog, err, errsz)) return 1;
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
            size_t sub_pos;
            ng_prologue(&c, &sub_pos);
            int nparams = s->u.func.param_count;
            /* 参数槽: 与局部变量一致, 放 rbp 负偏移 (正偏移会写进调用者栈帧!) */
            c.nlocals = 0; c.next_slot = 0;
            for (int i = 0; i < nparams; i++) {
                int idx = nl_add(&c, s->u.func.params[i].name, s->u.func.params[i].ts.type);
                if (is_pe) {
                    static const int wregs[4] = { X_RCX, X_RDX, X_R8, X_R9 };
                    x_mov_rm64_r64(&c, X_RBP, c.locals[idx].off, wregs[i]);
                } else {
                    static const int lregs[6] = { X_RDI, X_RSI, X_RDX, X_RCX, X_R8, X_R9 };
                    x_mov_rm64_r64(&c, X_RBP, c.locals[idx].off, lregs[i]);
                }
            }
            if (ng_stmt(&c, s->u.func.body, err, errsz)) return 1;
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
            if (ng_stmt(&c, s->u.mainn.body, err, errsz)) return 1;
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
        x_sub_rsp(&c, 32);
        x_call_iat(&c, NC_IMAGE_BASE + 0x1080); /* ExitProcess */
    }

    if (c.code.len > NC_MAX_CODE_SIZE) {
        snprintf(err, errsz, "代码超过 %dKB, 直译后端的胃装不下了 → 走 C 模式 (备选)", NC_MAX_CODE_SIZE / 1024);
        return 1;
    }
    *code = c.code; *data = c.data;
    return 0;
}

static int nc_write_elf(const NCBuf *code, const NCBuf *data, size_t entry_pos, const char *out_path, char *err, int errsz) {
    FILE *out = fopen(out_path, "wb");
    if (!out) { snprintf(err, errsz, "写 %s 时翻了车 (磁盘: 你礼貌吗)", out_path); return 1; }
    unsigned char eh[64]; memset(eh, 0, 64);
    memcpy(eh, "\x7f""ELF", 4);
    eh[4] = 2; eh[5] = 1; eh[6] = 1;
    uint16_t e_type = 2;      /* ET_EXEC */
    uint16_t e_machine = 0x3E; /* x86-64 */
    uint32_t e_version = 1;
    memcpy(eh + 16, &e_type, 2);
    memcpy(eh + 18, &e_machine, 2);
    memcpy(eh + 20, &e_version, 4);
    uint64_t entry = NC_ELF_CODE_ADDR + entry_pos;
    uint64_t code_off = 0x100, data_off = 0x4000;
    uint64_t filesz = data_off + data->len;
    memcpy(eh + 24, &entry, 8);
    uint64_t phoff = 64; memcpy(eh + 32, &phoff, 8);
    uint32_t ehsize = 64; memcpy(eh + 52, &ehsize, 4);
    uint32_t phentsize = 56; uint16_t phnum = 1;
    memcpy(eh + 54, &phentsize, 2); memcpy(eh + 56, &phnum, 2);
    fwrite(eh, 1, 64, out);
    unsigned char ph[56]; memset(ph, 0, 56);
    uint32_t ptype = 1, pflags = 7;
    memcpy(ph + 0, &ptype, 4); memcpy(ph + 4, &pflags, 4);
    uint64_t vaddr = NC_IMAGE_BASE;
    memcpy(ph + 16, &vaddr, 8); memcpy(ph + 24, &vaddr, 8);
    memcpy(ph + 32, &filesz, 8);
    memcpy(ph + 40, &filesz, 8);
    uint64_t align = 0x1000; memcpy(ph + 48, &align, 8);
    fwrite(ph, 1, 56, out);
    for (uint64_t i = 120; i < code_off; i++) fputc(0, out);
    fwrite(code->buf, 1, code->len, out);
    for (uint64_t i = code_off + code->len; i < data_off; i++) fputc(0, out);
    fwrite(data->buf, 1, data->len, out);
    fclose(out);
    return 0;
}

static int nc_write_pe(const NCBuf *code, const NCBuf *data, size_t entry_pos, const char *out_path, char *err, int errsz) {
    FILE *out = fopen(out_path, "wb");
    if (!out) { snprintf(err, errsz, "写 %s 时翻了车 (磁盘: 你礼貌吗)", out_path); return 1; }
    size_t text_len = code->len + 0x100;
    size_t text_raw = (text_len + 0x1FF) & ~(size_t)0x1FF;
    size_t data_raw = (data->len + 0x1FF) & ~(size_t)0x1FF;
    uint32_t size_of_image = (uint32_t)(((0x4000 + data_raw) + 0xFFF) & ~(uint32_t)0xFFF);

    unsigned char dos[64]; memset(dos, 0, 64);
    dos[0] = 'M'; dos[1] = 'Z';
    uint32_t lfanew = 0x40; memcpy(dos + 60, &lfanew, 4);
    fwrite(dos, 1, 64, out);
    fwrite("PE\0\0", 1, 4, out);
    unsigned char coff[20]; memset(coff, 0, 20);
    uint16_t machine = 0x8664; memcpy(coff + 0, &machine, 2);
    uint16_t nsec = 2; memcpy(coff + 2, &nsec, 2);
    uint16_t opt_size = 240; memcpy(coff + 16, &opt_size, 2);
    uint16_t chars = 0x0022; memcpy(coff + 18, &chars, 2);
    fwrite(coff, 1, 20, out);
    unsigned char opt[240]; memset(opt, 0, 240);
    uint16_t magic = 0x20B; memcpy(opt + 0, &magic, 2);
    uint32_t size_code = (uint32_t)text_raw; memcpy(opt + 12, &size_code, 4);
    uint32_t ep_rva = 0x1100 + (uint32_t)entry_pos;
    memcpy(opt + 16, &ep_rva, 4);
    uint32_t base_code_rva = 0x1100; memcpy(opt + 20, &base_code_rva, 4);
    uint64_t image_base = NC_IMAGE_BASE; memcpy(opt + 24, &image_base, 8);
    uint32_t sec_align = 0x1000; memcpy(opt + 32, &sec_align, 4);
    uint32_t file_align = 0x200; memcpy(opt + 36, &file_align, 4);
    opt[40] = 6; opt[42] = 0;
    opt[44] = 6; opt[46] = 0;
    memcpy(opt + 56, &size_of_image, 4);
    uint32_t size_hdr = 0x200; memcpy(opt + 60, &size_hdr, 4);
    uint16_t subsys = 3; memcpy(opt + 68, &subsys, 2);
    uint64_t stack_res = 0x100000, stack_com = 0x10000;
    memcpy(opt + 72, &stack_res, 8); memcpy(opt + 80, &stack_com, 8);
    uint32_t nrva = 16; memcpy(opt + 108, &nrva, 4);
    uint32_t imp_rva = 0x1000, imp_sz = 40;
    memcpy(opt + 120, &imp_rva, 4); memcpy(opt + 124, &imp_sz, 4); /* dir[1] */
    uint32_t iat_rva = 0x1070, iat_sz = 32;
    memcpy(opt + 112 + 12 * 8, &iat_rva, 4); memcpy(opt + 112 + 12 * 8 + 4, &iat_sz, 4); /* dir[12] */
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
    vsize = (uint32_t)data->len; vaddr = 0x4000;
    rsize = (uint32_t)data_raw; roff = 0x200 + (uint32_t)text_raw;
    memcpy(sh + 8, &vsize, 4); memcpy(sh + 12, &vaddr, 4);
    memcpy(sh + 16, &rsize, 4); memcpy(sh + 20, &roff, 4);
    schars = 0xC0000040; memcpy(sh + 36, &schars, 4);
    fwrite(sh, 1, 40, out);
    for (size_t i = 64 + 4 + 20 + 240 + 80; i < 0x200; i++) fputc(0, out);
    unsigned char imp[0x100]; memset(imp, 0, 0x100);
    uint32_t oft = 0x1070, name_rva = 0x1028, ft = 0x1070;
    memcpy(imp + 0, &oft, 4);
    memcpy(imp + 12, &name_rva, 4);
    memcpy(imp + 16, &ft, 4);
    memcpy(imp + 0x28, "kernel32.dll", 13);
    uint32_t hn1 = 0x1038, hn2 = 0x104D, hn3 = 0x105C;
    imp[0x3A] = 0; memcpy(imp + 0x3A, "GetStdHandle", 13); (void)hn1;
    memcpy(imp + 0x4F, "WriteFile", 10);
    memcpy(imp + 0x5E, "ExitProcess", 12);
    memcpy(imp + 0x70, &hn1, 4); memcpy(imp + 0x78, &hn2, 4); memcpy(imp + 0x80, &hn3, 4);
    fwrite(imp, 1, 0x100, out);
    fwrite(code->buf, 1, code->len, out);
    for (size_t i = 0x100 + code->len; i < text_raw; i++) fputc(0, out);
    fwrite(data->buf, 1, data->len, out);
    for (size_t i = data->len; i < data_raw; i++) fputc(0, out);
    fclose(out);
    return 0;
}

/* ========== WASM 发射器 ========== */
typedef struct {
    NCBuf w;                     /* 整个模块 */
    const char *strs[NC_MAX_STRS]; int str_off[NC_MAX_STRS]; int nstrs;
    int data_len;
    struct { const char *name; int nparams; int fidx; } funcs[NC_MAX_FUNCS];
    int nfuncs;
    struct { const char *name; int idx; VarType type; } locals[NC_MAX_LOCALS];
    int nlocals;
    int next_slot;   /* 下一个 local 索引; 字符串变量占2个 */
    int brk_stack[NC_MAX_LOOPDEPTH], cnt_stack[NC_MAX_LOOPDEPTH];
    int loop_depth;
    int depth;                   /* 当前 block/loop/if 嵌套深度 */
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
static int nw_local(NW *w, const char *name, VarType type) {
    for (int i = 0; i < w->nlocals; i++)
        if (strcmp(w->locals[i].name, name) == 0) return i; /* 返回数组下标; 槽号用 locals[idx].idx */
    if (w->nlocals >= NC_MAX_LOCALS) return -1;
    w->locals[w->nlocals].name = name;
    w->locals[w->nlocals].idx = w->next_slot;
    w->locals[w->nlocals].type = type;
    w->next_slot += nc_is_strtype(type) ? 2 : 1;
    return w->nlocals++;
}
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

static int nw_expr(NW *w, Expr *e, char *err, int errsz);
static int nw_stmt(NW *w, Stmt *s, char *err, int errsz);
static int nw_neg(NW *w, Expr *operand, char *err, int errsz);

/* 条件: 栈顶压 i32 (1 = 真) */
static int nw_cond(NW *w, Expr *e, char *err, int errsz) {
    if (e->type == EXPR_BINARY) {
        int op = e->u.binary.op;
        if (op == TOK_EQ || op == TOK_NE || op == TOK_LT_OP || op == TOK_GT_OP || op == TOK_LE || op == TOK_GE) {
            if (nw_expr(w, e->u.binary.left, err, errsz)) return 1;
            if (nw_expr(w, e->u.binary.right, err, errsz)) return 1;
            switch (op) {
            case TOK_EQ: ncb_put8(&w->w, 0x51); break;
            case TOK_NE: ncb_put8(&w->w, 0x52); break;
            case TOK_LT_OP: ncb_put8(&w->w, 0x53); break;
            case TOK_GT_OP: ncb_put8(&w->w, 0x55); break;
            case TOK_LE: ncb_put8(&w->w, 0x57); break;
            case TOK_GE: ncb_put8(&w->w, 0x59); break;
            }
            return 0;
        }
    }
    if (nw_expr(w, e, err, errsz)) return 1;
    ncb_put8(&w->w, 0x50); /* i64.eqz → i32 */
    ncb_put8(&w->w, 0x45); /* i32.eqz → 1 if nonzero */
    return 0;
}

static int nw_expr(NW *w, Expr *e, char *err, int errsz) {
    if (!e) { ncb_put8(&w->w, 0x42); w_s64(&w->w, 0); return 0; }
    switch (e->type) {
    case EXPR_NUMBER:
        ncb_put8(&w->w, 0x42); w_s64(&w->w, e->u.num.ival);
        return 0;
    case EXPR_IDENT: {
        int idx = nw_local(w, e->u.ident.name, e->value_type);
        if (idx < 0) { snprintf(err, errsz, "局部变量塞太多了, 栈帧表示已经爆仓"); return 1; }
        ncb_put8(&w->w, 0x20); w_u32(&w->w, (uint32_t)w->locals[idx].idx);
        nw_extend_type(w, w->locals[idx].type);
        return 0;
    }
    case EXPR_BINARY: {
        /* 逻辑运算: 短路求值, 结果 i64 0/1 */
        if (e->u.binary.op == TOK_LAND || e->u.binary.op == TOK_LOR) {
            int is_and = (e->u.binary.op == TOK_LAND);
            /* 求左操作数 → i64, 转条件: (a!=0) → i32 */
            if (nw_expr(w, e->u.binary.left, err, errsz)) return 1;
            ncb_put8(&w->w, 0x50); /* i64.eqz → i32 */
            ncb_put8(&w->w, 0x45); /* i32.eqz → i32: a!=0 */
            ncb_put8(&w->w, 0x04); ncb_put8(&w->w, 0x7E); /* if (result i64): 0x04=if, 0x7E=i64 */
            if (is_and) {
                /* a!=0: 求右操作数, 规整为 0/1 */
                if (nw_expr(w, e->u.binary.right, err, errsz)) return 1;
                ncb_put8(&w->w, 0x50); ncb_put8(&w->w, 0x45); ncb_put8(&w->w, 0xAD);
                ncb_put8(&w->w, 0x05); /* else: 0x05 */
                ncb_put8(&w->w, 0x42); w_s64(&w->w, 0); /* i64.const 0 */
            } else {
                /* a!=0: 直接 1 */
                ncb_put8(&w->w, 0x42); w_s64(&w->w, 1); /* i64.const 1 */
                ncb_put8(&w->w, 0x05); /* else */
                /* a==0: 求右操作数, 规整为 0/1 */
                if (nw_expr(w, e->u.binary.right, err, errsz)) return 1;
                ncb_put8(&w->w, 0x50); ncb_put8(&w->w, 0x45); ncb_put8(&w->w, 0xAD);
            }
            ncb_put8(&w->w, 0x0B); /* end */
            return 0;
        }
        if (nw_expr(w, e->u.binary.left, err, errsz)) return 1;
        if (nw_expr(w, e->u.binary.right, err, errsz)) return 1;
        switch (e->u.binary.op) {
        case TOK_PLUS: ncb_put8(&w->w, 0x7C); break;
        case TOK_MINUS: case TOK_MINUS_OP: ncb_put8(&w->w, 0x7D); break;
        case TOK_MUL: ncb_put8(&w->w, 0x7E); break;
        case TOK_DIV: ncb_put8(&w->w, 0x7F); break;
        case TOK_MOD: ncb_put8(&w->w, 0x81); break;
        /* 位运算: i64.and/or/xor/shl/shr_s (栈序左→右, shl/shr 语义正好是 左 op 右) */
        case TOK_AMPERSAND: ncb_put8(&w->w, 0x83); break;
        case TOK_BIT_OR:  ncb_put8(&w->w, 0x84); break;
        case TOK_BIT_XOR: ncb_put8(&w->w, 0x85); break;
        case TOK_SHL: ncb_put8(&w->w, 0x86); break;
        case TOK_SHR: ncb_put8(&w->w, 0x87); break; /* 算术右移 */
        case TOK_EQ: ncb_put8(&w->w, 0x51); goto extend;
        case TOK_NE: ncb_put8(&w->w, 0x52); goto extend;
        case TOK_LT_OP: ncb_put8(&w->w, 0x53); goto extend;
        case TOK_GT_OP: ncb_put8(&w->w, 0x55); goto extend;
        case TOK_LE: ncb_put8(&w->w, 0x57); goto extend;
        case TOK_GE: ncb_put8(&w->w, 0x59); goto extend;
        default: snprintf(err, errsz, "这个二元运算符直译后端没配对成功 → 走 C 模式 (备选)"); return 1;
        }
        return 0;
    extend:
        ncb_put8(&w->w, 0xAD); /* i64.extend_i32_u */
        return 0;
    }
    case EXPR_UNARY:
        if (e->u.unary.op == TOK_NOT) {
            if (nw_expr(w, e->u.unary.operand, err, errsz)) return 1;
            ncb_put8(&w->w, 0x50); /* i64.eqz → i32 */
            ncb_put8(&w->w, 0x45); /* i32.eqz */
            ncb_put8(&w->w, 0xAD); /* → i64 */
            return 0;
        }
        if (e->u.unary.op == TOK_BIT_NOT) {
            /* ~x = x xor -1: 先压 x, 再压 i64.const -1, 然后 i64.xor */
            if (nw_expr(w, e->u.unary.operand, err, errsz)) return 1;
            ncb_put8(&w->w, 0x42); w_s64(&w->w, -1);
            ncb_put8(&w->w, 0x85); /* i64.xor */
            return 0;
        }
        /* 负号: 0 - x (不先压 operand) */
        return nw_neg(w, e->u.unary.operand, err, errsz);
    case EXPR_CALL: {
        int fi = nw_find_func(w, e->u.call.name);
        if (fi < 0) { snprintf(err, errsz, "函数 '%s' 未登记 (内部错误)", e->u.call.name); return 1; }
        for (int i = 0; i < e->u.call.argc; i++)
            if (nw_expr(w, e->u.call.args[i], err, errsz)) return 1;
        ncb_put8(&w->w, 0x10); w_u32(&w->w, (uint32_t)w->funcs[fi].fidx);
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
        ncb_put8(&w->w, 0x41); w_s64(&w->w, w->str_off[si]);
        ncb_put8(&w->w, 0x41); w_s64(&w->w, (int64_t)strlen(str));
        ncb_put8(&w->w, 0x10); w_u32(&w->w, 1); /* print_str = import 1 */
    } else if (kind == OUT_NEXT) {
        ncb_put8(&w->w, 0x10); w_u32(&w->w, 2); /* newline = import 2 */
    } else {
        /* 字符串变量输出: local[idx]=ptr, local[idx+1]=len → print_str */
        if (ex && ex->type == EXPR_IDENT) {
            int oi = -1;
            for (int i = 0; i < w->nlocals; i++)
                if (strcmp(w->locals[i].name, ex->u.ident.name) == 0) { oi = i; break; }
            if (oi >= 0 && nc_is_strtype(w->locals[oi].type)) {
                ncb_put8(&w->w, 0x20); w_u32(&w->w, (uint32_t)w->locals[oi].idx);     /* ptr (i64) */
                ncb_put8(&w->w, 0xA7); /* i32.wrap_i64 */
                ncb_put8(&w->w, 0x20); w_u32(&w->w, (uint32_t)(w->locals[oi].idx + 1)); /* len (i64) */
                ncb_put8(&w->w, 0xA7); /* i32.wrap_i64 */
                ncb_put8(&w->w, 0x10); w_u32(&w->w, 1); /* print_str (i32,i32) */
                return 0;
            }
        }
        if (nw_expr(w, ex, err, errsz)) return 1;
        ncb_put8(&w->w, 0x10); w_u32(&w->w, 0); /* print_i64 = import 0 */
    }
    return 0;
}

static int nw_stmt(NW *w, Stmt *s, char *err, int errsz) {
    for (; s; s = s->next) {
        if (!s) break;
        switch (s->type) {
        case STMT_CREATE:
            for (int i = 0; i < s->u.create.count; i++)
                if (nw_local(w, s->u.create.vars[i].name, s->u.create.vars[i].ts.type) < 0) { snprintf(err, errsz, "局部变量塞太多了, 栈帧表示已经爆仓"); return 1; }
            break;
        case STMT_ASSIGN: {
            int idx = nw_local(w, s->u.assign.name, s->u.assign.value ? s->u.assign.value->value_type : TYPE_UNKNOWN);
            if (idx < 0) { snprintf(err, errsz, "局部变量塞太多了, 栈帧表示已经爆仓"); return 1; }
            Expr *val = s->u.assign.value;
            /* 字符串变量赋值: local[idx]=ptr, local[idx+1]=len */
            if (nc_is_strtype(w->locals[idx].type) && val && val->type == EXPR_STRING) {
                int si = nw_add_string(w, val->u.str.s);
                if (si < 0) { snprintf(err, errsz, "字符串常量太多, 数据区的小纸条写不下了"); return 1; }
                ncb_put8(&w->w, 0x42); w_s64(&w->w, w->str_off[si]); /* ptr: i64.const */
                ncb_put8(&w->w, 0x21); w_u32(&w->w, (uint32_t)w->locals[idx].idx);
                ncb_put8(&w->w, 0x42); w_s64(&w->w, (int64_t)strlen(val->u.str.s)); /* len: i64.const */
                ncb_put8(&w->w, 0x21); w_u32(&w->w, (uint32_t)(w->locals[idx].idx + 1));
                break;
            }
            if (nw_expr(w, val, err, errsz)) return 1;
            nw_trunc_type(w, w->locals[idx].type);
            ncb_put8(&w->w, 0x21); w_u32(&w->w, (uint32_t)w->locals[idx].idx);
            break;
        }
        case STMT_RETURN:
            if (s->u.ret.value) { if (nw_expr(w, s->u.ret.value, err, errsz)) return 1; }
            else { ncb_put8(&w->w, 0x42); w_s64(&w->w, 0); }
            ncb_put8(&w->w, 0x0F); /* return */
            break;
        case STMT_OUT:
            for (int i = 0; i < s->u.out.count; i++)
                if (nw_out_item(w, s->u.out.items[i].kind, s->u.out.items[i].str,
                                s->u.out.items[i].expr, err, errsz)) return 1;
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
            ncb_put8(&w->w, 0x1A); /* drop */
            break;
        case STMT_BLOCK:
            if (nw_stmt(w, s->u.block.body, err, errsz)) return 1;
            break;
        default:
            snprintf(err, errsz, "这条语句绕过了安检 (内部错误)");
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
            for (int i = 0; i < s->u.out.count; i++) {
                if (s->u.out.items[i].kind == OUT_STRING) nw_add_string(w, s->u.out.items[i].str);
                else if (s->u.out.items[i].kind == OUT_EXPR) nw_collect_expr(w, s->u.out.items[i].expr);
            }
            break;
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
        default: break;
        }
    }
    return 0;
}

static int nc_write_wasm(Stmt *prog, const char *out_path, char *err, int errsz) {
    NW w; memset(&w, 0, sizeof(w));
    ncb_init(&w.w);

    /* 预检 (复用 NC) */
    {
        NC c; nc_init(&c, 0, 0);
        c.reject_goto = 1;
        if (nc_prepare(&c, prog, err, errsz)) return 1;
        free(c.code.buf); free(c.data.buf);
    }
    /* 登记函数 */
    for (Stmt *s = prog; s; s = s->next) {
        if (s->type == STMT_FUNCTION) {
            if (w.nfuncs >= NC_MAX_FUNCS) { snprintf(err, errsz, "函数太多, 编译器小姐的通讯录爆了"); return 1; }
            w.funcs[w.nfuncs].name = s->u.func.name;
            w.funcs[w.nfuncs].nparams = s->u.func.param_count;
            w.funcs[w.nfuncs].fidx = 3 + w.nfuncs; /* 3 个 import */
            w.nfuncs++;
        }
    }
    /* 收集字符串 */
    for (Stmt *s = prog; s; s = s->next) {
        if (s->type == STMT_FUNCTION) nw_collect_strings(&w, s->u.func.body);
        else if (s->type == STMT_MAIN) nw_collect_strings(&w, s->u.mainn.body);
    }

    NCBuf *wasm = &w.w;
    ncb_write(wasm, "\0asm", 4);
    ncb_put32(wasm, 1); /* version */

    /* type section (id 1) */
    {
        NCBuf sec; ncb_init(&sec);
        w_u32(&sec, 11); /* 0..2 基础 + 3..9 参数型 + 10 ()->i32 */
        /* t0 (i64)->() */
        ncb_put8(&sec, 0x60); w_u32(&sec, 1); ncb_put8(&sec, 0x7E); w_u32(&sec, 0);
        /* t1 (i32,i32)->() */
        ncb_put8(&sec, 0x60); w_u32(&sec, 2); ncb_put8(&sec, 0x7F); ncb_put8(&sec, 0x7F); w_u32(&sec, 0);
        /* t2 ()->() */
        ncb_put8(&sec, 0x60); w_u32(&sec, 0); w_u32(&sec, 0);
        /* t3..t9 (i64^k)->i64 */
        for (int k = 0; k <= 6; k++) {
            ncb_put8(&sec, 0x60); w_u32(&sec, (uint32_t)k);
            for (int j = 0; j < k; j++) ncb_put8(&sec, 0x7E);
            w_u32(&sec, 1); ncb_put8(&sec, 0x7E);
        }
        /* t10 ()->i32 */
        ncb_put8(&sec, 0x60); w_u32(&sec, 0); w_u32(&sec, 1); ncb_put8(&sec, 0x7F);
        ncb_put8(wasm, 1); w_u32(wasm, (uint32_t)sec.len);
        ncb_write(wasm, sec.buf, sec.len);
        free(sec.buf);
    }
    /* import section (id 2): env.print_i64 / env.print_str / env.newline */
    {
        NCBuf sec; ncb_init(&sec);
        w_u32(&sec, 3);
        w_name(&sec, "env"); w_name(&sec, "print_i64"); ncb_put8(&sec, 0x00); w_u32(&sec, 0);
        w_name(&sec, "env"); w_name(&sec, "print_str"); ncb_put8(&sec, 0x00); w_u32(&sec, 1);
        w_name(&sec, "env"); w_name(&sec, "newline"); ncb_put8(&sec, 0x00); w_u32(&sec, 2);
        ncb_put8(wasm, 2); w_u32(wasm, (uint32_t)sec.len);
        ncb_write(wasm, sec.buf, sec.len);
        free(sec.buf);
    }
    /* function section (id 3): 用户函数 + 内部 main ()->i64 + 导出 wrapper ()->i32 */
    {
        NCBuf sec; ncb_init(&sec);
        w_u32(&sec, (uint32_t)(w.nfuncs + 2));
        for (int i = 0; i < w.nfuncs; i++)
            w_u32(&sec, (uint32_t)w_type_for(w.funcs[i].nparams));
        w_u32(&sec, 3);  /* 内部 main: ()->i64 */
        w_u32(&sec, 10); /* 导出 wrapper: ()->i32 */
        ncb_put8(wasm, 3); w_u32(wasm, (uint32_t)sec.len);
        ncb_write(wasm, sec.buf, sec.len);
        free(sec.buf);
    }
    /* memory section (id 5) */
    {
        NCBuf sec; ncb_init(&sec);
        w_u32(&sec, 1);
        ncb_put8(&sec, 0x00); /* 无上限 */
        w_u32(&sec, (uint32_t)((w.data_len / 65536) + 1));
        ncb_put8(wasm, 5); w_u32(wasm, (uint32_t)sec.len);
        ncb_write(wasm, sec.buf, sec.len);
        free(sec.buf);
    }
    /* export section (id 7): "main" → wrapper func idx 3+nfuncs+1; "memory" → mem 0 */
    {
        NCBuf sec; ncb_init(&sec);
        w_u32(&sec, 2);
        w_name(&sec, "main"); ncb_put8(&sec, 0x00); w_u32(&sec, (uint32_t)(3 + w.nfuncs + 1));
        w_name(&sec, "memory"); ncb_put8(&sec, 0x02); w_u32(&sec, 0);
        ncb_put8(wasm, 7); w_u32(wasm, (uint32_t)sec.len);
        ncb_write(wasm, sec.buf, sec.len);
        free(sec.buf);
    }
    /* code section (id 10): 用户函数 + 内部 main + 导出 wrapper */
    {
        NCBuf sec; ncb_init(&sec);
        w_u32(&sec, (uint32_t)(w.nfuncs + 2));
        for (Stmt *s = prog; s; s = s->next) {
            if (s->type != STMT_FUNCTION) continue;
            w.nlocals = 0; w.next_slot = 0; w.loop_depth = 0; w.depth = 0;
            for (int i = 0; i < s->u.func.param_count; i++) {
                if (w.nlocals >= NC_MAX_LOCALS) break;
                w.locals[w.nlocals].name = s->u.func.params[i].name;
                w.locals[w.nlocals].idx = w.next_slot;
                w.locals[w.nlocals].type = s->u.func.params[i].ts.type;
                w.nlocals++; w.next_slot += nc_is_strtype(w.locals[w.nlocals-1].type) ? 2 : 1;
            }
            NCBuf body; ncb_init(&body);
            NCBuf codebody; ncb_init(&codebody);
            NCBuf saved = w.w;        /* 保存原模块缓冲 */
            w.w = codebody;           /* 重定向发射目标 */
            int rc = nw_stmt(&w, s->u.func.body, err, errsz);
            if (!rc) {
                ncb_put8(&w.w, 0x42); w_s64(&w.w, 0); /* 默认返回 0 */
                ncb_put8(&w.w, 0x0B); /* end */
            }
            codebody = w.w;           /* 取回生成内容 */
            w.w = saved;              /* 恢复 */
            if (rc) { free(body.buf); free(codebody.buf); return 1; }
            w_u32(&body, 1);          /* 1 组 local 声明 */
            w_u32(&body, (uint32_t)(w.next_slot - s->u.func.param_count));
            ncb_put8(&body, 0x7E);    /* i64 */
            ncb_write(&body, codebody.buf, codebody.len);
            w_u32(&sec, (uint32_t)body.len);
            ncb_write(&sec, body.buf, body.len);
            free(body.buf); free(codebody.buf);
        }
        /* 内部 main (函数索引 3+nfuncs): ()->i64 */
        {
            int done = 0;
            for (Stmt *s = prog; s; s = s->next) {
                if (s->type != STMT_MAIN) continue;
                done = 1;
                w.nlocals = 0; w.next_slot = 0; w.loop_depth = 0; w.depth = 0;
                NCBuf body; ncb_init(&body);
                NCBuf codebody; ncb_init(&codebody);
                NCBuf saved = w.w;
                w.w = codebody;
                int rc = nw_stmt(&w, s->u.mainn.body, err, errsz);
                if (!rc) { ncb_put8(&w.w, 0x42); w_s64(&w.w, 0); ncb_put8(&w.w, 0x0B); }
                codebody = w.w;       /* 取回生成内容 */
                w.w = saved;          /* 恢复 */
                if (rc) { free(body.buf); free(codebody.buf); return 1; }
                w_u32(&body, 1);
                w_u32(&body, (uint32_t)w.next_slot);
                ncb_put8(&body, 0x7E);
                ncb_write(&body, codebody.buf, codebody.len);
                w_u32(&sec, (uint32_t)body.len);
                ncb_write(&sec, body.buf, body.len);
                free(body.buf); free(codebody.buf);
            }
            if (!done) { snprintf(err, errsz, "没找到 main, 程序没有主心骨 → 补一个 main { ... }"); return 1; }
        }
        /* 导出 wrapper (函数索引 3+nfuncs+1): ()->i32 { call 内部 main; wrap } */
        {
            NCBuf body; ncb_init(&body);
            w_u32(&body, 0); /* 无 local */
            ncb_put8(&body, 0x10); w_u32(&body, (uint32_t)(3 + w.nfuncs)); /* call 内部 main */
            ncb_put8(&body, 0xA7); /* i32.wrap_i64 */
            ncb_put8(&body, 0x0B);
            w_u32(&sec, (uint32_t)body.len);
            ncb_write(&sec, body.buf, body.len);
            free(body.buf);
        }
        ncb_put8(wasm, 10); w_u32(wasm, (uint32_t)sec.len);
        ncb_write(wasm, sec.buf, sec.len);
        free(sec.buf);
    }
    /* data section (id 11) */
    {
        NCBuf sec; ncb_init(&sec);
        w_u32(&sec, 1);
        ncb_put8(&sec, 0);
        ncb_put8(&sec, 0x41); w_s64(&sec, 0);
        ncb_put8(&sec, 0x0B);
        w_u32(&sec, (uint32_t)w.data_len);
        for (int i = 0; i < w.nstrs; i++) ncb_write(&sec, w.strs[i], strlen(w.strs[i]));
        ncb_put8(wasm, 11); w_u32(wasm, (uint32_t)sec.len);
        ncb_write(wasm, sec.buf, sec.len);
        free(sec.buf);
    }

    FILE *out = fopen(out_path, "wb");
    if (!out) { snprintf(err, errsz, "写 %s 时翻了车 (磁盘: 你礼貌吗)", out_path); return 1; }
    fwrite(wasm->buf, 1, wasm->len, out);
    fclose(out);
    free(wasm->buf);
    return 0;
}

/* ========== 统一入口 ========== */
static int maz_native_compile_program(Stmt *prog, const char *out_path, MazNativeKind kind,
                                      char *err, int errsz) {
    if (kind == MAZ_NATIVE_WASM)
        return nc_write_wasm(prog, out_path, err, errsz);
    err[0] = '\0';
    NCBuf code, data; ncb_init(&code); ncb_init(&data);
    size_t entry_pos = 0;
    if (nc_gen_native(prog, kind, &code, &data, &entry_pos, err, errsz)) {
        free(code.buf); free(data.buf);
        return 1;
    }
    int rc;
    if (kind == MAZ_NATIVE_ELF) rc = nc_write_elf(&code, &data, entry_pos, out_path, err, errsz);
    else rc = nc_write_pe(&code, &data, entry_pos, out_path, err, errsz);
    free(code.buf); free(data.buf);
    return rc;
}

#endif /* MAZ_NATIVE_H */
