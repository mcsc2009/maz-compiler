/* ================= M2S11: wasm32-wasi 目标的 WASI 适配层 =================
 * 让产物只 import 标准 wasi_snapshot_preview1, 不再需要仓库自带的 env 宿主
 * import。生成层的 13 个调用点 (原 env.print_i64 .. https_post) 保持不变,
 * 只是在 wasi 模式下从「导入函数」变成「模块内部 shim」, shim 再把语义落到
 * WASI preview1 调用上。所有 helper 与用户函数的调用索引由 shim_base 平移。
 *
 * 函数索引布局 (wasi 模式):
 *   0..6              : WASI import (见 NW_WASI_IMPORTS)
 *   base .. base+12   : 13 个 shim (base = NW_WASI_IMPORTS)
 *   base+13 ..        : WH_* helper / 用户函数 / main / wrapper
 *
 * 线性内存 scratch (S, 512B, 堆起点之前, 不参与 bump 分配):
 *   S+0 iov.buf(i32) S+4 iov.len(i32) S+8 nread/nwritten(i32)
 *   S+12 opened_fd(i32) S+16 newline 字节
 *   S+32..S+287 数字/行缓冲 (256B)
 *
 * 本轮 (S11a) 原生实现: 输出 (整数/浮点/字符串/换行) 与输入 (行/整数)。
 * 文件 I/O、filesize、https_* 由拒绝桩给出明确的运行期错误与替代方案,
 * 并在能力矩阵/差异清单中标为 wasi 目标不支持 —— 不假装成功。
 * ==================================================================== */
#ifndef MAZ_WASI_SHIM_H
#define MAZ_WASI_SHIM_H

#define NW_WASI_IMPORTS 7
#define NW_WASI_SCRATCH 512
#define NW_WASI_PREOPEN_FD 3
#define NW_WASI_ABI_VERSION 1

/* WASI import 索引 (与 import section 顺序严格一致) */
enum {
    WS_FD_WRITE = 0, WS_FD_READ, WS_PATH_OPEN, WS_FD_CLOSE,
    WS_FD_SEEK, WS_PATH_FILESTAT_GET, WS_PROC_EXIT
};
#define NW_WASI_NTYPES 6   /* 追加在 type section 末尾 (27+nfuncs 起) */

/* shim 编号 = 原 env import 编号, 函数类型沿用 type section 既有条目 */
enum {
    WS_PRINT_I64 = 0, WS_PRINT_STR, WS_NEWLINE, WS_PRINT_F64,
    WS_SCAN_STR, WS_SCAN_INT, WS_READFILE, WS_WRITEFILE,
    WS_ITOA, WS_FTOA, WS_FILESIZE, WS_HTTPS_GET, WS_HTTPS_POST,
    NW_SHIM_COUNT = 13
};

static void ws_i32load(NCBuf *b, uint32_t off)  { ncb_put8(b,0x28); w_u32(b,2); w_u32(b,off); }
static void ws_i32load8u(NCBuf *b, uint32_t off){ ncb_put8(b,0x2D); w_u32(b,0); w_u32(b,off); }
static void ws_i32store8(NCBuf *b, uint32_t off){ ncb_put8(b,0x3A); w_u32(b,0); w_u32(b,off); }
static void ws_f64c(NCBuf *b, double v) { ncb_put8(b,0x44); ncb_write(b,&v,8); }

/* 发射一个 shim 的函数体并追加到 code section sec。
 * S = scratch 基址, base = shim 起始函数索引, msg/msg_len = 拒绝文案地址。 */
static void nw_emit_wasi_shim(NCBuf *sec, int idx, uint32_t S, uint32_t base,
                              uint32_t msg, uint32_t msg_len) {
    NCBuf b; ncb_init(&b);
#define WOP(o)   wi_op(&b, (unsigned char)(o))
#define WC(v)    wi_i64c(&b, (int64_t)(v))
#define WI(v)    wi_i32c(&b, (int32_t)(v))
#define WG(i)    wi_get(&b, (uint32_t)(i))
#define WSET(i)  wi_set(&b, (uint32_t)(i))
#define WBR(n)   do { wi_op(&b,0x0C); w_u32(&b,(uint32_t)(n)); } while (0)
#define WBRIF(n) do { wi_op(&b,0x0D); w_u32(&b,(uint32_t)(n)); } while (0)
#define WBLOCK_LOOP() do { WOP(0x02); WOP(0x40); WOP(0x03); WOP(0x40); } while (0)
#define WEND_LOOP()  do { WOP(0x0B); WOP(0x0B); } while (0)
#define W_FD_WRITE() do { \
        WI(1); WI(S+0); WI(1); WI(S+8); wi_call(&b, WS_FD_WRITE); WOP(0x1A); \
    } while (0)
/* 写 stderr 一条明确拒绝文案; RET 版再压入 i64 0 作为返回值 */
#define W_REJECT_BODY() do { \
        WI(S+0); WI(msg); wi_i32store(&b,0); \
        WI(S+4); WI(msg_len); wi_i32store(&b,0); \
        WI(2); WI(S+0); WI(1); WI(S+8); wi_call(&b, WS_FD_WRITE); WOP(0x1A); \
    } while (0)
#define W_REJECT_RET0() do { W_REJECT_BODY(); WC(0); } while (0)

    switch (idx) {
    case WS_PRINT_STR: /* (p:i64, l:i64)->() */
        nw_emit_body_begin(&b, 0, 0);
        WI(S+0); WG(0); wi_addr32(&b); wi_i32store(&b,0);
        WI(S+4); WG(1); wi_addr32(&b); wi_i32store(&b,0);
        W_FD_WRITE();
        break;

    case WS_NEWLINE: /* ()->() */
        nw_emit_body_begin(&b, 0, 0);
        WI(S+16); WI(10); ws_i32store8(&b,0);
        WI(S+0); WI(S+16); wi_i32store(&b,0);
        WI(S+4); WI(1);   wi_i32store(&b,0);
        W_FD_WRITE();
        break;

    case WS_PRINT_I64: /* (v:i64)->(): itoa → scratch, 再 print_str */
        nw_emit_body_begin(&b, 0, 0);
        WC(S+32); WG(0); WC(S+32); WC(200);
        wi_call(&b, base + WS_ITOA);       /* 栈: [buf, len] */
        wi_call(&b, base + WS_PRINT_STR);
        break;

    case WS_PRINT_F64: /* (v:f64)->(): ftoa → scratch, 再 print_str */
        nw_emit_body_begin(&b, 0, 0);
        WC(S+32); WG(0); WC(S+32); WC(200);
        wi_call(&b, base + WS_FTOA);       /* 栈: [buf, len] */
        wi_call(&b, base + WS_PRINT_STR);
        break;

    case WS_ITOA: { /* (v:i64, buf:i64, cap:i64)->i64
                     * locals 3=tmp 4=n 5=i 6=neg 7=t */
        nw_emit_body_begin(&b, 5, 0);
        WG(0); WC(0); WOP(0x53); WOP(0xAC); WSET(6);          /* neg = (v<0) 扩成 i64 */
        WG(0); WSET(3);
        WG(0); WC(0); WOP(0x53); WOP(0x04); WOP(0x40);
          WC(0); WG(0); WOP(0x7D); WSET(3);                    /* tmp = abs(v) */
        WOP(0x0B);
        WC(1); WSET(4);
        WG(3); WC(10); WOP(0x7F); WSET(7);
        WBLOCK_LOOP();                                         /* 求位数 */
          WG(7); WOP(0x50); wi_op(&b,0x0D); w_u32(&b,1);
          WG(4); WC(1); WOP(0x7C); WSET(4);
          WG(7); WC(10); WOP(0x7F); WSET(7);
          WBR(0);
        WEND_LOOP();
        WG(4); WG(6); WOP(0x7C); WSET(4);                     /* n += neg */
        WG(4); WG(2); WOP(0x55); WOP(0x04); WOP(0x40);
          WC(0); wi_op(&b,0x0F); WOP(0x0B);                   /* n>cap → 0 */
        WG(4); WSET(5);
        WBLOCK_LOOP();                                         /* 从后往前写 */
          WG(5); WG(6); WOP(0x51); wi_op(&b,0x0D); w_u32(&b,1);
          WG(5); WC(1); WOP(0x7D); WSET(5);                   /* i-- */
          WG(1); WG(5); WOP(0x7C); wi_addr32(&b);             /* addr = buf+i */
          WC(48); WG(3); WC(10); WOP(0x81); WOP(0x7C);        /* 48 + tmp%10 */
          wi_u8store(&b,0);
          WG(3); WC(10); WOP(0x7F); WSET(3);
          WBR(0);
        WEND_LOOP();
        WG(6); WC(1); WOP(0x51); WOP(0x04); WOP(0x40);
          WG(1); wi_addr32(&b); WC(45); wi_u8store(&b,0);      /* '-' */
        WOP(0x0B);
        WG(4);
        break;
    }

    case WS_FTOA: { /* (v:f64, buf:i64, cap:i64)->i64
                     * locals 3=ipart 4=n 5=frac 6=i 7=t */
        nw_emit_body_begin(&b, 5, 0);
        WG(0); WOP(0x9D); WOP(0xB0); WSET(3);                 /* ipart=trunc(v) */
        WG(3); WG(1); WG(2); wi_call(&b, base + WS_ITOA); WSET(4);
        /* frac = trunc(|v - ipart| * 1e6 + 0.5) */
        WG(0); WG(3); WOP(0xB9); WOP(0xA1); WOP(0x99);
        ws_f64c(&b, 1000000.0); WOP(0xA2);
        ws_f64c(&b, 0.5); WOP(0xA0);
        WOP(0x9D); WOP(0xB0); WSET(5);
        WG(5); WOP(0x50); WOP(0x04); WOP(0x40); WG(4); wi_op(&b,0x0F); WOP(0x0B);
        WG(4); WC(8); WOP(0x7C); WG(2); WOP(0x55); WOP(0x04); WOP(0x40);
          WG(4); wi_op(&b,0x0F); WOP(0x0B);                    /* 容量不足 */
        WG(1); WG(4); WOP(0x7C); wi_addr32(&b); WC(46); wi_u8store(&b,0);
        WG(4); WC(1); WOP(0x7C); WSET(4);
        WC(100000); WSET(7); WC(0); WSET(6);
        WBLOCK_LOOP();                                         /* 6 位小数 */
          WG(6); WC(6); WOP(0x51); wi_op(&b,0x0D); w_u32(&b,1);
          WG(1); WG(4); WOP(0x7C); wi_addr32(&b);
          WC(48); WG(5); WG(7); WOP(0x7F); WC(10); WOP(0x81); WOP(0x7C);
          wi_u8store(&b,0);
          WG(4); WC(1); WOP(0x7C); WSET(4);
          WG(6); WC(1); WOP(0x7C); WSET(6);
          WG(7); WC(10); WOP(0x7F); WSET(7);
          WBR(0);
        WEND_LOOP();
        WBLOCK_LOOP();                                         /* 去尾部 0 */
          WG(4); WOP(0x50); wi_op(&b,0x0D); w_u32(&b,1);
          WG(1); WG(4); WC(1); WOP(0x7D); WOP(0x7C); wi_addr32(&b);
          wi_u8load(&b,0); WC(48); WOP(0x51); WOP(0x45); /* != '0' → 出 */
          wi_op(&b,0x0D); w_u32(&b,1);
          WG(4); WC(1); WOP(0x7D); WSET(4);
          WBR(0);
        WEND_LOOP();
        WG(1); WG(4); WC(1); WOP(0x7D); WOP(0x7C); wi_addr32(&b);
        wi_u8load(&b,0); WC(46); WOP(0x51); WOP(0x04); WOP(0x40);
          WG(4); WC(1); WOP(0x7D); WSET(4);
        WOP(0x0B);
        WG(4);
        break;
    }

    case WS_SCAN_STR: /* (buf:i64, cap:i64)->i64
                       * 行缓冲驻留 scratch: S+352 = end(i32), S+356 = pos(i32),
                       * S+360..S+511 = stdin 缓冲。首次调用一次 fd_read 读满,
                       * 之后逐行切分, 不会把后续行丢掉。
                       * locals 2=end 3=pos 4=i 5=c */
        nw_emit_body_begin(&b, 4, 0);
        WI(S+352); ws_i32load(&b,0); WOP(0xAC); WSET(2);
        WI(S+356); ws_i32load(&b,0); WOP(0xAC); WSET(3);
        WG(2); WOP(0x50); WOP(0x04); WOP(0x40);               /* 首次读入 */
          WI(S+0); WI(S+360); wi_i32store(&b,0);
          WI(S+4); WI(152);   wi_i32store(&b,0);
          WI(0); WI(S+0); WI(1); WI(S+8); wi_call(&b, WS_FD_READ); WOP(0x1A);
          WI(S+8); ws_i32load(&b,0); WOP(0xAC); WSET(2);
          WI(S+352); WG(2); wi_addr32(&b); wi_i32store(&b,0);
        WOP(0x0B);
        WG(3); WG(2); WOP(0x54); WOP(0x45); WOP(0x04); WOP(0x40);
          WC(-1); wi_op(&b,0x0F); WOP(0x0B);                   /* 已耗尽 */
        WC(0); WSET(4);
        WBLOCK_LOOP();                                         /* 拷一行 */
          WG(3); WG(2); WOP(0x54); WOP(0x45); wi_op(&b,0x0D); w_u32(&b,1);
          WI(S+360); WG(3); wi_addr32(&b); WOP(0x6A); wi_u8load(&b,0); WSET(5);
          WG(3); WC(1); WOP(0x7C); WSET(3);
          WG(5); WC(10); WOP(0x51); wi_op(&b,0x0D); w_u32(&b,1);
          WG(4); WG(1); WOP(0x54); WOP(0x45); wi_op(&b,0x0D); w_u32(&b,1);
          WG(0); WG(4); WOP(0x7C); wi_addr32(&b); WG(5); wi_u8store(&b,0);
          WG(4); WC(1); WOP(0x7C); WSET(4);
          WBR(0);
        WEND_LOOP();
        WI(S+356); WG(3); wi_addr32(&b); wi_i32store(&b,0);
        WG(4);                                                 /* 行长 (不含 \n) */
        break;

    case WS_SCAN_INT: /* ()->i64; locals 0=n 1=i 2=acc 3=c 4=neg */
        nw_emit_body_begin(&b, 5, 0);
        WC(S+32); WC(64); wi_call(&b, base + WS_SCAN_STR); WSET(0);
        WG(0); WC(0); WOP(0x53); WOP(0x04); WOP(0x40); WC(0); wi_op(&b,0x0F); WOP(0x0B);
        WC(0); WSET(1); WC(0); WSET(2); WC(0); WSET(4);
        WI(S+32); ws_i32load8u(&b,0); WOP(0xAC); WC(45); WOP(0x51);
        WOP(0x04); WOP(0x40); WC(1); WSET(4); WC(1); WSET(1); WOP(0x0B);
        WBLOCK_LOOP();
          WG(1); WG(0); WOP(0x54); WOP(0x45); wi_op(&b,0x0D); w_u32(&b,1); /* i>=n → 出 */
          WI(S+32); WG(1); wi_addr32(&b); WOP(0x6A); wi_u8load(&b,0); WSET(3);
          WG(3); WC(48); WOP(0x53); WBRIF(1);
          WG(3); WC(57); WOP(0x55); WBRIF(1);
          WG(2); WC(10); WOP(0x7E); WG(3); WC(48); WOP(0x7D); WOP(0x7C); WSET(2);
          WG(1); WC(1); WOP(0x7C); WSET(1);
          WBR(0);
        WEND_LOOP();
        WG(4); WC(1); WOP(0x51); WOP(0x04); WOP(0x40); WC(0); WG(2); WOP(0x7D); WSET(2); WOP(0x0B);
        WG(2);
        break;

    /* ---- S11b 待补: 本轮统一给明确拒绝 (不静默、不假装成功) ---- */
    case WS_READFILE:
    case WS_WRITEFILE:
    case WS_FILESIZE:
    case WS_HTTPS_GET:
    case WS_HTTPS_POST:
        nw_emit_body_begin(&b, 0, 0);
        if (idx == WS_WRITEFILE) W_REJECT_BODY();
        else W_REJECT_RET0();
        break;

    default:
        nw_emit_body_begin(&b, 0, 0);
        break;
    }
    WOP(0x0B); /* end */
    w_u32(sec, (uint32_t)b.len);
    ncb_write(sec, b.buf, b.len);
    free(b.buf);
#undef W_REJECT_RET0
#undef W_REJECT_BODY
#undef W_FD_WRITE
#undef WEND_LOOP
#undef WBLOCK_LOOP
#undef WBRIF
#undef WBR
#undef WSET
#undef WG
#undef WI
#undef WC
#undef WOP
}

#endif /* MAZ_WASI_SHIM_H */
