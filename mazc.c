/*
 * mazc.c - maz 语言编译器 (LLVM IR 后端)
 * 功能：
 *   1. 完整词法/语法分析，构建抽象语法树（AST）
 *   2. 静态类型推断，消除运行时类型检查
 *   3. 生成 LLVM IR 文本（.ll），获得跨平台与优化能力
 *   4. 支持独立编译单元：任意源码文件 (不限后缀与魔数) 可编译为 .o，多文件链接
 *   5. 生成 DWARF 调试信息，支持 gdb 调试
 *
 * 编译本编译器：
 *   gcc -o mazc mazc.c -std=c99 -O2 -Wall
 *
 * 使用：
 *   ./mazc input.txt -o output        # 编译并链接为可执行文件
 *   ./mazc -c input.txt               # 编译为独立目标文件 .o
 *   ./mazc -g input.txt -o output     # 生成调试信息
 *   ./mazc a.txt b.txt -o output       # 多文件编译链接
 *   ./mazc -S input.txt               # 仅输出 LLVM IR (.ll)
 */

#include "maz_portable.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdarg.h>
#include <errno.h>
/* Windows (MinGW-w64) 没有 sys/wait.h 和 libgen.h，用兼容层替代 */
#if !MAZ_WINDOWS
#  include <sys/wait.h>
#  include <libgen.h>
#endif

/* ========== 常量 ========== */
#define MAX_TOKEN_LEN 256
#define MAX_PARAMS 16
#define MAX_STRINGS 1024
#define MAX_FUNCS 256
#define MAX_VARS 2048

/* ========== Token ========== */
typedef enum {
    TOK_EOF,
    TOK_IDENT,
    TOK_NUMBER,
    TOK_STRING,
    TOK_DOT,
    TOK_COMMA,
    TOK_LPAREN,
    TOK_RPAREN,
    TOK_LBRACE,
    TOK_RBRACE,
    TOK_LBRACKET,
    TOK_RBRACKET,
    TOK_ARROW_L,   /* <== 赋值/输入箭头 */
    TOK_ARROW_R,   /* ==> 输出箭头 */
    TOK_ARROW_S,   /* -> 函数返回类型标注 */
    TOK_ARROW_W,   /* <- (保留, out 分隔符) */
    TOK_TRY_MARK,
    TOK_GT,
    TOK_MINUS,
    TOK_COLON,
    TOK_SEMICOLON,
    TOK_ASSIGN,
    TOK_EQ,
    TOK_NE,
    TOK_GE,
    TOK_LE,
    TOK_GT_OP,
    TOK_LT_OP,
    TOK_PLUS,
    TOK_MINUS_OP,
    TOK_MUL,
    TOK_DIV,
    TOK_MOD,
    TOK_AMPERSAND,
    TOK_NOT,
    TOK_HASH,
    TOK_LEN,
    TOK_CREATE,
    TOK_KILL,
    TOK_RETURN,
    TOK_REMEMBER,
    TOK_FORGET,
    TOK_CLEAN,
    TOK_LIVE,
    TOK_DIE,
    TOK_IN,
    TOK_OUT,
    TOK_NEXT,
    TOK_IF,
    TOK_FOR,
    TOK_WHILE,
    TOK_FUNCTION,
    TOK_READFILE,
    TOK_WRITEFILE,
    TOK_HTTPS_GET,   /* https_get 关键字 */
    TOK_HTTPS_POST,  /* https_post 关键字 */
    TOK_BOX,
    TOK_INT,
    TOK_LONG_LONG,
    TOK_DOUBLE,
    TOK_CHAR,
    TOK_TXT,
    TOK_BUF,
    TOK_SET,
    TOK_GOTO,
    TOK_START,
    TOK_END,
    TOK_WAIT,
    TOK_SAVE,
    TOK_DISCARD,
    TOK_MAZ,
    TOK_CPP,
    TOK_MAIN,
    TOK_BREAK,
    TOK_CONTINUE,
    TOK_ELSE,
    TOK_INCLUDE,
    TOK_SHL,       /* << */
    TOK_SHR,       /* >> */
    TOK_BIT_OR,    /* |  */
    TOK_BIT_XOR,   /* ^  */
    TOK_BIT_NOT,   /* ~  */
    TOK_LAND,      /* && 逻辑与 (短路) */
    TOK_LOR,       /* || 逻辑或 (短路) */
    TOK_STRUCT,    /* struct keyword */
    TOK_FIELD,     /* .field access */
    /* 固定宽度整数类型 */
    TOK_U8, TOK_U16, TOK_U32, TOK_U64,
    TOK_S8, TOK_S16, TOK_S32, TOK_S64,
    /* 内核开发 */
    TOK_ASM, TOK_VOLATILE, TOK_STATIC_VAR,
    TOK_ENTRY_DIRECTIVE,  /* @entry */
    TOK_INTERRUPT_ATTR,   /* #[interrupt] */
    /* 原子操作与内存屏障 */
    TOK_ATOMIC_ADD, TOK_ATOMIC_CMPXCHG, TOK_ATOMIC_XCHG, TOK_MB, TOK_RMB, TOK_WMB,
    /* CPU 状态寄存器读写 */
    TOK_READ_CR0, TOK_READ_CR2, TOK_READ_CR3, TOK_READ_CR4,
    TOK_WRITE_CR0, TOK_WRITE_CR2, TOK_WRITE_CR3, TOK_WRITE_CR4,
    TOK_RDMSR, TOK_WRMSR,
    /* 调试支持 */
    TOK_MAZ_PUTCHAR,
    /* 多核 SMP spinlock */
    TOK_SPINLOCK, TOK_SPIN_LOCK, TOK_SPIN_UNLOCK,
    /* 模块系统 */
    TOK_IMPORT, TOK_AS, TOK_PUB, TOK_USE, TOK_NAMESPACE,
    /* 内存管理: Arena + Borrow Checker */
    TOK_ARENA, TOK_ARENA_ALLOC, TOK_ARENA_FREE,
    TOK_BORROW, TOK_BORROW_MUT, TOK_DROP,
    /* 错误处理 */
    TOK_TRY, TOK_CATCH,
    /* 泛型 */
    TOK_GENERIC,
    /* FFI */
    TOK_EXTERN,
    /* P1: 外部运行时编排 (set / let ... run) */
    TOK_LET, TOK_RUN
} TokenType;

typedef struct {
    TokenType type;
    char text[MAX_TOKEN_LEN];
    int line;
    int col;
} Token;

/* ========== 词法分析器状态 ========== */
typedef struct {
    char *src;
    long size;
    long pos;
    int line;
    int col;
    Token peek;
    int peek_valid;
} Lexer;

typedef struct {
    long pos;
    int line;
    int col;
    Token peek;
    int peek_valid;
} SrcState;

static Lexer g_lex;

static SrcState save_src_state(void) {
    SrcState s;
    s.pos = g_lex.pos;
    s.line = g_lex.line;
    s.col = g_lex.col;
    s.peek = g_lex.peek;
    s.peek_valid = g_lex.peek_valid;
    return s;
}

static void restore_src_state(SrcState s) {
    g_lex.pos = s.pos;
    g_lex.line = s.line;
    g_lex.col = s.col;
    g_lex.peek = s.peek;
    g_lex.peek_valid = s.peek_valid;
}

static int is_ident_char(int c) { return isalnum(c) || c == '_'; }

/* 错误恢复: 允许多次报错，累积到阈值后退出 */
static int g_error_count = 0;
static int g_last_tok_col = 1; /* 最近消费 token 的 1-based 起始列 */
#define MAX_ERRORS 10

/* ================= M1S2: 稳定诊断契约 =================
 * 三类 severity: error / warning / note。
 * 默认文本格式 (maz 特色文案, 始终保留, 无开关; severity 是严谨性底线):
 *     编译器小姐[error][E1090][3:20]: 类型不匹配: 'x' 期望 int, 实际 txt
 *   汇总行无位置: 编译器小姐[error][E1002]: 解析阶段发现 1 个错误
 *   固定前缀 + [severity] + [E码] + [行:列] + 沙雕正文, 可正则解析;
 *   severity 三值 error / warning / note, 与 JSON 的 severity 字段同源。
 * --error-format=json: 显式结构化输出, 每行一个 JSON 对象, 字段固定
 *     {"severity":"error","code":"E1090","line":3,"col":20,
 *      "message":"...","title":"...","doc":"..."}
 * E 码表 g_ecodes[] 是稳定契约的一部分: --list-error-codes / JSON 的
 * title / doc 字段都取自它, 便于凭 E 码定位文档条目。
 * ==================================================== */
#define MAZC_VERSION "1.2.0"
typedef enum { DIAG_ERROR = 0, DIAG_WARNING = 1, DIAG_NOTE = 2 } DiagSeverity;
static const char *diag_sev_name(DiagSeverity s) {
    return s == DIAG_WARNING ? "warning" : s == DIAG_NOTE ? "note" : "error";
}

typedef struct StdlibCap StdlibCap;   /* M2S9: 能力表在 maz_native.h include 之后定义 */
static const StdlibCap *stdlib_cap_lookup(const char *name);

typedef struct { int code; const char *title; } ECodeEntry;
static const ECodeEntry g_ecodes[] = {
    {1, "错误条数超阈值"}, {1001, "词法/语法错误"}, {1002, "解析阶段错误汇总"},
    {1011, "借用数量超限"}, {1012, "借用检查错误"}, {1013, "借用/解析警告"},
    {1014, "借用检查错误"}, {1015, "借用检查错误"}, {1016, "泛型未实现"},
    {1042, "变量未声明"}, {1043, "重复声明"}, {1044, "函数未定义"},
    {1045, "检查阶段错误汇总"}, {1046, "作用域检查错误"},
    {1050, "原子操作地址语义错误"}, {1051, "模块导入错误"}, {1052, "模块解析错误"},
    {1053, "语义检查错误"}, {1054, "语义检查错误"}, {1055, "语义检查错误"},
    {1056, "语义检查错误"}, {1057, "语义检查错误"}, {1058, "语义检查错误"},
    {1059, "字符串登记遗漏 (内部登记断言)"}, {1060, "生成层登记遗漏"},
    {1061, "生成层登记遗漏 (内部登记断言)"},
    {1070, "运行时别名未注册/重复"}, {1071, "通道协议值错误"},
    {1072, "通道行数不足"}, {1073, "通道多余行 (警告)"},
    {1074, "外部进程非零退出"}, {1075, "解释器/脚本/模板路径不安全"},
    {1076, "通道块内禁止文件与网络 I/O"}, {1077, "外部运行时编排未放行"},
    {1078, "变量项类型后缀不匹配/未 create"}, {1079, "运行期核心尚未接入"},
    {1080, "let 变换负数禁止"}, {1081, "let 变换阈值位数超限"},
    {1082, "let 变换目标槽未声明"}, {1083, "buf 下标越界"},
    {1084, "buf 容量非法"}, {1085, "let 变换阈值格式错误"},
    {1086, "let 变换舍入规则错误"}, {1087, "https_* 禁止长链"},
    {1088, "编译命令模板非法"}, {1089, "编译步骤失败"},
    {1090, "赋值类型不匹配"}, {1091, "函数实参个数不匹配"},
    {1092, "结构体字段不存在"}, {1093, "IR 生成层不支持的类型操作"},
    {1094, "目标架构不支持或与输出格式冲突"},
    {1095, "产物文件头与目标格式不符"},
    {1096, "标准库/运行时能力目标不支持"},
    {1097, "项目清单语法错误"},
    {1098, "项目清单路径/语义错误"},
    {1099, "内部编译器错误"},
    {2001, "直译后端不支持该合法构造 (回退 C)"},
    {3001, "源文件打不开"}, {3002, "临时文件创建失败"}, {3003, "输出文件创建失败"},
    {3004, "自动构建运行时库失败"}, {3005, "未知输入文件类型"},
    {3006, "该模式只支持单个输入"}, {3007, "未知命令行选项"},
    {3008, "路径不安全"}, {3010, "WASM 沙箱不支持 freestanding 内核"},
    {4001, "C 工具链编译失败"}, {4002, "LLVM/OBJ 后端工具缺失"},
    {4003, "链接失败"}, {5001, "内存分配失败"}
};
static const int g_necodes = (int)(sizeof(g_ecodes) / sizeof(g_ecodes[0]));
static const char *diag_ecode_title(int code) {
    for (int i = 0; i < g_necodes; i++)
        if (g_ecodes[i].code == code) return g_ecodes[i].title;
    return "未登记的诊断码";
}
static void diag_list_ecodes(void) {
    for (int i = 0; i < g_necodes; i++)
        printf("E%04d  %s  docs/DIAGNOSTICS.md#e%04d\n",
               g_ecodes[i].code, g_ecodes[i].title, g_ecodes[i].code);
}

static int g_diag_json = 0;        /* --error-format=json */
static int g_diag_warnings = 0;

static void diag_json_escape(FILE *f, const char *s) {
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        switch (*p) {
        case '"':  fputs("\\\"", f); break;
        case '\\': fputs("\\\\", f); break;
        case '\n': fputs("\\n", f); break;
        case '\r': fputs("\\r", f); break;
        case '\t': fputs("\\t", f); break;
        default:
            if (*p < 0x20) fprintf(f, "\\u%04x", *p);
            else fputc(*p, f);
        }
    }
}
/* line < 0 表示汇总行 (无位置) */
static void diag_print(DiagSeverity sev, int line, int col, int ecode, const char *msg) {
    const char *sn = diag_sev_name(sev);
    if (g_diag_json) {
        fprintf(stderr, "{\"severity\":\"%s\",\"code\":\"E%d\",\"line\":", sn, ecode);
        if (line >= 0) fprintf(stderr, "%d,\"col\":%d", line, col);
        else fprintf(stderr, "null,\"col\":null");
        fprintf(stderr, ",\"message\":\"");
        diag_json_escape(stderr, msg);
        fprintf(stderr, "\",\"title\":\"%s\",\"doc\":\"docs/DIAGNOSTICS.md#e%04d\"}\n",
                diag_ecode_title(ecode), ecode);
    } else {
        /* 默认文本: 人格化前缀 + severity + E 码 + [行:列] + 沙雕文案, 恒定不变。 */
        if (line >= 0)
            fprintf(stderr, "编译器小姐[%s][E%d][%d:%d]: %s\n", sn, ecode, line, col, msg);
        else
            fprintf(stderr, "编译器小姐[%s][E%d]: %s\n", sn, ecode, msg);
    }
}
static void diag_emit_va(DiagSeverity sev, int line, int col, int ecode,
                         const char *fmt, va_list ap) {
    char msg[2048];
    vsnprintf(msg, sizeof(msg), fmt, ap);
    diag_print(sev, line, col, ecode, msg);
    if (sev == DIAG_ERROR) g_error_count++;
    if (sev == DIAG_WARNING) g_diag_warnings++;
    if (g_error_count >= MAX_ERRORS) {
        diag_print(DIAG_ERROR, -1, -1, 1, "错误太多, 建议直接开始重写");
        exit(1);
    }
}
static void diag_emit(DiagSeverity sev, int line, int col, int ecode,
                      const char *fmt, ...) __attribute__((format(printf, 5, 6)));
static void diag_emit(DiagSeverity sev, int line, int col, int ecode,
                      const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    diag_emit_va(sev, line, col, ecode, fmt, ap);
    va_end(ap);
}
/* 汇总行 (无行列), 不重复计错 */
static void diag_summary(int ecode, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
static void diag_summary(int ecode, const char *fmt, ...) {
    char msg[2048];
    va_list ap; va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    diag_print(DIAG_ERROR, -1, -1, ecode, msg);
}
/* 直译后端返回的诊断串: 形如 "[E2001][5:3]: msg", 也兼容无码旧串。
 * 只输出、不计 g_error_count —— 否则 compile_c_mode 会把"后端不支持"
 * 误判成"真报错", 破坏合法构造的自动回退。 */
static void diag_native(const char *raw) {
    int ecode = 0, line = -1, col = -1;
    const char *msg = raw;
    if (raw && raw[0] == '[' && raw[1] == 'E') {
        char *end;
        long ec = strtol(raw + 2, &end, 10);
        if (end && end[0] == ']' && end[1] == '[') {
            long ln = strtol(end + 2, &end, 10);
            if (end && end[0] == ':') {
                long cl = strtol(end + 1, &end, 10);
                if (end && end[0] == ']' && end[1] == ':') {
                    ecode = (int)ec; line = (int)ln; col = (int)cl;
                    msg = end + 2;
                    while (*msg == ' ') msg++;
                }
            }
        }
    }
    DiagSeverity sev = (ecode == 1073) ? DIAG_WARNING : DIAG_NOTE;
    if (ecode == 1099) sev = DIAG_ERROR;
    diag_print(ecode ? sev : DIAG_ERROR, line, col, ecode ? ecode : 1002, msg);
}

static void lex_error(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    diag_emit_va(DIAG_ERROR, g_lex.line, g_lex.col > 0 ? g_lex.col : 1, 1001, fmt, ap);
    va_end(ap);
}

/* 统一报错出口: severity + E代码 + [行:列] + 消息。
 * 一切编译期错误都从这里走, 保证格式统一、可解析、分级清晰。 */
static void err_at(int line, int col, int ecode, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
static void err_at(int line, int col, int ecode, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    diag_emit_va(DIAG_ERROR, line > 0 ? line : 1, col > 0 ? col : 1, ecode, fmt, ap);
    va_end(ap);
}
static void diag_warn(int line, int col, int ecode, const char *fmt, ...)
    __attribute__((format(printf, 4, 5)));
static void diag_warn(int line, int col, int ecode, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    diag_emit_va(DIAG_WARNING, line > 0 ? line : 1, col > 0 ? col : 1, ecode, fmt, ap);
    va_end(ap);
}
static void diag_note(int line, int col, int ecode, const char *fmt, ...)
    __attribute__((format(printf, 4, 5)));
static void diag_note(int line, int col, int ecode, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    diag_emit_va(DIAG_NOTE, line > 0 ? line : 1, col > 0 ? col : 1, ecode, fmt, ap);
    va_end(ap);
}

/* system() 返回的是 wait status (典型 256), 不是进程退出码;
 * 直接 return rc 会让 exit(256) 被 shell 截断成 0, CI 误判编译成功。
 * 统一归一化为 [0,255] 的真实退出码 (异常终止按 1 处理)。 */
static int tool_fail_status(int rc) {
#ifdef _WIN32
    (void)rc;
    return 1;
#else
    if (WIFEXITED(rc)) {
        int e = WEXITSTATUS(rc);
        return e ? e : 1;
    }
    return 1;
#endif
}

static int lex_getc(void) {
    if (g_lex.pos >= g_lex.size) return EOF;
    /* 按无符号字节读取: 0xFF 不再被误判为 EOF, 任意字节内容都交给语法判定 */
    int c = (unsigned char)g_lex.src[g_lex.pos++];
    if (c == '\n') { g_lex.line++; g_lex.col = 0; }
    else g_lex.col++;
    return c;
}

static void lex_ungetc(int c) {
    if (g_lex.pos > 0 && c != EOF) {
        g_lex.pos--;
        if (c == '\n') { g_lex.line--; g_lex.col = 0; }
        else if (g_lex.col > 0) g_lex.col--;
    }
}

static void skip_whitespace(void) {
    int c;
    while ((c = lex_getc()) != EOF) {
        if (c == '/') {
            int n = lex_getc();
            if (n == '/') { while ((c = lex_getc()) != EOF && c != '\n'); }
            else if (n == '*') {
                int prev = 0;
                while ((c = lex_getc()) != EOF) { if (prev == '*' && c == '/') break; prev = c; }
            } else { lex_ungetc(n); lex_ungetc(c); break; }
        } else if (!isspace(c)) {
            lex_ungetc(c); break;
        }
    }
}

static TokenType lookup_keyword(const char *s) {
    static struct { const char *w; TokenType t; } kw[] = {
        {"create", TOK_CREATE}, {"kill", TOK_KILL}, {"return", TOK_RETURN},
        {"remember", TOK_REMEMBER}, {"forget", TOK_FORGET}, {"clean", TOK_CLEAN},
        {"live", TOK_LIVE}, {"die", TOK_DIE}, {"in", TOK_IN}, {"out", TOK_OUT},
        {"next", TOK_NEXT}, {"if", TOK_IF}, {"for", TOK_FOR}, {"while", TOK_WHILE},
        {"function", TOK_FUNCTION}, {"readfile", TOK_READFILE}, {"writefile", TOK_WRITEFILE},
        {"https_get", TOK_HTTPS_GET}, {"https_post", TOK_HTTPS_POST},
        {"len", TOK_LEN}, {"box", TOK_BOX},
        {"int", TOK_INT}, {"long", TOK_LONG_LONG}, {"double", TOK_DOUBLE},
        {"char", TOK_CHAR}, {"txt", TOK_TXT}, {"buf", TOK_BUF}, {"main", TOK_MAIN},
        {"break", TOK_BREAK}, {"continue", TOK_CONTINUE},
        {"else", TOK_ELSE},
        {"struct", TOK_STRUCT},
        /* 固定宽度整数类型 */
        {"u8", TOK_U8}, {"u16", TOK_U16}, {"u32", TOK_U32}, {"u64", TOK_U64},
        {"s8", TOK_S8}, {"s16", TOK_S16}, {"s32", TOK_S32}, {"s64", TOK_S64},
        /* 内核开发 */
        {"asm", TOK_ASM}, {"volatile", TOK_VOLATILE}, {"static", TOK_STATIC_VAR},
        /* 原子操作与内存屏障 */
        {"atomic_add", TOK_ATOMIC_ADD}, {"atomic_cmpxchg", TOK_ATOMIC_CMPXCHG}, {"atomic_xchg", TOK_ATOMIC_XCHG},
        {"mb", TOK_MB}, {"rmb", TOK_RMB}, {"wmb", TOK_WMB},
        /* CPU 状态寄存器 */
        {"read_cr0", TOK_READ_CR0}, {"read_cr2", TOK_READ_CR2}, {"read_cr3", TOK_READ_CR3}, {"read_cr4", TOK_READ_CR4},
        {"write_cr0", TOK_WRITE_CR0}, {"write_cr2", TOK_WRITE_CR2}, {"write_cr3", TOK_WRITE_CR3}, {"write_cr4", TOK_WRITE_CR4},
        {"rdmsr", TOK_RDMSR}, {"wrmsr", TOK_WRMSR},
        /* 调试支持 */
        {"maz_putchar", TOK_MAZ_PUTCHAR},
        /* 内存管理: Arena + Borrow Checker */
        {"arena", TOK_ARENA}, {"arena_alloc", TOK_ARENA_ALLOC}, {"arena_free", TOK_ARENA_FREE},
        {"borrow", TOK_BORROW}, {"borrow_mut", TOK_BORROW_MUT}, {"drop", TOK_DROP},
        /* 模块系统 */
        {"import", TOK_IMPORT}, {"as", TOK_AS}, {"pub", TOK_PUB}, {"use", TOK_USE},
        /* 多核 SMP */
        {"spinlock", TOK_SPINLOCK}, {"spin_lock", TOK_SPIN_LOCK}, {"spin_unlock", TOK_SPIN_UNLOCK},
        /* 错误处理 */
        {"try", TOK_TRY}, {"catch", TOK_CATCH},
        /* 泛型 */
        {"generic", TOK_GENERIC},
        /* FFI */
        {"extern", TOK_EXTERN},
        /* P1: 外部运行时编排 (裸 set/let/run; -set 前缀仍走 TOK_SET 但保留原行为) */
        {"set", TOK_SET}, {"let", TOK_LET}, {"run", TOK_RUN},
        {NULL, TOK_EOF}
    };
    for (int i = 0; kw[i].w; i++) if (strcmp(s, kw[i].w) == 0) return kw[i].t;
    return TOK_IDENT;
}

Token get_token(void) {
    if (g_lex.peek_valid) {
        g_lex.peek_valid = 0;
        g_last_tok_col = g_lex.peek.col + 1; /* 消费 peeked token 也要更新定位 */
        return g_lex.peek;
    }
    skip_whitespace();
    Token tok = {0};
    tok.line = g_lex.line; tok.col = g_lex.col;
    g_last_tok_col = g_lex.col + 1; /* 1-based 起始列, 供 AST 定位 */
    int c = lex_getc();
    if (c == EOF) { tok.type = TOK_EOF; return tok; }

    if (isalpha(c) || c == '_') {
        int i = 0; tok.text[i++] = (char)c;
        while ((c = lex_getc()) != EOF && is_ident_char(c)) {
            if (i < MAX_TOKEN_LEN - 1) tok.text[i++] = (char)c;
        }
        lex_ungetc(c); tok.text[i] = '\0';
        tok.type = lookup_keyword(tok.text);
        return tok;
    }

    if (isdigit(c)) {
        int i = 0; tok.text[i++] = (char)c;
        int has_dot = 0;
        int is_hex = 0;
        /* 检测十六进制前缀 0x 或 0X */
        if (c == '0') {
            int n = lex_getc();
            if (n == 'x' || n == 'X') {
                is_hex = 1;
                if (i < MAX_TOKEN_LEN - 1) tok.text[i++] = (char)n;
            } else {
                lex_ungetc(n);
            }
        }
        if (is_hex) {
            /* 解析十六进制数字 */
            while ((c = lex_getc()) != EOF) {
                if (isxdigit(c)) {
                    if (i < MAX_TOKEN_LEN - 1) tok.text[i++] = (char)c;
                } else break;
            }
            lex_ungetc(c); tok.text[i] = '\0';
            tok.type = TOK_NUMBER; return tok;
        }
        c = lex_getc();
        while (c != EOF) {
            if (isdigit(c)) { if (i < MAX_TOKEN_LEN - 1) tok.text[i++] = (char)c; }
            else if (c == '.' && !has_dot) {
                int n = lex_getc();
                if (isdigit(n)) {
                    has_dot = 1;
                    if (i < MAX_TOKEN_LEN - 1) tok.text[i++] = '.';
                    if (i < MAX_TOKEN_LEN - 1) tok.text[i++] = (char)n;
                } else { lex_ungetc(n); break; }
            } else break;
            c = lex_getc();
        }
        lex_ungetc(c); tok.text[i] = '\0';
        tok.type = TOK_NUMBER; return tok;
    }

    if (c == '"') {
        int i = 0;
        while ((c = lex_getc()) != EOF && c != '"') {
            if (c == '\\') {
                c = lex_getc();
                if (c == 'n') c = '\n'; else if (c == 't') c = '\t'; else if (c == 'r') c = '\r';
            }
            if (i < MAX_TOKEN_LEN - 1) tok.text[i++] = (char)c;
        }
        tok.text[i] = '\0'; tok.type = TOK_STRING; return tok;
    }

    switch (c) {
        case '.': tok.type = TOK_DOT; strcpy(tok.text, "."); break;
        case ',': tok.type = TOK_COMMA; strcpy(tok.text, ","); break;
        case '(': tok.type = TOK_LPAREN; strcpy(tok.text, "("); break;
        case ')': tok.type = TOK_RPAREN; strcpy(tok.text, ")"); break;
        case '{': tok.type = TOK_LBRACE; strcpy(tok.text, "{"); break;
        case '}': tok.type = TOK_RBRACE; strcpy(tok.text, "}"); break;
        case '[': tok.type = TOK_LBRACKET; strcpy(tok.text, "["); break;
        case ']': tok.type = TOK_RBRACKET; strcpy(tok.text, "]"); break;
        case '?': tok.type = TOK_TRY_MARK; strcpy(tok.text, "?"); break;
        case ':': {
            int n = lex_getc();
            if (n == ':') { tok.type = TOK_NAMESPACE; strcpy(tok.text, "::"); }
            else { lex_ungetc(n); tok.type = TOK_COLON; strcpy(tok.text, ":"); }
            break;
        }
        case ';': tok.type = TOK_SEMICOLON; strcpy(tok.text, ";"); break;
        case '#': {
            int n = lex_getc();
            if (n == '[') {
                /* #[interrupt] 属性 */
                char buf[MAX_TOKEN_LEN]; int i = 0;
                while ((c = lex_getc()) != EOF && c != ']' && i < MAX_TOKEN_LEN - 1) buf[i++] = (char)c;
                buf[i] = '\0';
                if (strcmp(buf, "interrupt") == 0 || strncmp(buf, "interrupt(", 10) == 0) {
                    tok.type = TOK_INTERRUPT_ATTR;
                    strcpy(tok.text, buf);
                    return tok;
                }
                for (int j = i - 1; j >= 0; j--) lex_ungetc(buf[j]);
                lex_ungetc('[');
                tok.type = TOK_HASH; strcpy(tok.text, "#");
            } else { lex_ungetc(n); tok.type = TOK_HASH; strcpy(tok.text, "#"); }
            break;
        }
        case '@': {
            /* @entry 指令 */
            char buf[MAX_TOKEN_LEN]; int i = 0;
            while ((c = lex_getc()) != EOF && is_ident_char(c) && i < MAX_TOKEN_LEN - 1) buf[i++] = (char)c;
            lex_ungetc(c); buf[i] = '\0';
            if (strcmp(buf, "entry") == 0) {
                tok.type = TOK_ENTRY_DIRECTIVE;
                strcpy(tok.text, buf);
                return tok;
            }
            /* 不是 @entry, 放回 */
            for (int j = i - 1; j >= 0; j--) lex_ungetc(buf[j]);
            tok.type = TOK_EOF; strcpy(tok.text, "");
            break;
        }
        case '/': tok.type = TOK_DIV; strcpy(tok.text, "/"); break;
        case '%': tok.type = TOK_MOD; strcpy(tok.text, "%"); break;
        case '+': {
            int n = lex_getc();
            lex_ungetc(n); tok.type = TOK_PLUS; strcpy(tok.text, "+");
            break;
        }
        case '-': {
            int n = lex_getc();
            if (n == '>') { tok.type = TOK_ARROW_S; strcpy(tok.text, "->"); }
            else if (isalpha(n)) {
                char buf[MAX_TOKEN_LEN]; int i = 0; buf[i++] = (char)n;
                while ((c = lex_getc()) != EOF && isalpha(c) && i < MAX_TOKEN_LEN - 1) buf[i++] = (char)c;
                buf[i] = '\0'; lex_ungetc(c);
                if (strcmp(buf, "maz") == 0) { tok.type = TOK_MAZ; strcpy(tok.text, "-maz"); }
                else if (strcmp(buf, "set") == 0) { tok.type = TOK_SET; strcpy(tok.text, "-set"); }
                else if (strcmp(buf, "goto") == 0) { tok.type = TOK_GOTO; strcpy(tok.text, "-goto"); }
                else if (strcmp(buf, "start") == 0) { tok.type = TOK_START; strcpy(tok.text, "-start"); }
                else if (strcmp(buf, "end") == 0) { tok.type = TOK_END; strcpy(tok.text, "-end"); }
                else if (strcmp(buf, "wait") == 0) { tok.type = TOK_WAIT; strcpy(tok.text, "-wait"); }
                else if (strcmp(buf, "save") == 0) { tok.type = TOK_SAVE; strcpy(tok.text, "-save"); }
                else if (strcmp(buf, "discard") == 0) { tok.type = TOK_DISCARD; strcpy(tok.text, "-discard"); }
                else if (strcmp(buf, "C") == 0) {
                    if (lex_getc() == '+' && lex_getc() == '+') { tok.type = TOK_CPP; strcpy(tok.text, "-C++"); }
                    else { tok.type = TOK_MINUS; strcpy(tok.text, "-"); }
                } else {
                    for (int j = (int)strlen(buf) - 1; j >= 0; j--) lex_ungetc(buf[j]);
                    tok.type = TOK_MINUS; strcpy(tok.text, "-");
                }
            } else { lex_ungetc(n); tok.type = TOK_MINUS; strcpy(tok.text, "-"); }
            break;
        }
        case '*': {
            int n = lex_getc();
            if (n == '[') {
                int i = 0;
                while ((c = lex_getc()) != EOF && c != ']' && i < MAX_TOKEN_LEN - 1) tok.text[i++] = (char)c;
                tok.text[i] = '\0';
                tok.type = TOK_INCLUDE;
                return tok;
            } else { lex_ungetc(n); tok.type = TOK_MUL; strcpy(tok.text, "*"); }
            break;
        }
        case '<': {
            int n = lex_getc();
            if (n == '<') { tok.type = TOK_SHL; strcpy(tok.text, "<<"); }
            else if (n == '-') { tok.type = TOK_ARROW_W; strcpy(tok.text, "<-"); }
            else if (n == '=') {
                int n2 = lex_getc();
                if (n2 == '=') { tok.type = TOK_ARROW_L; strcpy(tok.text, "<=="); }
                else { lex_ungetc(n2); tok.type = TOK_LE; strcpy(tok.text, "<="); }
            } else { lex_ungetc(n); tok.type = TOK_LT_OP; strcpy(tok.text, "<"); }
            break;
        }
        case '>': {
            int n = lex_getc();
            if (n == '>') { tok.type = TOK_SHR; strcpy(tok.text, ">>"); }
            else if (n == '=') { tok.type = TOK_GE; strcpy(tok.text, ">="); }
            else { lex_ungetc(n); tok.type = TOK_GT_OP; strcpy(tok.text, ">"); }
            break;
        }
        case '=': {
            int n = lex_getc();
            if (n == '=') {
                int n2 = lex_getc();
                if (n2 == '>') { tok.type = TOK_ARROW_R; strcpy(tok.text, "==>"); }
                else { lex_ungetc(n2); tok.type = TOK_EQ; strcpy(tok.text, "=="); }
            } else { lex_ungetc(n); tok.type = TOK_ASSIGN; strcpy(tok.text, "="); }
            break;
        }
        case '!': {
            int n = lex_getc();
            if (n == '=') { tok.type = TOK_NE; strcpy(tok.text, "!="); }
            else { lex_ungetc(n); tok.type = TOK_NOT; strcpy(tok.text, "!"); }
            break;
        }
        case '&': {
            int n = lex_getc();
            if (n == '&') { tok.type = TOK_LAND; strcpy(tok.text, "&&"); }
            else { lex_ungetc(n); tok.type = TOK_AMPERSAND; strcpy(tok.text, "&"); }
            break;
        }
        case '|': {
            int n = lex_getc();
            if (n == '|') { tok.type = TOK_LOR; strcpy(tok.text, "||"); }
            else { lex_ungetc(n); tok.type = TOK_BIT_OR; strcpy(tok.text, "|"); }
            break;
        }
        case '^': tok.type = TOK_BIT_XOR; strcpy(tok.text, "^"); break;
        case '~': tok.type = TOK_BIT_NOT; strcpy(tok.text, "~"); break;
        default: tok.type = TOK_EOF; strcpy(tok.text, ""); break;
    }
    return tok;
}

static Token peek_token(void) {
    if (!g_lex.peek_valid) { g_lex.peek = get_token(); g_lex.peek_valid = 1; }
    return g_lex.peek;
}

static TokenType peek_type(void) {
    if (!g_lex.peek_valid) { g_lex.peek = get_token(); g_lex.peek_valid = 1; }
    return g_lex.peek.type;
}

static void expect(TokenType t) {
    Token tok = get_token();
    if (tok.type != t) {
        lex_error("语法大翻车: 编译器小姐满心期待 %d, 你却递上 %s, 她的内心是崩溃的", t, tok.text);
        /* 错误恢复: 跳过 token 直到找到期望的或同步点 */
        while (tok.type != TOK_EOF && tok.type != t &&
               tok.type != TOK_SEMICOLON && tok.type != TOK_DOT &&
               tok.type != TOK_RBRACE && tok.type != TOK_RPAREN) {
            tok = get_token();
        }
    }
}

/* ========== 前向声明 ========== */
static int struct_lookup_exists(const char *name);
static int io_is_type_kw(TokenType t);   /* P5 延伸: 表达式位置的 name(type) 判据 */

/* ========== 类型系统 ========== */
typedef enum {
    TYPE_INT,
    TYPE_LONG_LONG,
    TYPE_DOUBLE,
    TYPE_CHAR,
    TYPE_TXT,
    TYPE_BUF,       /* buf(N): 固定长度内联字符缓冲区 */
    TYPE_BOX,
    TYPE_POINTER,
    TYPE_STRUCT,
    /* 固定宽度整数类型 */
    TYPE_U8, TYPE_U16, TYPE_U32, TYPE_U64,
    TYPE_S8, TYPE_S16, TYPE_S32, TYPE_S64,
    TYPE_UNKNOWN
} VarType;

typedef struct {
    VarType type;
    VarType base;
    int is_pointer;
    char *struct_name;  /* struct name for TYPE_STRUCT */
    VarType generic_param;  /* 泛型参数: box(int) 中的 int */
    char *generic_struct_name; /* 泛型结构体名 */
    int buf_len;            /* TYPE_BUF 的字节容量 N (buf(N)), 其余类型为 0 */
} TypeSpec;

static VarType keyword_to_type(TokenType t) {
    switch (t) {
        case TOK_INT: return TYPE_INT;
        case TOK_LONG_LONG: return TYPE_LONG_LONG;
        case TOK_DOUBLE: return TYPE_DOUBLE;
        case TOK_CHAR: return TYPE_CHAR;
        case TOK_TXT: return TYPE_TXT;
        case TOK_BUF: return TYPE_BUF;
        case TOK_BOX: return TYPE_BOX;
        case TOK_STRUCT: return TYPE_STRUCT;
        case TOK_U8: return TYPE_U8;
        case TOK_U16: return TYPE_U16;
        case TOK_U32: return TYPE_U32;
        case TOK_U64: return TYPE_U64;
        case TOK_S8: return TYPE_S8;
        case TOK_S16: return TYPE_S16;
        case TOK_S32: return TYPE_S32;
        case TOK_S64: return TYPE_S64;
        default: return TYPE_UNKNOWN;
    }
}

static VarType string_to_type(const char *s) {
    if (strcmp(s, "int") == 0) return TYPE_INT;
    if (strcmp(s, "long") == 0 || strcmp(s, "long long") == 0) return TYPE_LONG_LONG;
    if (strcmp(s, "double") == 0) return TYPE_DOUBLE;
    if (strcmp(s, "char") == 0) return TYPE_CHAR;
    if (strcmp(s, "txt") == 0) return TYPE_TXT;
    if (strcmp(s, "buf") == 0) return TYPE_BUF;
    if (strcmp(s, "box") == 0 || strcmp(s, "list") == 0) return TYPE_BOX;
    if (strcmp(s, "u8") == 0) return TYPE_U8;
    if (strcmp(s, "u16") == 0) return TYPE_U16;
    if (strcmp(s, "u32") == 0) return TYPE_U32;
    if (strcmp(s, "u64") == 0) return TYPE_U64;
    if (strcmp(s, "s8") == 0) return TYPE_S8;
    if (strcmp(s, "s16") == 0) return TYPE_S16;
    if (strcmp(s, "s32") == 0) return TYPE_S32;
    if (strcmp(s, "s64") == 0) return TYPE_S64;
    if (struct_lookup_exists(s)) return TYPE_STRUCT;
    return TYPE_UNKNOWN;
}

static TypeSpec parse_type_specifier(void) {
    TypeSpec ts = {0};
    Token tok = get_token();
    /* "long long" 在词法层是两个 TOK_LONG_LONG 词元; 类型后缀/标注处合并成一个 */
    if (tok.type == TOK_LONG_LONG && peek_type() == TOK_LONG_LONG) get_token();
    ts.base = string_to_type(tok.text);
    if (ts.base == TYPE_UNKNOWN) ts.base = keyword_to_type(tok.type);
    ts.type = ts.base;
    if (ts.base == TYPE_STRUCT) ts.struct_name = strdup(tok.text);
    /* buf(N): 固定长度内联字符缓冲区, N 必须是十进制正整数常量 */
    if (ts.base == TYPE_BUF) {
        if (peek_type() != TOK_LPAREN)
            err_at(tok.line, tok.col, 1083, "buf 要写明容量, 例如 buf(16).");
        get_token(); /* 消费 ( */
        Token n = get_token();
        if (n.type != TOK_NUMBER || strchr(n.text, '.') ||
            strspn(n.text, "0123456789") != strlen(n.text))
            err_at(n.line, n.col, 1083, "buf 容量得是十进制正整数常量");
        long cap = strtol(n.text, NULL, 10);
        if (cap < 1 || cap > 4096)
            err_at(n.line, n.col, 1084, "buf 容量需在 1..4096 之间");
        ts.buf_len = (int)cap;
        expect(TOK_RPAREN);
        if (peek_type() == TOK_MUL) { get_token(); ts.is_pointer = 1; ts.type = TYPE_POINTER; }
        return ts;
    }
    /* 泛型参数: box(int) 或 box(txt) 语法 */
    if (peek_type() == TOK_LPAREN) {
        get_token(); /* 消费 ( */
        Token param = get_token();
        VarType gp = string_to_type(param.text);
        if (gp == TYPE_UNKNOWN) gp = keyword_to_type(param.type);
        ts.generic_param = gp;
        ts.generic_struct_name = ts.struct_name ? ts.struct_name : strdup(tok.text);
        if (ts.base == TYPE_BOX) {
            /* box(int) 仍然映射为 TYPE_BOX, 但记录泛型参数 */
            ts.type = TYPE_BOX;
        }
        expect(TOK_RPAREN);
    }
    if (peek_type() == TOK_MUL) { get_token(); ts.is_pointer = 1; ts.type = TYPE_POINTER; }
    return ts;
}

static TypeSpec parse_optional_type_suffix(void) {
    TypeSpec ts = {0};
    ts.type = TYPE_UNKNOWN;   /* 默认: 未指定类型 (区别于 TYPE_INT==0) */
    ts.base = TYPE_UNKNOWN;
    ts.generic_param = TYPE_UNKNOWN;
    ts.generic_struct_name = NULL;
    ts.buf_len = 0;
    if (peek_type() == TOK_LPAREN) {
        get_token();
        ts = parse_type_specifier();
        expect(TOK_RPAREN);
    }
    return ts;
}

/* ========== AST - 表达式 ========== */
typedef enum {
    EXPR_NUMBER,
    EXPR_STRING,
    EXPR_IDENT,
    EXPR_BINARY,
    EXPR_UNARY,
    EXPR_CALL,
    EXPR_INDEX,
    EXPR_LEN,
    EXPR_ADDRESSOF,
    EXPR_DEREF,
    EXPR_FIELD,
    EXPR_TRY_MARK,  /* ? 操作符 */
    EXPR_ARENA_ALLOC /* arena_alloc(A, size) 作为表达式: 分配并返回指针 */
} ExprType;

typedef struct Expr Expr;
struct Expr {
    ExprType type;
    VarType value_type;       /* 推断或声明的类型 (真实类型, 不得被使用点覆盖) */
    VarType coerce_type;      /* 使用点的目标类型提示 (TYPE_UNKNOWN 表示无);
                              * 生成层按此类型处理结果, 不污染 value_type */
    VarType ptr_base;         /* 指针基类型 */
    int aux_id;               /* 辅助ID（字符串常量编号等） */
    int line;                 /* 源码行号（调试信息用） */
    int col;                  /* 源码列号（报错定位用） */
    union {
        struct { long long ival; double dval; int is_int; } num;
        struct { char *s; } str;
        struct { char *name; TypeSpec explicit_type; } ident;
        struct { TokenType op; Expr *left, *right; } binary;
        struct { TokenType op; Expr *operand; } unary;
        struct { char *name; Expr **args; int argc; } call;
        struct { Expr *base, *index; } index;
        struct { Expr *expr; } len;
        struct { char *name; VarType base; } addr;
        struct { Expr *ptr; VarType explicit_base; } deref;  /* explicit_base: *(type) 类型标注, TYPE_UNKNOWN 表示无标注 */
        struct { Expr *base; char *name; int idx; char *struct_name; } field;
        struct { Expr *expr; } try_mark;  /* ? 操作符 */
        struct { char *arena_name; Expr *size_expr; } arena_alloc;
    } u;
};

/* ========== P0.5: 6 类 I/O 语句统一的项序列 ==========
 * IN / OUT / READFILE / WRITEFILE / HTTPS_GET / HTTPS_POST 共用一套「箭头 + 项链」语法:
 * 流入侧 (in/readfile/https_*) 只接受 <==, 流出侧 (out/writefile) 只接受 ==>。
 * 项共四类: 字符串字面量 / next(换行控制, 仅 ==> 链) / 一般表达式 / 类型化变量 name(type)。
 * OUT_VAR 项同时填 expr(EXPR_IDENT), 让现有遍历/生成函数不必为类型后置重写一遍。
 */
enum { OUT_STRING = 0, OUT_EXPR = 1, OUT_NEXT = 2, OUT_VAR = 3 };
typedef struct {
    int kind;
    char *str;      /* OUT_STRING: 字面量; OUT_VAR: 槽名 */
    Expr *expr;     /* OUT_EXPR: 表达式; OUT_VAR: EXPR_IDENT(槽名) */
    TypeSpec ts;    /* OUT_VAR: 类型后置 */
} IOItem;
/* OUT_VAR 项也带 expr(EXPR_IDENT), 因此凡"项里有表达式"的判断都要覆盖它 */
static inline int io_has_expr(const IOItem *it) {
    return it->kind == OUT_EXPR || it->kind == OUT_VAR;
}

typedef struct {
    IOItem *items;
    int count;
    int cap;
    char *arg;      /* READFILE/WRITEFILE: 路径; HTTPS_*: URL; IN/OUT: NULL */
} IOChain;

/* ========== AST - 语句 ========== */
typedef enum {
    STMT_CREATE,
    STMT_ASSIGN,
    STMT_INDEX_ASSIGN,
    STMT_DEREF_ASSIGN,
    STMT_FIELD_ASSIGN,  /* p.x <== val. */
    STMT_KILL,
    STMT_RETURN,
    STMT_SIMPLE_CMD,   /* remember/forget/clean */
    STMT_OUT,
    STMT_READFILE,
    STMT_WRITEFILE,
    STMT_HTTPS_GET,   /* HTTPS GET 请求 */
    STMT_HTTPS_POST,  /* HTTPS POST 请求 */
    STMT_GOTO,
    STMT_LABEL,
    STMT_IF,
    STMT_WHILE,
    STMT_FOR,
    STMT_IN,
    STMT_MAZ,
    STMT_EXPR,
    STMT_BLOCK,
    STMT_FUNCTION,
    STMT_MAIN,
    STMT_BREAK,
    STMT_CONTINUE,
    STMT_STRUCT,
    STMT_ASM,         /* 内联汇编 */
    STMT_STATIC_VAR,  /* 静态变量声明 */
    STMT_ENTRY,       /* @entry 指令 */
    /* 原子操作与内存屏障 */
    STMT_ATOMIC, STMT_MEMBAR,
    /* CPU 状态寄存器 */
    STMT_CPU_REG,
    /* 调试输出 */
    STMT_DEBUG_OUT,
    /* 多核 SMP spinlock */
    STMT_SPINLOCK,
    /* 模块系统 */
    STMT_IMPORT, STMT_USE,
    /* 内存管理: Arena + Borrow Checker */
    STMT_ARENA_CREATE, STMT_ARENA_ALLOC, STMT_ARENA_FREE,
    STMT_BORROW, STMT_BORROW_MUT, STMT_DROP,
    /* 错误处理 */
    STMT_TRY,
    /* FFI */
    STMT_EXTERN,
    /* P1: 外部运行时编排 */
    STMT_SET_RUNTIME, STMT_RUN_BLOCK,
    STMT_LET_TRANSFORM   /* §8: let 变量变换 (值转换/拷贝 + 舍入策略) */
} StmtType;

typedef struct Stmt Stmt;
struct Stmt {
    StmtType type;
    Stmt *next;  /* 块内语句链表 */
    int line;    /* 源码行号（调试信息用） */
    int col;     /* 源码列号（报错定位用） */
    /* P1: 该 in/out 语句是否位于外部运行时花括号通道内。
     * 只供生成阶段切换 I/O 另一端 (控制台 ↔ 子进程管道), 解析层不区分块内块外。 */
    int in_foreign_block;
    union {
        struct { /* CREATE */
            struct { char *name; TypeSpec ts; } *vars;
            int count;
        } create;
        struct { /* ASSIGN */
            char *name;
            TypeSpec explicit_type;
            Expr *value;
        } assign;
        struct { /* INDEX_ASSIGN */
            char *name;
            Expr *index;
            Expr *value;
        } index_assign;
        struct { /* DEREF_ASSIGN */
            Expr *ptr;
            Expr *value;
            VarType explicit_base;  /* *(type) 标注, TYPE_UNKNOWN 表示无标注 */
        } deref_assign;
        struct { /* FIELD_ASSIGN */
            char *base;   /* 结构体变量名 */
            char *field;  /* 字段名 */
            Expr *value;
        } field_assign;
        struct { /* KILL */
            char *name;  /* NULL 表示 kill. */
            TypeSpec explicit_type;
            int kill_maz;
        } kill;
        struct { /* RETURN */
            Expr *value;
            int has_maz, has_cpp;
        } ret;
        struct { /* SIMPLE_CMD */
            TokenType cmd;
            char *name;
            TypeSpec explicit_type;
        } simple;
        /* P0.5: 6 类 I/O 语句 (OUT / READFILE / WRITEFILE / HTTPS_*) 统一项序列 */
        IOChain io;
        struct { /* GOTO, LABEL */
            char *name;
        } jump;
        struct { /* IF */
            Expr *cond;
            Stmt *body;
            Stmt *else_body;
        } iff;
        struct { /* WHILE */
            Expr *cond;
            Stmt *body;
        } whil;
        struct { /* FOR */
            Stmt *init;
            Expr *cond;
            Stmt *step;
            Stmt *body;
        } forr;
        /* IN 也复用 u.io (P0.5) */
        struct { /* EXPR */
            Expr *expr;
        } expr;
        struct { /* BLOCK */
            Stmt *body;
        } block;
        struct { /* FUNCTION */
            char *name;
            struct { char *name; TypeSpec ts; } *params;
            int param_count;
            TypeSpec ret_type;
            Stmt *body;
            int is_interrupt;  /* #[interrupt] 属性 */
            int has_error_code; /* 中断带错误码 */
            int is_pub;          /* pub 标记 */
        } func;
        struct { /* MAIN */
            Stmt *body;
        } mainn;
        struct { /* STRUCT */
            char *name;
            struct { char *name; TypeSpec ts; } *fields;
            int count;
        } struct_def;
        struct { /* ASM */
            char *asm_str;       /* 汇编字符串 */
            int is_volatile;     /* volatile 修饰 */
            char *constraints;   /* 约束字符串 (扩展形式) */
            char *operands;      /* 操作数 */
        } asm_stmt;
        struct { /* STATIC_VAR */
            char *name;
            TypeSpec ts;
            Expr *init;          /* 初始值 (NULL 表示零初始化) */
        } static_var;
        struct { /* ENTRY */
            char *entry_name;    /* 入口函数名 */
        } entry;
        struct { /* ATOMIC */
            char *op; Expr *ptr; Expr *val; Expr *cmp;
        } atomic;
        struct { /* MEMBAR */
            char *kind;  /* "mb", "rmb", "wmb" */
        } membar;
        struct { /* CPU_REG */
            char *reg; Expr *val;
        } cpu_reg;
        struct { /* DEBUG_OUT */
            Expr *val; int port;
        } debug_out;
        struct { /* SPINLOCK */
            char *name; char *op; Expr *lock_var;
        } spinlock;
        /* 模块系统 */
        struct { char *path; char *alias; } import;
        struct { char *alias; char *name; char *resolved; } use_sym;
        /* 内存管理: Arena */
        struct { char *name; int size; } arena_create;
        struct { char *arena_name; char *var_name; TypeSpec ts; Expr *size_expr; } arena_alloc;
        struct { char *name; } arena_free;
        /* 借用检查 */
        struct { char *var_name; int is_mut; } borrow;
        struct { char *var_name; } drop;
        /* 错误处理 */
        struct { Stmt *body; Stmt *catch_body; char *err_var; } try_stmt;
        /* FFI */
        struct { char *abi; char *name; TypeSpec ret_type; struct { char *name; TypeSpec ts; } *params; int param_count; } extern_func;
        /* P1: 外部运行时编排。
         * compile_cmd 是「先编译再执行产物」的可选挂点, 初始 NULL、不参与 P0–P6 生成。 */
        struct { char *alias; char *path; char *compile_cmd;
                 int path_is_var; char *path_var; VarType path_var_type; } set_runtime;
        struct { char *alias; char *script; Stmt *body;
                 int script_is_var; char *script_var; VarType script_var_type; } run_block;
        /* §8 let 变换: let <src>(<type>) ==> <dst>(<type>)[ ( <cmp> 0.xxx ) ].
         * cmp_kind: 0=默认四舍五入, 1='>', 2='>=', 3='<', 4='<='。
         * frac_digits=N (阈值小数位数), digit=d (末位门槛数字)。 */
        struct { char *src_name; TypeSpec src_ts; char *dst_name; TypeSpec dst_ts;
                 int has_rule; int cmp_kind; int frac_digits; int digit; } let_transform;
    } u;
};

/* ========== 内存池 ========== */
/* Chunk 链表式 Arena: 每个 chunk 独立分配永不释放，
 * 扩容时旧 chunk 中的指针不受影响，彻底消除 realloc 导致的 use-after-free */
typedef struct ArenaChunk {
    char *base;
    size_t used;
    size_t cap;
    struct ArenaChunk *next;
} ArenaChunk;

typedef struct Arena {
    ArenaChunk *head;   /* 链表头 */
    ArenaChunk *cur;    /* 当前写入 chunk */
    size_t chunk_size;  /* 每个 chunk 的默认大小 */
} Arena;

static Arena g_arena;

static void arena_init(Arena *a) {
    a->head = NULL;
    a->cur = NULL;
    a->chunk_size = 65536;  /* 默认 64KB */
}

static ArenaChunk *arena_new_chunk(Arena *a, size_t min_size) {
    size_t sz = a->chunk_size;
    while (sz < min_size + sizeof(ArenaChunk)) sz *= 2;
    ArenaChunk *ch = (ArenaChunk*)malloc(sz);
    if (!ch) { diag_summary(5001, "内存告急, 编译器小姐的脑容量已耗尽, 再也装不下一行了"); exit(1); }
    ch->base = (char*)(ch + 1);
    ch->cap = sz - sizeof(ArenaChunk);
    ch->used = 0;
    ch->next = NULL;
    if (a->cur) a->cur->next = ch;
    if (!a->head) a->head = ch;
    a->cur = ch;
    return ch;
}

static void *arena_alloc(Arena *a, size_t n) {
    n = (n + 7) & ~7;
    ArenaChunk *ch = a->cur;
    if (!ch || ch->used + n > ch->cap) {
        ch = arena_new_chunk(a, n);
    }
    void *p = ch->base + ch->used;
    ch->used += n;
    return p;
}

static char *arena_strdup(Arena *a, const char *s) {
    size_t n = strlen(s) + 1;
    char *p = arena_alloc(a, n);
    memcpy(p, s, n);
    return p;
}

static void *arena_calloc(Arena *a, size_t n) {
    void *p = arena_alloc(a, n);
    memset(p, 0, n);
    return p;
}

/* 数组在 arena 上倍增扩容: 旧块不回收, 内容复制到新块。
 * 用于语法元素数量不设硬上限的解析 (create 变量 / out 项等), 避免定长数组写越界。 */
static void *arena_grow(Arena *a, void *ptr, size_t old_n, size_t new_n) {
    void *p = arena_alloc(a, new_n);
    if (ptr && old_n) memcpy(p, ptr, old_n);
    return p;
}

/* ========== 结构体定义跟踪 ========== */
typedef struct StructDef {
    char *name;
    struct { char *name; int type; } *fields;
    int count;
    struct StructDef *next;
} StructDef;

static StructDef *g_structs = NULL;
static void precollect_struct_names(const char *src);

/* 「信任程序员」开关: 打开后关闭全部编译期检查 (作用域/借用/路径),
 * 默认关闭, 保留的所有护栏与既有行为完全一致。C 语言同款哲学。 */
static int g_maz_trust_programmer = 0;

/* 内核开发编译选项 */
static int g_freestanding = 0;
static char g_entry_name[128] = "";
static char g_linker_script[512] = "";
/* 多架构支持 */
static int g_target_arch = 0;  /* 0=x86, 1=arm, 2=riscv */
/* Bootloader 支持 */
static int g_multiboot = 0;
static int g_uefi = 0;
/* 内置内存分配器 */
static int g_with_kmalloc = 0;

/* 模块解析后源码大小 (用于 import 语句) */
static long g_last_module_size = 0;

/* 模块系统 */
#define MAX_MODULES 32
#define MAX_EXPORTS 128
#define MAX_ALIASES 256

/* 模块导出符号表 */
static struct {
    char *module_alias;   /* 模块别名, 如 "io" */
    char *name;           /* 符号原名, 如 "print" */
    char *resolved;       /* 解析后的名字, 如 "io_print" */
    int is_pub;           /* 是否为公开符号 */
} g_exports[MAX_EXPORTS];
static int g_export_count = 0;

/* 模块注册表 */
static struct {
    char *alias;       /* 模块别名, 如 "io" */
    char *path;        /* 源文件路径, 如 "std/io.txt" */
    char *src;         /* 源码内容 (用于二次解析) */
    long src_size;     /* 源码大小 */
    int imported;      /* 是否已导入 */
} g_modules[MAX_MODULES];
static int g_module_count = 0;

/* use 别名表 */
static struct {
    char *alias_name;   /* 别名, 如 "print" */
    char *target_name;  /* 目标, 如 "io_print" */
} g_aliases[MAX_ALIASES];
static int g_alias_count = 0;

/* ========== P1: 外部运行时编排 ==========
 * 独立的信任开关: set/let...run 等价于源码内嵌命令执行,
 * 必须由 --allow-runtime 显式开启, 不复用 --trust-me。 */
static int g_allow_runtime = 0;
static int path_is_safe(const char *path);  /* 定义在下方, 此处仅作前向声明 */

/* 运行时别名注册表: 与上面的 use 别名表分开, 不污染模块系统。
 * compile_cmd 是「编译期调用其他编译器, 再执行产物」的挂点: 由 set 的可选
 * ==> ("模板") 登记, let ... run 在编译期展开 %s/%o 并调用外部编译器。 */
#define MAX_RUNTIME_ALIASES 32
static struct {
    char *alias;
    char *path;          /* 字面量形式路径; 变量形式为 NULL */
    char *compile_cmd;
    int is_var;          /* 1 = (name(txt)) 运行期变量形式 */
    char *var_name;      /* 变量形式的 maz 变量名 */
    VarType var_type;
    char *scope_func;    /* 变量形式所在函数; NULL = 字面量形式 (全局可见) */
} g_runtime_aliases[MAX_RUNTIME_ALIASES];
static int g_runtime_alias_count = 0;

static void runtime_alias_reset(void) { g_runtime_alias_count = 0; }

/* §9: 当前函数上下文 (解析期 / C 生成期各一份)。
 * 变量形式的别名按隐藏 C 变量作用域处理, 跨函数不可见;
 * 字面量形式走编译期全局表, 不受此约束。 */
static const char *g_parse_cur_func = NULL;
static const char *g_c_cur_func = NULL;

/* 字面量形式全局可见; 变量形式 (隐藏 C 变量) 跨函数不可见。
 * cur_func 为 NULL 时表示程序级顶层 (只能看见字面量登记)。 */
static int runtime_alias_find_scoped(const char *alias, const char *cur_func) {
    for (int i = 0; i < g_runtime_alias_count; i++) {
        if (strcmp(g_runtime_aliases[i].alias, alias) != 0) continue;
        if (!g_runtime_aliases[i].is_var) return i;   /* 全局 */
        if (cur_func && g_runtime_aliases[i].scope_func &&
            strcmp(g_runtime_aliases[i].scope_func, cur_func) == 0) return i;
    }
    return -1;
}

static int runtime_alias_find(const char *alias) {
    for (int i = 0; i < g_runtime_alias_count; i++)
        if (strcmp(g_runtime_aliases[i].alias, alias) == 0) return i;
    return -1;
}

/* 路径审计: 存在 + 可执行 (解释器) / 可读 (脚本)。
 * 复用 path_is_safe 拒绝 shell 危险字符, 与 auto_build_libmaz 的候选路径思路同源。 */
static int runtime_path_ok(const char *path, int need_exec) {
    if (!path || !*path) return 0;
    if (!path_is_safe(path)) return 0;
#ifndef X_OK
#  define X_OK 0
#endif
    if (access(path, need_exec ? X_OK : 0) != 0) {
        /* 相对路径: 按候选目录再找一次 */
        static const char *cands[] = {"./", "/usr/bin/", "/usr/local/bin/", "/bin/", NULL};
        char full[1024];
        for (int i = 0; cands[i]; i++) {
            snprintf(full, sizeof(full), "%s%s", cands[i], path);
            if (access(full, need_exec ? X_OK : 0) == 0) return 1;
        }
        return 0;
    }
    return 1;
}

/* 变量形式不做编译期路径审计 (值运行期才有); 等价审计挪到 maz_foreign_exec 入口,
 * 由 maz_foreign_fail(1075,...) 打 E1075 + [行:列]。 */
static void runtime_alias_add(const char *alias, const char *path, const char *compile_cmd,
                              int line, int col,
                              int is_var, const char *var_name, VarType var_type,
                              const char *scope_func) {
    if (runtime_alias_find(alias) >= 0) {
        err_at(line, col, 1070, "运行时别名 '%s' 已经注册过了, 编译器小姐不收重名", alias);
        return;
    }
    if (g_runtime_alias_count >= MAX_RUNTIME_ALIASES) {
        err_at(line, col, 1070, "运行时别名表满了 (%d 个), 编译器小姐的抽屉塞不下", MAX_RUNTIME_ALIASES);
        return;
    }
    if (!is_var && !runtime_path_ok(path, 1)) {
        err_at(line, col, 1075, "解释器路径 '%s' 不存在 / 不可执行 / 含危险字符", path);
        return;
    }
    int i = g_runtime_alias_count++;
    g_runtime_aliases[i].alias = arena_strdup(&g_arena, alias);
    g_runtime_aliases[i].path = is_var ? NULL : arena_strdup(&g_arena, path);
    g_runtime_aliases[i].compile_cmd = compile_cmd
        ? arena_strdup(&g_arena, compile_cmd) : NULL;
    g_runtime_aliases[i].is_var = is_var;
    g_runtime_aliases[i].var_name = is_var ? arena_strdup(&g_arena, var_name) : NULL;
    g_runtime_aliases[i].var_type = var_type;
    g_runtime_aliases[i].scope_func = is_var && scope_func
                                     ? arena_strdup(&g_arena, scope_func) : NULL;
}

/* 循环依赖检测: 导入链栈 */
#define MAX_IMPORT_CHAIN 32
static const char *g_import_chain[MAX_IMPORT_CHAIN];
static int g_import_chain_depth = 0;

/* M2S14: 模块搜索路径 = 清单 [modules].paths (优先) + 默认兜底路径。
 * 数组由 manifest_rebuild_paths() 填充; 清单解析/发现在文件后部 CLI 区。
 * 清单里的相对路径一律相对清单所在目录, 与 cwd 无关 (S15 离线复现前提)。 */
#define MAX_MANIFEST_PATHS 16
#define MANIFEST_NAME "maz.toml"

static const char *g_default_search_paths[] = {"./", "std/", "modules/", "/workspace/", NULL};
static char g_manifest_paths[MAX_MANIFEST_PATHS][512];
static int g_manifest_npaths = 0;
static char g_manifest_dir[512];       /* 清单所在目录, 带尾部分隔符 */
static char g_manifest_file[512];
static char g_manifest_name[128];
static char g_manifest_version[64];
static char g_manifest_entry[512];
static char g_build_out[512];        /* M2S15: [build] out / target / opt */
static char g_build_target[64];
static char g_build_opt[16];
static int g_manifest_loaded = 0;
static const char *g_module_search_paths[MAX_MANIFEST_PATHS + 8];

static void manifest_rebuild_paths(void) {
    int n = 0;
    for (int i = 0; i < g_manifest_npaths; i++)
        g_module_search_paths[n++] = g_manifest_paths[i];
    for (int i = 0; g_default_search_paths[i]; i++)
        g_module_search_paths[n++] = g_default_search_paths[i];
    g_module_search_paths[n] = NULL;
}

static void manifest_reset(void) {
    g_manifest_npaths = 0;
    g_manifest_dir[0] = '\0'; g_manifest_file[0] = '\0';
    g_manifest_name[0] = '\0'; g_manifest_version[0] = '\0';
    g_manifest_entry[0] = '\0';
    g_build_out[0] = '\0'; g_build_target[0] = '\0'; g_build_opt[0] = '\0';
    g_manifest_loaded = 0;
    manifest_rebuild_paths();
}

/* 借用检查器状态 */
#define MAX_BORROWS 256
static struct {
    char *var_name;    /* 被借用的变量名 */
    int is_mut;        /* 是否可变借用 */
    int line;          /* 借用发生的行号 */
} g_borrows[MAX_BORROWS];
static int g_borrow_count = 0;

static StructDef *struct_lookup(const char *name) {
    for (StructDef *sd = g_structs; sd; sd = sd->next)
        if (strcmp(sd->name, name) == 0) return sd;
    return NULL;
}

static int struct_lookup_exists(const char *name) {
    return struct_lookup(name) != NULL;
}

static void struct_collect(Stmt *prog) {
    for (Stmt *s = prog; s; s = s->next) {
        if (s->type == STMT_STRUCT) {
            StructDef *sd = struct_lookup(s->u.struct_def.name);
            if (sd && sd->count > 0) continue;  /* 已填过字段表 */
            if (!sd) {
                sd = arena_calloc(&g_arena, sizeof(StructDef));
                sd->name = s->u.struct_def.name;
                sd->next = g_structs;
                g_structs = sd;
            }
            sd->count = s->u.struct_def.count;
            sd->fields = arena_alloc(&g_arena, sd->count * sizeof(sd->fields[0]));
            for (int i = 0; i < sd->count; i++) {
                sd->fields[i].name = s->u.struct_def.fields[i].name;
                sd->fields[i].type = s->u.struct_def.fields[i].ts.type;
                if (sd->fields[i].type == TYPE_UNKNOWN || sd->fields[i].type == 0)
                    sd->fields[i].type = TYPE_INT;
            }
        }
    }
}

/* 预扫描源码里的 struct 名称, 供 string_to_type 在解析阶段即识别自定义类型。
 * 只需记录名字, 字段表仍由 struct_collect 在 AST 建好后填充。 */
static void precollect_struct_names(const char *src) {
    size_t n = strlen(src);
    for (size_t i = 0; i + 6 < n; i++) {
        if (strncmp(src + i, "struct", 6) != 0) continue;
        if (i > 0 && (isalnum((unsigned char)src[i - 1]) || src[i - 1] == '_')) continue;
        size_t j = i + 6;
        while (j < n && isspace((unsigned char)src[j])) j++;
        if (j >= n || !(isalpha((unsigned char)src[j]) || src[j] == '_')) continue;
        size_t k = j;
        while (k < n && (isalnum((unsigned char)src[k]) || src[k] == '_')) k++;
        size_t m = k;
        while (m < n && isspace((unsigned char)src[m])) m++;
        if (m < n && src[m] == '{') {
            char nm[128];
            size_t len = k - j;
            if (len >= sizeof(nm)) len = sizeof(nm) - 1;
            memcpy(nm, src + j, len); nm[len] = 0;
            if (!struct_lookup_exists(nm)) {
                StructDef *sd = arena_calloc(&g_arena, sizeof(StructDef));
                sd->name = arena_strdup(&g_arena, nm);
                sd->fields = NULL; sd->count = 0;
                sd->next = g_structs; g_structs = sd;
            }
        }
        i = k;
    }
}

/* 结构体字段查询: 给定结构体名与字段名, 返回字段索引; 找不到返回 -1。
 * 同时通过 out_type 回填字段类型。 */
static int struct_field_lookup(const char *struct_name, const char *field, VarType *out_type) {
    StructDef *sd = struct_lookup(struct_name);
    if (!sd) return -1;
    for (int i = 0; i < sd->count; i++)
        if (strcmp(sd->fields[i].name, field) == 0) {
            if (out_type) *out_type = (VarType)sd->fields[i].type;
            return i;
        }
    return -1;
}

/* ========== AST 构造函数 ========== */
static Expr *new_expr(ExprType t) {
    Expr *e = arena_calloc(&g_arena, sizeof(Expr));
    e->type = t;
    e->value_type = TYPE_UNKNOWN;
    e->coerce_type = TYPE_UNKNOWN;
    e->line = g_lex.line;
    e->col = g_last_tok_col;
    if (t == EXPR_IDENT) {
        e->u.ident.explicit_type.type = TYPE_UNKNOWN;
        e->u.ident.explicit_type.base = TYPE_UNKNOWN;
    }
    return e;
}

static Stmt *new_stmt(StmtType t) {
    Stmt *s = arena_calloc(&g_arena, sizeof(Stmt));
    s->type = t;
    s->line = g_lex.line;
    s->col = g_last_tok_col;
    return s;
}

/* ========== 表达式解析 ========== */
static Expr *parse_expression(void);
static Expr *parse_logical_or(void);
static Expr *parse_compare(void);
static Expr *parse_bitwise(void);
static Expr *parse_shift(void);
static Expr *parse_addsub(void);
static Expr *parse_muldiv(void);
static Expr *parse_factor(void);
static char *namespace_resolve(const char *alias, const char *name);
static char *namespace_lookup_alias(const char *name);

/* 解析数字字符串 (支持十六进制 0x 前缀) */
static long long parse_number_val(const char *s) {
    char *endptr = NULL;
    errno = 0;
    long long val;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        val = strtoll(s + 2, &endptr, 16);
    else
        val = strtoll(s, &endptr, 10);
    if (errno == ERANGE || (endptr && *endptr != '\0')) {
        diag_warn(1, 1, 1013, "数字 '%s' 解析警告 (溢出或非法字符)", s);
    }
    return val;
}

static Expr *parse_factor(void) {
    Token tok = peek_token();

    if (tok.type == TOK_AMPERSAND) {
        get_token();
        Token name = get_token();
        if (name.type != TOK_IDENT) lex_error("& 后面得跟个变量名, 编译器小姐可不认识匿名人士");
        VarType base = TYPE_UNKNOWN;
        if (peek_type() == TOK_LPAREN) {
            get_token();
            TypeSpec ts = parse_type_specifier();
            base = ts.base;
            expect(TOK_RPAREN);
        }
        Expr *e = new_expr(EXPR_ADDRESSOF);
        e->u.addr.name = arena_strdup(&g_arena, name.text);
        e->u.addr.base = base;
        e->value_type = TYPE_POINTER;
        e->ptr_base = base;
        return e;
    }

    if (tok.type == TOK_MUL) {
        get_token();
        VarType explicit_base = TYPE_UNKNOWN;
        /* 支持类型标注: *(type)(addr + offset) */
        if (peek_type() == TOK_LPAREN) {
            SrcState saved = save_src_state();
            get_token(); /* consume '(' */
            Token next = peek_token();
            VarType bt = keyword_to_type(next.type);
            if (bt == TYPE_UNKNOWN) bt = string_to_type(next.text);
            if (bt != TYPE_UNKNOWN) {
                TypeSpec ts = parse_type_specifier();
                expect(TOK_RPAREN);
                explicit_base = ts.base;
            } else {
                restore_src_state(saved);
            }
        }
        Expr *ptr = parse_factor();
        Expr *e = new_expr(EXPR_DEREF);
        e->u.deref.ptr = ptr;
        e->u.deref.explicit_base = explicit_base;
        e->value_type = (explicit_base != TYPE_UNKNOWN) ? explicit_base : TYPE_UNKNOWN;
        if (explicit_base != TYPE_UNKNOWN) e->ptr_base = explicit_base;
        return e;
    }

    if (tok.type == TOK_HASH || tok.type == TOK_LEN) {
        get_token();
        if (tok.type == TOK_LEN) expect(TOK_LPAREN);
        Expr *arg = parse_expression();
        if (tok.type == TOK_LEN) expect(TOK_RPAREN);
        Expr *e = new_expr(EXPR_LEN);
        e->u.len.expr = arg;
        e->value_type = TYPE_INT;
        return e;
    }

    if (tok.type == TOK_BIT_NOT) {
        get_token();
        Expr *op = parse_factor();
        Expr *e = new_expr(EXPR_UNARY);
        e->u.unary.op = TOK_BIT_NOT;
        e->u.unary.operand = op;
        e->value_type = TYPE_INT;
        return e;
    }

    if (tok.type == TOK_NOT) {
        get_token();
        Expr *op = parse_factor();
        Expr *e = new_expr(EXPR_UNARY);
        e->u.unary.op = TOK_NOT;
        e->u.unary.operand = op;
        e->value_type = TYPE_INT;
        return e;
    }

    if (tok.type == TOK_READ_CR0 || tok.type == TOK_READ_CR2 ||
        tok.type == TOK_READ_CR3 || tok.type == TOK_READ_CR4) {
        get_token();
        expect(TOK_LPAREN);
        expect(TOK_RPAREN);
        Expr *e = new_expr(EXPR_CALL);
        e->u.call.name = arena_strdup(&g_arena, tok.text);
        e->u.call.args = NULL;
        e->u.call.argc = 0;
        e->value_type = TYPE_LONG_LONG;
        return e;
    }

    if (tok.type == TOK_RDMSR) {
        get_token();
        expect(TOK_LPAREN);
        Expr *msr = parse_expression();
        expect(TOK_RPAREN);
        Expr *e = new_expr(EXPR_CALL);
        e->u.call.name = arena_strdup(&g_arena, "rdmsr");
        e->u.call.args = arena_alloc(&g_arena, sizeof(Expr*));
        e->u.call.args[0] = msr;
        e->u.call.argc = 1;
        e->value_type = TYPE_LONG_LONG;
        return e;
    }

    /* arena_alloc(arena, size) as expression: 真正分配并返回指针 */
    if (tok.type == TOK_ARENA_ALLOC) {
        get_token(); /* 消费 arena_alloc */
        expect(TOK_LPAREN);
        Token aname = get_token();
        if (aname.type != TOK_IDENT)
            lex_error("arena_alloc 需要 arena 名称");
        expect(TOK_COMMA);
        Expr *size_expr = parse_expression();
        expect(TOK_RPAREN);
        Expr *e = new_expr(EXPR_ARENA_ALLOC);
        e->u.arena_alloc.arena_name = arena_strdup(&g_arena, aname.text);
        e->u.arena_alloc.size_expr = size_expr;
        e->value_type = TYPE_POINTER;
        return e;
    }

    if (tok.type == TOK_MINUS || tok.type == TOK_MINUS_OP) {
        get_token();
        Expr *op = parse_factor();
        Expr *e = new_expr(EXPR_UNARY);
        e->u.unary.op = TOK_MINUS;
        e->u.unary.operand = op;
        e->value_type = op->value_type;
        return e;
    }

    if (tok.type == TOK_NUMBER) {
        get_token();
        Expr *e = new_expr(EXPR_NUMBER);
        e->u.num.is_int = (strchr(tok.text, '.') == NULL);
        if (e->u.num.is_int) e->u.num.ival = parse_number_val(tok.text);
        else e->u.num.dval = atof(tok.text);
        e->value_type = e->u.num.is_int ? TYPE_INT : TYPE_DOUBLE;
        return e;
    }

    if (tok.type == TOK_STRING) {
        get_token();
        Expr *e = new_expr(EXPR_STRING);
        e->u.str.s = arena_strdup(&g_arena, tok.text);
        e->value_type = TYPE_TXT;
        if (peek_type() == TOK_LBRACKET) {
            get_token();
            Expr *idx = parse_expression();
            expect(TOK_RBRACKET);
            Expr *base = e;
            e = new_expr(EXPR_INDEX);
            e->u.index.base = base;
            e->u.index.index = idx;
            e->value_type = TYPE_INT;
        }
        return e;
    }

    if (tok.type == TOK_IDENT) {
        get_token();
        char *name = arena_strdup(&g_arena, tok.text);
        int ident_col = tok.col + 1; /* 记录 ident 自身起始列, 后续 peek 会移动 g_last_tok_col */

        /* 命名空间解析: alias::name */
        if (peek_type() == TOK_NAMESPACE) {
            get_token(); /* 消费 :: */
            Token member = get_token();
            if (member.type != TOK_IDENT)
                lex_error(":: 后面需要标识符, 编译器小姐看不懂这个");
            /* 解析命名空间: 将 alias::name 解析为别名前缀名 */
            char *resolved = namespace_resolve(name, member.text);
            name = resolved;
        }

        /* M2S10: name.method(args...) 作为表达式 (方法调用语法进入赋值右值 /
         * 一般表达式)。与 parse_statement 的语句形式构造同一个
         * __maz_method_<member>(name, args...) 调用, 生成层统一分派。
         * 单独的语句终止符 '.' 用前瞻排除, 不吞掉句号。 */
        if (peek_type() == TOK_DOT) {
            SrcState msv = save_src_state();
            int saved_last_tok_col = g_last_tok_col;
            Token dot = get_token();
            Token mm = get_token();
            Token lp = peek_token();
            /* '.' 在 maz 里同时是语句终止符。只认「紧邻接收者 + 同行 +
             * 紧邻方法名 + 紧邻左括号」的形态, 否则 '... + i.' 末尾的点
             * 会和下一行 'i(int)' 拼成假方法调用 i.i(int)。 */
            int anchored = (dot.line == tok.line &&
                            dot.col == tok.col + (int)strlen(name));
            int contiguous = (mm.line == dot.line && mm.col == dot.col + 1 &&
                              lp.type == TOK_LPAREN && lp.line == mm.line &&
                              lp.col == mm.col + (int)strlen(mm.text));
            int is_method = (mm.type == TOK_IDENT && anchored && contiguous);
            restore_src_state(msv);
            g_last_tok_col = saved_last_tok_col;
            if (is_method) {
                get_token();                 /* 消费 . */
                Token member = get_token();  /* 方法名 */
                get_token();                 /* 消费 ( */
                Expr **margs = arena_alloc(&g_arena, (MAX_PARAMS + 1) * sizeof(Expr*));
                Expr *recv = new_expr(EXPR_IDENT);
                recv->col = ident_col;
                recv->u.ident.name = name;
                recv->value_type = TYPE_UNKNOWN;
                margs[0] = recv;
                int argc = 1;
                if (peek_type() != TOK_RPAREN) {
                    margs[argc++] = parse_expression();
                    while (peek_type() == TOK_COMMA) {
                        get_token();
                        if (argc >= MAX_PARAMS)
                            lex_error("实参像不要钱似的往外冒, 编译器小姐的胳膊已经抱断了");
                        margs[argc++] = parse_expression();
                    }
                }
                expect(TOK_RPAREN);
                char mname[128];
                snprintf(mname, sizeof(mname), "__maz_method_%s", member.text);
                Expr *call = new_expr(EXPR_CALL);
                call->col = ident_col;
                call->u.call.name = arena_strdup(&g_arena, mname);
                call->u.call.args = margs;
                call->u.call.argc = argc;
                call->value_type = TYPE_UNKNOWN;
                return call;
            }
        }

        if (peek_type() == TOK_LPAREN) {
            /* P5 延伸: name(type) 是"类型化变量引用", 不是函数调用。
             * 统一 I/O 之外的地方 (赋值右值 / 索引赋值右值 / 字段赋值右值 /
             * 一般表达式) 也能用类型后置精确点名同名不同类型变量,
             * 与 nl_find_ident 的 (name, type) 复合键对齐。 */
            SrcState sv = save_src_state();
            get_token(); /* 消费 ( */
            int typed = io_is_type_kw(peek_type());
            if (typed) {
                /* "long long" 在词法层是两个 TOK_LONG_LONG 词元 */
                while (io_is_type_kw(peek_type())) get_token();
                typed = (peek_type() == TOK_RPAREN);
            }
            restore_src_state(sv);
            if (typed) {
                TypeSpec ts = parse_optional_type_suffix();  /* 吃 ( type ) */
                Expr *e = new_expr(EXPR_IDENT);
                e->col = ident_col;
                e->u.ident.name = name;
                e->u.ident.explicit_type = ts;
                return e;
            }
            get_token();
            Expr **args = NULL;
            int argc = 0;
            if (peek_type() != TOK_RPAREN) {
                args = arena_alloc(&g_arena, MAX_PARAMS * sizeof(Expr*));
                args[argc++] = parse_expression();
                while (peek_type() == TOK_COMMA) {
                    get_token();
                    if (argc >= MAX_PARAMS) lex_error("实参像不要钱似的往外冒, 编译器小姐的胳膊已经抱断了");
                    args[argc++] = parse_expression();
                }
            }
            expect(TOK_RPAREN);
            Expr *e = new_expr(EXPR_CALL);
            e->u.call.name = name;
            e->u.call.args = args;
            e->u.call.argc = argc;
            e->value_type = TYPE_UNKNOWN;
            return e;
        }

        if (peek_type() == TOK_LBRACKET) {
            get_token();
            Expr *idx = parse_expression();
            expect(TOK_RBRACKET);
            Expr *base = new_expr(EXPR_IDENT);
            base->col = ident_col;
            base->u.ident.name = name;
            base->value_type = TYPE_UNKNOWN;
            Expr *e = new_expr(EXPR_INDEX);
            e->col = ident_col;
            e->u.index.base = base;
            e->u.index.index = idx;
            e->value_type = TYPE_INT;
            return e;
        }

        Expr *e = new_expr(EXPR_IDENT);
        e->col = ident_col;
        e->u.ident.name = name;
        e->value_type = TYPE_UNKNOWN;

        /* field access: ident.field */
        if (peek_type() == TOK_DOT) {
            /* 确保下一个 token 是标识符 (字段名), 否则 . 可能是语句终止符 */
            SrcState saved = save_src_state();
            get_token(); /* 消费 . */
            Token f = get_token();
            if (f.type == TOK_IDENT) {
                /* 消歧: 语句以句号结尾, 下一句开头必然是 name(type) 或 name(args),
                 * 即 field 后紧跟 '(' 就是下一句的开头, 这个 '.' 是语句终止符不是成员访问.
                 * 例: c(int) <== a ^ b.\n gen(int) <== ...  ← b 后的 '.' 会被误吞成 b.gen */
                {
                    SrcState saved2 = save_src_state();
                    Token after = get_token();
                    restore_src_state(saved2);
                    if (after.type == TOK_LPAREN) {
                        restore_src_state(saved);
                        return e;
                    }
                }
                Expr *fe = new_expr(EXPR_FIELD);
                fe->u.field.base = e;
                fe->u.field.name = arena_strdup(&g_arena, f.text);
                fe->value_type = TYPE_UNKNOWN;
                return fe;
            }
            /* 不是字段访问, 回退 */
            restore_src_state(saved);
        }

        return e;
    }

    if (tok.type == TOK_LPAREN) {
        get_token();
        Expr *e = parse_logical_or();
        expect(TOK_RPAREN);
        return e;
    }

    if (tok.type == TOK_LIVE || tok.type == TOK_DIE) {
        get_token();
        expect(TOK_LPAREN);
        Token v = get_token();
        expect(TOK_RPAREN);
        Expr *e = new_expr(EXPR_CALL);
        e->u.call.name = arena_strdup(&g_arena, tok.type == TOK_LIVE ? "__maz_live" : "__maz_die");
        e->u.call.args = arena_alloc(&g_arena, sizeof(Expr*));
        Expr *id = new_expr(EXPR_IDENT);
        id->u.ident.name = arena_strdup(&g_arena, v.text);
        e->u.call.args[0] = id;
        e->u.call.argc = 1;
        e->value_type = TYPE_INT;
        return e;
    }

    lex_error("表达式 %s 太抽象了, 编译器小姐看了一会儿, 决定原地摆烂", tok.text);
    return NULL;
}

static Expr *parse_muldiv(void) {
    Expr *left = parse_factor();
    while (peek_type() == TOK_MUL || peek_type() == TOK_DIV || peek_type() == TOK_MOD) {
        TokenType op = get_token().type;
        Expr *right = parse_factor();
        Expr *e = new_expr(EXPR_BINARY);
        e->u.binary.op = op;
        e->u.binary.left = left;
        e->u.binary.right = right;
        e->value_type = TYPE_DOUBLE;
        left = e;
    }
    return left;
}

static Expr *parse_shift(void) {
    Expr *left = parse_muldiv();
    while (peek_type() == TOK_SHL || peek_type() == TOK_SHR) {
        TokenType op = get_token().type;
        Expr *right = parse_muldiv();
        Expr *e = new_expr(EXPR_BINARY);
        e->u.binary.op = op;
        e->u.binary.left = left;
        e->u.binary.right = right;
        e->value_type = TYPE_INT;
        left = e;
    }
    return left;
}

static Expr *parse_bitwise(void) {
    Expr *left = parse_shift();
    while (peek_type() == TOK_BIT_OR || peek_type() == TOK_BIT_XOR || peek_type() == TOK_AMPERSAND) {
        TokenType op = get_token().type;
        Expr *right = parse_shift();
        Expr *e = new_expr(EXPR_BINARY);
        e->u.binary.op = op;
        e->u.binary.left = left;
        e->u.binary.right = right;
        e->value_type = TYPE_INT;
        left = e;
    }
    return left;
}

static Expr *parse_addsub(void) {
    Expr *left = parse_bitwise();
    while (peek_type() == TOK_PLUS || peek_type() == TOK_MINUS || peek_type() == TOK_MINUS_OP) {
        TokenType op = get_token().type;
        Expr *right = parse_bitwise();
        Expr *e = new_expr(EXPR_BINARY);
        e->u.binary.op = op;
        e->u.binary.left = left;
        e->u.binary.right = right;
        e->value_type = TYPE_UNKNOWN;
        left = e;
    }
    return left;
}

static Expr *parse_compare(void) {
    Expr *left = parse_addsub();
    while (peek_type() == TOK_EQ || peek_type() == TOK_NE || peek_type() == TOK_GE ||
           peek_type() == TOK_LE || peek_type() == TOK_GT_OP || peek_type() == TOK_LT_OP) {
        TokenType op = get_token().type;
        Expr *right = parse_addsub();
        Expr *e = new_expr(EXPR_BINARY);
        e->u.binary.op = op;
        e->u.binary.left = left;
        e->u.binary.right = right;
        e->value_type = TYPE_INT;
        left = e;
    }
    return left;
}

/* 逻辑与: && (优先级低于比较, 高于 ||) */
static Expr *parse_logical_and(void) {
    Expr *left = parse_compare();
    while (peek_type() == TOK_LAND) {
        get_token();
        Expr *right = parse_compare();
        Expr *e = new_expr(EXPR_BINARY);
        e->u.binary.op = TOK_LAND;
        e->u.binary.left = left;
        e->u.binary.right = right;
        e->value_type = TYPE_INT;
        left = e;
    }
    return left;
}

/* 逻辑或: || (最低优先级) */
static Expr *parse_logical_or(void) {
    Expr *left = parse_logical_and();
    while (peek_type() == TOK_LOR) {
        get_token();
        Expr *right = parse_logical_and();
        Expr *e = new_expr(EXPR_BINARY);
        e->u.binary.op = TOK_LOR;
        e->u.binary.left = left;
        e->u.binary.right = right;
        e->value_type = TYPE_INT;
        left = e;
    }
    return left;
}

static Expr *parse_expression(void) {
    Expr *e = parse_logical_or();
    /* ? 后缀操作符: 错误传播, 类似 Rust 的 ? */
    if (peek_type() == TOK_TRY_MARK) {
        get_token(); /* 消费 ? */
        if (!e) {
            lex_error("? 操作符前面需要一个有效表达式, 编译器小姐懵了");
            return NULL;
        }
        Expr *tm = new_expr(EXPR_TRY_MARK);
        tm->u.try_mark.expr = e;
        tm->value_type = e->value_type;
        return tm;
    }
    return e;
}

/* ========== 语句解析 ========== */
static Stmt *parse_statement(void);
static Stmt *parse_block(void);
static Stmt *parse_program(void);
static char *module_resolve_path(const char *path);
static void module_prefix_symbols(Stmt *prog, const char *prefix);
static void module_prefix_expr(Expr *e, const char *prefix);
static void module_prefix_exprs_in_stmt(Stmt *s, const char *prefix);
static void namespace_register_export(const char *alias, const char *name, const char *resolved, int is_pub);
static char *namespace_resolve(const char *alias, const char *name);
static void namespace_add_alias(const char *alias_name, const char *target_name);
static char *namespace_lookup_alias(const char *name);

static Stmt *parse_assignment_or_call_inner(Token name_tok, int require_dot) {
    char *name = arena_strdup(&g_arena, name_tok.text);

    /* 字段赋值: p.x <== val.  (p 后紧跟 . 标识符 且之后是 <==) */
    if (peek_type() == TOK_DOT) {
        SrcState saved = save_src_state();
        get_token(); /* 消费 . */
        Token fld = get_token();
        if (fld.type == TOK_IDENT && peek_type() == TOK_ARROW_L) {
            get_token(); /* 消费 <== */
            Expr *val = parse_expression();
            Stmt *s = new_stmt(STMT_FIELD_ASSIGN);
            s->u.field_assign.base = name;
            s->u.field_assign.field = arena_strdup(&g_arena, fld.text);
            s->u.field_assign.value = val;
            return s;
        }
        restore_src_state(saved);
    }

    TypeSpec ts = parse_optional_type_suffix();

    if (peek_type() == TOK_COLON) {
        if (!require_dot) lex_error("for 循环里还想挂牌子? 编译器小姐说: 这片地儿不收名片");
        get_token();
        expect(TOK_DOT);   /* 标签语句强制以 . 结尾 */
        Stmt *s = new_stmt(STMT_LABEL);
        s->u.jump.name = name;
        return s;
    }

    if (peek_type() == TOK_LBRACKET) {
        get_token();
        Expr *idx = parse_expression();
        expect(TOK_RBRACKET);
        expect(TOK_ARROW_L);   /* 索引赋值强制 <== */
        Expr *val = parse_expression();
        Stmt *s = new_stmt(STMT_INDEX_ASSIGN);
        s->u.index_assign.name = name;
        s->u.index_assign.index = idx;
        s->u.index_assign.value = val;
        return s;
    }

    if (peek_type() == TOK_ARROW_L) {   /* 赋值只接受 <== */
        /* 赋值必须带类型后缀: a(int) <== 10. 支持同名不同型 */
        if (ts.type == TYPE_UNKNOWN)
            lex_error("赋值得先报上类型, 比如 %s(int) <== ..., 编译器小姐才肯收货", name);
        get_token();
        Expr *val = parse_expression();
        Stmt *s = new_stmt(STMT_ASSIGN);
        s->u.assign.name = name;
        s->u.assign.explicit_type = ts;
        s->u.assign.value = val;
        return s;
    } else if (peek_type() == TOK_ASSIGN) {
        lex_error("想赋值? 请用 <==, 那个 = 早就被编译器小姐拉黑了");
    }

    lex_error("%s 开头的语句让编译器小姐陷入长达三秒的沉思, 然后她摆烂了", name_tok.text);
    return NULL;
}

static Stmt *parse_assignment_or_call(Token name_tok) {
    Stmt *s = parse_assignment_or_call_inner(name_tok, 1);
    /* 标签语句已在内部消费了结尾的 . */
    if (s->type != STMT_LABEL)
        expect(TOK_DOT);
    return s;
}

/* ========== Borrow Checker Lite ========== */
static void borrow_check_reset(void) {
    g_borrow_count = 0;
}

static void borrow_check_add(const char *var_name, int is_mut, int line, int col) {
    if (g_maz_trust_programmer) return;
    if (g_borrow_count >= MAX_BORROWS) {
        err_at(line, col, 1011, "借用太多啦, 脑子装不下了 (最多 %d 个)", MAX_BORROWS);
        return;
    }
    /* 检查是否已有冲突借用 */
    for (int i = 0; i < g_borrow_count; i++) {
        if (strcmp(g_borrows[i].var_name, var_name) == 0) {
            if (g_borrows[i].is_mut || is_mut) {
                err_at(line, col, 1012,
                    "借用冲突! 变量 '%s' 已经被%s借用了, 不能再%s借用", var_name,
                    g_borrows[i].is_mut ? "可变" : "不可变",
                    is_mut ? "可变" : "不可变");
                return;
            }
        }
    }
    g_borrows[g_borrow_count].var_name = (char*)var_name; /* 注意: 不复制, 指向 arena */
    g_borrows[g_borrow_count].is_mut = is_mut;
    g_borrows[g_borrow_count].line = line;
    g_borrow_count++;
}

static void borrow_check_remove(const char *var_name, int line, int col) {
    if (g_maz_trust_programmer) return;
    int found = 0;
    for (int i = 0; i < g_borrow_count; i++) {
        if (strcmp(g_borrows[i].var_name, var_name) == 0) {
            found = 1;
            /* 移位删除 */
            for (int j = i; j < g_borrow_count - 1; j++)
                g_borrows[j] = g_borrows[j + 1];
            g_borrow_count--;
            i--;
        }
    }
    if (!found) {
        diag_warn(line, col > 0 ? col : 1, 1013, "变量 '%s' 没有被借用, drop 多余了", var_name);
    }
}

/* 检查变量是否被借用 (用于 kill 时) */
static void borrow_check_before_kill(const char *var_name, int line, int col) {
    if (g_maz_trust_programmer) return;
    for (int i = 0; i < g_borrow_count; i++) {
        if (strcmp(g_borrows[i].var_name, var_name) == 0) {
            err_at(line, col, 1014,
                "借用冲突! 变量 '%s' 在第 %d 行被借用了, 不能 kill",
                var_name, g_borrows[i].line);
            return;
        }
    }
}

/* 检查函数结束时所有借用是否已释放 */
static void borrow_check_verify_all_freed(int line, int col) {
    if (g_maz_trust_programmer) return;
    if (g_borrow_count > 0) {
        err_at(line, col, 1015, "函数结束时还有 %d 个借用没有释放", g_borrow_count);
        for (int i = 0; i < g_borrow_count; i++) {
            fprintf(stderr, "  - 变量 '%s' 在第 %d 行被%s借用\n",
                g_borrows[i].var_name, g_borrows[i].line,
                g_borrows[i].is_mut ? "可变" : "不可变");
        }
    }
}

/* 错误恢复: 丢掉当前无法识别的整句, 避免 parse_block 反复解析同一个 token
 * 把一次语法错放大成 10 次 E1001 + E0001。 */
static void skip_bad_statement(void) {
    int depth = 0;
    for (;;) {
        TokenType t = peek_type();
        if (t == TOK_EOF) return;
        if (t == TOK_RBRACE && depth == 0) return;   /* 留给 parse_block 收尾 */
        if (t == TOK_LBRACE) depth++;
        else if (t == TOK_RBRACE) depth--;
        get_token();
        if (t == TOK_DOT && depth == 0) return;
    }
}

/* ===== P0.5: 6 类 I/O 语句共享的项/链解析 ===== */
static int io_is_type_kw(TokenType t) {
    switch (t) {
        case TOK_INT: case TOK_LONG_LONG: case TOK_DOUBLE: case TOK_CHAR:
        case TOK_TXT: case TOK_BOX: case TOK_BUF:
        case TOK_U8: case TOK_U16: case TOK_U32: case TOK_U64:
        case TOK_S8: case TOK_S16: case TOK_S32: case TOK_S64:
            return 1;
        default: return 0;
    }
}

/* 前瞻 IDENT '(' 类型关键字 ')' —— 类型后置判据，不改词法状态。
 * 注意不能把 name(type) 交给 parse_expression(): parse_primary 会把它当赋值起点。 */
static int io_peek_var_suffix(void) {
    SrcState saved = save_src_state();
    Token id = get_token();
    int ok = 0;
    if (id.type == TOK_IDENT && peek_type() == TOK_LPAREN) {
        get_token();
        ok = io_is_type_kw(peek_type());
    }
    restore_src_state(saved);
    return ok;
}

/* §9: set / let ... run 括号里的路径参数。
 *   ("字面量") 或 (name(txt)) —— 路径必须是 txt 字符串变量。
 * 变量形式复用 io_peek_var_suffix 的前瞻与专用子解析, **不走 parse_expression**:
 * `address(txt)` 在表达式位置会被 parse_primary 的"类型后缀 → 赋值路径"判定撞上
 * (§0.1 记过的老坑)。非字符串类型给 E1078。 */
static void parse_runtime_path_arg(int line, int col, const char *what,
                                   int *is_var, const char **lit,
                                   const char **var_name, VarType *var_type) {
    *is_var = 0; *lit = ""; *var_name = NULL; *var_type = TYPE_UNKNOWN;
    if (io_peek_var_suffix()) {
        Token id = get_token();       /* IDENT */
        get_token();                  /* '(' */
        TypeSpec ts = parse_type_specifier();
        expect(TOK_RPAREN);
        if (ts.type != TYPE_TXT)
            err_at(line, col, 1078,
                   "%s得用 txt 字符串变量 (name(txt)), 编译器小姐不认别的类型", what);
        *is_var = 1;
        *var_name = arena_strdup(&g_arena, id.text);
        *var_type = ts.type;
        return;
    }
    Token p = get_token();
    if (p.type != TOK_STRING)
        lex_error("%s得给个路径字符串或 name(txt) 变量, 编译器小姐不知道往哪找人", what);
    /* Token.text 指向词法缓冲, 后续解析 (尤其花括号块) 会复用它;
     * 这里立刻复制进 arena, 不能等调用方返回后再 strdup。 */
    *lit = (p.type == TOK_STRING) ? arena_strdup(&g_arena, p.text) : "";
}

static void io_push(IOChain *io, IOItem it) {
    if (io->count >= io->cap) {
        int old = io->cap;
        io->cap *= 2;
        io->items = arena_grow(&g_arena, io->items,
                               old * sizeof(io->items[0]), io->cap * sizeof(io->items[0]));
    }
    io->items[io->count++] = it;
}

/* var_only=1: 流入侧 (in/readfile/https_*)，项必须是 name(type) 类型化变量。
 * 长链不限项数 (动态扩容); 箭头方向严格，错箭头统一 E1078。 */
static void parse_io_chain(Stmt *s, TokenType arrow, int var_only) {
    IOChain *io = &s->u.io;
    io->cap = MAX_PARAMS;
    io->items = arena_alloc(&g_arena, io->cap * sizeof(io->items[0]));
    io->count = 0;
    const char *aname = (arrow == TOK_ARROW_L) ? "<==" : "==>";
    if (peek_type() == arrow) get_token();
    else err_at(s->line, s->col, 1078,
                "I/O 语句要用 %s 呀, 别的方向编译器小姐一概不认", aname);
    for (;;) {
        Token n = peek_token();
        if (n.type == TOK_DOT) break;
        IOItem it;
        memset(&it, 0, sizeof(it));
        if (n.type == TOK_STRING) {
            get_token();
            if (var_only)
                err_at(s->line, s->col, 1078,
                       "流入侧 (in/readfile/https_*) 只接受 name(type) 变量, 不收字面量");
            it.kind = OUT_STRING;
            it.str = arena_strdup(&g_arena, n.text);
        } else if (n.type == TOK_NEXT) {
            get_token();
            if (arrow != TOK_ARROW_R)
                err_at(s->line, s->col, 1078,
                       "next 是输出换行控制项, 只能出现在 ==> 链里");
            it.kind = OUT_NEXT;
        } else if (io_peek_var_suffix()) {
            Token id = get_token();
            TypeSpec ts = parse_optional_type_suffix();
            it.kind = OUT_VAR;
            it.str = arena_strdup(&g_arena, id.text);
            it.ts = ts;
            /* 同时造 EXPR_IDENT, 让遍历/生成层复用既有表达式路径 */
            it.expr = new_expr(EXPR_IDENT);
            it.expr->u.ident.name = arena_strdup(&g_arena, id.text);
            it.expr->u.ident.explicit_type = ts;
        } else {
            Expr *e = parse_expression();
            if (var_only)
                err_at(s->line, s->col, 1078,
                       "流入侧 (in/readfile/https_*) 只接受 name(type) 变量, 后缀别漏了");
            else if (e && e->type == EXPR_IDENT)
                err_at(s->line, s->col, 1078,
                       "I/O 项 '%s' 少了类型后置, 要写成 name(type) 编译器小姐才认",
                       e->u.ident.name);
            it.kind = OUT_EXPR;
            it.expr = e;
        }
        io_push(io, it);
        TokenType sep = peek_type();
        if (sep == arrow) get_token();
        else if (sep == TOK_ARROW_L || sep == TOK_ARROW_R ||
                 sep == TOK_ARROW_S || sep == TOK_ARROW_W)
            err_at(s->line, s->col, 1078,
                   "I/O 链只能用 %s 串联, 别的箭头编译器小姐一概不认", aname);
        else break;
    }
    expect(TOK_DOT);
}

/* ========== P1: 外部运行时编排 (set / let ... run) ==========
 * 语法:
 *   set Python <== ("解释器路径").
 *   let Python run ("脚本路径") {
 *       out ==> v(long long).
 *       in <== a(int) <== a(long) <== a(double).
 *   }
 * 花括号内复用 P0.5 的 parse_io_chain (parse_block → parse_statement → case TOK_IN/OUT),
 * 不写第二套项解析器; 块内 in/out 打 in_foreign_block 标记供生成阶段切 I/O 端点。 */

/* 信任开关: 不管 --trust-me, 只看 --allow-runtime (D03) */
static void runtime_trust_check(Token t) {
    if (!g_allow_runtime)
        err_at(t.line, t.col, 1077,
               "外部运行时编排要显式加 --allow-runtime 才放行, --trust-me 不算 (安全边界)");
}

/* 编译期编译挂点 (compile_cmd): 展开 %s / %o 模板, 在编译期调用其他编译器,
 * 再让 let ... run 执行产物路径。命令来自源码字面量, 走 path_is_safe 危险字符审计。
 * %s = 源码/脚本路径, %o = 编译产物路径; 二者都必须在模板里出现。 */
static const char *runtime_compile_step(const char *tmpl, const char *script,
                                        int line, int col) {
    if (!strstr(tmpl, "%s") || !strstr(tmpl, "%o")) {
        err_at(line, col, 1088,
               "编译命令模板得同时带 %%s (源码路径) 和 %%o (产物路径)");
        return script;  /* 早退: 不执行命令, 避免连锁的路径误报 */
    }
    if (!path_is_safe(tmpl)) {
        err_at(line, col, 1075, "编译命令模板含危险字符, 编译器小姐不敢替你执行");
        return script;
    }
    char out[512];
    maz_temp_path(out, sizeof(out), "mazcc", (int)maz_getpid(), ".out");
    char cmd[2048];
    size_t k = 0;
    for (const char *q = tmpl; *q && k + 2 < sizeof(cmd); ) {
        if (q[0] == '%' && q[1] == 's') {
            k += (size_t)snprintf(cmd + k, sizeof(cmd) - k, "%s", script); q += 2;
        } else if (q[0] == '%' && q[1] == 'o') {
            k += (size_t)snprintf(cmd + k, sizeof(cmd) - k, "%s", out); q += 2;
        } else {
            cmd[k++] = *q++;
        }
    }
    cmd[k] = 0;
    int rc = system(cmd);
    if (rc != 0)
        err_at(line, col, 1089, "编译步骤失败 (%%s -> %%o), 外部编译器返回 %d: %s",
               tool_fail_status(rc), cmd);
    return arena_strdup(&g_arena, out);
}

static Stmt *parse_run_block(Token let_tok, Token alias_tok) {
    expect(TOK_RUN);
    expect(TOK_LPAREN);
    int scr_is_var = 0; const char *scr_lit = "", *scr_var = NULL;
    VarType scr_vt = TYPE_UNKNOWN;
    parse_runtime_path_arg(let_tok.line, let_tok.col, "run 的脚本路径",
                           &scr_is_var, &scr_lit, &scr_var, &scr_vt);
    expect(TOK_RPAREN);
    expect(TOK_LBRACE);
    Stmt *body = parse_block();
    expect(TOK_RBRACE);
    if (peek_type() == TOK_DOT) {
        lex_error("let ... run 的 } 之后不该再跟句点, 它不是普通语句");
        get_token();
    }

    Stmt *s = new_stmt(STMT_RUN_BLOCK);
    s->line = let_tok.line; s->col = let_tok.col;
    s->u.run_block.alias = arena_strdup(&g_arena, alias_tok.text);
    s->u.run_block.script = scr_is_var ? NULL : arena_strdup(&g_arena, scr_lit);
    s->u.run_block.script_is_var = scr_is_var;
    s->u.run_block.script_var = scr_is_var ? (char*)scr_var : NULL;
    s->u.run_block.script_var_type = scr_vt;
    s->u.run_block.body = body;

    runtime_trust_check(let_tok);
    /* 变量形式别名按隐藏 C 变量作用域, 跨函数不可见 */
    int cc_ai = runtime_alias_find_scoped(s->u.run_block.alias, g_parse_cur_func);
    if (cc_ai < 0)
        err_at(let_tok.line, let_tok.col, 1070,
               "运行时别名 '%s' 还没 set 过 (或跨函数不可见), 编译器小姐不认识它",
               s->u.run_block.alias);
    else if (g_runtime_aliases[cc_ai].compile_cmd) {
        /* 编译期挂点: 先调外部编译器把源码编成产物, run 再执行产物路径 */
        if (scr_is_var)
            err_at(let_tok.line, let_tok.col, 1088,
                   "别名登记了编译命令模板, run 的脚本路径得写字面量, 变量形式编译期展开不了");
        else {
            const char *cc_out = runtime_compile_step(
                g_runtime_aliases[cc_ai].compile_cmd, s->u.run_block.script,
                let_tok.line, let_tok.col);
            s->u.run_block.script = cc_out;
            /* 产物本身可执行 (如 gcc -o %o): 让它同时充当解释器,
             * argv[1] 仍是它自己, 满足运行期路径审计且 C 程序可忽略。 */
            if (access(cc_out, X_OK) == 0) {
                g_runtime_aliases[cc_ai].path = (char *)cc_out;
                g_runtime_aliases[cc_ai].is_var = 0;
                g_runtime_aliases[cc_ai].scope_func = NULL;
            }
        }
    }
    if (!scr_is_var && !runtime_path_ok(s->u.run_block.script, 0))
        err_at(let_tok.line, let_tok.col, 1075,
               "脚本路径 '%s' 不存在 / 不可读 / 含危险字符", s->u.run_block.script);

    /* 花括号是子进程 stdin/stdout 通道, 天然只收 in / out (语法统一, 场所分工) */
    Stmt *inner = (body && body->type == STMT_BLOCK) ? body->u.block.body : body;
    for (Stmt *p = inner; p; p = p->next) {
        if (p->type == STMT_IN || p->type == STMT_OUT) {
            p->in_foreign_block = 1;
        } else {
            err_at(p->line, p->col, 1076,
                   "子进程通道花括号里只收 in / out, readfile/writefile/https_* 是别处用的");
        }
    }
    return s;
}

static Stmt *parse_set_runtime(Token set_tok) {
    Token a = get_token();
    if (a.type != TOK_IDENT)
        lex_error("set 得给个运行时别名 (如 Python), 编译器小姐没法凭空起名");
    expect(TOK_ARROW_L);
    expect(TOK_LPAREN);
    int p_is_var = 0; const char *p_lit = "", *p_var = NULL;
    VarType p_vt = TYPE_UNKNOWN;
    parse_runtime_path_arg(set_tok.line, set_tok.col, "set 的解释器路径",
                           &p_is_var, &p_lit, &p_var, &p_vt);
    expect(TOK_RPAREN);
    const char *cc_tmpl = NULL;
    if (peek_type() == TOK_ARROW_R) {
        get_token();
        expect(TOK_LPAREN);
        Token c = get_token();
        if (c.type != TOK_STRING)
            lex_error("set 的编译命令模板得是个字符串, 里头用 %s 和 %o 占位");
        cc_tmpl = arena_strdup(&g_arena, c.text);
        expect(TOK_RPAREN);
        if (!strstr(cc_tmpl, "%s") || !strstr(cc_tmpl, "%o"))
            err_at(set_tok.line, set_tok.col, 1088,
                   "编译命令模板得同时带 %%s (源码路径) 和 %%o (产物路径)");
        if (!path_is_safe(cc_tmpl))
            err_at(set_tok.line, set_tok.col, 1075,
                   "编译命令模板含危险字符, 编译器小姐不敢替你执行");
    }
    expect(TOK_DOT);

    Stmt *s = new_stmt(STMT_SET_RUNTIME);
    s->line = set_tok.line; s->col = set_tok.col;
    s->u.set_runtime.alias = arena_strdup(&g_arena, a.text);
    s->u.set_runtime.path = p_is_var ? NULL : arena_strdup(&g_arena, p_lit);
    s->u.set_runtime.compile_cmd = cc_tmpl ? (char *)cc_tmpl : NULL;
    s->u.set_runtime.path_is_var = p_is_var;
    s->u.set_runtime.path_var = p_is_var ? (char*)p_var : NULL;
    s->u.set_runtime.path_var_type = p_vt;

    runtime_trust_check(set_tok);
    /* 变量形式必须在可执行块内 (顶层没有运行期执行点) */
    if (p_is_var && !g_parse_cur_func)
        err_at(set_tok.line, set_tok.col, 1078,
               "set 用 name(txt) 变量形式得写在可执行块里, 顶层只能写死路径字面量");
    runtime_alias_add(s->u.set_runtime.alias, s->u.set_runtime.path, cc_tmpl,
                      set_tok.line, set_tok.col, p_is_var, p_var, p_vt,
                      g_parse_cur_func);
    return s;
}

/* §8: let 变量变换。语法:
 *   let <源名>(<源类型>) ==> <目标名>(<目标类型>)[ ( <cmp> <阈值> ) ] .
 * 与 `let Python run (...) {...}` 共用 TOK_LET, 由 case TOK_LET 分派。
 * 阈值形如 0.d / 0.0d (N=小数位数 1..15, d=末位数字); 逐位数字比较规格见计划 §8.2。 */
static Stmt *parse_let_transform(Token let_tok, Token a) {
    Stmt *s = new_stmt(STMT_LET_TRANSFORM);
    s->line = let_tok.line; s->col = let_tok.col;
    s->u.let_transform.src_name = arena_strdup(&g_arena, a.text);
    s->u.let_transform.src_ts = parse_optional_type_suffix();
    s->u.let_transform.dst_name = NULL;
    memset(&s->u.let_transform.dst_ts, 0, sizeof(TypeSpec));
    s->u.let_transform.has_rule = 0;
    s->u.let_transform.cmp_kind = 0;
    s->u.let_transform.frac_digits = 0;
    s->u.let_transform.digit = 0;

    if (peek_type() == TOK_ARROW_R) get_token();
    else err_at(let_tok.line, let_tok.col, 1082,
                "let 变换要用 ==> 指向目标, 编译器小姐不认别的方向");
    Token b = get_token();
    if (b.type != TOK_IDENT)
        lex_error("let 变换总得给个目标变量名吧, 编译器小姐没法凭空变出个名字");
    s->u.let_transform.dst_name = arena_strdup(&g_arena, b.text);
    s->u.let_transform.dst_ts = parse_optional_type_suffix();

    if (peek_type() == TOK_LPAREN) {
        get_token();                       /* '(' */
        Token c = get_token();
        int kind = 0;
        switch (c.type) {
        case TOK_GT_OP: kind = 1; break;
        case TOK_GE:    kind = 2; break;
        case TOK_LT_OP: kind = 3; break;
        case TOK_LE:    kind = 4; break;
        default:
            err_at(c.line, c.col, 1085,
                   "自定义进位规则只认 > / >= / < / <= 四种比较符");
            break;
        }
        Token t = get_token();
        /* Token.text 指向词法缓冲, 后续 expect 会覆盖它, 立刻复制进 arena */
        char *thr = arena_strdup(&g_arena, t.text);
        int bad = (t.type != TOK_NUMBER) || strncmp(thr, "0.", 2) != 0;
        int nd = bad ? 0 : (int)strlen(thr) - 2;
        if (!bad)
            for (int i = 2; thr[i]; i++)
                if (thr[i] < '0' || thr[i] > '9') { bad = 1; break; }
        if (bad || nd < 1)
            err_at(t.line, t.col, 1085,
                   "自定义进位阈值要写成 0.d 或 0.0d (小数位全是数字), 例如 0.2 / 0.06");
        else if (nd > 15)
            err_at(t.line, t.col, 1081,
                   "自定义进位阈值小数位数超过 15 位, 编译器小姐拒绝处理");
        else {
            s->u.let_transform.has_rule = 1;
            s->u.let_transform.cmp_kind = kind;
            s->u.let_transform.frac_digits = nd;
            s->u.let_transform.digit = thr[nd + 1] - '0';
        }
        expect(TOK_RPAREN);
    }
    expect(TOK_DOT);
    return s;
}

static Stmt *parse_statement(void) {
    Token tok = peek_token();

    switch (tok.type) {
        case TOK_EOF: return NULL;

        case TOK_DOT: get_token(); if (peek_type() == TOK_RBRACE || peek_type() == TOK_EOF) return NULL; return parse_statement();

        /* P1: 裸 set; -set 前缀族 (tok.text 以 '-' 开头) 保持原有未实现行为 */
        case TOK_SET: {
            if (tok.text[0] == '-') {
                lex_error("这句 %s 实在太抽象, 编译器小姐选择躺平认嘲", tok.text);
                skip_bad_statement();
                return NULL;
            }
            get_token();
            return parse_set_runtime(tok);
        }

        /* P1: let 消歧 (§1.3)。
         * 后跟变量 (IDENT '(' 类型 ')'、句点收尾) → §8 变量变换, 本期只留分支占位;
         * 后跟的不是变量 (运行时别名, 无句点、以 } 收尾) → 外部运行时。 */
        case TOK_LET: {
            get_token();
            int is_var = io_peek_var_suffix();   /* 前瞻不改词法状态 */
            Token a = get_token();
            if (a.type != TOK_IDENT) {
                lex_error("let 后面总得跟个名字, 编译器小姐在等你点名");
                skip_bad_statement();
                return NULL;
            }
            if (!is_var && peek_type() == TOK_RUN)
                return parse_run_block(tok, a);
            return parse_let_transform(tok, a);
        }

        case TOK_CREATE: {
            get_token();
            Stmt *s = new_stmt(STMT_CREATE);
            int cap = MAX_PARAMS;
            s->u.create.vars = arena_alloc(&g_arena, cap * sizeof(s->u.create.vars[0]));
            int i = 0;
            do {
                Token n = get_token();
                if (n.type != TOK_IDENT) lex_error("create 总得给个变量名吧, 编译器小姐没法凭空变出个名字");
                TypeSpec ts = parse_optional_type_suffix();
                if (i >= cap) {
                    int old_cap = cap;
                    cap *= 2;
                    s->u.create.vars = arena_grow(&g_arena, s->u.create.vars,
                        old_cap * sizeof(s->u.create.vars[0]), cap * sizeof(s->u.create.vars[0]));
                }
                s->u.create.vars[i].name = arena_strdup(&g_arena, n.text);
                s->u.create.vars[i].ts = ts;
                i++;
                if (peek_type() == TOK_COMMA) get_token();
            } while (peek_type() != TOK_DOT && peek_type() != TOK_EOF);
            s->u.create.count = i;
            expect(TOK_DOT);
            return s;
        }

        case TOK_KILL: {
            get_token();
            Stmt *s = new_stmt(STMT_KILL);
            Token n = peek_token();
            if (n.type == TOK_DOT) { get_token(); s->u.kill.name = NULL; return s; }
            if (n.type == TOK_MAZ) { get_token(); expect(TOK_DOT); s->u.kill.kill_maz = 1; return s; }
            if (n.type == TOK_IDENT) {
                get_token();
                s->u.kill.name = arena_strdup(&g_arena, n.text);
                s->u.kill.explicit_type = parse_optional_type_suffix();
                expect(TOK_DOT);
                return s;
            }
            expect(TOK_DOT);
            return s;
        }

        case TOK_RETURN: {
            get_token();
            Stmt *s = new_stmt(STMT_RETURN);
            if (peek_type() != TOK_DOT) {
                s->u.ret.value = parse_expression();
            }
            while (peek_type() == TOK_MINUS || peek_type() == TOK_MAZ || peek_type() == TOK_CPP) {
                Token t = get_token();
                if (t.type == TOK_MAZ) s->u.ret.has_maz = 1;
                if (t.type == TOK_CPP) s->u.ret.has_cpp = 1;
            }
            expect(TOK_DOT);
            return s;
        }

        case TOK_REMEMBER:
        case TOK_FORGET:
        case TOK_CLEAN: {
            get_token();
            Token n = get_token();
            if (n.type != TOK_IDENT) lex_error("这条命令得跟个变量名, 编译器小姐在等你的点名");
            Stmt *s = new_stmt(STMT_SIMPLE_CMD);
            s->u.simple.cmd = tok.type;
            s->u.simple.name = arena_strdup(&g_arena, n.text);
            s->u.simple.explicit_type = parse_optional_type_suffix();
            expect(TOK_DOT);
            return s;
        }

        case TOK_OUT: {
            get_token();
            Stmt *s = new_stmt(STMT_OUT);
            parse_io_chain(s, TOK_ARROW_R, 0);
            return s;
        }

        case TOK_READFILE: {
            get_token();
            Stmt *s = new_stmt(STMT_READFILE);
            Token p = get_token();
            if (p.type != TOK_STRING) lex_error("readfile 得给个路径字符串, 编译器小姐又不会读心术");
            s->u.io.arg = arena_strdup(&g_arena, p.text);
            parse_io_chain(s, TOK_ARROW_L, 1);
            return s;
        }

        case TOK_WRITEFILE: {
            get_token();
            Stmt *s = new_stmt(STMT_WRITEFILE);
            Token p = get_token();
            if (p.type != TOK_STRING) lex_error("writefile 得给个路径字符串, 编译器小姐不知道往哪下笔");
            s->u.io.arg = arena_strdup(&g_arena, p.text);
            parse_io_chain(s, TOK_ARROW_R, 0);
            return s;
        }

        case TOK_HTTPS_GET:
        case TOK_HTTPS_POST: {
            int is_post = (tok.type == TOK_HTTPS_POST);
            get_token();
            Stmt *s = new_stmt(is_post ? STMT_HTTPS_POST : STMT_HTTPS_GET);
            Token u = get_token();
            if (u.type != TOK_STRING) lex_error("https_get/https_post 得给个 URL 字符串, 编译器小姐不知道往哪连");
            s->u.io.arg = arena_strdup(&g_arena, u.text);
            parse_io_chain(s, TOK_ARROW_L, 1);
            /* https_* 禁止长链: 一次请求只回填一个 txt 变量 (直译后端原生完成)。
             * 收紧后不再需要 C 回退里的 maz_str_dup 依次赋值那套。 */
            {
                int nvars = 0, bad = 0;
                for (int i = 0; i < s->u.io.count; i++) {
                    IOItem *it = &s->u.io.items[i];
                    if (it->kind != OUT_VAR) { bad = 1; continue; }
                    nvars++;
                    if (it->ts.type != TYPE_TXT) bad = 1;
                }
                if (nvars != 1 || bad)
                    err_at(s->line, s->col, 1087,
                           "https_get/https_post 不支持长链, 只能 <== 一个 name(txt) 变量");
            }
            return s;
        }

        case TOK_GOTO: {
            get_token();
            Token n = get_token();
            if (n.type != TOK_IDENT) lex_error("goto 得指个标签名, 编译器小姐不能让你瞎蹦跶");
            Stmt *s = new_stmt(STMT_GOTO);
            s->u.jump.name = arena_strdup(&g_arena, n.text);
            expect(TOK_DOT);
            return s;
        }

        case TOK_IF: {
            get_token();
            Stmt *s = new_stmt(STMT_IF);
            expect(TOK_LPAREN);
            s->u.iff.cond = parse_expression();
            expect(TOK_RPAREN);
            expect(TOK_LBRACE);
            s->u.iff.body = parse_block();
            expect(TOK_RBRACE);
            /* 处理 else / else if */
            if (peek_type() == TOK_ELSE) {
                get_token();
                if (peek_type() == TOK_IF) {
                    /* else if → 递归解析为 if 语句 */
                    s->u.iff.else_body = parse_statement();
                } else {
                    expect(TOK_LBRACE);
                    s->u.iff.else_body = parse_block();
                    expect(TOK_RBRACE);
                }
            }
            return s;
        }

        case TOK_WHILE: {
            get_token();
            Stmt *s = new_stmt(STMT_WHILE);
            expect(TOK_LPAREN);
            s->u.whil.cond = parse_expression();
            expect(TOK_RPAREN);
            expect(TOK_LBRACE);
            s->u.whil.body = parse_block();
            expect(TOK_RBRACE);
            return s;
        }

        case TOK_FOR: {
            get_token();
            Stmt *s = new_stmt(STMT_FOR);
            expect(TOK_LPAREN);
            Token n = peek_token();
            if (n.type == TOK_IDENT) {
                get_token();
                s->u.forr.init = parse_assignment_or_call_inner(n, 0);
            }
            expect(TOK_COMMA);
            s->u.forr.cond = parse_expression();
            expect(TOK_COMMA);
            Token n2 = peek_token();
            if (n2.type == TOK_IDENT) {
                get_token();
                s->u.forr.step = parse_assignment_or_call_inner(n2, 0);
            }
            expect(TOK_RPAREN);
            expect(TOK_LBRACE);
            s->u.forr.body = parse_block();
            expect(TOK_RBRACE);
            return s;
        }

        case TOK_IN: {
            get_token();
            Stmt *s = new_stmt(STMT_IN);
            parse_io_chain(s, TOK_ARROW_L, 1);
            return s;
        }

        case TOK_MAZ: {
            get_token();
            expect(TOK_DOT);
            return new_stmt(STMT_MAZ);
        }

        case TOK_BREAK: {
            get_token();
            expect(TOK_DOT);
            return new_stmt(STMT_BREAK);
        }

        case TOK_CONTINUE: {
            get_token();
            expect(TOK_DOT);
            return new_stmt(STMT_CONTINUE);
        }

        case TOK_STRUCT: {
            get_token();
            Stmt *s = new_stmt(STMT_STRUCT);
            Token n = get_token();
            if (n.type != TOK_IDENT) lex_error("struct 总得有个名字, 编译器小姐没法给无名氏建模");
            s->u.struct_def.name = arena_strdup(&g_arena, n.text);
            expect(TOK_LBRACE);
            int scap = MAX_PARAMS;
            s->u.struct_def.fields = arena_alloc(&g_arena, scap * sizeof(s->u.struct_def.fields[0]));
            s->u.struct_def.count = 0;
            while (peek_type() != TOK_RBRACE && peek_type() != TOK_EOF) {
                Token fn = get_token();
                if (fn.type != TOK_IDENT) lex_error("struct 字段得有个名字, 编译器小姐记不住无名字段");
                expect(TOK_LPAREN);
                TypeSpec fts = parse_type_specifier();
                expect(TOK_RPAREN);
                if (s->u.struct_def.count >= scap) {
                    int old_cap = scap;
                    scap *= 2;
                    s->u.struct_def.fields = arena_grow(&g_arena, s->u.struct_def.fields,
                        old_cap * sizeof(s->u.struct_def.fields[0]), scap * sizeof(s->u.struct_def.fields[0]));
                }
                s->u.struct_def.fields[s->u.struct_def.count].name = arena_strdup(&g_arena, fn.text);
                s->u.struct_def.fields[s->u.struct_def.count].ts = fts;
                s->u.struct_def.count++;
                expect(TOK_DOT);
            }
            expect(TOK_RBRACE);
            expect(TOK_DOT);
            return s;
        }

        case TOK_INTERRUPT_ATTR: {
            /* #[interrupt] 或 #[interrupt(error_code)] */
            int is_interrupt = 1, has_error_code = 0;
            if (strncmp(tok.text, "interrupt(error_code)", 21) == 0)
                has_error_code = 1;
            /* 消费 #[interrupt] token, 然后读取 function */
            get_token(); /* 消费 TOK_FUNCTION? 或者下一个 token */
            Token nxt = peek_token();
            if (nxt.type != TOK_FUNCTION) {
                /* TOK_INTERRUPT_ATTR 被 consume 了, 下一个应该是 function */
                /* 实际上 get_token() 已经消费了 #[interrupt], 现在 peek 应该是 function */
                /* 不对, 我们已经消费了 tok, 需要重新获取 */
            }
            /* 回退: 重新设计 */
            /* 消费 TOK_INTERRUPT_ATTR, 然后解析 function */
            Token ftok = get_token();
            if (ftok.type != TOK_FUNCTION)
                lex_error("#[interrupt] 只能修饰 function, 编译器小姐看不懂这个用法");
            Stmt *s = new_stmt(STMT_FUNCTION);
            s->u.func.is_interrupt = is_interrupt;
            s->u.func.has_error_code = has_error_code;
            Token n = get_token();
            if (n.type != TOK_IDENT) lex_error("function 总得有个名字, 编译器小姐不能成天喊它'喂'");
            s->u.func.name = arena_strdup(&g_arena, n.text);
            s->u.func.params = arena_alloc(&g_arena, MAX_PARAMS * sizeof(s->u.func.params[0]));
            s->u.func.param_count = 0;
            expect(TOK_LPAREN);
            if (peek_type() != TOK_RPAREN) {
                Token p = get_token();
                if (p.type != TOK_IDENT) lex_error("函数参数得有名字, 编译器小姐记不住'那个谁'");
                s->u.func.params[0].name = arena_strdup(&g_arena, p.text);
                s->u.func.params[0].ts = parse_optional_type_suffix();
                s->u.func.param_count = 1;
                while (peek_type() == TOK_COMMA) {
                    get_token();
                    if (s->u.func.param_count >= MAX_PARAMS) lex_error("参数多得像批发, 编译器小姐数到后面就摆烂了");
                    p = get_token();
                    if (p.type != TOK_IDENT) lex_error("这参数又没名字, 编译器小姐的记性真的不够用");
                    s->u.func.params[s->u.func.param_count].name = arena_strdup(&g_arena, p.text);
                    s->u.func.params[s->u.func.param_count].ts = parse_optional_type_suffix();
                    s->u.func.param_count++;
                }
            }
            expect(TOK_RPAREN);
            s->u.func.ret_type.type = TYPE_INT;
            s->u.func.ret_type.base = TYPE_UNKNOWN;
            if (peek_type() == TOK_ARROW_S) {
                get_token();
                s->u.func.ret_type = parse_type_specifier();
            }
            expect(TOK_LBRACE);
            g_parse_cur_func = s->u.func.name;
            s->u.func.body = parse_block();
            g_parse_cur_func = NULL;
            expect(TOK_RBRACE);
            return s;
        }

        case TOK_ENTRY_DIRECTIVE: {
            /* @entry name */
            get_token(); /* 消费 @entry */
            Token ename = get_token();
            if (ename.type != TOK_IDENT)
                lex_error("@entry 后面得跟个函数名, 编译器小姐需要一个入口");
            Stmt *s = new_stmt(STMT_ENTRY);
            s->u.entry.entry_name = arena_strdup(&g_arena, ename.text);
            return s;
        }

        case TOK_ASM: {
            get_token(); /* 消费 asm */
            int is_volatile = 0;
            if (peek_type() == TOK_VOLATILE) {
                get_token(); is_volatile = 1;
            }
            Stmt *s = new_stmt(STMT_ASM);
            s->u.asm_stmt.is_volatile = is_volatile;
            if (peek_type() == TOK_LPAREN) {
                /* 扩展形式: asm volatile("..." : : "...") */
                get_token();
                Token asm_tok = get_token();
                s->u.asm_stmt.asm_str = arena_strdup(&g_arena, asm_tok.text);
                /* 收集剩余约束字符串 */
                char buf[1024] = "";
                while (peek_type() != TOK_RPAREN && peek_type() != TOK_DOT && peek_type() != TOK_EOF) {
                    Token t = get_token();
                    if (t.type == TOK_STRING) {
                        if (buf[0]) strcat(buf, " ");
                        strcat(buf, t.text);
                    } else if (t.type == TOK_COLON) {
                        if (buf[0]) strcat(buf, " ");
                        strcat(buf, ":");
                    } else {
                        if (buf[0]) strcat(buf, " ");
                        strncat(buf, t.text, sizeof(buf) - strlen(buf) - 1);
                    }
                }
                s->u.asm_stmt.constraints = arena_strdup(&g_arena, buf);
                if (peek_type() == TOK_RPAREN) get_token();
            } else {
                /* 简单形式: asm { "..." } */
                expect(TOK_LBRACE);
                char buf[2048] = "";
                while (peek_type() != TOK_RBRACE && peek_type() != TOK_EOF) {
                    Token t = get_token();
                    if (t.type == TOK_STRING) {
                        if (buf[0]) strcat(buf, "\n");
                        strcat(buf, t.text);
                    }
                }
                expect(TOK_RBRACE);
                s->u.asm_stmt.asm_str = arena_strdup(&g_arena, buf);
            }
            expect(TOK_DOT);
            return s;
        }

        case TOK_STATIC_VAR: {
            get_token(); /* 消费 static */
            Token vname = get_token();
            if (vname.type != TOK_IDENT)
                lex_error("static 后面得跟个变量名, 编译器小姐需要一个名字");
            Stmt *s = new_stmt(STMT_STATIC_VAR);
            s->u.static_var.name = arena_strdup(&g_arena, vname.text);
            s->u.static_var.ts = parse_optional_type_suffix();
            if (s->u.static_var.ts.type == TYPE_UNKNOWN)
                s->u.static_var.ts.type = TYPE_INT;
            if (peek_type() == TOK_ARROW_L) {
                get_token(); /* 消费 <== */
                Token val = get_token();
                if (val.type == TOK_NUMBER) {
                    Expr *e = new_expr(EXPR_NUMBER);
                    e->u.num.is_int = (strchr(val.text, '.') == NULL);
                    if (e->u.num.is_int) e->u.num.ival = parse_number_val(val.text);
                    else e->u.num.dval = atof(val.text);
                    e->value_type = e->u.num.is_int ? TYPE_INT : TYPE_DOUBLE;
                    s->u.static_var.init = e;
                } else {
                    s->u.static_var.init = parse_expression();
                }
            } else {
                s->u.static_var.init = NULL; /* 零初始化 */
            }
            expect(TOK_DOT);
            return s;
        }

        /* 原子操作 */
        case TOK_ATOMIC_ADD:
        case TOK_ATOMIC_CMPXCHG:
        case TOK_ATOMIC_XCHG: {
            TokenType op = tok.type;
            get_token();
            expect(TOK_LPAREN);
            Expr *ptr = parse_expression();
            expect(TOK_COMMA);
            Expr *val = parse_expression();
            Expr *cmp = NULL;
            if (op == TOK_ATOMIC_CMPXCHG) {
                expect(TOK_COMMA);
                cmp = parse_expression();
            }
            expect(TOK_RPAREN);
            Stmt *s = new_stmt(STMT_ATOMIC);
            if (op == TOK_ATOMIC_ADD) s->u.atomic.op = "add";
            else if (op == TOK_ATOMIC_CMPXCHG) s->u.atomic.op = "cmpxchg";
            else s->u.atomic.op = "xchg";
            s->u.atomic.ptr = ptr;
            s->u.atomic.val = val;
            s->u.atomic.cmp = cmp;
            expect(TOK_DOT);
            return s;
        }

        /* 内存屏障 */
        case TOK_MB:
        case TOK_RMB:
        case TOK_WMB: {
            get_token();
            Stmt *s = new_stmt(STMT_MEMBAR);
            if (tok.type == TOK_MB) s->u.membar.kind = "mb";
            else if (tok.type == TOK_RMB) s->u.membar.kind = "rmb";
            else s->u.membar.kind = "wmb";
            expect(TOK_DOT);
            return s;
        }

        /* CPU 状态寄存器读写 */
        case TOK_READ_CR0:
        case TOK_READ_CR2:
        case TOK_READ_CR3:
        case TOK_READ_CR4: {
            get_token();
            Stmt *s = new_stmt(STMT_CPU_REG);
            if (tok.type == TOK_READ_CR0) s->u.cpu_reg.reg = "cr0";
            else if (tok.type == TOK_READ_CR2) s->u.cpu_reg.reg = "cr2";
            else if (tok.type == TOK_READ_CR3) s->u.cpu_reg.reg = "cr3";
            else s->u.cpu_reg.reg = "cr4";
            s->u.cpu_reg.val = NULL;
            expect(TOK_LPAREN);
            expect(TOK_RPAREN);
            expect(TOK_DOT);
            return s;
        }
        case TOK_WRITE_CR0:
        case TOK_WRITE_CR2:
        case TOK_WRITE_CR3:
        case TOK_WRITE_CR4: {
            get_token();
            expect(TOK_LPAREN);
            Expr *val = parse_expression();
            expect(TOK_RPAREN);
            Stmt *s = new_stmt(STMT_CPU_REG);
            if (tok.type == TOK_WRITE_CR0) s->u.cpu_reg.reg = "cr0";
            else if (tok.type == TOK_WRITE_CR2) s->u.cpu_reg.reg = "cr2";
            else if (tok.type == TOK_WRITE_CR3) s->u.cpu_reg.reg = "cr3";
            else s->u.cpu_reg.reg = "cr4";
            s->u.cpu_reg.val = val;
            expect(TOK_DOT);
            return s;
        }
        case TOK_RDMSR: {
            get_token();
            expect(TOK_LPAREN);
            Expr *msr = parse_expression();
            expect(TOK_RPAREN);
            Stmt *s = new_stmt(STMT_CPU_REG);
            s->u.cpu_reg.reg = "msr";
            s->u.cpu_reg.val = msr;
            expect(TOK_DOT);
            return s;
        }
        case TOK_WRMSR: {
            get_token();
            expect(TOK_LPAREN);
            Expr *msr = parse_expression();
            expect(TOK_COMMA);
            Expr *val = parse_expression();
            expect(TOK_RPAREN);
            Stmt *s = new_stmt(STMT_CPU_REG);
            s->u.cpu_reg.reg = "msr_val";
            s->u.cpu_reg.val = msr;
            s->u.atomic.ptr = val; /* 借用 atomic.ptr 存储第二个参数 */
            expect(TOK_DOT);
            return s;
        }

        /* 调试支持 */
        case TOK_MAZ_PUTCHAR: {
            get_token();
            expect(TOK_LPAREN);
            Expr *ch = parse_expression();
            expect(TOK_RPAREN);
            Stmt *s = new_stmt(STMT_DEBUG_OUT);
            s->u.debug_out.val = ch;
            s->u.debug_out.port = 0x3F8; /* COM1 */
            expect(TOK_DOT);
            return s;
        }

        /* 多核 SMP spinlock */
        case TOK_SPINLOCK: {
            /* create mylock(spinlock). */
            get_token();
            Stmt *s = new_stmt(STMT_SPINLOCK);
            s->u.spinlock.op = "create";
            expect(TOK_DOT);
            return s;
        }
        case TOK_SPIN_LOCK: {
            get_token();
            expect(TOK_LPAREN);
            Expr *lock_var = parse_expression();
            expect(TOK_RPAREN);
            Stmt *s = new_stmt(STMT_SPINLOCK);
            s->u.spinlock.op = "lock";
            s->u.spinlock.lock_var = lock_var;
            expect(TOK_DOT);
            return s;
        }
        /* ========== 内存管理: Arena ========== */
        case TOK_ARENA: {
            get_token(); /* 消费 arena */
            Token aname = get_token();
            if (aname.type != TOK_IDENT)
                lex_error("arena 总得有个名字, 编译器小姐需要一个区域名");
            Stmt *s = new_stmt(STMT_ARENA_CREATE);
            s->u.arena_create.name = arena_strdup(&g_arena, aname.text);
            s->u.arena_create.size = 65536; /* 默认 64KB */
            if (peek_type() == TOK_LPAREN) {
                get_token();
                Token num_tok = get_token();
                s->u.arena_create.size = (int)parse_number_val(num_tok.text);
                expect(TOK_RPAREN);
            }
            expect(TOK_DOT);
            return s;
        }

        case TOK_ARENA_ALLOC: {
            get_token(); /* 消费 arena_alloc */
            expect(TOK_LPAREN);
            Token aname = get_token();
            if (aname.type != TOK_IDENT)
                lex_error("arena_alloc 需要 arena 名称");
            expect(TOK_COMMA);
            Expr *size_expr = parse_expression();  /* size 真正交给后端, 不再丢弃 */
            expect(TOK_RPAREN);
            Stmt *s = new_stmt(STMT_ARENA_ALLOC);
            s->u.arena_alloc.arena_name = arena_strdup(&g_arena, aname.text);
            s->u.arena_alloc.size_expr = size_expr;
            s->u.arena_alloc.ts.type = TYPE_UNKNOWN;
            /* 每次分配生成唯一变量名, 避免多次 arena_alloc 撞同一个 _arena_tmp */
            char vbuf[256];
            snprintf(vbuf, sizeof(vbuf), "_arena_%s_%d", aname.text, s->line);
            s->u.arena_alloc.var_name = arena_strdup(&g_arena, vbuf);
            if (peek_type() == TOK_DOT) get_token();  /* 句号可写可不写 */
            return s;
        }

        case TOK_ARENA_FREE: {
            get_token(); /* 消费 arena_free */
            expect(TOK_LPAREN);
            Token aname = get_token();
            if (aname.type != TOK_IDENT)
                lex_error("arena_free 需要 arena 名称");
            expect(TOK_RPAREN);
            Stmt *s = new_stmt(STMT_ARENA_FREE);
            s->u.arena_free.name = arena_strdup(&g_arena, aname.text);
            expect(TOK_DOT);
            return s;
        }

        /* ========== Borrow Checker ========== */
        case TOK_BORROW: {
            get_token(); /* 消费 borrow */
            expect(TOK_LPAREN);
            Token vname = get_token();
            if (vname.type != TOK_IDENT)
                lex_error("borrow 需要变量名");
            expect(TOK_RPAREN);
            Stmt *s = new_stmt(STMT_BORROW);
            s->u.borrow.var_name = arena_strdup(&g_arena, vname.text);
            s->u.borrow.is_mut = 0;
            expect(TOK_DOT);
            return s;
        }

        case TOK_BORROW_MUT: {
            get_token(); /* 消费 borrow_mut */
            expect(TOK_LPAREN);
            Token vname = get_token();
            if (vname.type != TOK_IDENT)
                lex_error("borrow_mut 需要变量名");
            expect(TOK_RPAREN);
            Stmt *s = new_stmt(STMT_BORROW_MUT);
            s->u.borrow.var_name = arena_strdup(&g_arena, vname.text);
            s->u.borrow.is_mut = 1;
            expect(TOK_DOT);
            return s;
        }

        case TOK_DROP: {
            get_token(); /* 消费 drop */
            expect(TOK_LPAREN);
            Token vname = get_token();
            if (vname.type != TOK_IDENT)
                lex_error("drop 需要变量名");
            expect(TOK_RPAREN);
            Stmt *s = new_stmt(STMT_DROP);
            s->u.drop.var_name = arena_strdup(&g_arena, vname.text);
            expect(TOK_DOT);
            return s;
        }

        case TOK_SPIN_UNLOCK: {
            get_token();
            expect(TOK_LPAREN);
            Expr *lock_var = parse_expression();
            expect(TOK_RPAREN);
            Stmt *s = new_stmt(STMT_SPINLOCK);
            s->u.spinlock.op = "unlock";
            s->u.spinlock.lock_var = lock_var;
            expect(TOK_DOT);
            return s;
        }

        /* ========== 模块系统: import ========== */
        case TOK_IMPORT: {
            get_token(); /* 消费 import */
            Token path_tok = get_token();
            if (path_tok.type != TOK_STRING)
                lex_error("import 需要一个字符串路径, 如 import \"std/io.txt\"");
            if (peek_type() != TOK_AS)
                lex_error("import 需要 as 别名, 如 import \"std/io.txt\" as io");
            get_token(); /* 消费 as */
            Token alias_tok = get_token();
            if (alias_tok.type != TOK_IDENT)
                lex_error("as 后面需要模块别名, 如 import \"std/io.txt\" as io");
            expect(TOK_DOT);

            /* 检查是否已导入 */
            for (int i = 0; i < g_module_count; i++) {
                if (strcmp(g_modules[i].alias, alias_tok.text) == 0) {
                    Stmt *s = new_stmt(STMT_IMPORT);
                    s->u.import.path = arena_strdup(&g_arena, path_tok.text);
                    s->u.import.alias = arena_strdup(&g_arena, alias_tok.text);
                    return s;
                }
            }

            /* 循环依赖检测: 检查当前模块是否已在导入链中 */
            for (int i = 0; i < g_import_chain_depth; i++) {
                if (strcmp(g_import_chain[i], path_tok.text) == 0) {
                    err_at(tok.line, tok.col, 1051,
                        "检测到循环依赖: %s 已在导入链里绕圈, 编译器小姐拒绝陪跑", path_tok.text);
                    Stmt *s = new_stmt(STMT_IMPORT);
                    s->u.import.path = arena_strdup(&g_arena, path_tok.text);
                    s->u.import.alias = arena_strdup(&g_arena, alias_tok.text);
                    return s;
                }
            }

            /* 解析模块路径 */
            char *msrc = module_resolve_path(path_tok.text);
            if (!msrc) {
                err_at(tok.line, tok.col, 1052,
                    "找不到模块 '%s', 翻遍了抽屉也没找到", path_tok.text);
                Stmt *s = new_stmt(STMT_IMPORT);
                s->u.import.path = arena_strdup(&g_arena, path_tok.text);
                s->u.import.alias = arena_strdup(&g_arena, alias_tok.text);
                return s;
            }

            /* 保存当前词法分析器状态 */
            Lexer saved_lex = g_lex;

            /* 推入导入链 (循环依赖检测) */
            if (g_import_chain_depth < MAX_IMPORT_CHAIN) {
                g_import_chain[g_import_chain_depth++] = path_tok.text;
            }

            /* 初始化模块词法分析器 */
            memset(&g_lex, 0, sizeof(g_lex));
            g_lex.src = msrc;
            g_lex.size = g_last_module_size;
            g_lex.line = 1; g_lex.col = 0;
            g_lex.col = 0;

            /* 解析模块 AST */
            Stmt *mprog = parse_program();

            /* 恢复词法分析器 */
            g_lex = saved_lex;

            /* 弹出导入链 */
            g_import_chain_depth--;

            /* 对模块中所有符号添加前缀，同时注册到导出表 */
            for (Stmt *ms = mprog; ms; ms = ms->next) {
                module_prefix_symbols(ms, alias_tok.text);
                module_prefix_exprs_in_stmt(ms, alias_tok.text);
            }

            /* 注册模块 */
            if (g_module_count < MAX_MODULES) {
                g_modules[g_module_count].alias = arena_strdup(&g_arena, alias_tok.text);
                g_modules[g_module_count].path = arena_strdup(&g_arena, path_tok.text);
                g_modules[g_module_count].src = msrc;
                g_modules[g_module_count].src_size = g_last_module_size;
                g_modules[g_module_count].imported = 1;
                g_module_count++;
            }

            /* 创建 import 语句, 携带模块 AST */
            Stmt *s = new_stmt(STMT_IMPORT);
            s->u.import.path = arena_strdup(&g_arena, path_tok.text);
            s->u.import.alias = arena_strdup(&g_arena, alias_tok.text);
            s->next = mprog;
            return s;
        }

        /* ========== 模块系统: pub ========== */
        case TOK_PUB: {
            get_token(); /* 消费 pub */
            TokenType next = peek_type();
            if (next == TOK_FUNCTION) {
                Stmt *s = parse_statement();
                if (s && s->type == STMT_FUNCTION) {
                    s->u.func.is_pub = 1;
                }
                return s;
            } else if (next == TOK_STRUCT) {
                Stmt *s = parse_statement();
                return s;
            } else if (next == TOK_STATIC_VAR) {
                Stmt *s = parse_statement();
                return s;
            } else {
                lex_error("pub 只能修饰 function / struct / static 变量");
            }
            break;
        }

        /* ========== 模块系统: use ========== */
        case TOK_USE: {
            get_token(); /* 消费 use */
            /* 语法: use alias::name. */
            Token alias_tok = get_token();
            if (alias_tok.type != TOK_IDENT)
                lex_error("use 后面需要模块别名, 如 use io::print.");
            if (peek_type() != TOK_NAMESPACE)
                lex_error("use 需要 :: 运算符, 如 use io::print.");
            get_token(); /* 消费 :: */
            Token name_tok = get_token();
            if (name_tok.type != TOK_IDENT)
                lex_error("use 需要符号名, 如 use io::print.");
            expect(TOK_DOT);

            /* 解析命名空间 */
            char *resolved = namespace_resolve(alias_tok.text, name_tok.text);
            /* 注册别名 */
            namespace_add_alias(name_tok.text, resolved);

            Stmt *s = new_stmt(STMT_USE);
            s->u.use_sym.alias = arena_strdup(&g_arena, name_tok.text);
            s->u.use_sym.name = arena_strdup(&g_arena, name_tok.text);
            s->u.use_sym.resolved = resolved;
            return s;
        }

        /* ========== 错误处理: try/catch ========== */
        case TOK_TRY: {
            get_token(); /* 消费 try */
            expect(TOK_LBRACE);
            Stmt *body = parse_block();
            expect(TOK_RBRACE);
            Stmt *s = new_stmt(STMT_TRY);
            s->u.try_stmt.body = body;
            s->u.try_stmt.catch_body = NULL;
            s->u.try_stmt.err_var = NULL;
            if (peek_type() == TOK_CATCH) {
                get_token(); /* 消费 catch */
                if (peek_type() == TOK_LPAREN) {
                    get_token();
                    Token err = get_token();
                    if (err.type != TOK_IDENT)
                        lex_error("catch 需要错误变量名, 如 catch(err)");
                    s->u.try_stmt.err_var = arena_strdup(&g_arena, err.text);
                    expect(TOK_RPAREN);
                }
                expect(TOK_LBRACE);
                s->u.try_stmt.catch_body = parse_block();
                expect(TOK_RBRACE);
            }
            return s;
        }

        /* ========== FFI: extern ========== */
        case TOK_EXTERN: {
            get_token(); /* 消费 extern */
            /* 读取 ABI: "C" */
            Token abi_tok = get_token();
            char *abi = "C";
            if (abi_tok.type == TOK_STRING)
                abi = arena_strdup(&g_arena, abi_tok.text);
            else
                lex_error("extern 需要 ABI 字符串, 如 extern \"C\"");
            if (strcmp(abi, "C") != 0)
                err_at(tok.line, tok.col, 1060,
                    "extern 目前只实现 \"C\" ABI, '%s' 还没接通 (别让编译器小姐假装懂)", abi);
            /* 读取 function */
            if (peek_type() != TOK_FUNCTION)
                lex_error("extern 后面需要 function, 编译器小姐需要一个函数声明");
            get_token(); /* 消费 function */
            Token name_tok = get_token();
            if (name_tok.type != TOK_IDENT)
                lex_error("extern function 需要函数名");
            Stmt *s = new_stmt(STMT_EXTERN);
            s->u.extern_func.abi = abi;
            s->u.extern_func.name = arena_strdup(&g_arena, name_tok.text);
            s->u.extern_func.params = arena_alloc(&g_arena, MAX_PARAMS * sizeof(s->u.extern_func.params[0]));
            s->u.extern_func.param_count = 0;
            /* 参数支持三种写法: name(type) / 单独的类型 (如 puts(txt)) / 单独的名字 */
            expect(TOK_LPAREN);
            if (peek_type() != TOK_RPAREN) {
                Token p = get_token();
                TypeSpec pts = {0};
                pts.type = TYPE_UNKNOWN;
                char *pname = NULL;
                VarType kt = keyword_to_type(p.type);
                if (kt != TYPE_UNKNOWN) {
                    /* 无名类型参数: 自动补一个形参名给 C 声明用 */
                    pts.type = kt;
                    char nb[32];
                    snprintf(nb, sizeof(nb), "_maz_arg0");
                    pname = arena_strdup(&g_arena, nb);
                } else if (p.type == TOK_IDENT) {
                    pname = arena_strdup(&g_arena, p.text);
                    pts = parse_optional_type_suffix();
                    if (pts.type == TYPE_UNKNOWN) pts.type = TYPE_INT;
                } else {
                    lex_error("extern 参数需要名字或类型, 如 n(int) 或 txt");
                    pname = arena_strdup(&g_arena, "_maz_arg0");
                    pts.type = TYPE_INT;
                }
                s->u.extern_func.params[0].name = pname;
                s->u.extern_func.params[0].ts = pts;
                s->u.extern_func.param_count = 1;
                while (peek_type() == TOK_COMMA) {
                    get_token();
                    p = get_token();
                    pts.type = TYPE_UNKNOWN;
                    kt = keyword_to_type(p.type);
                    if (kt != TYPE_UNKNOWN) {
                        pts.type = kt;
                        char nb[32];
                        snprintf(nb, sizeof(nb), "_maz_arg%d", s->u.extern_func.param_count);
                        pname = arena_strdup(&g_arena, nb);
                    } else if (p.type == TOK_IDENT) {
                        pname = arena_strdup(&g_arena, p.text);
                        pts = parse_optional_type_suffix();
                        if (pts.type == TYPE_UNKNOWN) pts.type = TYPE_INT;
                    } else {
                        lex_error("extern 参数需要名字或类型, 如 n(int) 或 txt");
                        char nb[32];
                        snprintf(nb, sizeof(nb), "_maz_arg%d", s->u.extern_func.param_count);
                        pname = arena_strdup(&g_arena, nb);
                        pts.type = TYPE_INT;
                    }
                    if (s->u.extern_func.param_count >= MAX_PARAMS)
                        lex_error("extern 参数超过 16 个了, 编译器小姐的名片只印得下这么多");
                    s->u.extern_func.params[s->u.extern_func.param_count].name = pname;
                    s->u.extern_func.params[s->u.extern_func.param_count].ts = pts;
                    s->u.extern_func.param_count++;
                }
            }
            expect(TOK_RPAREN);
            s->u.extern_func.ret_type.type = TYPE_INT;
            if (peek_type() == TOK_ARROW_S) {
                get_token();
                s->u.extern_func.ret_type = parse_type_specifier();
            }
            expect(TOK_DOT);
            return s;
        }

        case TOK_FUNCTION: {
            get_token();
            Stmt *s = new_stmt(STMT_FUNCTION);
            Token n = get_token();
            if (n.type != TOK_IDENT) lex_error("function 总得有个名字, 编译器小姐不能成天喊它'喂'");
            s->u.func.name = arena_strdup(&g_arena, n.text);
            s->u.func.params = arena_alloc(&g_arena, MAX_PARAMS * sizeof(s->u.func.params[0]));
            s->u.func.param_count = 0;
            expect(TOK_LPAREN);
            if (peek_type() != TOK_RPAREN) {
                Token p = get_token();
                if (p.type != TOK_IDENT) lex_error("函数参数得有名字, 编译器小姐记不住'那个谁'");
                s->u.func.params[0].name = arena_strdup(&g_arena, p.text);
                s->u.func.params[0].ts = parse_optional_type_suffix();
                s->u.func.param_count = 1;
                while (peek_type() == TOK_COMMA) {
                    get_token();
                    if (s->u.func.param_count >= MAX_PARAMS) lex_error("参数多得像批发, 编译器小姐数到后面就摆烂了");
                    p = get_token();
                    if (p.type != TOK_IDENT) lex_error("这参数又没名字, 编译器小姐的记性真的不够用");
                    s->u.func.params[s->u.func.param_count].name = arena_strdup(&g_arena, p.text);
                    s->u.func.params[s->u.func.param_count].ts = parse_optional_type_suffix();
                    s->u.func.param_count++;
                }
            }
            expect(TOK_RPAREN);
            s->u.func.ret_type.type = TYPE_INT;
            s->u.func.ret_type.base = TYPE_UNKNOWN;
            if (peek_type() == TOK_ARROW_S) {
                get_token();
                s->u.func.ret_type = parse_type_specifier();
            }
            expect(TOK_LBRACE);
            g_parse_cur_func = s->u.func.name;
            s->u.func.body = parse_block();
            g_parse_cur_func = NULL;
            expect(TOK_RBRACE);
            return s;
        }

        case TOK_MAIN: {
            get_token();
            Stmt *s = new_stmt(STMT_MAIN);
            expect(TOK_LBRACE);
            g_parse_cur_func = "__main__";
            s->u.mainn.body = parse_block();
            g_parse_cur_func = NULL;
            expect(TOK_RBRACE);
            return s;
        }

        case TOK_IDENT: {
            get_token();
            /* 命名空间解析: alias::name */
            if (peek_type() == TOK_NAMESPACE) {
                get_token(); /* 消费 :: */
                Token member = get_token();
                if (member.type != TOK_IDENT)
                    lex_error(":: 后面需要标识符, 编译器小姐看不懂这个");
                char *resolved = namespace_resolve(tok.text, member.text);
                /* 构造新的 name_tok, 用解析后的名字替换 */
                tok.text[0] = '\0';
                strncpy(tok.text, resolved, MAX_TOKEN_LEN - 1);
                tok.text[MAX_TOKEN_LEN - 1] = '\0';
            }
            /* 函数调用语句 / 列表方法调用 / 赋值 */
            if (peek_type() == TOK_LPAREN) {
                /* 检查是否为类型后缀 (int) (double) 等, 而非函数调用 */
                SrcState saved = save_src_state();
                get_token(); /* consume '(' */
                Token next = get_token();
                restore_src_state(saved);
                if (next.type == TOK_INT || next.type == TOK_LONG_LONG ||
                    next.type == TOK_DOUBLE || next.type == TOK_CHAR ||
                    next.type == TOK_TXT ||
                    next.type == TOK_BOX ||
                    next.type == TOK_U8 || next.type == TOK_U16 ||
                    next.type == TOK_U32 || next.type == TOK_U64 ||
                    next.type == TOK_S8 || next.type == TOK_S16 ||
                    next.type == TOK_S32 || next.type == TOK_S64) {
                    /* 类型后缀: 走赋值路径 */
                    return parse_assignment_or_call(tok);
                }
                Expr *e = new_expr(EXPR_IDENT);
                e->u.ident.name = arena_strdup(&g_arena, tok.text);
                get_token();
                Expr **args = arena_alloc(&g_arena, MAX_PARAMS * sizeof(Expr*));
                int argc = 0;
                if (peek_type() != TOK_RPAREN) {
                    args[argc++] = parse_expression();
                    while (peek_type() == TOK_COMMA) {
                        get_token();
                        if (argc >= MAX_PARAMS) lex_error("实参一个接一个, 编译器小姐的手已经抱不下了");
                        args[argc++] = parse_expression();
                    }
                }
                expect(TOK_RPAREN);
                Expr *call = new_expr(EXPR_CALL);
                call->u.call.name = e->u.ident.name;
                call->u.call.args = args;
                call->u.call.argc = argc;
                Stmt *s = new_stmt(STMT_EXPR);
                s->u.expr.expr = call;
                expect(TOK_DOT);
                return s;
            }
            if (peek_type() == TOK_DOT) {
                /* 可能是 list.method() */
                SrcState saved = save_src_state();
                get_token();
                Token member = get_token();
                if (member.type == TOK_IDENT && peek_type() == TOK_LPAREN) {
                    get_token();
                    Expr **args = arena_alloc(&g_arena, MAX_PARAMS * sizeof(Expr*));
                    int argc = 0;
                    if (peek_type() != TOK_RPAREN) {
                        args[argc++] = parse_expression();
                        while (peek_type() == TOK_COMMA) {
                            get_token();
                            if (argc >= MAX_PARAMS) lex_error("实参还在加? 编译器小姐真的要被你压垮了");
                            args[argc++] = parse_expression();
                        }
                    }
                    expect(TOK_RPAREN);
                    expect(TOK_DOT);
                    /* 构造方法调用表达式: __maz_method_<member>(list, args...) */
                    char mname[128];
                    snprintf(mname, sizeof(mname), "__maz_method_%s", member.text);
                    Expr *call = new_expr(EXPR_CALL);
                    call->u.call.name = arena_strdup(&g_arena, mname);
                    call->u.call.args = arena_alloc(&g_arena, (MAX_PARAMS + 1) * sizeof(Expr*));
                    Expr *list = new_expr(EXPR_IDENT);
                    list->u.ident.name = arena_strdup(&g_arena, tok.text);
                    call->u.call.args[0] = list;
                    for (int i = 0; i < argc; i++) call->u.call.args[i + 1] = args[i];
                    call->u.call.argc = argc + 1;
                    Stmt *s = new_stmt(STMT_EXPR);
                    s->u.expr.expr = call;
                    return s;
                } else {
                    restore_src_state(saved);
                }
            }
            Stmt *s = parse_assignment_or_call(tok);
            return s;
        }

        case TOK_MUL: {
            /* 解引用赋值: *ptr = value. 或 *(type)(addr+offset) = value. */
            get_token();
            VarType explicit_base = TYPE_UNKNOWN;
            /* 支持类型标注: *(type) */
            if (peek_type() == TOK_LPAREN) {
                SrcState saved = save_src_state();
                get_token(); /* consume '(' */
                Token next = peek_token();
                VarType bt = keyword_to_type(next.type);
                if (bt == TYPE_UNKNOWN) bt = string_to_type(next.text);
                if (bt != TYPE_UNKNOWN) {
                    TypeSpec ts = parse_type_specifier();
                    expect(TOK_RPAREN);
                    explicit_base = ts.base;
                } else {
                    restore_src_state(saved);
                }
            }
            Expr *ptr = parse_expression();
            expect(TOK_ARROW_L);   /* 解引用赋值强制 <== */
            Expr *val = parse_expression();
            Stmt *s = new_stmt(STMT_DEREF_ASSIGN);
            s->u.deref_assign.ptr = ptr;
            s->u.deref_assign.value = val;
            s->u.deref_assign.explicit_base = explicit_base;
            expect(TOK_DOT);
            return s;
        }

        case TOK_GENERIC:
            /* 泛型只有枚举/关键字表, 尚无实现: 明确报错一次, 不再连环 E1001 → E0001 */
            err_at(tok.line, tok.col, 1016,
                "generic 泛型还在规划中 (尚未实现), 编译器小姐拒绝假装看得懂");
            skip_bad_statement();
            return NULL;
        default:
            lex_error("这句 %s 实在太抽象, 编译器小姐选择躺平认嘲", tok.text);
            skip_bad_statement();
            return NULL;
    }
    return NULL;
}

static Stmt *parse_block(void) {
    Stmt head = {0};
    Stmt *tail = &head;
    while (peek_type() != TOK_RBRACE && peek_type() != TOK_EOF) {
        Stmt *s = parse_statement();
        if (s) { tail->next = s; tail = s; }
    }
    Stmt *block = new_stmt(STMT_BLOCK);
    block->u.block.body = head.next;
    return block;
}

/* 前向声明 */
static Stmt *parse_program(void);
static void module_prefix_symbols(Stmt *prog, const char *prefix);
static void module_prefix_expr(Expr *e, const char *prefix);
static void module_prefix_exprs_in_stmt(Stmt *s, const char *prefix);
static char *read_file(const char *path, long *size_out);
static int path_is_safe(const char *path);

/* 模块系统: 按搜索路径查找模块文件 */
static char *module_resolve_path(const char *path) {
    long size;
    char *src = read_file(path, &size);
    if (src) {
        g_last_module_size = size;
        return src;
    }
    for (int i = 0; g_module_search_paths[i]; i++) {
        char full[512];
        snprintf(full, sizeof(full), "%s%s", g_module_search_paths[i], path);
        src = read_file(full, &size);
        if (src) { g_last_module_size = size; return src; }
    }
    for (int i = 0; g_module_search_paths[i]; i++) {
        char full[512];
        snprintf(full, sizeof(full), "%s%s.txt", g_module_search_paths[i], path);
        src = read_file(full, &size);
        if (src) { g_last_module_size = size; return src; }
    }
    for (int i = 0; g_module_search_paths[i]; i++) {
        char full[512];
        snprintf(full, sizeof(full), "%s%s.mz", g_module_search_paths[i], path);
        src = read_file(full, &size);
        if (src) { g_last_module_size = size; return src; }
    }
    return NULL;
}

/* 模块系统: 给 AST 中所有符号添加模块前缀 */
static void module_prefix_symbols(Stmt *prog, const char *prefix) {
    if (!prog) return;
    char prefixed[256];
    for (Stmt *s = prog; s; s = s->next) {
        switch (s->type) {
        case STMT_FUNCTION:
            if (s->u.func.is_pub) {
                /* pub 函数: 使用别名直接作为前缀 (如 print → io_print) */
                /* 注册到导出表 */
                namespace_register_export(prefix, s->u.func.name, NULL, 1);
                snprintf(prefixed, sizeof(prefixed), "%s_%s", prefix, s->u.func.name);
                s->u.func.name = arena_strdup(&g_arena, prefixed);
                module_prefix_symbols(s->u.func.body, prefix);
                module_prefix_exprs_in_stmt(s->u.func.body, prefix);
            } else {
                /* 私有函数: 双下划线前缀 (如 internal → __io_internal) */
                namespace_register_export(prefix, s->u.func.name, NULL, 0);
                snprintf(prefixed, sizeof(prefixed), "__%s_%s", prefix, s->u.func.name);
                s->u.func.name = arena_strdup(&g_arena, prefixed);
                module_prefix_symbols(s->u.func.body, prefix);
                module_prefix_exprs_in_stmt(s->u.func.body, prefix);
            }
            break;
        case STMT_STATIC_VAR:
            snprintf(prefixed, sizeof(prefixed), "__%s_%s", prefix, s->u.static_var.name);
            s->u.static_var.name = arena_strdup(&g_arena, prefixed);
            break;
        case STMT_STRUCT:
            snprintf(prefixed, sizeof(prefixed), "__%s_%s", prefix, s->u.struct_def.name);
            s->u.struct_def.name = arena_strdup(&g_arena, prefixed);
            break;
        case STMT_BLOCK:
            module_prefix_symbols(s->u.block.body, prefix);
            break;
        case STMT_RUN_BLOCK:
            /* P1: 外部运行时通道块内的表达式同样要加模块前缀 */
            module_prefix_symbols(s->u.run_block.body, prefix);
            break;        case STMT_LET_TRANSFORM: break;  /* §8: 槽名已由 create 登记, 无需前缀改写 */
        case STMT_IF:
            module_prefix_symbols(s->u.iff.body, prefix);
            module_prefix_symbols(s->u.iff.else_body, prefix);
            break;
        case STMT_WHILE:
            module_prefix_symbols(s->u.whil.body, prefix);
            break;
        case STMT_FOR:
            module_prefix_symbols(s->u.forr.body, prefix);
            break;
        default:
            break;
        }
    }
}

/* 模块系统: 给表达式中的函数调用添加前缀 */
static void module_prefix_expr(Expr *e, const char *prefix) {
    if (!e) return;
    char prefixed[256];
    switch (e->type) {
    case EXPR_CALL: {
        /* 通过导出表检查是否为 pub 函数 */
        int is_pub = 0;
        for (int i = 0; i < g_export_count; i++) {
            if (strcmp(g_exports[i].module_alias, prefix) == 0 &&
                strcmp(g_exports[i].name, e->u.call.name) == 0) {
                is_pub = g_exports[i].is_pub;
                break;
            }
        }
        if (is_pub)
            snprintf(prefixed, sizeof(prefixed), "%s_%s", prefix, e->u.call.name);
        else
            snprintf(prefixed, sizeof(prefixed), "__%s_%s", prefix, e->u.call.name);
        e->u.call.name = arena_strdup(&g_arena, prefixed);
        for (int i = 0; i < e->u.call.argc; i++)
            module_prefix_expr(e->u.call.args[i], prefix);
        break;
    }
    case EXPR_BINARY:
        module_prefix_expr(e->u.binary.left, prefix);
        module_prefix_expr(e->u.binary.right, prefix);
        break;
    case EXPR_UNARY:
        module_prefix_expr(e->u.unary.operand, prefix);
        break;
    case EXPR_INDEX:
        module_prefix_expr(e->u.index.base, prefix);
        module_prefix_expr(e->u.index.index, prefix);
        break;
    case EXPR_FIELD:
        module_prefix_expr(e->u.field.base, prefix);
        break;
    case EXPR_TRY_MARK:
        module_prefix_expr(e->u.try_mark.expr, prefix);
        break;
    case EXPR_ARENA_ALLOC:
        module_prefix_expr(e->u.arena_alloc.size_expr, prefix);
        break;
    default:
        break;
    }
}

/* 递归处理语句中的表达式 */
static void module_prefix_exprs_in_stmt(Stmt *s, const char *prefix) {
    if (!s) return;
    switch (s->type) {
    case STMT_ASSIGN:
        module_prefix_expr(s->u.assign.value, prefix);
        break;
    case STMT_OUT:
        for (int i = 0; i < s->u.io.count; i++)
            if (s->u.io.items[i].expr)
                module_prefix_expr(s->u.io.items[i].expr, prefix);
        break;
    case STMT_IF:
        if (s->u.iff.cond)
            module_prefix_expr(s->u.iff.cond, prefix);
        module_prefix_exprs_in_stmt(s->u.iff.body, prefix);
        if (s->u.iff.else_body)
            module_prefix_exprs_in_stmt(s->u.iff.else_body, prefix);
        break;
    case STMT_WHILE:
        if (s->u.whil.cond)
            module_prefix_expr(s->u.whil.cond, prefix);
        module_prefix_exprs_in_stmt(s->u.whil.body, prefix);
        break;
    case STMT_FOR:
        if (s->u.forr.init)
            module_prefix_exprs_in_stmt(s->u.forr.init, prefix);
        if (s->u.forr.cond)
            module_prefix_expr(s->u.forr.cond, prefix);
        if (s->u.forr.step)
            module_prefix_exprs_in_stmt(s->u.forr.step, prefix);
        module_prefix_exprs_in_stmt(s->u.forr.body, prefix);
        break;
    case STMT_RETURN:
        if (s->u.ret.value)
            module_prefix_expr(s->u.ret.value, prefix);
        break;
    case STMT_BLOCK:
        for (Stmt *c = s->u.block.body; c; c = c->next)
            module_prefix_exprs_in_stmt(c, prefix);
        break;
    case STMT_RUN_BLOCK:
        module_prefix_exprs_in_stmt(s->u.run_block.body, prefix);
        break;    case STMT_LET_TRANSFORM: break;  /* §8: 无表达式 */
    case STMT_FUNCTION:
        module_prefix_exprs_in_stmt(s->u.func.body, prefix);
        break;
    case STMT_ATOMIC:
        module_prefix_expr(s->u.atomic.ptr, prefix);
        module_prefix_expr(s->u.atomic.val, prefix);
        if (s->u.atomic.cmp) module_prefix_expr(s->u.atomic.cmp, prefix);
        break;
    case STMT_CPU_REG:
        if (s->u.cpu_reg.val) module_prefix_expr(s->u.cpu_reg.val, prefix);
        break;
    case STMT_DEBUG_OUT:
        module_prefix_expr(s->u.debug_out.val, prefix);
        break;
    case STMT_SPINLOCK:
        if (s->u.spinlock.lock_var)
            module_prefix_expr(s->u.spinlock.lock_var, prefix);
        break;
    case STMT_TRY:
        /* 为 try 体中的表达式添加前缀 */
        module_prefix_exprs_in_stmt(s->u.try_stmt.body, prefix);
        if (s->u.try_stmt.catch_body)
            module_prefix_exprs_in_stmt(s->u.try_stmt.catch_body, prefix);
        break;
    case STMT_EXTERN:
        /* extern 声明: 无需前缀处理 */
        break;
    default:
        break;
    }
}

/* ========== 命名空间系统 ========== */

/* 注册模块导出符号 */
static void namespace_register_export(const char *alias, const char *name, const char *resolved, int is_pub) {
    if (g_export_count >= MAX_EXPORTS) {
        err_at(g_lex.line, g_last_tok_col, 1056,
               "导出符号太多了, 脑袋装不下 (最多 %d 个)", MAX_EXPORTS);
        return;
    }
    g_exports[g_export_count].module_alias = arena_strdup(&g_arena, alias);
    g_exports[g_export_count].name = arena_strdup(&g_arena, name);
    /* 自动生成 resolved 名称: pub → alias_name, private → __alias_name */
    if (!resolved) {
        char buf[256];
        if (is_pub)
            snprintf(buf, sizeof(buf), "%s_%s", alias, name);
        else
            snprintf(buf, sizeof(buf), "__%s_%s", alias, name);
        g_exports[g_export_count].resolved = arena_strdup(&g_arena, buf);
    } else {
        g_exports[g_export_count].resolved = arena_strdup(&g_arena, resolved);
    }
    g_exports[g_export_count].is_pub = is_pub;
    g_export_count++;
}

/* 命名空间解析: alias::name → resolved_name */
static char *namespace_resolve(const char *alias, const char *name) {
    for (int i = 0; i < g_export_count; i++) {
        if (strcmp(g_exports[i].module_alias, alias) == 0 &&
            strcmp(g_exports[i].name, name) == 0) {
            if (!g_exports[i].is_pub) {
                err_at(g_lex.line, g_last_tok_col, 1053,
                    "'%s' 是模块 '%s' 的私有符号, 不能通过 :: 访问", name, alias);
                return "__maz_private_symbol";
            }
            return g_exports[i].resolved;
        }
    }
    err_at(g_lex.line, g_last_tok_col, 1054,
        "模块 '%s' 中没有找到符号 '%s', 是不是拼错了?", alias, name);
    return "__maz_unresolved_symbol";
}

/* 添加 use 别名 */
static void namespace_add_alias(const char *alias_name, const char *target_name) {
    if (g_alias_count >= MAX_ALIASES) {
        err_at(g_lex.line, g_last_tok_col, 1057,
               "use 别名太多了, 记不住 (最多 %d 个)", MAX_ALIASES);
        return;
    }
    /* 检查是否已有同名别名 */
    for (int i = 0; i < g_alias_count; i++) {
        if (strcmp(g_aliases[i].alias_name, alias_name) == 0) {
            err_at(g_lex.line, g_last_tok_col, 1055,
                "别名 '%s' 已经存在, 不能重复定义", alias_name);
            return;
        }
    }
    g_aliases[g_alias_count].alias_name = arena_strdup(&g_arena, alias_name);
    g_aliases[g_alias_count].target_name = arena_strdup(&g_arena, target_name);
    g_alias_count++;
}

/* 查找 use 别名 */
static char *namespace_lookup_alias(const char *name) {
    for (int i = 0; i < g_alias_count; i++) {
        if (strcmp(g_aliases[i].alias_name, name) == 0)
            return g_aliases[i].target_name;
    }
    return NULL;
}

/* 解析并合并头文件: *[header1, header2, ...] */
static Stmt *parse_include_files(void) {
    Token tok = get_token(); /* 消费 TOK_INCLUDE, tok.text 包含头文件列表 */
    Stmt head = {0};
    Stmt *tail = &head;

    const char *s = tok.text;
    while (*s) {
        /* 跳过空白 */
        while (*s && (*s == ' ' || *s == '\t')) s++;
        if (!*s) break;

        /* 读取头文件名 */
        char name[256];
        int i = 0;
        while (*s && *s != ',' && i < 255) name[i++] = *s++;
        name[i] = '\0';

        /* 去除尾部空白 */
        while (i > 0 && (name[i-1] == ' ' || name[i-1] == '\t')) name[--i] = '\0';

        if (*name) {
            long hsize;
            char *hsrc = read_file(name, &hsize);
            if (!hsrc) {
                err_at(g_lex.line, g_last_tok_col, 1058,
                       "头文件 %s 不存在, 翻遍了抽屉也没找到", name);
                continue;  /* 跳过缺失头文件, 继续解析其余, 不直接退出 */
            }

            /* 保存当前词法分析器状态 */
            Lexer saved_lex = g_lex;

            /* 初始化头文件词法分析器 */
            memset(&g_lex, 0, sizeof(g_lex));
            g_lex.src = hsrc;
            g_lex.size = hsize;
            g_lex.line = 1; g_lex.col = 0;
            g_lex.col = 0;

            /* 递归解析头文件 */
            Stmt *hprog = parse_program();

            /* 恢复词法分析器 */
            g_lex = saved_lex;

            free(hsrc);

            /* 追加头文件 AST 到结果 */
            if (hprog) {
                tail->next = hprog;
                while (tail->next) tail = tail->next;
            }
        }
        if (*s == ',') s++;
    }
    return head.next;
}

/* ===== use 别名统一重写 =====
 * use m::add. 之后调用 add(...) 时, 后端看到的仍应是模块前缀后的 m_add。
 * 此前只有 IR/C 生成器临时查找别名, 而作用域检查 (g_ft) 与直译后端
 * (maz_native.h) 都查不到, 于是报 E1044。解析结束后一次性重写整棵 AST。 */
static void alias_rewrite_expr(Expr *e);
static void alias_rewrite_block(Stmt *blk);

static void alias_rewrite_expr(Expr *e) {
    if (!e) return;
    switch (e->type) {
    case EXPR_CALL: {
        char *target = namespace_lookup_alias(e->u.call.name);
        if (target) e->u.call.name = target;
        for (int i = 0; i < e->u.call.argc; i++)
            alias_rewrite_expr(e->u.call.args[i]);
        break;
    }
    case EXPR_BINARY:
        alias_rewrite_expr(e->u.binary.left);
        alias_rewrite_expr(e->u.binary.right);
        break;
    case EXPR_UNARY:
        alias_rewrite_expr(e->u.unary.operand);
        break;
    case EXPR_INDEX:
        alias_rewrite_expr(e->u.index.base);
        alias_rewrite_expr(e->u.index.index);
        break;
    case EXPR_LEN:
        alias_rewrite_expr(e->u.len.expr);
        break;
    case EXPR_DEREF:
        alias_rewrite_expr(e->u.deref.ptr);
        break;
    case EXPR_FIELD:
        alias_rewrite_expr(e->u.field.base);
        break;
    case EXPR_TRY_MARK:
        alias_rewrite_expr(e->u.try_mark.expr);
        break;
    case EXPR_ARENA_ALLOC:
        alias_rewrite_expr(e->u.arena_alloc.size_expr);
        break;
    default:
        break;
    }
}

static void alias_rewrite_stmt(Stmt *s) {
    if (!s) return;
    switch (s->type) {
    case STMT_ASSIGN:            alias_rewrite_expr(s->u.assign.value); break;
    case STMT_INDEX_ASSIGN:      alias_rewrite_expr(s->u.index_assign.index);
                                 alias_rewrite_expr(s->u.index_assign.value); break;
    case STMT_DEREF_ASSIGN:      alias_rewrite_expr(s->u.deref_assign.ptr);
                                 alias_rewrite_expr(s->u.deref_assign.value); break;
    case STMT_FIELD_ASSIGN:      alias_rewrite_expr(s->u.field_assign.value); break;
    case STMT_RETURN:            alias_rewrite_expr(s->u.ret.value); break;
    case STMT_OUT:
        for (int i = 0; i < s->u.io.count; i++)
            if (io_has_expr(&s->u.io.items[i]))
                alias_rewrite_expr(s->u.io.items[i].expr);
        break;
    case STMT_WRITEFILE:
        for (int i = 0; i < s->u.io.count; i++)
            if (io_has_expr(&s->u.io.items[i]))
                alias_rewrite_expr(s->u.io.items[i].expr);
        break;
    case STMT_IF:                alias_rewrite_expr(s->u.iff.cond);
                                 alias_rewrite_block(s->u.iff.body);
                                 alias_rewrite_block(s->u.iff.else_body); break;
    case STMT_WHILE:             alias_rewrite_expr(s->u.whil.cond);
                                 alias_rewrite_block(s->u.whil.body); break;
    case STMT_FOR:               alias_rewrite_stmt(s->u.forr.init);
                                 alias_rewrite_expr(s->u.forr.cond);
                                 alias_rewrite_stmt(s->u.forr.step);
                                 alias_rewrite_block(s->u.forr.body); break;
    case STMT_EXPR:              alias_rewrite_expr(s->u.expr.expr); break;
    case STMT_BLOCK:             alias_rewrite_block(s); break;
    case STMT_FUNCTION:          alias_rewrite_block(s->u.func.body); break;
    case STMT_MAIN:              alias_rewrite_block(s->u.mainn.body); break;
    case STMT_ATOMIC:            alias_rewrite_expr(s->u.atomic.ptr);
                                 alias_rewrite_expr(s->u.atomic.val);
                                 alias_rewrite_expr(s->u.atomic.cmp); break;
    case STMT_CPU_REG:           alias_rewrite_expr(s->u.cpu_reg.val); break;
    case STMT_DEBUG_OUT:         alias_rewrite_expr(s->u.debug_out.val); break;
    case STMT_SPINLOCK:          alias_rewrite_expr(s->u.spinlock.lock_var); break;
    case STMT_ARENA_ALLOC:       alias_rewrite_expr(s->u.arena_alloc.size_expr); break;
    case STMT_STATIC_VAR:        alias_rewrite_expr(s->u.static_var.init); break;
    case STMT_TRY:               alias_rewrite_block(s->u.try_stmt.body);
                                 alias_rewrite_block(s->u.try_stmt.catch_body); break;
    case STMT_RUN_BLOCK:         alias_rewrite_block(s->u.run_block.body); break;
    case STMT_SET_RUNTIME:       break;  /* 编译期别名表登记, 无表达式 */
    case STMT_LET_TRANSFORM:     break;  /* §8: 无表达式 */
    default:                     break;
    }
}

static void alias_rewrite_block(Stmt *blk) {
    if (!blk) return;
    if (blk->type == STMT_BLOCK) {
        for (Stmt *s = blk->u.block.body; s; s = s->next)
            alias_rewrite_stmt(s);
    } else {
        alias_rewrite_stmt(blk);
    }
}

static void resolve_use_aliases(Stmt *prog) {
    for (Stmt *s = prog; s; s = s->next)
        alias_rewrite_stmt(s);
}

static Stmt *parse_program(void) {
    Stmt head = {0};
    Stmt *tail = &head;
    while (peek_type() != TOK_EOF) {
        if (peek_type() == TOK_INCLUDE) {
            Stmt *incs = parse_include_files();
            if (incs) {
                tail->next = incs;
                while (tail->next) tail = tail->next;
            }
            continue;
        }
        if (peek_type() == TOK_IMPORT) {
            Stmt *s = parse_statement();
            if (s) {
                tail->next = s;
                while (tail->next) tail = tail->next;
            }
            continue;
        }
        Stmt *s = parse_statement();
        if (s) { tail->next = s; tail = s; }
    }
    /* 全程序别名归一: 让作用域检查、IR/C 代码生成、直译后端看到同一份 AST */
    resolve_use_aliases(head.next);
    return head.next;
}



/* ========== 符号表 ========== */
typedef struct SymEntry {
    char *name;
    VarType type;
    VarType ptr_base;      /* 指针基类型 (type==TYPE_POINTER 时有效) */
    char *struct_name;   /* 结构体类型名 (type==TYPE_STRUCT 时有效) */
    int buf_len;         /* type==TYPE_BUF 时的字节容量 */
    int alloca_reg;      /* LLVM alloca 寄存器编号 */
    int line;            /* 声明行号 */
    int is_param;
    struct SymEntry *next;
} SymEntry;

typedef struct Scope {
    SymEntry *entries;
    struct Scope *parent;
} Scope;

static Scope *scope_new(Scope *parent) {
    Scope *s = arena_calloc(&g_arena, sizeof(Scope));
    s->parent = parent;
    return s;
}

/* 作用域查找: type==TYPE_UNKNOWN 时仅按名字匹配, 否则按名字+类型匹配 */
static SymEntry *scope_lookup(Scope *sc, const char *name, VarType type) {
    for (Scope *s = sc; s; s = s->parent)
        for (SymEntry *e = s->entries; e; e = e->next) {
            if (strcmp(e->name, name) != 0) continue;
            if (type == TYPE_UNKNOWN) return e;
            if (e->type == type) return e;
        }
    return NULL;
}

static SymEntry *scope_add(Scope *sc, const char *name, VarType type) {
    SymEntry *e = arena_calloc(&g_arena, sizeof(SymEntry));
    e->name = arena_strdup(&g_arena, name);
    e->type = type;
    e->ptr_base = TYPE_UNKNOWN;
    e->struct_name = NULL;
    e->alloca_reg = -1;
    e->next = sc->entries;
    sc->entries = e;
    return e;
}

/* ========== 函数表 ========== */
typedef struct FuncEntry {
    char *name;
    VarType param_types[MAX_PARAMS];
    int param_count;
    VarType ret_type;
    int defined;
    struct FuncEntry *next;
} FuncEntry;

typedef struct { FuncEntry *head; } FuncTable;

static FuncEntry *ft_lookup(FuncTable *ft, const char *name) {
    for (FuncEntry *e = ft->head; e; e = e->next)
        if (strcmp(e->name, name) == 0) return e;
    return NULL;
}

static FuncEntry *ft_add(FuncTable *ft, const char *name,
                         VarType *ptypes, int np, VarType ret, int defined) {
    FuncEntry *e = ft_lookup(ft, name);
    if (e) { if (defined) e->defined = 1; return e; }
    e = arena_calloc(&g_arena, sizeof(FuncEntry));
    e->name = arena_strdup(&g_arena, name);
    e->param_count = np;
    for (int i = 0; i < np && i < MAX_PARAMS; i++) e->param_types[i] = ptypes[i];
    e->ret_type = ret;
    e->defined = defined;
    e->next = ft->head;
    ft->head = e;
    return e;
}

/* 函数作用域表 */
typedef struct FuncScopeEntry {
    char *name;
    Scope *scope;
    VarType ret_type;
    struct FuncScopeEntry *next;
} FuncScopeEntry;

static FuncScopeEntry *g_func_scopes = NULL;

static Scope *get_func_scope(const char *name, VarType *ret_out) {
    for (FuncScopeEntry *e = g_func_scopes; e; e = e->next)
        if (strcmp(e->name, name) == 0) {
            if (ret_out) *ret_out = e->ret_type;
            return e->scope;
        }
    return NULL;
}

static void store_func_scope(const char *name, Scope *sc, VarType ret) {
    FuncScopeEntry *e = arena_calloc(&g_arena, sizeof(FuncScopeEntry));
    e->name = arena_strdup(&g_arena, name);
    e->scope = sc;
    e->ret_type = ret;
    e->next = g_func_scopes;
    g_func_scopes = e;
}

/* ========== 类型推断 ========== */

static int type_rank(VarType t) {
    switch (t) {
        case TYPE_CHAR:      return 1;
        case TYPE_INT:       return 2;
        case TYPE_LONG_LONG: return 3;
        case TYPE_DOUBLE:    return 4;
        case TYPE_TXT:
        case TYPE_BOX:       return 6;
        case TYPE_POINTER:   return 7;
        case TYPE_STRUCT:   return 8;
        default:             return 0;
    }
}

static VarType promote_type(VarType a, VarType b) {
    if (a == TYPE_TXT || b == TYPE_TXT)
        return TYPE_TXT;
    if (a == TYPE_DOUBLE || b == TYPE_DOUBLE) return TYPE_DOUBLE;
    if (a == TYPE_LONG_LONG || b == TYPE_LONG_LONG) return TYPE_LONG_LONG;
    /* 固定宽度 64 位类型提升到 i64 */
    if (a == TYPE_U64 || a == TYPE_S64 || b == TYPE_U64 || b == TYPE_S64) return TYPE_LONG_LONG;
    if (a == TYPE_INT || b == TYPE_INT) return TYPE_INT;
    /* 固定宽度 <= 32 位类型提升到 i32 */
    if (a == TYPE_U8 || a == TYPE_U16 || a == TYPE_U32 ||
        a == TYPE_S8 || a == TYPE_S16 || a == TYPE_S32) return TYPE_INT;
    if (b == TYPE_U8 || b == TYPE_U16 || b == TYPE_U32 ||
        b == TYPE_S8 || b == TYPE_S16 || b == TYPE_S32) return TYPE_INT;
    if (a == TYPE_CHAR || b == TYPE_CHAR) return TYPE_CHAR;
    return TYPE_INT;
}

/* ========== 作用域检查: 变量未定义/重复定义在编译早期带行列报出 ==========
 * 不再让"内部错误: 变量未登记"落到后端, 更不让 gcc 替我们二度吐槽。 */

/* CPU 内置调用: 不走函数表, 单独放行 */
static int scope_is_cpu_builtin(const char *n) {
    static const char *names[] = {"read_cr0","read_cr2","read_cr3","read_cr4",
        "rdmsr","wrmsr","outb","inb","outw","inw","outl","inl","halt","cli","sti",
        "lidt","lgdt","cpuid","invlpg","tlb_flush","arena_alloc","arena_free",
        "getpid","kill","signal","mmap","munmap","readfile","writefile",NULL};
    for (int i = 0; names[i]; i++)
        if (strcmp(names[i], n) == 0) return 1;
    return 0;
}

#define SCOPE_MAX_VARS 512

static FuncTable g_ft; /* 作用域检查用函数表 (collect_functions 填充) */
static void collect_functions(Stmt *prog, FuncTable *ft);


/* ========== M1S1: 后端无关的语义分析 pass 基础设施 ==========
 * 三类诊断:K 用户代码错误 (E1042/E1043/E1090-E1092)、
 *          I 内部编译器错误 (E1099, 由 maz_native.h 断言点发射)、
 *          B 后端不支持 (E2001, 只允许"合法但直译后端尚未实现的构造")。
 * 语义错误一律在生成任何产物之前经 err_at 报出, 不触发 C 回退。 */
static const char *maz_type_name(VarType t) {
    switch (t) {
    case TYPE_INT: return "int";
    case TYPE_LONG_LONG: return "long long";
    case TYPE_DOUBLE: return "double";
    case TYPE_CHAR: return "char";
    case TYPE_TXT: return "txt";
    case TYPE_BUF: return "buf(N)";
    case TYPE_BOX: return "box";
    case TYPE_POINTER: return "指针";
    case TYPE_STRUCT: return "struct";
    case TYPE_U8: return "u8";  case TYPE_U16: return "u16";
    case TYPE_U32: return "u32"; case TYPE_U64: return "u64";
    case TYPE_S8: return "s8";  case TYPE_S16: return "s16";
    case TYPE_S32: return "s32"; case TYPE_S64: return "s64";
    default: return "未知类型";
    }
}

/* 赋值兼容: 数值组之间隐式转换; 字符串组 (txt/buf) 互通; 其余要求同类。
 * TYPE_UNKNOWN 一律视为 int (与 infer_stmt 的归一化一致)。 */
static int sem_is_num(VarType t) {
    return t == TYPE_INT || t == TYPE_LONG_LONG || t == TYPE_DOUBLE || t == TYPE_CHAR
        || t == TYPE_U8 || t == TYPE_U16 || t == TYPE_U32 || t == TYPE_U64
        || t == TYPE_S8 || t == TYPE_S16 || t == TYPE_S32 || t == TYPE_S64;
}
static int sem_is_str(VarType t) { return t == TYPE_TXT || t == TYPE_BUF; }
static VarType sem_norm(VarType t) { return (t == TYPE_UNKNOWN || t == 0) ? TYPE_INT : t; }
static int sem_assignable(VarType want, VarType got) {
    want = sem_norm(want); got = sem_norm(got);
    if (want == got) return 1;
    if (sem_is_num(want) && sem_is_num(got)) return 1;
    if (sem_is_str(want) && sem_is_str(got)) return 1;
    return 0;
}

/* 声明表: (name, type) 复合键, 跨语句可见; 同名多类型声明合法 (P5 目标样例)。 */
typedef struct { const char *name; VarType type; } SemDecl;
#define SEM_MAX_DECLS (SCOPE_MAX_VARS * 2)
static SemDecl g_sem_decls[SEM_MAX_DECLS];
static int g_sem_ndecls;
static void sem_decl_reset(void) { g_sem_ndecls = 0; }
static int sem_decl_find(const char *nm, VarType t) {
    for (int i = 0; i < g_sem_ndecls; i++)
        if (strcmp(g_sem_decls[i].name, nm) == 0 && g_sem_decls[i].type == sem_norm(t)) return i;
    return -1;
}
static int sem_decl_find_name(const char *nm) {
    for (int i = 0; i < g_sem_ndecls; i++)
        if (strcmp(g_sem_decls[i].name, nm) == 0) return i;
    return -1;
}
static void sem_decl_add(const char *nm, VarType t) {
    if (g_sem_ndecls < SEM_MAX_DECLS) {
        g_sem_decls[g_sem_ndecls].name = nm;
        g_sem_decls[g_sem_ndecls].type = sem_norm(t);
        g_sem_ndecls++;
    }
}
/* 无类型后缀的赋值: 优先选与右值兼容的那个同名声明 */
static VarType sem_decl_pick(const char *nm, VarType got) {
    int first = sem_decl_find_name(nm);
    if (first < 0) return TYPE_UNKNOWN;
    for (int i = first; i < g_sem_ndecls; i++)
        if (strcmp(g_sem_decls[i].name, nm) == 0 && sem_assignable(g_sem_decls[i].type, got))
            return g_sem_decls[i].type;
    return g_sem_decls[first].type;
}

static void scope_check_expr(Expr *e, char **vars, int *nvars);
static void scope_check_body(Stmt *body, char **vars, int *nvars);

static void scope_check_expr(Expr *e, char **vars, int *nvars) {
    if (!e) return;
    switch (e->type) {
    case EXPR_IDENT:
        for (int i = 0; i < *nvars; i++)
            if (strcmp(vars[i], e->u.ident.name) == 0) return;
        err_at(e->line, e->col, 1042,
            "变量 '%s' 查无此人, 编译器小姐翻遍了整个函数也没找到", e->u.ident.name);
        return;
    case EXPR_BINARY:
        scope_check_expr(e->u.binary.left, vars, nvars);
        scope_check_expr(e->u.binary.right, vars, nvars);
        return;
    case EXPR_UNARY:
        scope_check_expr(e->u.unary.operand, vars, nvars);
        return;
    case EXPR_INDEX:
        scope_check_expr(e->u.index.base, vars, nvars);
        scope_check_expr(e->u.index.index, vars, nvars);
        return;
    case EXPR_LEN:
        scope_check_expr(e->u.len.expr, vars, nvars);
        return;
    case EXPR_CALL:
        if (!scope_is_cpu_builtin(e->u.call.name) &&
            !stdlib_cap_lookup(e->u.call.name)) {
            int found = 0;
            for (int i = 0; i < *nvars; i++)
                if (strcmp(vars[i], e->u.call.name) == 0) { found = 1; break; }
            if (!found && !ft_lookup(&g_ft, e->u.call.name))
                err_at(e->line, e->col, 1044,
                    "函数 '%s' 未定义, 你在召唤一个不存在的 allies", e->u.call.name);
        }
        for (int i = 0; i < e->u.call.argc; i++)
            scope_check_expr(e->u.call.args[i], vars, nvars);
        return;
    case EXPR_FIELD:
        scope_check_expr(e->u.field.base, vars, nvars);
        return;
    default:
        return;
    }
}

static void scope_check_body(Stmt *body, char **vars, int *nvars) {
    for (Stmt *s = body; s; s = s->next) {
        switch (s->type) {
        case STMT_CREATE:
            /* 与 infer_stmt 一致: 按 (name, type) 去重, 允许同名多类型声明
             * (create a(int),a(long),a(double) 是目标样例的合法写法)。
             * vars 只按名字查存在性, 所以同名只登记一次即可。 */
            for (int i = 0; i < s->u.create.count; i++) {
                const char *nm = s->u.create.vars[i].name;
                VarType tp = sem_norm(s->u.create.vars[i].ts.type);
                /* 同一条 create 列表 + 跨语句, 统一按 (name,type) 复合键查重 */
                int dup = 0;
                for (int j = 0; j < i; j++)
                    if (strcmp(s->u.create.vars[j].name, nm) == 0 &&
                        sem_norm(s->u.create.vars[j].ts.type) == tp) { dup = 1; break; }
                if (!dup && sem_decl_find(nm, tp) >= 0) dup = 1;
                if (dup) {
                    err_at(s->line, s->col, 1043,
                        "变量 '%s(%s)' 已经登记在案, 重复建档编译器小姐会脸盲的",
                        nm, maz_type_name(tp));
                    continue;
                }
                sem_decl_add(nm, tp);
                int seen = 0;
                for (int j = 0; j < *nvars; j++)
                    if (strcmp(vars[j], nm) == 0) { seen = 1; break; }
                if (!seen && *nvars < SCOPE_MAX_VARS) vars[(*nvars)++] = (char *)nm;
            }
            break;
        case STMT_ASSIGN: {
            /* 赋值左值必须先 create; 类型不兼容给 E1090 + 期望/实际类型,
             * 绝不让"内部错误"文案露面, 更不触发 C 回退。 */
            const char *nm = s->u.assign.name;
            VarType at = s->u.assign.explicit_type.type;
            VarType got = s->u.assign.value ? s->u.assign.value->value_type : TYPE_INT;
            got = sem_norm(got);
            int found = (at == TYPE_UNKNOWN) ? sem_decl_find_name(nm) : sem_decl_find(nm, at);
            if (found < 0) {
                err_at(s->line, s->col, 1042,
                    "变量 '%s' 查无此人, 赋值左值得先 create 登记", nm);
            } else {
                VarType want = (at == TYPE_UNKNOWN) ? sem_decl_pick(nm, got) : sem_norm(at);
                if (s->u.assign.value->coerce_type == TYPE_UNKNOWN && !sem_assignable(want, got))
                    err_at(s->line, s->col, 1090,
                        "类型不匹配: '%s' 期望 %s, 实际 %s", nm,
                        maz_type_name(want), maz_type_name(got));
                if (want == TYPE_UNKNOWN) want = TYPE_INT;
            }
            scope_check_expr(s->u.assign.value, vars, nvars);
            break;
        }
        case STMT_INDEX_ASSIGN:
            if (sem_decl_find_name(s->u.index_assign.name) < 0)
                err_at(s->line, s->col, 1042,
                    "变量 '%s' 查无此人, 下标赋值找不着容器", s->u.index_assign.name);
            scope_check_expr(s->u.index_assign.index, vars, nvars);
            scope_check_expr(s->u.index_assign.value, vars, nvars);
            break;
        case STMT_DEREF_ASSIGN:
            scope_check_expr(s->u.deref_assign.ptr, vars, nvars);
            scope_check_expr(s->u.deref_assign.value, vars, nvars);
            break;
        case STMT_FIELD_ASSIGN: {
            int found = 0;
            for (int j = 0; j < *nvars; j++)
                if (strcmp(vars[j], s->u.field_assign.base) == 0) { found = 1; break; }
            if (!found)
                err_at(s->line, s->col, 1042,
                    "变量 '%s' 查无此人, 字段赋值找不到落脚点", s->u.field_assign.base);
            scope_check_expr(s->u.field_assign.value, vars, nvars);
            break;
        }
        case STMT_OUT:
            for (int i = 0; i < s->u.io.count; i++)
                if (io_has_expr(&s->u.io.items[i]))
                    scope_check_expr(s->u.io.items[i].expr, vars, nvars);
            break;
        case STMT_IF:
            scope_check_expr(s->u.iff.cond, vars, nvars);
            scope_check_body(s->u.iff.body, vars, nvars);
            scope_check_body(s->u.iff.else_body, vars, nvars);
            break;
        case STMT_WHILE:
            scope_check_expr(s->u.whil.cond, vars, nvars);
            scope_check_body(s->u.whil.body, vars, nvars);
            break;
        case STMT_FOR:
            scope_check_body(s->u.forr.init, vars, nvars);
            scope_check_expr(s->u.forr.cond, vars, nvars);
            scope_check_body(s->u.forr.step, vars, nvars);
            scope_check_body(s->u.forr.body, vars, nvars);
            break;
        case STMT_RETURN:
            scope_check_expr(s->u.ret.value, vars, nvars);
            break;
        case STMT_EXPR:
            scope_check_expr(s->u.expr.expr, vars, nvars);
            break;
        case STMT_BLOCK:
            scope_check_body(s->u.block.body, vars, nvars);
            break;
        case STMT_RUN_BLOCK:
            scope_check_body(s->u.run_block.body, vars, nvars);
            break;        case STMT_LET_TRANSFORM: break;  /* §8: 槽存在性由 infer_stmt 用符号表精查 */
        case STMT_WRITEFILE:
            for (int i = 0; i < s->u.io.count; i++)
                if (io_has_expr(&s->u.io.items[i]))
                    scope_check_expr(s->u.io.items[i].expr, vars, nvars);
            break;
        default:
            break;
        }
    }
}

/* 返回 0 = 通过; 发现错误时报错并返回 1 */
static int scope_check_program(Stmt *prog) {
    static char *vars[SCOPE_MAX_VARS];
    int nvars = 0;
    collect_functions(prog, &g_ft);
    for (Stmt *s = prog; s; s = s->next) {
        if (s->type == STMT_FUNCTION) {
            nvars = 0; sem_decl_reset();
            for (int i = 0; i < s->u.func.param_count && i < SCOPE_MAX_VARS; i++) {
                vars[nvars++] = s->u.func.params[i].name;
                sem_decl_add(s->u.func.params[i].name, s->u.func.params[i].ts.type);
            }
            scope_check_body(s->u.func.body, vars, &nvars);
        } else if (s->type == STMT_MAIN) {
            nvars = 0; sem_decl_reset();
            scope_check_body(s->u.mainn.body, vars, &nvars);
        }
    }
    return (g_error_count > 0) ? 1 : 0;
}

static void collect_functions(Stmt *prog, FuncTable *ft) {
    /* 内置函数 */
    { VarType p[] = {TYPE_INT}; ft_add(ft, "itos", p, 1, TYPE_TXT, 1); }
    { VarType p[] = {TYPE_LONG_LONG}; ft_add(ft, "ltos", p, 1, TYPE_TXT, 1); }
    { VarType p[] = {TYPE_DOUBLE}; ft_add(ft, "dtos", p, 1, TYPE_TXT, 1); }
    { VarType p[] = {TYPE_TXT}; ft_add(ft, "atoi", p, 1, TYPE_INT, 1); }
    { VarType p[] = {TYPE_TXT}; ft_add(ft, "atod", p, 1, TYPE_DOUBLE, 1); }
    { VarType p[] = {TYPE_INT}; ft_add(ft, "isdigit", p, 1, TYPE_INT, 1); }
    { VarType p[] = {TYPE_INT}; ft_add(ft, "isalpha", p, 1, TYPE_INT, 1); }
    { VarType p[] = {TYPE_TXT, TYPE_INT, TYPE_INT}; ft_add(ft, "substr", p, 3, TYPE_TXT, 1); }
    { VarType p[] = {TYPE_TXT}; ft_add(ft, "__maz_live", p, 1, TYPE_INT, 1); }
    { VarType p[] = {TYPE_TXT}; ft_add(ft, "__maz_die", p, 1, TYPE_INT, 1); }
    { VarType p[] = {TYPE_BOX, TYPE_LONG_LONG}; ft_add(ft, "__maz_method_push", p, 2, TYPE_BOX, 1); }
    { VarType p[] = {TYPE_BOX}; ft_add(ft, "__maz_method_pop", p, 1, TYPE_BOX, 1); }
    { VarType p[] = {TYPE_BOX}; ft_add(ft, "__maz_method_clear", p, 1, TYPE_BOX, 1); }

    for (Stmt *s = prog; s; s = s->next) {
        if (s->type == STMT_EXTERN) {
            /* FFI 声明也要进函数表, 否则调用点被作用域检查判 E1044。
             * defined=0: 只有声明没有定义, IR 层据此发 declare。 */
            VarType ptypes[MAX_PARAMS];
            for (int i = 0; i < s->u.extern_func.param_count && i < MAX_PARAMS; i++) {
                VarType pt = s->u.extern_func.params[i].ts.type;
                ptypes[i] = (pt != TYPE_UNKNOWN && pt != 0) ? pt : TYPE_INT;
                s->u.extern_func.params[i].ts.type = ptypes[i];
            }
            VarType ret = s->u.extern_func.ret_type.type;
            if (ret == TYPE_UNKNOWN || ret == 0) ret = TYPE_INT;
            s->u.extern_func.ret_type.type = ret;
            ft_add(ft, s->u.extern_func.name, ptypes, s->u.extern_func.param_count, ret, 0);
        }
        if (s->type == STMT_FUNCTION) {
            VarType ptypes[MAX_PARAMS];
            for (int i = 0; i < s->u.func.param_count && i < MAX_PARAMS; i++) {
                TypeSpec *ts = &s->u.func.params[i].ts;
                ptypes[i] = (ts->type != TYPE_UNKNOWN && ts->type != 0) ? ts->type : TYPE_INT;
                ts->type = ptypes[i];
            }
            VarType ret = (s->u.func.ret_type.type != TYPE_UNKNOWN && s->u.func.ret_type.type != 0)
                          ? s->u.func.ret_type.type : TYPE_INT;
            s->u.func.ret_type.type = ret;
            ft_add(ft, s->u.func.name, ptypes, s->u.func.param_count, ret, 1);
        }
    }
}

static VarType infer_expr(Expr *e, Scope *sc, FuncTable *ft);

static VarType infer_expr(Expr *e, Scope *sc, FuncTable *ft) {
    if (!e) return TYPE_INT;
    switch (e->type) {
    case EXPR_NUMBER:
        e->value_type = e->u.num.is_int ? TYPE_INT : TYPE_DOUBLE;
        break;
    case EXPR_STRING:
        e->value_type = TYPE_TXT;
        break;
    case EXPR_IDENT: {
        SymEntry *v = scope_lookup(sc, e->u.ident.name, e->u.ident.explicit_type.type);
        e->value_type = v ? v->type : TYPE_INT;
        /* 指针变量: 传播基类型，防止 EXPR_DEREF 丢失 ptr_base */
        if (v && v->type == TYPE_POINTER && v->ptr_base != TYPE_UNKNOWN && v->ptr_base != 0)
            e->ptr_base = v->ptr_base;
        break;
    }
    case EXPR_BINARY: {
        VarType lt = infer_expr(e->u.binary.left, sc, ft);
        VarType rt = infer_expr(e->u.binary.right, sc, ft);
        switch (e->u.binary.op) {
        case TOK_EQ: case TOK_NE: case TOK_GE: case TOK_LE:
        case TOK_GT_OP: case TOK_LT_OP:
        case TOK_LAND: case TOK_LOR:
            e->value_type = TYPE_INT; break;
        case TOK_PLUS:
            /* 指针算术: ptr + offset → 传播 ptr_base, 结果仍为指针 */
            if (lt == TYPE_POINTER || (e->u.binary.left->ptr_base != TYPE_UNKNOWN && e->u.binary.left->ptr_base != 0)) {
                e->ptr_base = e->u.binary.left->ptr_base;
                e->value_type = TYPE_POINTER;
            } else if (rt == TYPE_POINTER || (e->u.binary.right->ptr_base != TYPE_UNKNOWN && e->u.binary.right->ptr_base != 0)) {
                e->ptr_base = e->u.binary.right->ptr_base;
                e->value_type = TYPE_POINTER;
            } else if (lt == TYPE_TXT || rt == TYPE_TXT)
                e->value_type = TYPE_TXT;
            else
                e->value_type = promote_type(lt, rt);
            break;
        case TOK_MINUS:
            /* 指针算术: ptr - offset → 传播 ptr_base, 结果仍为指针 */
            if (lt == TYPE_POINTER || (e->u.binary.left->ptr_base != TYPE_UNKNOWN && e->u.binary.left->ptr_base != 0)) {
                e->ptr_base = e->u.binary.left->ptr_base;
                e->value_type = TYPE_POINTER;
            } else {
                e->value_type = promote_type(lt, rt);
            }
            break;
        case TOK_SHL: case TOK_SHR:
        case TOK_BIT_OR: case TOK_BIT_XOR: case TOK_AMPERSAND:
            e->value_type = promote_type(lt, rt);
            break;
        default:
            e->value_type = promote_type(lt, rt);
            break;
        }
        break;
    }
    case EXPR_UNARY:
        e->value_type = (e->u.unary.op == TOK_NOT || e->u.unary.op == TOK_BIT_NOT) ? TYPE_INT
                        : infer_expr(e->u.unary.operand, sc, ft);
        break;
    case EXPR_CALL: {
        FuncEntry *f = ft_lookup(ft, e->u.call.name);
        if (!f) {
            VarType ptypes[16];
            int np = e->u.call.argc < 16 ? e->u.call.argc : 16;
            for (int i = 0; i < np; i++)
                ptypes[i] = infer_expr(e->u.call.args[i], sc, ft);
            f = ft_add(ft, e->u.call.name, ptypes, np, TYPE_INT, 0);
        } else {
            for (int i = 0; i < e->u.call.argc; i++)
                infer_expr(e->u.call.args[i], sc, ft);
        }
        if (!g_maz_trust_programmer && f->defined && e->u.call.argc != f->param_count)
            err_at(e->line, e->col, 1091,
                "函数 '%s' 实参个数不对: 期望 %d 个, 实际 %d 个",
                e->u.call.name, f->param_count, e->u.call.argc);
        e->value_type = f->ret_type;
        break;
    }
    case EXPR_INDEX: {
        VarType bt = infer_expr(e->u.index.base, sc, ft);
        infer_expr(e->u.index.index, sc, ft);
        e->value_type = (bt == TYPE_BOX) ? TYPE_LONG_LONG : TYPE_INT;
        break;
    }
    case EXPR_LEN:
        infer_expr(e->u.len.expr, sc, ft);
        e->value_type = TYPE_INT;
        break;
    case EXPR_ARENA_ALLOC:
        infer_expr(e->u.arena_alloc.size_expr, sc, ft);
        e->value_type = TYPE_POINTER;
        break;
    case EXPR_ADDRESSOF: {
        SymEntry *v = scope_lookup(sc, e->u.addr.name, TYPE_UNKNOWN);
        if (v) e->ptr_base = v->type;
        else if (e->u.addr.base != TYPE_UNKNOWN && e->u.addr.base != 0) e->ptr_base = e->u.addr.base;
        else e->ptr_base = TYPE_INT;
        e->value_type = TYPE_POINTER;
        break;
    }
    case EXPR_DEREF: {
        VarType pt = infer_expr(e->u.deref.ptr, sc, ft);
        /* 显式类型标注优先: *(type)(addr + offset) */
        if (e->u.deref.explicit_base != TYPE_UNKNOWN && e->u.deref.explicit_base != 0) {
            e->value_type = e->u.deref.explicit_base;
            e->ptr_base = e->u.deref.explicit_base;
        } else if (e->u.deref.ptr->ptr_base != TYPE_UNKNOWN && e->u.deref.ptr->ptr_base != 0) {
            /* 指针有基类型信息 (含指针算术传播), 使用之 */
            e->value_type = e->u.deref.ptr->ptr_base;
            e->ptr_base = e->u.deref.ptr->ptr_base;
        } else {
            e->value_type = TYPE_INT;
            e->ptr_base = TYPE_INT;
        }
        (void)pt;
        break;
    }
    case EXPR_FIELD: {
        infer_expr(e->u.field.base, sc, ft);
        /* 从基变量查结构体名, 再查字段类型与索引 */
        char *sname = NULL;
        if (e->u.field.base->type == EXPR_IDENT) {
            SymEntry *v = scope_lookup(sc, e->u.field.base->u.ident.name, TYPE_UNKNOWN);
            if (v && v->type == TYPE_STRUCT) sname = v->struct_name;
        } else if (e->u.field.base->type == EXPR_FIELD) {
            sname = e->u.field.base->u.field.struct_name;
        }
        if (sname) {
            VarType ft = TYPE_INT;
            int idx = struct_field_lookup(sname, e->u.field.name, &ft);
            e->u.field.idx = idx;
            e->u.field.struct_name = sname;
            e->value_type = (idx >= 0) ? ft : TYPE_INT;
        } else {
            e->u.field.idx = -1;
            e->value_type = TYPE_INT;
        }
        break;
    }
    case EXPR_TRY_MARK: {
        /* ? 操作符: 传播内部表达式类型 */
        e->value_type = infer_expr(e->u.try_mark.expr, sc, ft);
        break;
    }
    }
    return e->value_type;
}

/* P0.5: 6 类 I/O 语句统一的推断 + 类型后置校验。
 * 规定: name(type) 必须按 (name, type) 命中 create 过的槽, 否则 E1078;
 * OUT_VAR 项的 EXPR_IDENT 也走 infer_expr, 让生成层拿到 value_type。 */
static void infer_io_chain(Stmt *s, Scope *sc, FuncTable *ft) {
    for (int i = 0; i < s->u.io.count; i++) {
        IOItem *it = &s->u.io.items[i];
        if (!io_has_expr(it)) continue;
        if (it->kind == OUT_VAR) {
            SymEntry *v = scope_lookup(sc, it->str, it->ts.type);
            if (!v)
                err_at(s->line, s->col, 1078,
                       "I/O 项 '%s' 的类型后置与 create 声明对不上 (或未声明), 编译器小姐不认",
                       it->str);
        }
        infer_expr(it->expr, sc, ft);
    }
}

static void infer_stmt(Stmt *s, Scope *sc, FuncTable *ft);

static void infer_block(Stmt *blk, Scope *sc, FuncTable *ft) {
    if (!blk) return;
    if (blk->type == STMT_BLOCK) {
        for (Stmt *s = blk->u.block.body; s; s = s->next)
            infer_stmt(s, sc, ft);
    } else {
        infer_stmt(blk, sc, ft);
    }
}

/* 原子操作首参的"地址语义"检查:
 * 只认 &变量 或推断为指针类型的表达式; 值语义一律 E1050, 避免后端把值当地址。
 * g_atomic_sem_checked 防止 infer_program 被多个后端重复调用时重复报错。 */
static int g_atomic_sem_checked = 0;
static void check_atomic_address(Expr *ptr, int line, int col, const char *op) {
    if (g_maz_trust_programmer || g_atomic_sem_checked) return;
    if (!ptr) return;
    if (ptr->type == EXPR_ADDRESSOF) return;
    if (ptr->value_type == TYPE_POINTER) return;
    g_atomic_sem_checked = 1;
    err_at(line, col, 1050,
        "%s 首参必须是地址 (&变量 或指针表达式), 光给个值编译器小姐只能往野地址上撞", op);
}

static void infer_stmt(Stmt *s, Scope *sc, FuncTable *ft) {
    if (!s) return;
    switch (s->type) {
    case STMT_CREATE:
        for (int i = 0; i < s->u.create.count; i++) {
            VarType t = s->u.create.vars[i].ts.type;
            if (t == TYPE_UNKNOWN || t == 0) t = TYPE_INT;
            s->u.create.vars[i].ts.type = t;
            /* 按 (name, type) 去重: create a(int),a(long),a(double) 是合法的
             * 同名多类型声明 (scope_add 头插 + c_var_name 的 __tN 后缀已支持),
             * 用 TYPE_UNKNOWN 查会把后两种误判成"重复声明"。 */
            SymEntry *exist = scope_lookup(sc, s->u.create.vars[i].name, t);
            if (!exist) {
                SymEntry *v = scope_add(sc, s->u.create.vars[i].name, t);
                if (t == TYPE_POINTER)
                    v->ptr_base = s->u.create.vars[i].ts.base;
                if (t == TYPE_STRUCT)
                    v->struct_name = s->u.create.vars[i].ts.struct_name;
                if (t == TYPE_BUF)
                    v->buf_len = s->u.create.vars[i].ts.buf_len;
            } else {
                if (t == TYPE_POINTER)
                    exist->ptr_base = s->u.create.vars[i].ts.base;
                if (t == TYPE_STRUCT)
                    exist->struct_name = s->u.create.vars[i].ts.struct_name;
                if (t == TYPE_BUF)
                    exist->buf_len = s->u.create.vars[i].ts.buf_len;
            }
        }
        break;
    case STMT_ASSIGN: {
        VarType vt = infer_expr(s->u.assign.value, sc, ft);
        /* 优先使用显式类型后缀, 支持同名不同型: a(int)=10, a(double)=3.14 */
        VarType at = s->u.assign.explicit_type.type;
        if (at == TYPE_UNKNOWN) at = vt;
        SymEntry *v = scope_lookup(sc, s->u.assign.name, at);
        if (v) {
            if (v->type == TYPE_UNKNOWN || v->type == 0) v->type = at;
            /* 指针赋值: 保存基类型，供后续 *p 解引用使用 */
            if (at == TYPE_POINTER)
                v->ptr_base = s->u.assign.value->ptr_base;
        } else {
            v = scope_add(sc, s->u.assign.name, at);
            if (at == TYPE_POINTER)
                v->ptr_base = s->u.assign.value->ptr_base;
        }
        if (at == TYPE_STRUCT && s->u.assign.explicit_type.struct_name)
            v->struct_name = s->u.assign.explicit_type.struct_name;
        break;
    }
    case STMT_FIELD_ASSIGN: {
        SymEntry *v = scope_lookup(sc, s->u.field_assign.base, TYPE_UNKNOWN);
        if (v && v->struct_name) {
            VarType fty = TYPE_INT;
            int idx = struct_field_lookup(v->struct_name, s->u.field_assign.field, &fty);
            if (idx >= 0) {
                VarType vt = infer_expr(s->u.field_assign.value, sc, ft);
                if (vt == TYPE_UNKNOWN || vt == 0) vt = fty;
                /* 目标类型只作生成层提示, 不改 value_type (P5 复合键) */
                s->u.field_assign.value->coerce_type = vt;
            } else {
                if (!g_maz_trust_programmer)
                    err_at(s->line, s->col, 1092,
                        "结构体 '%s' 没有字段 '%s'", v->struct_name,
                        s->u.field_assign.field ? s->u.field_assign.field : "?");
                infer_expr(s->u.field_assign.value, sc, ft);
            }
        } else {
            infer_expr(s->u.field_assign.value, sc, ft);
        }
        break;
    }
    case STMT_INDEX_ASSIGN: {
        SymEntry *v = scope_lookup(sc, s->u.index_assign.name, TYPE_UNKNOWN);
        VarType base_type = v ? v->type : TYPE_INT;
        infer_expr(s->u.index_assign.index, sc, ft);
        VarType val_type = infer_expr(s->u.index_assign.value, sc, ft);
        /* 目标类型只作生成层提示 (coerce_type), **绝不覆盖 value_type**:
         * value_type 是 P5 的 (name, type) 复合键退化依据, 覆盖它会让
         * nl_find_ident() 拿 TYPE_LONG_LONG 去查 create 成 TYPE_INT 的槽,
         * 落空报"变量未登记"。 */
        /* 如果是 box，值应为 i64 */
        if (base_type == TYPE_BOX && val_type != TYPE_LONG_LONG)
            s->u.index_assign.value->coerce_type = TYPE_LONG_LONG;
        /* 如果是 txt，值应为 int (字符码) */
        if ((base_type == TYPE_TXT) && val_type != TYPE_INT)
            s->u.index_assign.value->coerce_type = TYPE_INT;
        break;
    }
    case STMT_DEREF_ASSIGN: {
        infer_expr(s->u.deref_assign.ptr, sc, ft);
        VarType val_type = infer_expr(s->u.deref_assign.value, sc, ft);
        /* 显式类型标注优先: 将值类型设为目标类型, 便于代码生成器做类型转换 */
        VarType base = s->u.deref_assign.explicit_base;
        if (base == TYPE_UNKNOWN || base == 0) base = s->u.deref_assign.ptr->ptr_base;
        if (base != TYPE_UNKNOWN && base != 0 && val_type != base)
            s->u.deref_assign.value->coerce_type = base;  /* 同上: 不污染复合键 */
        break;
    }
    case STMT_RETURN:
        if (s->u.ret.value) infer_expr(s->u.ret.value, sc, ft);
        break;
    case STMT_OUT:
        for (int i = 0; i < s->u.io.count; i++)
            if (io_has_expr(&s->u.io.items[i]))
                infer_expr(s->u.io.items[i].expr, sc, ft);
        break;
    case STMT_IF:
        infer_expr(s->u.iff.cond, sc, ft);
        infer_block(s->u.iff.body, sc, ft);
        if (s->u.iff.else_body) infer_block(s->u.iff.else_body, sc, ft);
        break;
    case STMT_WHILE:
        infer_expr(s->u.whil.cond, sc, ft);
        infer_block(s->u.whil.body, sc, ft);
        break;
    case STMT_FOR:
        if (s->u.forr.init) infer_stmt(s->u.forr.init, sc, ft);
        infer_expr(s->u.forr.cond, sc, ft);
        if (s->u.forr.step) infer_stmt(s->u.forr.step, sc, ft);
        infer_block(s->u.forr.body, sc, ft);
        break;
    case STMT_EXPR:
        infer_expr(s->u.expr.expr, sc, ft);
        break;
    case STMT_BLOCK:
        infer_block(s, sc, ft);
        break;
    case STMT_FUNCTION: {
        Scope *fsc = scope_new(NULL);
        for (int i = 0; i < s->u.func.param_count; i++) {
            VarType pt = s->u.func.params[i].ts.type;
            if (pt == TYPE_UNKNOWN || pt == 0) pt = TYPE_INT;
            s->u.func.params[i].ts.type = pt;
            SymEntry *v = scope_add(fsc, s->u.func.params[i].name, pt);
            if (pt == TYPE_POINTER) v->ptr_base = s->u.func.params[i].ts.base;
        }
        infer_block(s->u.func.body, fsc, ft);
        store_func_scope(s->u.func.name, fsc, s->u.func.ret_type.type);
        break;
    }
    case STMT_MAIN: {
        Scope *fsc = scope_new(NULL);
        infer_block(s->u.mainn.body, fsc, ft);
        store_func_scope("__main__", fsc, TYPE_INT);
        break;
    }
    case STMT_HTTPS_GET:
    case STMT_HTTPS_POST:
    case STMT_READFILE:
        infer_io_chain(s, sc, ft);
        break;
    case STMT_ATOMIC:
        /* 原子/自旋锁首参必须是"地址": 推断后按类型检查, 不再一刀切只看 & 语法 */
        infer_expr(s->u.atomic.ptr, sc, ft);
        infer_expr(s->u.atomic.val, sc, ft);
        if (s->u.atomic.cmp) infer_expr(s->u.atomic.cmp, sc, ft);
        check_atomic_address(s->u.atomic.ptr, s->line, s->col,
                             s->u.atomic.op);
        break;
    case STMT_SPINLOCK:
        if (s->u.spinlock.lock_var) {
            infer_expr(s->u.spinlock.lock_var, sc, ft);
            if (strcmp(s->u.spinlock.op, "lock") == 0 ||
                strcmp(s->u.spinlock.op, "unlock") == 0)
                check_atomic_address(s->u.spinlock.lock_var, s->line, s->col,
                                     s->u.spinlock.op);
        }
        break;
    case STMT_WRITEFILE:
        infer_io_chain(s, sc, ft);
        break;
    case STMT_IN:
        infer_io_chain(s, sc, ft);
        break;
    case STMT_RUN_BLOCK:
        /* P1: 块内 in/out 复用同一个 infer_io_chain (C12 的 E1078 校验在此生效)。
         * §9: 脚本路径变量形式的 create / 类型核对。 */
        if (s->u.run_block.script_is_var) {
            SymEntry *v = scope_lookup(sc, s->u.run_block.script_var,
                                       s->u.run_block.script_var_type);
            if (!v)
                err_at(s->line, s->col, 1078,
                       "run 的脚本路径变量 '%s' 没 create 过 (或类型后置对不上), 编译器小姐不认",
                       s->u.run_block.script_var);
        }
        infer_block(s->u.run_block.body, sc, ft);
        break;
    case STMT_LET_TRANSFORM: {
        /* §8 编译期校验: 源/目标槽必须 create 过且类型匹配;
         * 自定义进位规则只允许用在浮点→整型方向。 */
        TypeSpec *sts = &s->u.let_transform.src_ts;
        TypeSpec *dts = &s->u.let_transform.dst_ts;
        if (sts->type == TYPE_UNKNOWN || sts->type == 0) sts->type = TYPE_INT;
        if (dts->type == TYPE_UNKNOWN || dts->type == 0) dts->type = TYPE_INT;
        SymEntry *sv = scope_lookup(sc, s->u.let_transform.src_name, sts->type);
        SymEntry *dv = scope_lookup(sc, s->u.let_transform.dst_name, dts->type);
        if (!sv)
            err_at(s->line, s->col, 1082,
                   "let 变换的源槽 '%s' (指定类型) 还没 create 过, 编译器小姐查无此人",
                   s->u.let_transform.src_name);
        if (!dv)
            err_at(s->line, s->col, 1082,
                   "let 变换的目标槽 '%s' (指定类型) 还没 create 过, 编译器小姐查无此人",
                   s->u.let_transform.dst_name);
        if (s->u.let_transform.has_rule &&
            !(sv && sv->type == TYPE_DOUBLE && dv && dv->type != TYPE_DOUBLE))
            err_at(s->line, s->col, 1086,
                   "自定义进位规则只能用在浮点→整型方向 (整→浮点是加宽, 无舍入)");
        break;
    }
    case STMT_SET_RUNTIME:
        /* §9: 解释器路径变量形式的 create / 类型核对 */
        /* §9: 解释器路径变量形式的 create / 类型核对 */
        if (s->u.set_runtime.path_is_var) {
            SymEntry *v = scope_lookup(sc, s->u.set_runtime.path_var,
                                       s->u.set_runtime.path_var_type);
            if (!v)
                err_at(s->line, s->col, 1078,
                       "set 的解释器路径变量 '%s' 没 create 过 (或类型后置对不上), 编译器小姐不认",
                       s->u.set_runtime.path_var);
        }
        break;
    case STMT_BREAK:
    case STMT_CONTINUE:
    case STMT_STRUCT:
        break;
    case STMT_TRY: {
        /* 推断 try 体 */
        Scope *try_sc = scope_new(sc);
        if (s->u.try_stmt.err_var) {
            /* 错误变量: 在 catch 作用域中可用 */
            scope_add(try_sc, s->u.try_stmt.err_var, TYPE_INT);
        }
        infer_block(s->u.try_stmt.body, try_sc, ft);
        if (s->u.try_stmt.catch_body)
            infer_block(s->u.try_stmt.catch_body, try_sc, ft);
        break;
    }
    case STMT_EXTERN:
        /* extern 声明: 无需类型推断, 参数类型已在解析时确定 */
        break;
    default:
        break;
    }
}

static void infer_program(Stmt *prog, FuncTable *ft) {
    collect_functions(prog, ft);
    Scope *global_sc = scope_new(NULL);
    for (Stmt *s = prog; s; s = s->next)
        infer_stmt(s, global_sc, ft);
}

/* M1S1: 独立、完整、后端无关的语义分析 pass。
 * 顺序固定: 类型推断 (填 AST 的 value_type/ptr_base) → 作用域/声明/左值/类型兼容。
 * 所有编译入口 (直译 / C / IR / OBJ / GUI) 都走这里, 语义错误在生成产物之前
 * 以固定 E 码 + [行:列] 报出并置 g_error_count, 因此 --force-c 也绕不过去,
 * 且 compile_c_mode 的"真报错不回退"分支会挡住自动回退。 */
static int semantic_check_program(Stmt *prog) {
    infer_program(prog, &g_ft);        /* 幂等: 后端重复调用不改变 AST 语义 */
    if (g_error_count > 0) return 1;
    if (!g_maz_trust_programmer && scope_check_program(prog) != 0) return 1;
    return (g_error_count > 0) ? 1 : 0;
}



/* ========== 优化 pass: 常量折叠 + 死代码消除 ========== */

/* 判断表达式是否为常量 */
static int is_const_expr(Expr *e) {
    if (!e) return 0;
    switch (e->type) {
    case EXPR_NUMBER: return 1;
    case EXPR_UNARY: return is_const_expr(e->u.unary.operand);
    case EXPR_BINARY:
        return is_const_expr(e->u.binary.left) && is_const_expr(e->u.binary.right);
    default: return 0;
    }
}

/* 常量折叠: 递归折叠表达式中的常量子表达式 */
static Expr *fold_expr(Expr *e) {
    if (!e) return e;
    switch (e->type) {
    case EXPR_BINARY: {
        e->u.binary.left = fold_expr(e->u.binary.left);
        e->u.binary.right = fold_expr(e->u.binary.right);
        /* 尝试折叠 */
        Expr *l = e->u.binary.left;
        Expr *r = e->u.binary.right;
        if (!is_const_expr(l) || !is_const_expr(r)) return e;

        VarType lt = l->value_type;
        VarType rt = r->value_type;
        int both_int = (lt == TYPE_INT || lt == TYPE_LONG_LONG || lt == TYPE_CHAR) &&
                       (rt == TYPE_INT || rt == TYPE_LONG_LONG || rt == TYPE_CHAR);
        int both_dbl = (lt == TYPE_DOUBLE || rt == TYPE_DOUBLE);

        if (both_int) {
            long long lv = l->u.num.ival;
            long long rv = r->u.num.ival;
            long long result = 0;
            int valid = 1;
            switch (e->u.binary.op) {
            case TOK_PLUS:    result = lv + rv; break;
            case TOK_MINUS: case TOK_MINUS_OP: result = lv - rv; break;
            case TOK_MUL:     result = lv * rv; break;
            case TOK_DIV:     result = (rv != 0) ? lv / rv : 0; break;
            case TOK_MOD:     result = (rv != 0) ? lv % rv : 0; break;
            case TOK_EQ:      result = (lv == rv) ? 1 : 0; break;
            case TOK_NE:      result = (lv != rv) ? 1 : 0; break;
            case TOK_GE:      result = (lv >= rv) ? 1 : 0; break;
            case TOK_LE:      result = (lv <= rv) ? 1 : 0; break;
            case TOK_GT_OP:   result = (lv > rv) ? 1 : 0; break;
            case TOK_LT_OP:   result = (lv < rv) ? 1 : 0; break;
            default: valid = 0; break;
            }
            if (valid) {
                e->type = EXPR_NUMBER;
                e->u.num.ival = result;
                e->u.num.is_int = 1;
                e->value_type = (e->u.binary.op >= TOK_EQ && e->u.binary.op <= TOK_LT_OP)
                                ? TYPE_INT : promote_type(lt, rt);
                return e;
            }
        } else if (both_dbl) {
            /* 至少一个是 double */
            double lv = l->u.num.is_int ? (double)l->u.num.ival : l->u.num.dval;
            double rv = r->u.num.is_int ? (double)r->u.num.ival : r->u.num.dval;
            double result = 0;
            int valid = 1;
            switch (e->u.binary.op) {
            case TOK_PLUS:    result = lv + rv; break;
            case TOK_MINUS: case TOK_MINUS_OP: result = lv - rv; break;
            case TOK_MUL:     result = lv * rv; break;
            case TOK_DIV:     result = (rv != 0) ? lv / rv : 0; break;
            case TOK_EQ:      result = (lv == rv) ? 1 : 0; break;
            case TOK_NE:      result = (lv != rv) ? 1 : 0; break;
            case TOK_GE:      result = (lv >= rv) ? 1 : 0; break;
            case TOK_LE:      result = (lv <= rv) ? 1 : 0; break;
            case TOK_GT_OP:   result = (lv > rv) ? 1 : 0; break;
            case TOK_LT_OP:   result = (lv < rv) ? 1 : 0; break;
            default: valid = 0; break;
            }
            if (valid) {
                int is_cmp = (e->u.binary.op >= TOK_EQ && e->u.binary.op <= TOK_LT_OP);
                e->type = EXPR_NUMBER;
                if (is_cmp) {
                    e->u.num.ival = (long long)result;
                    e->u.num.is_int = 1;
                    e->value_type = TYPE_INT;
                } else {
                    e->u.num.dval = result;
                    e->u.num.is_int = 0;
                    e->value_type = TYPE_DOUBLE;
                }
                return e;
            }
        }
        return e;
    }
    case EXPR_UNARY: {
        e->u.unary.operand = fold_expr(e->u.unary.operand);
        Expr *operand = e->u.unary.operand;
        if (!is_const_expr(operand)) return e;
        if (operand->u.num.is_int) {
            long long v = operand->u.num.ival;
            if (e->u.unary.op == TOK_MINUS || e->u.unary.op == TOK_MINUS_OP) {
                e->type = EXPR_NUMBER;
                e->u.num.ival = -v;
                e->u.num.is_int = 1;
                e->value_type = operand->value_type;
                return e;
            }
            if (e->u.unary.op == TOK_NOT) {
                e->type = EXPR_NUMBER;
                e->u.num.ival = (v == 0) ? 1 : 0;
                e->u.num.is_int = 1;
                e->value_type = TYPE_INT;
                return e;
            }
            if (e->u.unary.op == TOK_BIT_NOT) {
                e->type = EXPR_NUMBER;
                e->u.num.ival = ~v;
                e->u.num.is_int = 1;
                e->value_type = TYPE_INT;
                return e;
            }
        } else {
            double v = operand->u.num.dval;
            if (e->u.unary.op == TOK_MINUS || e->u.unary.op == TOK_MINUS_OP) {
                e->type = EXPR_NUMBER;
                e->u.num.dval = -v;
                e->u.num.is_int = 0;
                e->value_type = TYPE_DOUBLE;
                return e;
            }
            if (e->u.unary.op == TOK_NOT) {
                e->type = EXPR_NUMBER;
                e->u.num.ival = (v == 0.0) ? 1 : 0;
                e->u.num.is_int = 1;
                e->value_type = TYPE_INT;
                return e;
            }
        }
        return e;
    }
    case EXPR_DEREF:
        /* 折叠解引用内部的指针表达式 (如 *(addr + 8) 中的 addr + 8) */
        e->u.deref.ptr = fold_expr(e->u.deref.ptr);
        return e;
    case EXPR_FIELD:
        e->u.field.base = fold_expr(e->u.field.base);
        return e;
    case EXPR_ADDRESSOF:
        return e;
    case EXPR_TRY_MARK:
        e->u.try_mark.expr = fold_expr(e->u.try_mark.expr);
        return e;
    default:
        return e;
    }
}

/* 对语句中的表达式执行常量折叠 */
static void fold_stmt(Stmt *s) {
    if (!s) return;
    switch (s->type) {
    case STMT_ASSIGN:
        s->u.assign.value = fold_expr(s->u.assign.value);
        break;
    case STMT_INDEX_ASSIGN:
        s->u.index_assign.index = fold_expr(s->u.index_assign.index);
        s->u.index_assign.value = fold_expr(s->u.index_assign.value);
        break;
    case STMT_DEREF_ASSIGN:
        s->u.deref_assign.ptr = fold_expr(s->u.deref_assign.ptr);
        s->u.deref_assign.value = fold_expr(s->u.deref_assign.value);
        break;
    case STMT_RETURN:
        if (s->u.ret.value) s->u.ret.value = fold_expr(s->u.ret.value);
        break;
    case STMT_OUT:
        for (int i = 0; i < s->u.io.count; i++)
            if (io_has_expr(&s->u.io.items[i]))
                s->u.io.items[i].expr = fold_expr(s->u.io.items[i].expr);
        break;
    case STMT_IF:
        s->u.iff.cond = fold_expr(s->u.iff.cond);
        if (s->u.iff.body) {
            if (s->u.iff.body->type == STMT_BLOCK)
                for (Stmt *st = s->u.iff.body->u.block.body; st; st = st->next) fold_stmt(st);
            else fold_stmt(s->u.iff.body);
        }
        if (s->u.iff.else_body) {
            if (s->u.iff.else_body->type == STMT_BLOCK)
                for (Stmt *st = s->u.iff.else_body->u.block.body; st; st = st->next) fold_stmt(st);
            else fold_stmt(s->u.iff.else_body);
        }
        break;
    case STMT_WHILE:
        s->u.whil.cond = fold_expr(s->u.whil.cond);
        if (s->u.whil.body) {
            if (s->u.whil.body->type == STMT_BLOCK)
                for (Stmt *st = s->u.whil.body->u.block.body; st; st = st->next) fold_stmt(st);
            else fold_stmt(s->u.whil.body);
        }
        break;
    case STMT_FOR:
        if (s->u.forr.init) fold_stmt(s->u.forr.init);
        if (s->u.forr.cond) s->u.forr.cond = fold_expr(s->u.forr.cond);
        if (s->u.forr.step) fold_stmt(s->u.forr.step);
        if (s->u.forr.body) {
            if (s->u.forr.body->type == STMT_BLOCK)
                for (Stmt *st = s->u.forr.body->u.block.body; st; st = st->next) fold_stmt(st);
            else fold_stmt(s->u.forr.body);
        }
        break;
    case STMT_EXPR:
        s->u.expr.expr = fold_expr(s->u.expr.expr);
        break;
    case STMT_BLOCK:
        for (Stmt *st = s->u.block.body; st; st = st->next) fold_stmt(st);
        break;
    case STMT_RUN_BLOCK:
        if (s->u.run_block.body && s->u.run_block.body->type == STMT_BLOCK)
            for (Stmt *st = s->u.run_block.body->u.block.body; st; st = st->next)
                fold_stmt(st);
        break;    case STMT_LET_TRANSFORM: break;  /* §8: 无常量可折叠 */
    case STMT_FUNCTION: {
        if (s->u.func.body) {
            if (s->u.func.body->type == STMT_BLOCK)
                for (Stmt *st = s->u.func.body->u.block.body; st; st = st->next) fold_stmt(st);
            else fold_stmt(s->u.func.body);
        }
        break;
    }
    case STMT_MAIN: {
        if (s->u.mainn.body) {
            if (s->u.mainn.body->type == STMT_BLOCK)
                for (Stmt *st = s->u.mainn.body->u.block.body; st; st = st->next) fold_stmt(st);
            else fold_stmt(s->u.mainn.body);
        }
        break;
    }
    case STMT_TRY: {
        if (s->u.try_stmt.body) {
            if (s->u.try_stmt.body->type == STMT_BLOCK)
                for (Stmt *st = s->u.try_stmt.body->u.block.body; st; st = st->next) fold_stmt(st);
            else fold_stmt(s->u.try_stmt.body);
        }
        if (s->u.try_stmt.catch_body) {
            if (s->u.try_stmt.catch_body->type == STMT_BLOCK)
                for (Stmt *st = s->u.try_stmt.catch_body->u.block.body; st; st = st->next) fold_stmt(st);
            else fold_stmt(s->u.try_stmt.catch_body);
        }
        break;
    }
    default:
        break;
    }
}

/* 死代码消除: 移除不可达语句 */
static void dce_block(Stmt *blk) {
    if (!blk || blk->type != STMT_BLOCK) return;
    Stmt *prev = NULL;
    Stmt *curr = blk->u.block.body;
    int reached_terminator = 0;

    while (curr) {
        if (reached_terminator) {
            /* 移除不可达语句 */
            Stmt *next = curr->next;
            if (prev) prev->next = next;
            else blk->u.block.body = next;
            curr = next;
            continue;
        }

        /* 递归处理嵌套块 */
        switch (curr->type) {
        case STMT_IF: {
            /* 检查条件是否为常量 */
            Expr *cond = curr->u.iff.cond;
            if (is_const_expr(cond)) {
                long long cv = cond->u.num.is_int ? cond->u.num.ival :
                               (cond->u.num.dval != 0.0 ? 1 : 0);
                if (cv) {
                    /* 条件恒真: 用 body 替换 if 语句 */
                    Stmt *body = curr->u.iff.body;
                    if (body && body->type == STMT_BLOCK) {
                        Stmt *last = body->u.block.body;
                        if (last) {
                            while (last->next) last = last->next;
                            last->next = curr->next;
                            if (prev) prev->next = body->u.block.body;
                            else blk->u.block.body = body->u.block.body;
                        }
                    }
                } else {
                    /* 条件恒假: 如果有 else_body 则用 else_body 替换, 否则移除整个 if */
                    Stmt *replace = curr->u.iff.else_body;
                    if (replace && replace->type == STMT_BLOCK) {
                        Stmt *last = replace->u.block.body;
                        if (last) {
                            while (last->next) last = last->next;
                            last->next = curr->next;
                            if (prev) prev->next = replace->u.block.body;
                            else blk->u.block.body = replace->u.block.body;
                        }
                    } else {
                        Stmt *next = curr->next;
                        if (prev) prev->next = next;
                        else blk->u.block.body = next;
                        curr = next;
                        continue;
                    }
                }
            }
            if (curr->u.iff.body) dce_block(curr->u.iff.body);
            if (curr->u.iff.else_body) dce_block(curr->u.iff.else_body);
            break;
        }
        case STMT_WHILE: {
            Expr *cond = curr->u.whil.cond;
            if (is_const_expr(cond)) {
                long long cv = cond->u.num.is_int ? cond->u.num.ival :
                               (cond->u.num.dval != 0.0 ? 1 : 0);
                if (!cv) {
                    /* 条件恒假: 移除 while */
                    Stmt *next = curr->next;
                    if (prev) prev->next = next;
                    else blk->u.block.body = next;
                    curr = next;
                    continue;
                }
            }
            if (curr->u.whil.body) dce_block(curr->u.whil.body);
            break;
        }
        case STMT_FOR: {
            if (curr->u.forr.cond && is_const_expr(curr->u.forr.cond)) {
                long long cv = curr->u.forr.cond->u.num.is_int ?
                               curr->u.forr.cond->u.num.ival :
                               (curr->u.forr.cond->u.num.dval != 0.0 ? 1 : 0);
                if (!cv) {
                    /* 条件恒假: 移除 for */
                    Stmt *next = curr->next;
                    if (prev) prev->next = next;
                    else blk->u.block.body = next;
                    curr = next;
                    continue;
                }
            }
            if (curr->u.forr.body) dce_block(curr->u.forr.body);
            break;
        }
        case STMT_BLOCK:
            dce_block(curr);
            break;
        case STMT_RUN_BLOCK:
            if (curr->u.run_block.body) dce_block(curr->u.run_block.body);
            break;        case STMT_LET_TRANSFORM: break;  /* §8: 有副作用, 不可删 */
        case STMT_FUNCTION:
            if (curr->u.func.body) dce_block(curr->u.func.body);
            break;
        case STMT_MAIN:
            if (curr->u.mainn.body) dce_block(curr->u.mainn.body);
            break;
        case STMT_RETURN:
        case STMT_GOTO:
        case STMT_BREAK:
        case STMT_CONTINUE:
            reached_terminator = 1;
            break;
        case STMT_STRUCT:
            break;
        case STMT_TRY:
            if (curr->u.try_stmt.body) dce_block(curr->u.try_stmt.body);
            if (curr->u.try_stmt.catch_body) dce_block(curr->u.try_stmt.catch_body);
            break;
        default:
            break;
        }

        prev = curr;
        curr = curr->next;
    }
}

/* 优化入口 */
static void optimize_program(Stmt *prog, int opt_level) {
    if (opt_level <= 0) return;
    for (Stmt *s = prog; s; s = s->next) {
        fold_stmt(s);
    }
    if (opt_level >= 1) {
        for (Stmt *s = prog; s; s = s->next) {
            if (s->type == STMT_FUNCTION && s->u.func.body)
                dce_block(s->u.func.body);
            else if (s->type == STMT_MAIN && s->u.mainn.body)
                dce_block(s->u.mainn.body);
        }
    }
}

/* ========== LLVM IR 生成器 ========== */

typedef struct { char str[128]; VarType type; } IRVal;

typedef struct StrConst {
    char *content;
    int len;
    int id;
    struct StrConst *next;
} StrConst;

typedef struct {
    char *buf;
    size_t len, cap;
} DbgBuf;

static void dbg_init(DbgBuf *d) {
    d->cap = 8192; d->len = 0;
    d->buf = (char*)malloc(d->cap);
    d->buf[0] = '\0';
}

static void dbg_append(DbgBuf *d, const char *fmt, ...) {
    va_list ap;
    while (1) {
        va_start(ap, fmt);
        int n = vsnprintf(d->buf + d->len, d->cap - d->len, fmt, ap);
        va_end(ap);
        if (n < 0) break;
        if ((size_t)n < d->cap - d->len) { d->len += n; break; }
        d->cap = (d->len + n + 1) * 2;
        d->buf = (char*)realloc(d->buf, d->cap);
    }
}

typedef struct {
    FILE *out;
    DbgBuf dbg;
    int reg;
    int bb;
    int dbg_id;
    Scope *scope;
    FuncTable *ft;
    StrConst *strs;
    int str_count;
    const char *src_file;
    const char *src_dir;
    int cur_func_md;
    int debug;
    int opt_level;
    /* 循环栈 */
    int loop_brk[64];
    int loop_cont[64];
    int loop_depth;
    /* 当前函数返回类型 */
    VarType cur_ret_type;
    /* 标签表 (goto/label) */
    struct { char name[64]; int bb; } labels[256];
    int label_count;
    /* 错误处理: try/catch 错误跳转目标 */
    int try_error_bb;   /* -1 表示没有活跃的 try, 否则是 catch 块 BB */
    int try_merge_bb;   /* try/catch 合并后的 BB */
} IRGen;

static const char *ir_type_str(VarType t) {
    switch (t) {
        case TYPE_INT:       return "i32";
        case TYPE_LONG_LONG: return "i64";
        case TYPE_DOUBLE:    return "double";
        case TYPE_CHAR:      return "i32";
        case TYPE_TXT:       return "i8*";
        case TYPE_BOX:       return "%struct.MazBox*";
        case TYPE_POINTER:   return "i64";
        case TYPE_STRUCT:    return "i8*";
        case TYPE_U8:        return "i8";
        case TYPE_U16:       return "i16";
        case TYPE_U32:       return "i32";
        case TYPE_U64:       return "i64";
        case TYPE_S8:        return "i8";
        case TYPE_S16:       return "i16";
        case TYPE_S32:       return "i32";
        case TYPE_S64:       return "i64";
        default:             return "i32";
    }
}

static int ir_newreg(IRGen *g) { return ++g->reg; }
static int ir_newbb(IRGen *g) { return ++g->bb; }

static void ir_emit(IRGen *g, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    vfprintf(g->out, fmt, ap);
    va_end(ap);
    fputc('\n', g->out);
}

static void ir_emit_raw(IRGen *g, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    vfprintf(g->out, fmt, ap);
    va_end(ap);
}

/* 带调试信息的指令 */
static void ir_emit_dbg(IRGen *g, int line, const char *fmt, ...) {
    fprintf(g->out, "  ");
    va_list ap; va_start(ap, fmt);
    vfprintf(g->out, fmt, ap);
    va_end(ap);
    if (g->debug && line > 0) {
        int did = ++g->dbg_id;
        fprintf(g->out, ", !dbg !%d", did);
        dbg_append(&g->dbg, "!%d = !DILocation(line: %d, column: 1, scope: !%d)\n",
                   did, line, g->cur_func_md);
    }
    fputc('\n', g->out);
}

/* 不带调试信息的指令 */
static void ir_emit_nd(IRGen *g, const char *fmt, ...) {
    fprintf(g->out, "  ");
    va_list ap; va_start(ap, fmt);
    vfprintf(g->out, fmt, ap);
    va_end(ap);
    fputc('\n', g->out);
}

/* 获取字符串常量ID */
static int ir_get_string(IRGen *g, const char *s) {
    int len = (int)strlen(s);
    for (StrConst *c = g->strs; c; c = c->next) {
        if (c->len == len && memcmp(c->content, s, len) == 0)
            return c->id;
    }
    StrConst *c = (StrConst*)calloc(1, sizeof(StrConst));
    c->content = strdup(s);
    c->len = len;
    c->id = g->str_count++;
    c->next = g->strs;
    g->strs = c;
    return c->id;
}

/* LLVM字符串转义 */
static void ir_escape_string(FILE *out, const char *s, int len) {
    for (int i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '\\') fprintf(out, "\\\\");
        else if (c == '"') fprintf(out, "\\22");
        else if (c >= 32 && c < 127) fputc(c, out);
        else fprintf(out, "\\%02X", c);
    }
}

/* 类型转换: int <-> double, int <-> long, 等 */
static IRVal ir_convert(IRGen *g, IRVal v, VarType target, int line) {
    (void)line;
    if (v.type == target) return v;
    IRVal r;
    r.type = target;

    if (target == TYPE_DOUBLE && v.type != TYPE_DOUBLE) {
        int reg = ir_newreg(g);
        const char *op = (v.type == TYPE_LONG_LONG) ? "sitofp" : "sitofp";
        const char *from = (v.type == TYPE_LONG_LONG) ? "i64" : "i32";
        ir_emit_nd(g, "%%r%d = %s %s %s to double", reg, op, from, v.str);
        snprintf(r.str, sizeof(r.str), "%%r%d", reg);
        return r;
    }
    if (v.type == TYPE_DOUBLE && target != TYPE_DOUBLE) {
        int reg = ir_newreg(g);
        const char *to = (target == TYPE_LONG_LONG) ? "i64" : "i32";
        ir_emit_nd(g, "%%r%d = fptosi double %s to %s", reg, v.str, to);
        snprintf(r.str, sizeof(r.str), "%%r%d", reg);
        return r;
    }
    if (target == TYPE_LONG_LONG && v.type == TYPE_INT) {
        int reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = sext i32 %s to i64", reg, v.str);
        snprintf(r.str, sizeof(r.str), "%%r%d", reg);
        return r;
    }
    /* 字符串指针 (i8*) ↔ 整数地址: 内核里字符串常量常作 int 地址传递 */
    if ((target == TYPE_LONG_LONG || target == TYPE_INT) &&
        (v.type == TYPE_TXT)) {
        int reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = ptrtoint i8* %s to %s", reg, v.str,
                   (target == TYPE_LONG_LONG) ? "i64" : "i32");
        snprintf(r.str, sizeof(r.str), "%%r%d", reg);
        return r;
    }
    if ((target == TYPE_TXT) && v.type == TYPE_LONG_LONG) {
        int reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = inttoptr i64 %s to i8*", reg, v.str);
        snprintf(r.str, sizeof(r.str), "%%r%d", reg);
        return r;
    }
    if (target == TYPE_INT && v.type == TYPE_LONG_LONG) {
        int reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = trunc i64 %s to i32", reg, v.str);
        snprintf(r.str, sizeof(r.str), "%%r%d", reg);
        return r;
    }
    if (target == TYPE_LONG_LONG && v.type == TYPE_CHAR) {
        int reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = sext i32 %s to i64", reg, v.str);
        snprintf(r.str, sizeof(r.str), "%%r%d", reg);
        return r;
    }
    if (target == TYPE_INT && v.type == TYPE_CHAR) {
        return v; /* char 已是 i32 */
    }
    if (target == TYPE_CHAR && (v.type == TYPE_INT || v.type == TYPE_LONG_LONG)) {
        if (v.type == TYPE_LONG_LONG) {
            int reg = ir_newreg(g);
            ir_emit_nd(g, "%%r%d = trunc i64 %s to i32", reg, v.str);
            snprintf(r.str, sizeof(r.str), "%%r%d", reg);
            return r;
        }
        return v;
    }
    /* 默认: 不转换 */
    return v;
}

/* 将任意值转为 i1 (布尔) */
static IRVal ir_to_bool(IRGen *g, IRVal v, int line) {
    (void)line;
    IRVal r;
    r.type = TYPE_INT;
    if (v.type == TYPE_INT) {
        int reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = icmp ne i32 %s, 0", reg, v.str);
        snprintf(r.str, sizeof(r.str), "%%r%d", reg);
    } else if (v.type == TYPE_LONG_LONG) {
        int reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = icmp ne i64 %s, 0", reg, v.str);
        snprintf(r.str, sizeof(r.str), "%%r%d", reg);
    } else if (v.type == TYPE_DOUBLE) {
        int reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = fcmp one double %s, 0.000000e+00", reg, v.str);
        snprintf(r.str, sizeof(r.str), "%%r%d", reg);
    } else if (v.type == TYPE_TXT) {
        int reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = icmp ne i8* %s, null", reg, v.str);
        snprintf(r.str, sizeof(r.str), "%%r%d", reg);
    } else if (v.type == TYPE_BOX) {
        int reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = icmp ne %%struct.MazBox* %s, null", reg, v.str);
        snprintf(r.str, sizeof(r.str), "%%r%d", reg);
    } else if (v.type == TYPE_STRUCT) {
        int reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = icmp ne i8* %s, null", reg, v.str);
        snprintf(r.str, sizeof(r.str), "%%r%d", reg);
    } else {
        snprintf(r.str, sizeof(r.str), "%s", v.str);
    }
    return r;
}

/* 标签管理 */
static int ir_label_find(IRGen *g, const char *name) {
    for (int i = 0; i < g->label_count; i++)
        if (strcmp(g->labels[i].name, name) == 0) return g->labels[i].bb;
    return -1;
}

static int ir_label_get_or_alloc(IRGen *g, const char *name) {
    int bb = ir_label_find(g, name);
    if (bb >= 0) return bb;
    if (g->label_count >= 256) return -1;
    bb = ir_newbb(g);
    strncpy(g->labels[g->label_count].name, name, 63);
    g->labels[g->label_count].name[63] = 0;
    g->labels[g->label_count].bb = bb;
    g->label_count++;
    return bb;
}

/* 预扫描块中的标签，为每个标签分配基本块号 */
static void ir_prescan_labels(IRGen *g, Stmt *blk) {
    if (!blk) return;
    if (blk->type == STMT_BLOCK) {
        for (Stmt *s = blk->u.block.body; s; s = s->next)
            if (s->type == STMT_LABEL)
                ir_label_get_or_alloc(g, s->u.jump.name);
    } else if (blk->type == STMT_LABEL) {
        ir_label_get_or_alloc(g, blk->u.jump.name);
    }
}

/* 前向声明 */
static IRVal ir_gen_expr(IRGen *g, Expr *e);
static void ir_gen_stmt(IRGen *g, Stmt *s);
static void ir_gen_block(IRGen *g, Stmt *blk);

/* 生成字符串常量的 GEP 引用 */
static void ir_str_gep(IRGen *g, int sid, char *out, size_t outsz) {
    StrConst *c = g->strs;
    while (c && c->id != sid) c = c->next;
    int len = c ? c->len + 1 : 1;
    snprintf(out, outsz, "getelementptr inbounds ([%d x i8], [%d x i8]* @.str.%d, i32 0, i32 0)",
             len, len, sid);
}

/* 表达式生成器 */
static IRVal ir_gen_expr(IRGen *g, Expr *e) {
    if (!e) {
        IRVal r = {"0", TYPE_INT};
        return r;
    }
    int line = e->line ? e->line : 1;

    switch (e->type) {
    case EXPR_NUMBER: {
        IRVal r;
        if (e->u.num.is_int) {
            r.type = TYPE_INT;
            snprintf(r.str, sizeof(r.str), "%lld", e->u.num.ival);
        } else {
            r.type = TYPE_DOUBLE;
            snprintf(r.str, sizeof(r.str), "0x%016llX", *(unsigned long long*)&e->u.num.dval);
        }
        return r;
    }
    case EXPR_STRING: {
        int sid = ir_get_string(g, e->u.str.s);
        char gep[256];
        ir_str_gep(g, sid, gep, sizeof(gep));
        IRVal r;
        r.type = TYPE_TXT;
        if (g_freestanding) {
            /* freestanding 内核无 libc: 字符串常量只读, 直接返回常量地址 */
            snprintf(r.str, sizeof(r.str), "%s", gep);
            return r;
        }
        /* 堆拷贝以支持可变性 */
        int reg = ir_newreg(g);
        ir_emit_dbg(g, line, "%%r%d = call i8* @maz_str_dup(i8* %s)", reg, gep);
        snprintf(r.str, sizeof(r.str), "%%r%d", reg);
        return r;
    }
    case EXPR_IDENT: {
        SymEntry *v = scope_lookup(g->scope, e->u.ident.name, e->u.ident.explicit_type.type);
        if (!v || v->alloca_reg < 0) {
            IRVal r = {"0", TYPE_INT};
            return r;
        }
        int reg = ir_newreg(g);
        const char *ty = ir_type_str(v->type);
        ir_emit_dbg(g, line, "%%r%d = load %s, %s* %%v%d", reg, ty, ty, v->alloca_reg);
        IRVal r;
        r.type = v->type;
        snprintf(r.str, sizeof(r.str), "%%r%d", reg);
        return r;
    }
    case EXPR_BINARY: {
        VarType lt = e->u.binary.left->value_type;
        VarType rt = e->u.binary.right->value_type;

        /* 字符串拼接: + */
        if (e->u.binary.op == TOK_PLUS &&
            (lt == TYPE_TXT || rt == TYPE_TXT)) {
            IRVal l = ir_gen_expr(g, e->u.binary.left);
            IRVal r2 = ir_gen_expr(g, e->u.binary.right);
            /* 确保都是 i8* */
            if (l.type != TYPE_TXT) {
                /* 转换为字符串 */
                int reg = ir_newreg(g);
                if (l.type == TYPE_DOUBLE) {
                    ir_emit_nd(g, "%%r%d = call i8* @maz_dtos(double %s)", reg, l.str);
                } else if (l.type == TYPE_LONG_LONG) {
                    ir_emit_nd(g, "%%r%d = call i8* @maz_ltos(i64 %s)", reg, l.str);
                } else {
                    ir_emit_nd(g, "%%r%d = call i8* @maz_itos(i32 %s)", reg, l.str);
                }
                snprintf(l.str, sizeof(l.str), "%%r%d", reg);
                l.type = TYPE_TXT;
            }
            if (r2.type != TYPE_TXT) {
                int reg = ir_newreg(g);
                if (r2.type == TYPE_DOUBLE) {
                    ir_emit_nd(g, "%%r%d = call i8* @maz_dtos(double %s)", reg, r2.str);
                } else if (r2.type == TYPE_LONG_LONG) {
                    ir_emit_nd(g, "%%r%d = call i8* @maz_ltos(i64 %s)", reg, r2.str);
                } else {
                    ir_emit_nd(g, "%%r%d = call i8* @maz_itos(i32 %s)", reg, r2.str);
                }
                snprintf(r2.str, sizeof(r2.str), "%%r%d", reg);
                r2.type = TYPE_TXT;
            }
            int reg = ir_newreg(g);
            ir_emit_dbg(g, line, "%%r%d = call i8* @maz_str_concat(i8* %s, i8* %s)",
                        reg, l.str, r2.str);
            IRVal r;
            r.type = TYPE_TXT;
            snprintf(r.str, sizeof(r.str), "%%r%d", reg);
            return r;
        }

        /* 字符串比较 */
        if ((lt == TYPE_TXT || rt == TYPE_TXT) &&
            (e->u.binary.op == TOK_EQ || e->u.binary.op == TOK_NE ||
             e->u.binary.op == TOK_GT_OP || e->u.binary.op == TOK_LT_OP ||
             e->u.binary.op == TOK_GE || e->u.binary.op == TOK_LE)) {
            IRVal l = ir_gen_expr(g, e->u.binary.left);
            IRVal r2 = ir_gen_expr(g, e->u.binary.right);
            int cmp_reg = ir_newreg(g);
            ir_emit_nd(g, "%%r%d = call i32 @maz_str_cmp(i8* %s, i8* %s)",
                       cmp_reg, l.str, r2.str);
            int reg = ir_newreg(g);
            const char *pred;
            switch (e->u.binary.op) {
                case TOK_EQ:    pred = "eq"; break;
                case TOK_NE:    pred = "ne"; break;
                case TOK_GT_OP: pred = "sgt"; break;
                case TOK_LT_OP: pred = "slt"; break;
                case TOK_GE:    pred = "sge"; break;
                case TOK_LE:    pred = "sle"; break;
                default:        pred = "eq"; break;
            }
            ir_emit_nd(g, "%%r%d = icmp %s i32 %%r%d, 0", reg, pred, cmp_reg);
            int zext = ir_newreg(g);
            ir_emit_nd(g, "%%r%d = zext i1 %%r%d to i32", zext, reg);
            IRVal r;
            r.type = TYPE_INT;
            snprintf(r.str, sizeof(r.str), "%%r%d", zext);
            return r;
        }

        /* 普通算术/比较 */
        IRVal l = ir_gen_expr(g, e->u.binary.left);
        IRVal r2 = ir_gen_expr(g, e->u.binary.right);
        VarType promote = promote_type(l.type, r2.type);

        l = ir_convert(g, l, promote, line);
        r2 = ir_convert(g, r2, promote, line);

        int reg = ir_newreg(g);
        const char *ty = ir_type_str(promote);

        switch (e->u.binary.op) {
        case TOK_PLUS:
            if (promote == TYPE_DOUBLE)
                ir_emit_nd(g, "%%r%d = fadd double %s, %s", reg, l.str, r2.str);
            else
                ir_emit_nd(g, "%%r%d = add %s %s, %s", reg, ty, l.str, r2.str);
            break;
        case TOK_MINUS: case TOK_MINUS_OP:
            if (promote == TYPE_DOUBLE)
                ir_emit_nd(g, "%%r%d = fsub double %s, %s", reg, l.str, r2.str);
            else
                ir_emit_nd(g, "%%r%d = sub %s %s, %s", reg, ty, l.str, r2.str);
            break;
        case TOK_MUL:
            if (promote == TYPE_DOUBLE)
                ir_emit_nd(g, "%%r%d = fmul double %s, %s", reg, l.str, r2.str);
            else
                ir_emit_nd(g, "%%r%d = mul %s %s, %s", reg, ty, l.str, r2.str);
            break;
        case TOK_DIV:
            if (promote == TYPE_DOUBLE)
                ir_emit_nd(g, "%%r%d = fdiv double %s, %s", reg, l.str, r2.str);
            else if (promote == TYPE_LONG_LONG)
                ir_emit_nd(g, "%%r%d = sdiv i64 %s, %s", reg, l.str, r2.str);
            else
                ir_emit_nd(g, "%%r%d = sdiv i32 %s, %s", reg, l.str, r2.str);
            break;
        case TOK_MOD:
            if (promote == TYPE_LONG_LONG)
                ir_emit_nd(g, "%%r%d = srem i64 %s, %s", reg, l.str, r2.str);
            else
                ir_emit_nd(g, "%%r%d = srem i32 %s, %s", reg, l.str, r2.str);
            break;
        case TOK_SHL:
            ir_emit_nd(g, "%%r%d = shl %s %s, %s", reg, ty, l.str, r2.str);
            break;
        case TOK_SHR:
            ir_emit_nd(g, "%%r%d = ashr %s %s, %s", reg, ty, l.str, r2.str);
            break;
        case TOK_BIT_OR:
            ir_emit_nd(g, "%%r%d = or %s %s, %s", reg, ty, l.str, r2.str);
            break;
        case TOK_BIT_XOR:
            ir_emit_nd(g, "%%r%d = xor %s %s, %s", reg, ty, l.str, r2.str);
            break;
        case TOK_AMPERSAND:
            ir_emit_nd(g, "%%r%d = and %s %s, %s", reg, ty, l.str, r2.str);
            break;
        case TOK_LAND: case TOK_LOR: {
            /* 备选 IR 模式: 非短路实现 (两侧都求值, 用逻辑与/或)。
             * 主力直译后端走真正的短路求值。 */
            const char *lop = (e->u.binary.op == TOK_LAND) ? "and" : "or";
            /* 先把操作数规整成 i1 (非0即真) */
            int a = ir_newreg(g), b = ir_newreg(g);
            if (promote == TYPE_DOUBLE) {
                ir_emit_nd(g, "%%r%d = fcmp one double %s, 0.0", a, l.str);
                ir_emit_nd(g, "%%r%d = fcmp one double %s, 0.0", b, r2.str);
            } else {
                ir_emit_nd(g, "%%r%d = icmp ne %s %s, 0", a, ty, l.str);
                ir_emit_nd(g, "%%r%d = icmp ne %s %s, 0", b, ty, r2.str);
            }
            ir_emit_nd(g, "%%r%d = %s i1 %%r%d, %%r%d", reg, lop, a, b);
            int z = ir_newreg(g);
            ir_emit_nd(g, "%%r%d = zext i1 %%r%d to i32", z, reg);
            reg = z;
            break;
        }
        case TOK_EQ: case TOK_NE: case TOK_GE: case TOK_LE:
        case TOK_GT_OP: case TOK_LT_OP: {
            const char *pred;
            switch (e->u.binary.op) {
                case TOK_EQ:    pred = "eq"; break;
                case TOK_NE:    pred = "ne"; break;
                case TOK_GE:    pred = "sge"; break;
                case TOK_LE:    pred = "sle"; break;
                case TOK_GT_OP: pred = "sgt"; break;
                case TOK_LT_OP: pred = "slt"; break;
                default:        pred = "eq"; break;
            }
            if (promote == TYPE_DOUBLE)
                ir_emit_nd(g, "%%r%d = fcmp %s double %s, %s", reg, pred, l.str, r2.str);
            else
                ir_emit_nd(g, "%%r%d = icmp %s %s %s, %s", reg, pred, ty, l.str, r2.str);
            int zext = ir_newreg(g);
            ir_emit_nd(g, "%%r%d = zext i1 %%r%d to i32", zext, reg);
            reg = zext;
            break;
        }
        default:
            ir_emit_nd(g, "%%r%d = add %s %s, %s", reg, ty, l.str, r2.str);
            break;
        }

        IRVal r;
        r.type = (e->u.binary.op >= TOK_EQ && e->u.binary.op <= TOK_LT_OP) ? TYPE_INT : promote;
        if (e->u.binary.op == TOK_LAND || e->u.binary.op == TOK_LOR) r.type = TYPE_INT;
        snprintf(r.str, sizeof(r.str), "%%r%d", reg);
        return r;
    }
    case EXPR_UNARY: {
        IRVal operand = ir_gen_expr(g, e->u.unary.operand);
        int reg = ir_newreg(g);
        if (e->u.unary.op == TOK_MINUS || e->u.unary.op == TOK_MINUS_OP) {
            if (operand.type == TYPE_DOUBLE)
                ir_emit_nd(g, "%%r%d = fneg double %s", reg, operand.str);
            else if (operand.type == TYPE_LONG_LONG)
                ir_emit_nd(g, "%%r%d = sub i64 0, %s", reg, operand.str);
            else
                ir_emit_nd(g, "%%r%d = sub i32 0, %s", reg, operand.str);
            snprintf(operand.str, sizeof(operand.str), "%%r%d", reg);
            return operand;
        }
        if (e->u.unary.op == TOK_NOT) {
            IRVal b = ir_to_bool(g, operand, line);
            int r2 = ir_newreg(g);
            ir_emit_nd(g, "%%r%d = xor i1 %s, true", r2, b.str);
            int zext = ir_newreg(g);
            ir_emit_nd(g, "%%r%d = zext i1 %%r%d to i32", zext, r2);
            IRVal r;
            r.type = TYPE_INT;
            snprintf(r.str, sizeof(r.str), "%%r%d", zext);
            return r;
        }
        if (e->u.unary.op == TOK_BIT_NOT) {
            const char *ty = ir_type_str(operand.type);
            int r2 = ir_newreg(g);
            ir_emit_nd(g, "%%r%d = xor %s %s, -1", r2, ty, operand.str);
            IRVal r;
            r.type = operand.type;
            snprintf(r.str, sizeof(r.str), "%%r%d", r2);
            return r;
        }
        return operand;
    }
    case EXPR_CALL: {
        /* 检查 use 别名 */
        char *alias = namespace_lookup_alias(e->u.call.name);
        if (alias) e->u.call.name = alias;

        /* 特殊处理: read_cr0/read_cr2/read_cr3/read_cr4 inline asm */
        if (strcmp(e->u.call.name, "read_cr0") == 0 ||
            strcmp(e->u.call.name, "read_cr2") == 0 ||
            strcmp(e->u.call.name, "read_cr3") == 0 ||
            strcmp(e->u.call.name, "read_cr4") == 0) {
            const char *cr = e->u.call.name + 5; /* "read_crX" -> "crX" */
            int res_reg = ir_newreg(g);
            ir_emit_dbg(g, line, "%%r%d = call i64 asm sideeffect \"mov %%%s, $0\", \"=r\"()",
                        res_reg, cr);
            IRVal r;
            r.type = TYPE_LONG_LONG;
            snprintf(r.str, sizeof(r.str), "%%r%d", res_reg);
            return r;
        }
        /* 特殊处理: rdmsr inline asm */
        if (strcmp(e->u.call.name, "rdmsr") == 0) {
            IRVal msr = ir_gen_expr(g, e->u.call.args[0]);
            msr = ir_convert(g, msr, TYPE_INT, line);
            int res_reg = ir_newreg(g);
            ir_emit_dbg(g, line, "%%r%d = call i64 asm sideeffect \"rdmsr\", \"=A,{cx}\"(i32 %s)",
                        res_reg, msr.str);
            IRVal r;
            r.type = TYPE_LONG_LONG;
            snprintf(r.str, sizeof(r.str), "%%r%d", res_reg);
            return r;
        }

        FuncEntry *f = ft_lookup(g->ft, e->u.call.name);
        if (!f) {
            /* 未知函数: 假设返回 i32 */
            IRVal r = {"0", TYPE_INT};
            return r;
        }

        /* 生成参数 */
        char arg_strs[MAX_PARAMS][128];
        for (int i = 0; i < e->u.call.argc && i < f->param_count; i++) {
            IRVal av = ir_gen_expr(g, e->u.call.args[i]);
            av = ir_convert(g, av, f->param_types[i], line);
            snprintf(arg_strs[i], sizeof(arg_strs[i]), "%s %s",
                     ir_type_str(f->param_types[i]), av.str);
        }

        int reg = ir_newreg(g);
        const char *ret_ty = ir_type_str(f->ret_type);

        /* 特殊处理: 方法调用使用原始函数名 */
        const char *fname = e->u.call.name;

        fprintf(g->out, "  ");
        if (f->ret_type != TYPE_INT || strcmp(ret_ty, "void") != 0) {
            fprintf(g->out, "%%r%d = ", reg);
        }
        fprintf(g->out, "call %s @%s(", ret_ty, fname);
        for (int i = 0; i < e->u.call.argc && i < f->param_count; i++) {
            if (i > 0) fprintf(g->out, ", ");
            fprintf(g->out, "%s", arg_strs[i]);
        }
        if (g->debug && line > 0) {
            int did = ++g->dbg_id;
            fprintf(g->out, "), !dbg !%d\n", did);
            dbg_append(&g->dbg, "!%d = !DILocation(line: %d, column: 1, scope: !%d)\n",
                       did, line, g->cur_func_md);
        } else {
            fprintf(g->out, ")\n");
        }

        IRVal r;
        r.type = f->ret_type;
        snprintf(r.str, sizeof(r.str), "%%r%d", reg);
        return r;
    }
    case EXPR_INDEX: {
        IRVal base = ir_gen_expr(g, e->u.index.base);
        IRVal idx = ir_gen_expr(g, e->u.index.index);
        idx = ir_convert(g, idx, TYPE_INT, line);

        if (base.type == TYPE_BOX) {
            int reg = ir_newreg(g);
            ir_emit_dbg(g, line, "%%r%d = call i64 @maz_box_at(%%struct.MazBox* %s, i32 %s)",
                        reg, base.str, idx.str);
            IRVal r;
            r.type = TYPE_LONG_LONG;
            snprintf(r.str, sizeof(r.str), "%%r%d", reg);
            return r;
        } else if (base.type == TYPE_TXT) {
            int reg = ir_newreg(g);
            ir_emit_dbg(g, line, "%%r%d = call i32 @maz_str_at(i8* %s, i32 %s)",
                        reg, base.str, idx.str);
            IRVal r;
            r.type = TYPE_INT;
            snprintf(r.str, sizeof(r.str), "%%r%d", reg);
            return r;
        }
        diag_emit(DIAG_ERROR, line, 1, 1093, "索引操作不支持类型 %d, 对非 box/txt 类型使用 [] 索引", base.type);
        IRVal r = {"0", TYPE_INT};
        return r;
    }
    case EXPR_LEN: {
        IRVal arg = ir_gen_expr(g, e->u.len.expr);
        int reg = ir_newreg(g);
        if (arg.type == TYPE_BOX) {
            ir_emit_dbg(g, line, "%%r%d = call i32 @maz_box_len(%%struct.MazBox* %s)",
                        reg, arg.str);
        } else {
            /* 字符串长度 */
            if (arg.type != TYPE_TXT) {
                /* 转为字符串 */
                int sreg = ir_newreg(g);
                if (arg.type == TYPE_DOUBLE)
                    ir_emit_nd(g, "%%r%d = call i8* @maz_dtos(double %s)", sreg, arg.str);
                else if (arg.type == TYPE_LONG_LONG)
                    ir_emit_nd(g, "%%r%d = call i8* @maz_ltos(i64 %s)", sreg, arg.str);
                else
                    ir_emit_nd(g, "%%r%d = call i8* @maz_itos(i32 %s)", sreg, arg.str);
                snprintf(arg.str, sizeof(arg.str), "%%r%d", sreg);
            }
            ir_emit_dbg(g, line, "%%r%d = call i32 @maz_str_len(i8* %s)", reg, arg.str);
        }
        IRVal r;
        r.type = TYPE_INT;
        snprintf(r.str, sizeof(r.str), "%%r%d", reg);
        return r;
    }
    case EXPR_ARENA_ALLOC: {
        const char *an = e->u.arena_alloc.arena_name;
        int brk_reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = load i8*, i8** @arena_%s_brk", brk_reg, an);
        char sz[64];
        if (e->u.arena_alloc.size_expr &&
            e->u.arena_alloc.size_expr->type == EXPR_NUMBER &&
            e->u.arena_alloc.size_expr->u.num.is_int) {
            snprintf(sz, sizeof(sz), "%lld", e->u.arena_alloc.size_expr->u.num.ival);
        } else if (e->u.arena_alloc.size_expr) {
            IRVal sv = ir_gen_expr(g, e->u.arena_alloc.size_expr);
            sv = ir_convert(g, sv, TYPE_LONG_LONG, line);
            snprintf(sz, sizeof(sz), "%s", sv.str);
        } else {
            strcpy(sz, "0");
        }
        int next_reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = getelementptr i8, i8* %%r%d, i64 %s",
                   next_reg, brk_reg, sz);
        ir_emit_nd(g, "store i8* %%r%d, i8** @arena_%s_brk", next_reg, an);
        /* 指针在本 IR 后端按 i64 整数表示, 与 EXPR_ADDRESSOF 对齐 */
        int int_reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = ptrtoint i8* %%r%d to i64", int_reg, brk_reg);
        IRVal r;
        r.type = TYPE_POINTER;
        snprintf(r.str, sizeof(r.str), "%%r%d", int_reg);
        return r;
    }
    case EXPR_ADDRESSOF: {
        SymEntry *v = scope_lookup(g->scope, e->u.addr.name, TYPE_UNKNOWN);
        if (!v || v->alloca_reg < 0) {
            IRVal r = {"0", TYPE_POINTER};
            return r;
        }
        int reg = ir_newreg(g);
        const char *ty = ir_type_str(v->type);
        ir_emit_dbg(g, line, "%%r%d = ptrtoint %s* %%v%d to i64", reg, ty, v->alloca_reg);
        IRVal r;
        r.type = TYPE_POINTER;
        snprintf(r.str, sizeof(r.str), "%%r%d", reg);
        return r;
    }
    case EXPR_DEREF: {
        IRVal ptr = ir_gen_expr(g, e->u.deref.ptr);
        ptr = ir_convert(g, ptr, TYPE_LONG_LONG, line); /* 地址可能是 i32, 统一扩到 i64 */
        VarType base = e->ptr_base;
        if (base == TYPE_UNKNOWN || base == 0) base = TYPE_INT;
        /* 1 字节类型内存布局是 i8, 但 IR 值语义统一 i32: load i8 后扩展 */
        int is_byte = (base == TYPE_CHAR || base == TYPE_U8 || base == TYPE_S8);
        const char *mem_ty = is_byte ? "i8" : ir_type_str(base);
        int p2i_reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = inttoptr i64 %s to %s*", p2i_reg, ptr.str, mem_ty);
        int reg = ir_newreg(g);
        ir_emit_dbg(g, line, "%%r%d = load %s, %s* %%r%d", reg, mem_ty, mem_ty, p2i_reg);
        IRVal r;
        if (is_byte) {
            int ext_reg = ir_newreg(g);
            ir_emit_nd(g, "%%r%d = %s i8 %%r%d to i32", ext_reg,
                       (base == TYPE_S8) ? "sext" : "zext", reg);
            r.type = TYPE_INT;
            snprintf(r.str, sizeof(r.str), "%%r%d", ext_reg);
        } else {
            r.type = base;
            snprintf(r.str, sizeof(r.str), "%%r%d", reg);
        }
        return r;
    }
    case EXPR_FIELD: {
        /* 查找结构体定义 */
        IRVal base_v = ir_gen_expr(g, e->u.field.base);
        /* 从基表达式对应的符号表项取准确的 struct 名 (多 struct 时不能盲取第一个) */
        char *struct_name = NULL;
        if (e->u.field.base->type == EXPR_IDENT) {
            SymEntry *v = scope_lookup(g->scope, e->u.field.base->u.ident.name, TYPE_UNKNOWN);
            if (v && v->struct_name) struct_name = v->struct_name;
        }
        if (!struct_name) {
            diag_emit(DIAG_ERROR, line, 1, 1093, "字段访问 .%s 失败, 变量不是 struct 类型", e->u.field.name);
            IRVal r = {"0", TYPE_INT};
            return r;
        }
        StructDef *sd = struct_lookup(struct_name);
        if (!sd) {
            diag_emit(DIAG_ERROR, line, 1, 1093, "字段访问 .%s 失败, struct '%s' 未定义", e->u.field.name, struct_name);
            IRVal r = {"0", TYPE_INT};
            return r;
        }
        /* 查找字段索引 */
        int field_idx = -1;
        VarType field_type = TYPE_INT;
        for (int i = 0; i < sd->count; i++) {
            if (strcmp(sd->fields[i].name, e->u.field.name) == 0) {
                field_idx = i;
                field_type = sd->fields[i].type;
                break;
            }
        }
        if (field_idx < 0) {
            diag_emit(DIAG_ERROR, line, 1, 1093, "struct '%s' 中不存在字段 '%s'", struct_name, e->u.field.name);
            IRVal r = {"0", TYPE_INT};
            return r;
        }
        /* 将 base_v (i8*) 转为 struct 指针, 然后 GEP */
        int cast_reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = bitcast i8* %s to %%struct.%s*", cast_reg, base_v.str, struct_name);
        int gep_reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = getelementptr inbounds %%struct.%s, %%struct.%s* %%r%d, i32 0, i32 %d",
                    gep_reg, struct_name, struct_name, cast_reg, field_idx);
        int load_reg = ir_newreg(g);
        const char *fty = ir_type_str(field_type);
        ir_emit_dbg(g, line, "%%r%d = load %s, %s* %%r%d", load_reg, fty, fty, gep_reg);
        IRVal r;
        r.type = field_type;
        snprintf(r.str, sizeof(r.str), "%%r%d", load_reg);
        return r;
    }
    case EXPR_TRY_MARK: {
        /* ? 操作符: 错误传播 */
        /* 评估表达式 */
        IRVal val = ir_gen_expr(g, e->u.try_mark.expr);
        /* 检查全局错误标志 @maz_error_flag */
        int err_reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = load i32, i32* @maz_error_flag", err_reg);
        int has_err_reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = icmp ne i32 %%r%d, 0", has_err_reg, err_reg);
        int err_bb = ir_newbb(g);
        int ok_bb = ir_newbb(g);
        ir_emit_nd(g, "br i1 %%r%d, label %%bb%d, label %%bb%d", has_err_reg, err_bb, ok_bb);
        /* 错误分支 */
        fprintf(g->out, "bb%d:\n", err_bb);
        if (g->try_error_bb >= 0) {
            /* 在 try 块内: 跳转到 catch 块 */
            ir_emit_nd(g, "br label %%bb%d", g->try_error_bb);
        } else {
            /* 不在 try 块内: 直接返回错误码 */
            int err_code = ir_newreg(g);
            ir_emit_nd(g, "%%r%d = load i64, i64* @maz_error_code", err_code);
            const char *ret_ty = ir_type_str(g->cur_ret_type);
            ir_emit_nd(g, "ret %s %%r%d", ret_ty, err_code);
        }
        /* 正常分支: 继续 */
        fprintf(g->out, "bb%d:\n", ok_bb);
        return val;
    }
    }
    IRVal r = {"0", TYPE_INT};
    return r;
}

/* 语句生成器 */
static void ir_gen_stmt(IRGen *g, Stmt *s) {
    if (!s) return;
    int line = s->line ? s->line : 1;

    switch (s->type) {
    case STMT_CREATE: {
        for (int i = 0; i < s->u.create.count; i++) {
            VarType vt = s->u.create.vars[i].ts.type;
            if (vt == TYPE_UNKNOWN || vt == 0) vt = TYPE_INT;
            SymEntry *v = scope_lookup(g->scope, s->u.create.vars[i].name, TYPE_UNKNOWN);
            if (!v) v = scope_add(g->scope, s->u.create.vars[i].name, vt);
            v->alloca_reg = ir_newreg(g);
            const char *ty = ir_type_str(vt);
            ir_emit_nd(g, "%%v%d = alloca %s", v->alloca_reg, ty);
            /* 初始化 */
            if (vt == TYPE_BOX) {
                int reg = ir_newreg(g);
                ir_emit_dbg(g, line, "%%r%d = call %%struct.MazBox* @maz_box_create()", reg);
                ir_emit_nd(g, "store %%struct.MazBox* %%r%d, %%struct.MazBox** %%v%d", reg, v->alloca_reg);
            } else if (vt == TYPE_TXT) {
                int sid = ir_get_string(g, "");
                char gep[256];
                ir_str_gep(g, sid, gep, sizeof(gep));
                if (g_freestanding) {
                    ir_emit_nd(g, "store i8* %s, i8** %%v%d", gep, v->alloca_reg);
                } else {
                    int reg = ir_newreg(g);
                    ir_emit_nd(g, "%%r%d = call i8* @maz_str_dup(i8* %s)", reg, gep);
                    ir_emit_nd(g, "store i8* %%r%d, i8** %%v%d", reg, v->alloca_reg);
                }
            } else if (vt == TYPE_DOUBLE) {
                ir_emit_nd(g, "store double 0.000000e+00, double* %%v%d", v->alloca_reg);
            } else if (vt == TYPE_LONG_LONG) {
                ir_emit_nd(g, "store i64 0, i64* %%v%d", v->alloca_reg);
            } else if (vt == TYPE_STRUCT) {
                /* 结构体变量: 栈上分配, 不依赖 libc malloc (freestanding 内核可用) */
                char *sname = s->u.create.vars[i].ts.struct_name;
                v->struct_name = sname;
                if (!sname) {
                    ir_emit_nd(g, "store i8* null, i8** %%v%d", v->alloca_reg);
                } else {
                    int obj_reg = ir_newreg(g);
                    ir_emit_nd(g, "%%r%d = alloca %%struct.%s", obj_reg, sname);
                    int cast_reg = ir_newreg(g);
                    ir_emit_nd(g, "%%r%d = bitcast %%struct.%s* %%r%d to i8*", cast_reg, sname, obj_reg);
                    ir_emit_nd(g, "store i8* %%r%d, i8** %%v%d", cast_reg, v->alloca_reg);
                }
            } else if (vt == TYPE_U64 || vt == TYPE_S64) {
                ir_emit_nd(g, "store i64 0, i64* %%v%d", v->alloca_reg);
            } else if (vt == TYPE_U32 || vt == TYPE_S32) {
                ir_emit_nd(g, "store i32 0, i32* %%v%d", v->alloca_reg);
            } else if (vt == TYPE_U16 || vt == TYPE_S16) {
                ir_emit_nd(g, "store i16 0, i16* %%v%d", v->alloca_reg);
            } else if (vt == TYPE_U8 || vt == TYPE_S8) {
                ir_emit_nd(g, "store i8 0, i8* %%v%d", v->alloca_reg);
            } else {
                ir_emit_nd(g, "store i32 0, i32* %%v%d", v->alloca_reg);
            }
        }
        break;
    }
    case STMT_ASSIGN: {
        IRVal val = ir_gen_expr(g, s->u.assign.value);
        SymEntry *v = scope_lookup(g->scope, s->u.assign.name, s->u.assign.explicit_type.type);
        if (!v) {
            /* 自动创建变量: 优先使用显式类型后缀 */
            VarType at = s->u.assign.explicit_type.type;
            if (at == TYPE_UNKNOWN) at = val.type;
            v = scope_add(g->scope, s->u.assign.name, at);
            v->alloca_reg = ir_newreg(g);
            const char *ty = ir_type_str(at);
            ir_emit_nd(g, "%%v%d = alloca %s", v->alloca_reg, ty);
        }
        val = ir_convert(g, val, v->type, line);
        const char *ty = ir_type_str(v->type);
        ir_emit_dbg(g, line, "store %s %s, %s* %%v%d", ty, val.str, ty, v->alloca_reg);
        break;
    }
    case STMT_INDEX_ASSIGN: {
        SymEntry *v = scope_lookup(g->scope, s->u.index_assign.name, TYPE_UNKNOWN);
        IRVal idx = ir_gen_expr(g, s->u.index_assign.index);
        idx = ir_convert(g, idx, TYPE_INT, line);
        Expr *val_expr = s->u.index_assign.value;
        IRVal val = ir_gen_expr(g, val_expr);

        if (v && v->type == TYPE_BOX) {
            /* box 索引赋值: maz_box_set(b, idx, val_i64) */
            int breg = ir_newreg(g);
            ir_emit_nd(g, "%%r%d = load %%struct.MazBox*, %%struct.MazBox** %%v%d", breg, v->alloca_reg);
            IRVal v64 = ir_convert(g, val, TYPE_LONG_LONG, line);
            ir_emit_dbg(g, line, "call void @maz_box_set(%%struct.MazBox* %%r%d, i32 %s, i64 %s)",
                        breg, idx.str, v64.str);
        } else if (v && (v->type == TYPE_TXT)) {
            /* 字符串索引赋值: 带边界检查，越界时跳过 (maz_str_set_at 已支持扩展，但此处保护) */
            int sreg = ir_newreg(g);
            ir_emit_nd(g, "%%r%d = load i8*, i8** %%v%d", sreg, v->alloca_reg);
            IRVal vch = ir_convert(g, val, TYPE_INT, line);
            /* 边界检查: 0 <= idx < maz_str_len(s) */
            int len_reg = ir_newreg(g);
            ir_emit_nd(g, "%%r%d = call i32 @maz_str_len(i8* %%r%d)", len_reg, sreg);
            int ge0_reg = ir_newreg(g);
            ir_emit_nd(g, "%%r%d = icmp sge i32 %s, 0", ge0_reg, idx.str);
            int ltlen_reg = ir_newreg(g);
            ir_emit_nd(g, "%%r%d = icmp slt i32 %s, %%r%d", ltlen_reg, idx.str, len_reg);
            int inb_reg = ir_newreg(g);
            ir_emit_nd(g, "%%r%d = and i1 %%r%d, %%r%d", inb_reg, ge0_reg, ltlen_reg);
            int in_bb = ir_newbb(g);
            int end_bb = ir_newbb(g);
            ir_emit_nd(g, "br i1 %%r%d, label %%bb%d, label %%bb%d", inb_reg, in_bb, end_bb);
            ir_emit_nd(g, "bb%d:", in_bb);
            int nreg = ir_newreg(g);
            ir_emit_dbg(g, line, "%%r%d = call i8* @maz_str_set_at(i8* %%r%d, i32 %s, i32 %s)",
                        nreg, sreg, idx.str, vch.str);
            /* 将新串存回变量 (maz_str_set_at 可能返回新分配的串) */
            ir_emit_nd(g, "store i8* %%r%d, i8** %%v%d", nreg, v->alloca_reg);
            ir_emit_nd(g, "br label %%bb%d", end_bb);
            ir_emit_nd(g, "bb%d:", end_bb);
        } else {
            diag_emit(DIAG_ERROR, line, 1, 1093, "索引赋值不支持类型, 仅 box/txt 支持 [] = 赋值");
        }
        break;
    }
    case STMT_DEREF_ASSIGN: {
        IRVal ptr = ir_gen_expr(g, s->u.deref_assign.ptr);
        ptr = ir_convert(g, ptr, TYPE_LONG_LONG, line); /* 地址可能是 i32, 统一扩到 i64 */
        /* 显式类型标注优先, 其次使用指针的 ptr_base */
        VarType base = s->u.deref_assign.explicit_base;
        if (base == TYPE_UNKNOWN || base == 0) base = s->u.deref_assign.ptr->ptr_base;
        if (base == TYPE_UNKNOWN || base == 0) base = TYPE_INT;
        const char *base_ty = ir_type_str(base);
        IRVal val = ir_gen_expr(g, s->u.deref_assign.value);
        val = ir_convert(g, val, base, line);
        int p2i_reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = inttoptr i64 %s to %s*", p2i_reg, ptr.str, base_ty);
        ir_emit_dbg(g, line, "store %s %s, %s* %%r%d", base_ty, val.str, base_ty, p2i_reg);
        break;
    }
    case STMT_FIELD_ASSIGN: {
        SymEntry *v = scope_lookup(g->scope, s->u.field_assign.base, TYPE_UNKNOWN);
        char *sname = (v && v->struct_name) ? v->struct_name : NULL;
        if (!sname || !v || v->alloca_reg < 0) {
            diag_emit(DIAG_ERROR, line, 1, 1093, "字段赋值 .%s 失败, 变量不是 struct 类型", s->u.field_assign.field);
            break;
        }
        VarType fty = TYPE_INT;
        int idx = struct_field_lookup(sname, s->u.field_assign.field, &fty);
        if (idx < 0) {
            diag_emit(DIAG_ERROR, line, 1, 1093, "struct '%s' 中不存在字段 '%s'", sname, s->u.field_assign.field);
            break;
        }
        int obj_reg = ir_newreg(g);
        ir_emit_dbg(g, line, "%%r%d = load i8*, i8** %%v%d", obj_reg, v->alloca_reg);
        int cast_reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = bitcast i8* %%r%d to %%struct.%s*", cast_reg, obj_reg, sname);
        int gep_reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = getelementptr inbounds %%struct.%s, %%struct.%s* %%r%d, i32 0, i32 %d",
                   gep_reg, sname, sname, cast_reg, idx);
        IRVal val = ir_gen_expr(g, s->u.field_assign.value);
        val = ir_convert(g, val, fty, line);
        const char *fty_str = ir_type_str(fty);
        ir_emit_dbg(g, line, "store %s %s, %s* %%r%d", fty_str, val.str, fty_str, gep_reg);
        break;
    }
    case STMT_KILL: {
        if (s->u.kill.kill_maz) {
            /* 检查 kill 时是否有未释放的借用 */
            borrow_check_verify_all_freed(line, 0);
            /* kill -maz: 自我了断, 之后不可达 */
            ir_emit_dbg(g, line, "call i32 @maz_kill_self()");
            int bb = ir_newbb(g);
            ir_emit_nd(g, "bb%d:", bb);
            ir_emit_nd(g, "unreachable");
        } else if (s->u.kill.name) {
            /* kill 变量前检查借用 */
            borrow_check_before_kill(s->u.kill.name, line, 0);
            /* kill pid: 杀掉指定 PID 的进程 (仅在有足够权限时生效) */
            SymEntry *v = scope_lookup(g->scope, s->u.kill.name, s->u.kill.explicit_type.type);
            if (v && v->alloca_reg >= 0) {
                const char *ty = ir_type_str(v->type);
                int lreg = ir_newreg(g);
                ir_emit_dbg(g, line, "%%r%d = load %s, %s* %%v%d", lreg, ty, ty, v->alloca_reg);
                IRVal val;
                val.type = v->type;
                snprintf(val.str, sizeof(val.str), "%%r%d", lreg);
                /* 字符串变量先经 maz_atoi 解析成 PID */
                if (v->type == TYPE_TXT) {
                    int ireg = ir_newreg(g);
                    ir_emit_dbg(g, line, "%%r%d = call i32 @maz_atoi(i8* %s)", ireg, val.str);
                    val.type = TYPE_INT;
                    snprintf(val.str, sizeof(val.str), "%%r%d", ireg);
                }
                if (val.type == TYPE_INT || val.type == TYPE_LONG_LONG || val.type == TYPE_CHAR) {
                    val = ir_convert(g, val, TYPE_LONG_LONG, line);
                    ir_emit_dbg(g, line, "call i32 @maz_kill_process(i64 %s)", val.str);
                }
            }
        }
        /* kill. (无目标): 无操作 */
        break;
    }
    case STMT_RETURN: {
        if (s->u.ret.value) {
            IRVal val = ir_gen_expr(g, s->u.ret.value);
            val = ir_convert(g, val, g->cur_ret_type, line);
            ir_emit_dbg(g, line, "ret %s %s", ir_type_str(g->cur_ret_type), val.str);
        } else {
            ir_emit_dbg(g, line, "ret %s 0", ir_type_str(g->cur_ret_type));
        }
        /* 生成不可达块以避免验证错误 */
        int bb = ir_newbb(g);
        ir_emit_nd(g, "bb%d:", bb);
        ir_emit_nd(g, "unreachable");
        break;
    }
    case STMT_SIMPLE_CMD:
        /* remember/forget/clean: 无操作 */
        break;
    case STMT_OUT: {
        for (int i = 0; i < s->u.io.count; i++) {
            if (s->u.io.items[i].kind == OUT_STRING) {
                int sid = ir_get_string(g, s->u.io.items[i].str);
                char gep[256];
                ir_str_gep(g, sid, gep, sizeof(gep));
                ir_emit_dbg(g, line, "call void @maz_print_str(i8* %s)", gep);
            } else if (s->u.io.items[i].kind == OUT_NEXT) {
                ir_emit_dbg(g, line, "call void @maz_println()");
            } else {
                /* OUT_EXPR */
                Expr *ex = s->u.io.items[i].expr;
                IRVal val = ir_gen_expr(g, ex);
                VarType vt = ex->value_type;
                if (vt == TYPE_DOUBLE) {
                    ir_emit_dbg(g, line, "call void @maz_print_double(double %s)", val.str);
                } else if (vt == TYPE_LONG_LONG) {
                    ir_emit_dbg(g, line, "call void @maz_print_long(i64 %s)", val.str);
                } else if (vt == TYPE_TXT) {
                    ir_emit_dbg(g, line, "call void @maz_print_str(i8* %s)", val.str);
                } else if (vt == TYPE_CHAR) {
                    ir_emit_dbg(g, line, "call void @maz_print_char(i32 %s)", val.str);
                } else if (vt == TYPE_BOX) {
                    /* box 输出: 打印地址信息 */
                    int breg = ir_newreg(g);
                    ir_emit_nd(g, "%%r%d = ptrtoint %%struct.MazBox* %s to i64", breg, val.str);
                    ir_emit_dbg(g, line, "call void @maz_print_long(i64 %%r%d)", breg);
                } else {
                    /* int */
                    ir_emit_dbg(g, line, "call void @maz_print_int(i32 %s)", val.str);
                }
            }
        }
        break;
    }
    case STMT_READFILE: {
        int sid = ir_get_string(g, s->u.io.arg);
        char gep[256];
        ir_str_gep(g, sid, gep, sizeof(gep));
        int reg = ir_newreg(g);
        ir_emit_dbg(g, line, "%%r%d = call i8* @maz_readfile(i8* %s)", reg, gep);
        /* 长链语义: 同一份读入内容依次赋给链上每个变量 (后续项 dup) */
        int first = 1;
        for (int i = 0; i < s->u.io.count; i++) {
            IOItem *it = &s->u.io.items[i];
            if (it->kind != OUT_VAR) continue;
            SymEntry *v = scope_lookup(g->scope, it->str, it->ts.type);
            if (!v) v = scope_add(g->scope, it->str, TYPE_TXT);
            int srcreg = reg;
            if (!first) {
                int dr = ir_newreg(g);
                ir_emit_nd(g, "%%r%d = call i8* @maz_str_dup(i8* %%r%d)", dr, reg);
                srcreg = dr;
            }
            if ((v->type == TYPE_TXT)) {
                if (v->alloca_reg < 0) {
                    v->alloca_reg = ir_newreg(g);
                    ir_emit_nd(g, "%%v%d = alloca i8*", v->alloca_reg);
                }
                ir_emit_nd(g, "store i8* %%r%d, i8** %%v%d", srcreg, v->alloca_reg);
            } else {
                int ar = ir_newreg(g);
                ir_emit_dbg(g, line, "%%r%d = call i32 @maz_atoi(i8* %%r%d)", ar, srcreg);
                if (v->alloca_reg < 0) {
                    v->alloca_reg = ir_newreg(g);
                    ir_emit_nd(g, "%%v%d = alloca i32", v->alloca_reg);
                }
                ir_emit_nd(g, "store i32 %%r%d, i32* %%v%d", ar, v->alloca_reg);
            }
            first = 0;
        }
        break;
    }
    case STMT_WRITEFILE: {
        int sid = ir_get_string(g, s->u.io.arg);
        char gep[256];
        ir_str_gep(g, sid, gep, sizeof(gep));
        /* 链首截断: maz_writefile(path, NULL) */
        ir_emit_dbg(g, line, "call void @maz_writefile(i8* %s, i8* null)", gep);
        for (int i = 0; i < s->u.io.count; i++) {
            IOItem *it = &s->u.io.items[i];
            char vbuf[64];
            if (it->kind == OUT_NEXT) {
                int nsid = ir_get_string(g, "\n");
                ir_str_gep(g, nsid, vbuf, sizeof(vbuf));
            } else if (it->kind == OUT_STRING) {
                int ssid = ir_get_string(g, it->str);
                ir_str_gep(g, ssid, vbuf, sizeof(vbuf));
            } else {
                if (!io_has_expr(it)) continue;
                Expr *ex = it->expr;
                IRVal val = ir_gen_expr(g, ex);
                if (val.type != TYPE_TXT) {
                    int sreg = ir_newreg(g);
                    if (val.type == TYPE_DOUBLE)
                        ir_emit_nd(g, "%%r%d = call i8* @maz_dtos(double %s)", sreg, val.str);
                    else if (val.type == TYPE_LONG_LONG)
                        ir_emit_nd(g, "%%r%d = call i8* @maz_ltos(i64 %s)", sreg, val.str);
                    else
                        ir_emit_nd(g, "%%r%d = call i8* @maz_itos(i32 %s)", sreg, val.str);
                    snprintf(val.str, sizeof(val.str), "%%r%d", sreg);
                }
                snprintf(vbuf, sizeof(vbuf), "%s", val.str);
            }
            ir_emit_dbg(g, line, "call void @maz_writefile(i8* %s, i8* %s)", gep, vbuf);
        }
        break;
    }
    case STMT_HTTPS_GET:
    case STMT_HTTPS_POST: {
        int sid = ir_get_string(g, s->u.io.arg);
        char gep[256];
        ir_str_gep(g, sid, gep, sizeof(gep));
        int reg = ir_newreg(g);
        const char *func = (s->type == STMT_HTTPS_POST) ? "maz_https_post" : "maz_https_get";
        if (s->type == STMT_HTTPS_POST) {
            int empty_sid = ir_get_string(g, "");
            char empty_gep[256];
            ir_str_gep(g, empty_sid, empty_gep, sizeof(empty_gep));
            ir_emit_dbg(g, line, "%%r%d = call i8* @%s(i8* %s, i8* %s)", reg, func, gep, empty_gep);
        } else {
            ir_emit_dbg(g, line, "%%r%d = call i8* @%s(i8* %s)", reg, func, gep);
        }
        int first = 1;
        for (int i = 0; i < s->u.io.count; i++) {
            IOItem *it = &s->u.io.items[i];
            if (it->kind != OUT_VAR) continue;
            SymEntry *v = scope_lookup(g->scope, it->str, it->ts.type);
            if (!v) v = scope_add(g->scope, it->str, TYPE_TXT);
            int srcreg = reg;
            if (!first) {
                int dr = ir_newreg(g);
                ir_emit_nd(g, "%%r%d = call i8* @maz_str_dup(i8* %%r%d)", dr, reg);
                srcreg = dr;
            }
            if (v->alloca_reg < 0) {
                v->alloca_reg = ir_newreg(g);
                ir_emit_nd(g, "%%v%d = alloca i8*", v->alloca_reg);
            }
            ir_emit_nd(g, "store i8* %%r%d, i8** %%v%d", srcreg, v->alloca_reg);
            first = 0;
        }
        break;
    }
    case STMT_IN: {
        /* 长链: 每个 <== 项各读一次, 按类型选 scan_str/scan_int */
        for (int i = 0; i < s->u.io.count; i++) {
            IOItem *it = &s->u.io.items[i];
            if (it->kind != OUT_VAR) continue;
            SymEntry *v = scope_lookup(g->scope, it->str, it->ts.type);
            if (!v) v = scope_add(g->scope, it->str, it->ts.type);
            VarType vt = v->type;
            if (vt == TYPE_TXT) {
                int reg = ir_newreg(g);
                ir_emit_dbg(g, line, "%%r%d = call i8* @maz_scan_str()", reg);
                if (v->alloca_reg < 0) {
                    v->alloca_reg = ir_newreg(g);
                    ir_emit_nd(g, "%%v%d = alloca i8*", v->alloca_reg);
                }
                ir_emit_nd(g, "store i8* %%r%d, i8** %%v%d", reg, v->alloca_reg);
            } else {
                int reg = ir_newreg(g);
                ir_emit_dbg(g, line, "%%r%d = call i32 @maz_scan_int()", reg);
                if (v->alloca_reg < 0) {
                    v->alloca_reg = ir_newreg(g);
                    ir_emit_nd(g, "%%v%d = alloca i32", v->alloca_reg);
                }
                ir_emit_nd(g, "store i32 %%r%d, i32* %%v%d", reg, v->alloca_reg);
            }
        }
        break;
    }
    case STMT_GOTO: {
        int target_bb = ir_label_find(g, s->u.jump.name);
        if (target_bb < 0)
            target_bb = ir_label_get_or_alloc(g, s->u.jump.name);
        ir_emit_dbg(g, line, "br label %%bb%d", target_bb);
        /* goto 后面的代码不可达，创建一个新的落地基本块 */
        int fall = ir_newbb(g);
        ir_emit_nd(g, "bb%d:", fall);
        break;
    }
    case STMT_LABEL: {
        int target_bb = ir_label_find(g, s->u.jump.name);
        if (target_bb < 0) target_bb = ir_label_get_or_alloc(g, s->u.jump.name);
        ir_emit_nd(g, "br label %%bb%d", target_bb);
        ir_emit_nd(g, "bb%d:", target_bb);
        break;
    }
    case STMT_MAZ:
        /* maz 语句: 无操作 */
        break;
    case STMT_BREAK:
        if (g->loop_depth > 0)
            ir_emit_dbg(g, line, "br label %%bb%d", g->loop_brk[g->loop_depth - 1]);
        else
            ir_emit_nd(g, "unreachable");
        int break_fall = ir_newbb(g);
        ir_emit_nd(g, "bb%d:", break_fall);
        break;
    case STMT_CONTINUE:
        if (g->loop_depth > 0)
            ir_emit_dbg(g, line, "br label %%bb%d", g->loop_cont[g->loop_depth - 1]);
        else
            ir_emit_nd(g, "unreachable");
        int cont_fall = ir_newbb(g);
        ir_emit_nd(g, "bb%d:", cont_fall);
        break;
    case STMT_STRUCT:
        /* 结构体定义不做代码生成 */
        break;
    case STMT_IF: {
        IRVal cond = ir_gen_expr(g, s->u.iff.cond);
        IRVal b = ir_to_bool(g, cond, line);
        int then_bb = ir_newbb(g);
        int else_bb = s->u.iff.else_body ? ir_newbb(g) : 0;
        int end_bb = ir_newbb(g);
        if (else_bb) {
            ir_emit_nd(g, "br i1 %s, label %%bb%d, label %%bb%d", b.str, then_bb, else_bb);
        } else {
            ir_emit_nd(g, "br i1 %s, label %%bb%d, label %%bb%d", b.str, then_bb, end_bb);
        }
        ir_emit_nd(g, "bb%d:", then_bb);
        ir_gen_block(g, s->u.iff.body);
        ir_emit_nd(g, "br label %%bb%d", end_bb);
        if (else_bb) {
            ir_emit_nd(g, "bb%d:", else_bb);
            ir_gen_block(g, s->u.iff.else_body);
            ir_emit_nd(g, "br label %%bb%d", end_bb);
        }
        ir_emit_nd(g, "bb%d:", end_bb);
        break;
    }
    case STMT_WHILE: {
        int cond_bb = ir_newbb(g);
        int body_bb = ir_newbb(g);
        int end_bb = ir_newbb(g);
        ir_emit_nd(g, "br label %%bb%d", cond_bb);
        ir_emit_nd(g, "bb%d:", cond_bb);
        IRVal cond = ir_gen_expr(g, s->u.whil.cond);
        IRVal b = ir_to_bool(g, cond, line);
        ir_emit_nd(g, "br i1 %s, label %%bb%d, label %%bb%d", b.str, body_bb, end_bb);
        ir_emit_nd(g, "bb%d:", body_bb);
        if (g->loop_depth < 64) {
            g->loop_cont[g->loop_depth] = cond_bb;
            g->loop_brk[g->loop_depth] = end_bb;
            g->loop_depth++;
        }
        ir_gen_block(g, s->u.whil.body);
        if (g->loop_depth > 0) g->loop_depth--;
        ir_emit_nd(g, "br label %%bb%d", cond_bb);
        ir_emit_nd(g, "bb%d:", end_bb);
        break;
    }
    case STMT_FOR: {
        /* init */
        if (s->u.forr.init) ir_gen_stmt(g, s->u.forr.init);
        int cond_bb = ir_newbb(g);
        int body_bb = ir_newbb(g);
        int step_bb = ir_newbb(g);
        int end_bb = ir_newbb(g);
        ir_emit_nd(g, "br label %%bb%d", cond_bb);
        ir_emit_nd(g, "bb%d:", cond_bb);
        if (s->u.forr.cond) {
            IRVal cond = ir_gen_expr(g, s->u.forr.cond);
            IRVal b = ir_to_bool(g, cond, line);
            ir_emit_nd(g, "br i1 %s, label %%bb%d, label %%bb%d", b.str, body_bb, end_bb);
        } else {
            ir_emit_nd(g, "br label %%bb%d", body_bb);
        }
        ir_emit_nd(g, "bb%d:", body_bb);
        if (g->loop_depth < 64) {
            g->loop_cont[g->loop_depth] = step_bb;
            g->loop_brk[g->loop_depth] = end_bb;
            g->loop_depth++;
        }
        ir_gen_block(g, s->u.forr.body);
        if (g->loop_depth > 0) g->loop_depth--;
        ir_emit_nd(g, "br label %%bb%d", step_bb);
        ir_emit_nd(g, "bb%d:", step_bb);
        if (s->u.forr.step) ir_gen_stmt(g, s->u.forr.step);
        ir_emit_nd(g, "br label %%bb%d", cond_bb);
        ir_emit_nd(g, "bb%d:", end_bb);
        break;
    }
    case STMT_EXPR: {
        ir_gen_expr(g, s->u.expr.expr);
        break;
    }
    case STMT_BLOCK: {
        Scope *child = scope_new(g->scope);
        Scope *saved = g->scope;
        g->scope = child;
        for (Stmt *st = s->u.block.body; st; st = st->next)
            ir_gen_stmt(g, st);
        g->scope = saved;
        break;
    }
    case STMT_FUNCTION:
    case STMT_MAIN:
        /* 在函数级别处理 */
        break;
    case STMT_ASM: {
        /* 内联汇编 */
        if (s->u.asm_stmt.is_volatile)
            fprintf(g->out, "  call void asm sideeffect \"%s\", \"~{dirflag},~{fpsr},~{flags}\"()\n", s->u.asm_stmt.asm_str);
        else
            fprintf(g->out, "  call void asm sideeffect \"%s\", \"\"()\n", s->u.asm_stmt.asm_str);
        break;
    }
    case STMT_STATIC_VAR:
        /* 静态变量在程序级别处理 (ir_gen_program) */
        break;
    case STMT_ENTRY:
        /* @entry 指令在程序级别处理 */
        break;

    case STMT_ATOMIC: {
        /* atomic_add: atomicrmw add
           atomic_cmpxchg: cmpxchg
           atomic_xchg: atomicrmw xchg */
        IRVal ptr = ir_gen_expr(g, s->u.atomic.ptr);
        IRVal val = ir_gen_expr(g, s->u.atomic.val);
        val = ir_convert(g, val, TYPE_INT, line);
        int pi_reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = inttoptr i64 %s to i32*", pi_reg, ptr.str);
        if (strcmp(s->u.atomic.op, "cmpxchg") == 0 && s->u.atomic.cmp) {
            IRVal cmp = ir_gen_expr(g, s->u.atomic.cmp);
            cmp = ir_convert(g, cmp, TYPE_INT, line);
            int res_reg = ir_newreg(g);
            ir_emit_dbg(g, line, "%%r%d = cmpxchg i32* %%r%d, i32 %s, i32 %s seq_cst seq_cst",
                        res_reg, pi_reg, cmp.str, val.str);
        } else if (strcmp(s->u.atomic.op, "xchg") == 0) {
            int res_reg = ir_newreg(g);
            ir_emit_dbg(g, line, "%%r%d = atomicrmw xchg i32* %%r%d, i32 %s seq_cst",
                        res_reg, pi_reg, val.str);
        } else {
            /* atomic_add */
            int res_reg = ir_newreg(g);
            ir_emit_dbg(g, line, "%%r%d = atomicrmw add i32* %%r%d, i32 %s seq_cst",
                        res_reg, pi_reg, val.str);
        }
        break;
    }

    case STMT_MEMBAR: {
        /* mb: fence seq_cst
           rmb: fence acquire
           wmb: fence release */
        if (strcmp(s->u.membar.kind, "mb") == 0)
            ir_emit_dbg(g, line, "fence seq_cst");
        else if (strcmp(s->u.membar.kind, "rmb") == 0)
            ir_emit_dbg(g, line, "fence acquire");
        else
            ir_emit_dbg(g, line, "fence release");
        break;
    }

    case STMT_CPU_REG: {
        if (strcmp(s->u.cpu_reg.reg, "cr0") == 0 ||
            strcmp(s->u.cpu_reg.reg, "cr2") == 0 ||
            strcmp(s->u.cpu_reg.reg, "cr3") == 0 ||
            strcmp(s->u.cpu_reg.reg, "cr4") == 0) {
            if (s->u.cpu_reg.val == NULL) {
                /* read_crX */
                int res_reg = ir_newreg(g);
                ir_emit_dbg(g, line, "%%r%d = call i64 asm sideeffect \"mov %%%s, $0\", \"=r\"()",
                            res_reg, s->u.cpu_reg.reg);
            } else {
                /* write_crX */
                IRVal val = ir_gen_expr(g, s->u.cpu_reg.val);
                val = ir_convert(g, val, TYPE_LONG_LONG, line);
                ir_emit_dbg(g, line, "call void asm sideeffect \"mov $0, %%%s\", \"r\"(i64 %s)",
                            s->u.cpu_reg.reg, val.str);
            }
        } else if (strcmp(s->u.cpu_reg.reg, "msr") == 0) {
            /* rdmsr */
            IRVal msr = ir_gen_expr(g, s->u.cpu_reg.val);
            msr = ir_convert(g, msr, TYPE_INT, line);
            int res_reg = ir_newreg(g);
            ir_emit_dbg(g, line, "%%r%d = call i64 asm sideeffect \"rdmsr\", \"=A,{cx}\"(i32 %s)",
                        res_reg, msr.str);
        } else if (strcmp(s->u.cpu_reg.reg, "msr_val") == 0) {
            /* wrmsr */
            IRVal msr = ir_gen_expr(g, s->u.cpu_reg.val);
            msr = ir_convert(g, msr, TYPE_INT, line);
            IRVal val = ir_gen_expr(g, s->u.atomic.ptr);
            val = ir_convert(g, val, TYPE_INT, line);
            ir_emit_dbg(g, line, "call void asm sideeffect \"wrmsr\", \"{cx},{ax}\"(i32 %s, i32 %s)",
                        msr.str, val.str);
        }
        break;
    }

    case STMT_DEBUG_OUT: {
        /* maz_putchar: 通过 COM1 端口输出字符 */
        IRVal ch = ir_gen_expr(g, s->u.debug_out.val);
        ch = ir_convert(g, ch, TYPE_INT, line);
        /* 等待发送缓冲区为空: 循环读 0x3FD 端口，检查 bit 5 */
        int wait_bb = ir_newbb(g);
        int send_bb = ir_newbb(g);
        ir_emit_nd(g, "br label %%bb%d", wait_bb);
        ir_emit_nd(g, "bb%d:", wait_bb);
        int status_reg = ir_newreg(g);
        /* COM1 状态/数据端口 0x3FD/0x3F8 > 255, inb/outb 的 imm8 放不下, 必须经 dx 寻址;
         * LLVM IR 内联汇编中 $$ 转义字面 $, \0A 为换行 */
        ir_emit_nd(g, "%%r%d = call i8 asm sideeffect \"mov $$0x3FD, %%dx\\0Ainb %%dx, %%al\", \"={al},~{dx}\"()",
                    status_reg);
        int and_reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = and i8 %%r%d, 32", and_reg, status_reg);
        int cmp_reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = icmp eq i8 %%r%d, 0", cmp_reg, and_reg);
        ir_emit_nd(g, "br i1 %%r%d, label %%bb%d, label %%bb%d", cmp_reg, wait_bb, send_bb);
        ir_emit_nd(g, "bb%d:", send_bb);
        /* 发送字符: 先截到 i8 再经 al/dx 输出 */
        int ch8 = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = trunc i32 %s to i8", ch8, ch.str);
        ir_emit_dbg(g, line, "call void asm sideeffect \"mov $$0x3F8, %%dx\\0Aoutb %%al, %%dx\", \"{al},~{dx}\"(i8 %%r%d)",
                    ch8);
        break;
    }

    case STMT_SPINLOCK: {
        if (strcmp(s->u.spinlock.op, "create") == 0) {
            /* spinlock 变量分配: 全局 i32 初始化为 0 */
            /* 在 ir_gen_program 中处理? 这里生成全局变量声明 */
            break;
        } else if (strcmp(s->u.spinlock.op, "lock") == 0) {
            /* spin_lock: 原子 CAS 循环 */
            IRVal lock_var = ir_gen_expr(g, s->u.spinlock.lock_var);
            int pi_reg = ir_newreg(g);
            ir_emit_nd(g, "%%r%d = inttoptr i64 %s to i32*", pi_reg, lock_var.str);
            int loop_bb = ir_newbb(g);
            int done_bb = ir_newbb(g);
            ir_emit_nd(g, "br label %%bb%d", loop_bb);
            ir_emit_nd(g, "bb%d:", loop_bb);
            int locked_reg = ir_newreg(g);
            ir_emit_nd(g, "%%r%d = atomicrmw xchg i32* %%r%d, i32 1 seq_cst", locked_reg, pi_reg);
            int cmp_reg = ir_newreg(g);
            ir_emit_nd(g, "%%r%d = icmp eq i32 %%r%d, 0", cmp_reg, locked_reg);
            ir_emit_dbg(g, line, "br i1 %%r%d, label %%bb%d, label %%bb%d", cmp_reg, done_bb, loop_bb);
            ir_emit_nd(g, "bb%d:", done_bb);
        } else if (strcmp(s->u.spinlock.op, "unlock") == 0) {
            /* spin_unlock: store atomic 0 */
            IRVal lock_var = ir_gen_expr(g, s->u.spinlock.lock_var);
            int pi_reg = ir_newreg(g);
            ir_emit_nd(g, "%%r%d = inttoptr i64 %s to i32*", pi_reg, lock_var.str);
            ir_emit_dbg(g, line, "store atomic i32 0, i32* %%r%d seq_cst, align 4", pi_reg);
        }
        break;
    }
    case STMT_ARENA_CREATE: {
        /* 创建 arena: 分配一块堆内存 (bump allocator) */
        const char *aname = s->u.arena_create.name;
        int size = s->u.arena_create.size;
        /* 全局变量已在 ir_gen_program 程序级发射; 这里只做初始化 */
        int init_reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = call i8* @calloc(i64 1, i64 %d)", init_reg, size);
        ir_emit_nd(g, "store i8* %%r%d, i8** @arena_%s_base", init_reg, aname);
        ir_emit_nd(g, "store i8* %%r%d, i8** @arena_%s_brk", init_reg, aname);
        int end_reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = getelementptr i8, i8* %%r%d, i64 %d", end_reg, init_reg, size);
        ir_emit_nd(g, "store i8* %%r%d, i8** @arena_%s_end", end_reg, aname);
        break;
    }

    case STMT_ARENA_ALLOC: {
        /* 从 arena 分配: bump 指针前进 size 字节, 旧指针写入变量 */
        const char *aname = s->u.arena_alloc.arena_name;
        int brk_reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = load i8*, i8** @arena_%s_brk", brk_reg, aname);
        /* size: 常量直接发, 表达式走 ir_gen_expr 并扩展到 i64 */
        char size_str[64];
        if (s->u.arena_alloc.size_expr &&
            s->u.arena_alloc.size_expr->type == EXPR_NUMBER &&
            s->u.arena_alloc.size_expr->u.num.is_int) {
            snprintf(size_str, sizeof(size_str), "%lld",
                     s->u.arena_alloc.size_expr->u.num.ival);
        } else if (s->u.arena_alloc.size_expr) {
            IRVal sv = ir_gen_expr(g, s->u.arena_alloc.size_expr);
            sv = ir_convert(g, sv, TYPE_LONG_LONG, line);
            snprintf(size_str, sizeof(size_str), "%s", sv.str);
        } else {
            strcpy(size_str, "0");
        }
        int next_reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = getelementptr i8, i8* %%r%d, i64 %s",
                   next_reg, brk_reg, size_str);
        ir_emit_nd(g, "store i8* %%r%d, i8** @arena_%s_brk", next_reg, aname);
        /* 登记分配结果变量 (i8*), 供后续解引用/赋值语句使用 */
        SymEntry *v = scope_lookup(g->scope, s->u.arena_alloc.var_name, TYPE_UNKNOWN);
        if (!v) v = scope_add(g->scope, s->u.arena_alloc.var_name, TYPE_POINTER);
        if (v->alloca_reg < 0) {
            v->alloca_reg = ir_newreg(g);
            ir_emit_nd(g, "%%v%d = alloca i8*", v->alloca_reg);
        }
        ir_emit_nd(g, "store i8* %%r%d, i8** %%v%d", brk_reg, v->alloca_reg);
        break;
    }

    case STMT_ARENA_FREE: {
        /* 释放整个 arena */
        const char *aname = s->u.arena_free.name;
        int base_reg = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = load i8*, i8** @arena_%s_base", base_reg, aname);
        ir_emit_nd(g, "call void @free(i8* %%r%d)", base_reg);
        ir_emit_nd(g, "store i8* null, i8** @arena_%s_base", aname);
        ir_emit_nd(g, "store i8* null, i8** @arena_%s_brk", aname);
        ir_emit_nd(g, "store i8* null, i8** @arena_%s_end", aname);
        break;
    }

    case STMT_BORROW:
    case STMT_BORROW_MUT: {
        /* 借用检查: 纯编译期, 无运行时开销 */
        borrow_check_add(s->u.borrow.var_name, s->u.borrow.is_mut, line, 0);
        /* 生成注释 */
        fprintf(g->out, "; borrow(%s%s) at line %d\n",
            s->u.borrow.is_mut ? "mut " : "", s->u.borrow.var_name, line);
        break;
    }

    case STMT_DROP: {
        /* 释放借用 */
        borrow_check_remove(s->u.drop.var_name, line, 0);
        fprintf(g->out, "; drop(%s) at line %d\n", s->u.drop.var_name, line);
        break;
    }
    case STMT_TRY: {
        /* try/catch 错误处理 */
        int catch_bb = ir_newbb(g);
        int merge_bb = ir_newbb(g);

        /* 保存旧的 try 上下文 */
        int saved_try_bb = g->try_error_bb;
        int saved_merge_bb = g->try_merge_bb;
        g->try_error_bb = catch_bb;
        g->try_merge_bb = merge_bb;

        /* 保存当前错误状态 */
        int saved_flag = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = load i32, i32* @maz_error_flag", saved_flag);
        int saved_code = ir_newreg(g);
        ir_emit_nd(g, "%%r%d = load i64, i64* @maz_error_code", saved_code);
        /* 清除错误标志 */
        ir_emit_nd(g, "store i32 0, i32* @maz_error_flag");

        /* 进入 try 块 */
        int try_body_bb = ir_newbb(g);
        ir_emit_nd(g, "br label %%bb%d", try_body_bb);
        fprintf(g->out, "bb%d:\n", try_body_bb);
        ir_gen_block(g, s->u.try_stmt.body);
        /* try 块正常结束, 跳转到 merge */
        ir_emit_nd(g, "br label %%bb%d", merge_bb);

        /* catch 块 */
        fprintf(g->out, "bb%d:\n", catch_bb);
        if (s->u.try_stmt.catch_body) {
            ir_gen_block(g, s->u.try_stmt.catch_body);
        }
        /* 恢复错误状态 */
        ir_emit_nd(g, "store i32 %%r%d, i32* @maz_error_flag", saved_flag);
        ir_emit_nd(g, "store i64 %%r%d, i64* @maz_error_code", saved_code);
        ir_emit_nd(g, "br label %%bb%d", merge_bb);

        /* 合并 */
        fprintf(g->out, "bb%d:\n", merge_bb);

        /* 恢复旧的 try 上下文 */
        g->try_error_bb = saved_try_bb;
        g->try_merge_bb = saved_merge_bb;
        break;
    }
    case STMT_IMPORT:
        /* import 语句是占位符, AST 已通过 s->next 链接 */
        break;
    case STMT_USE:
        /* use 语句: 别名已在解析时注册到全局别名表, 无需生成代码 */
        break;
    case STMT_EXTERN:
        /* extern 声明: 在 ir_gen_program 中生成 declare, 此处无需处理 */
        break;
    case STMT_LET_TRANSFORM:
        /* §8: 舍入/自定义进位 helper 只在 C 回退与直译后端, IR 路径不支持 */
        err_at(s->line, s->col, 1079,
               "let 变换 (§8) 走 C 回退或直译后端, IR 路径不支持舍入 helper");
        break;
    case STMT_SET_RUNTIME:
        /* P1: 编译期别名表登记, 无 IR */
        break;
    case STMT_RUN_BLOCK:
        /* P2 运行期核心走 C 回退路径 (maz_foreign_exec); IR 路径不支持 spawn */
        err_at(s->line, s->col, 1079,
               "外部运行时编排走 C 工具链路径, IR 路径不支持 spawn 进程");
        break;
    }
}

static void ir_gen_block(IRGen *g, Stmt *blk) {
    if (!blk) return;
    if (blk->type == STMT_BLOCK) {
        Scope *child = scope_new(g->scope);
        Scope *saved = g->scope;
        g->scope = child;
        for (Stmt *s = blk->u.block.body; s; s = s->next)
            ir_gen_stmt(g, s);
        g->scope = saved;
    } else {
        ir_gen_stmt(g, blk);
    }
}

/* 根据架构返回中断调用约定 */
static const char *arch_interrupt_cc(void) {
    switch (g_target_arch) {
        case 0: return "x86_intrcc ";
        case 1: return "";   /* ARM 用不同方式 */
        case 2: return "";   /* RISC-V 用不同方式 */
        default: return "x86_intrcc ";
    }
}

/* 生成函数参数分配 */
static void ir_gen_function(IRGen *g, Stmt *func) {
    const char *fname = func->u.func.name;
    VarType ret_type = func->u.func.ret_type.type;
    if (ret_type == TYPE_UNKNOWN || ret_type == 0) ret_type = TYPE_INT;
    g->cur_ret_type = ret_type;

    /* 重置借用检查器 */
    borrow_check_reset();

    /* 获取函数作用域 */
    Scope *fsc = get_func_scope(fname, NULL);
    if (!fsc) fsc = scope_new(NULL);

    /* DISubprogram */
    int sub_md = 0;
    if (g->debug) {
        sub_md = ++g->dbg_id;
        int type_md = ++g->dbg_id;
        int types_md = ++g->dbg_id;
        dbg_append(&g->dbg, "!%d = !DISubroutineType(types: !%d)\n", type_md, types_md);
        dbg_append(&g->dbg, "!%d = !{null}\n", types_md);
        dbg_append(&g->dbg, "!%d = distinct !DISubprogram(name: \"%s\", scope: !1, file: !1, line: %d, type: !%d, scopeLine: %d, flags: DIFlagPrototyped, unit: !0)\n",
                   sub_md, fname, func->line ? func->line : 1, type_md, func->line ? func->line : 1);
    }
    g->cur_func_md = sub_md;

    /* 函数签名 */
    const char *cc = func->u.func.is_interrupt ? arch_interrupt_cc() : "";
    fprintf(g->out, "define %s%s @%s(", cc, ir_type_str(ret_type), fname);
    for (int i = 0; i < func->u.func.param_count; i++) {
        if (i > 0) fprintf(g->out, ", ");
        VarType pt = func->u.func.params[i].ts.type;
        if (pt == TYPE_UNKNOWN || pt == 0) pt = TYPE_INT;
        fprintf(g->out, "%s %%p%d", ir_type_str(pt), i);
    }
    fprintf(g->out, ")");
    if (func->u.func.is_interrupt)
        fprintf(g->out, " #0");
    if (g->debug && sub_md > 0)
        fprintf(g->out, " !dbg !%d", sub_md);
    fprintf(g->out, " {\n");
    fprintf(g->out, "entry:\n");

    /* 重置寄存器计数器 */
    g->reg = func->u.func.param_count; /* p0..p(n-1) */
    g->bb = 0;
    g->label_count = 0;

    /* 创建函数作用域 */
    Scope *saved_scope = g->scope;
    g->scope = fsc;

    /* 预扫描标签 */
    ir_prescan_labels(g, func->u.func.body);

    /* 为参数分配 alloca 并 store */
    for (int i = 0; i < func->u.func.param_count; i++) {
        VarType pt = func->u.func.params[i].ts.type;
        if (pt == TYPE_UNKNOWN || pt == 0) pt = TYPE_INT;
        SymEntry *v = scope_add(g->scope, func->u.func.params[i].name, pt);
        v->alloca_reg = ir_newreg(g);
        v->is_param = 1;
        if (pt == TYPE_POINTER) v->ptr_base = func->u.func.params[i].ts.base;
        const char *ty = ir_type_str(pt);
        ir_emit_nd(g, "%%v%d = alloca %s", v->alloca_reg, ty);
        ir_emit_nd(g, "store %s %%p%d, %s* %%v%d", ty, i, ty, v->alloca_reg);
    }

    /* 生成函数体 */
    ir_gen_block(g, func->u.func.body);

    /* 借用检查: 验证所有借用已释放 */
    borrow_check_verify_all_freed(func->line, func->col);

    /* 确保有 return */
    ir_emit_nd(g, "ret %s 0", ir_type_str(ret_type));
    fprintf(g->out, "}\n\n");

    g->scope = saved_scope;
}

/* 生成 main 函数 */
static void ir_gen_main(IRGen *g, Stmt *main_stmt) {
    g->cur_ret_type = TYPE_INT;

    /* DISubprogram for main */
    int sub_md = 0;
    if (g->debug) {
        sub_md = ++g->dbg_id;
        int type_md = ++g->dbg_id;
        int types_md = ++g->dbg_id;
        dbg_append(&g->dbg, "!%d = !DISubroutineType(types: !%d)\n", type_md, types_md);
        dbg_append(&g->dbg, "!%d = !{null}\n", types_md);
        dbg_append(&g->dbg, "!%d = distinct !DISubprogram(name: \"main\", scope: !1, file: !1, line: 1, type: !%d, scopeLine: 1, flags: DIFlagPrototyped, unit: !0)\n",
                   sub_md, type_md);
    }
    g->cur_func_md = sub_md;

    fprintf(g->out, "define i32 @main()");
    if (g->debug && sub_md > 0)
        fprintf(g->out, " !dbg !%d", sub_md);
    fprintf(g->out, " {\n");
    fprintf(g->out, "entry:\n");

    g->reg = 0;
    g->bb = 0;
    g->label_count = 0;

    /* 初始化运行时 */
    ir_emit_nd(g, "call void @maz_init()");

    /* 获取 main 作用域 */
    Scope *fsc = get_func_scope("__main__", NULL);
    if (!fsc) fsc = scope_new(NULL);
    Scope *saved_scope = g->scope;
    g->scope = fsc;

    /* 预扫描标签 */
    ir_prescan_labels(g, main_stmt->u.mainn.body);

    /* 生成 main 函数体 */
    ir_gen_block(g, main_stmt->u.mainn.body);

    /* 清理运行时 */
    ir_emit_nd(g, "call void @maz_cleanup()");

    ir_emit_nd(g, "ret i32 0");
    fprintf(g->out, "}\n\n");

    g->scope = saved_scope;
}

/* 发出运行时声明 */
static void ir_emit_struct_types(IRGen *g) {
    /* 用户定义的结构体类型 (freestanding 内核同样需要) */
    for (StructDef *sd = g_structs; sd; sd = sd->next) {
        fprintf(g->out, "%%struct.%s = type { ", sd->name);
        for (int i = 0; i < sd->count; i++) {
            if (i > 0) fprintf(g->out, ", ");
            VarType ft = sd->fields[i].type;
            if (ft == TYPE_INT) fprintf(g->out, "i32");
            else if (ft == TYPE_LONG_LONG) fprintf(g->out, "i64");
            else if (ft == TYPE_DOUBLE) fprintf(g->out, "double");
            else if (ft == TYPE_CHAR) fprintf(g->out, "i32");
            else if (ft == TYPE_TXT) fprintf(g->out, "i8*");
            else if (ft == TYPE_BOX) fprintf(g->out, "%%struct.MazBox*");
            else if (ft == TYPE_POINTER) fprintf(g->out, "i64");
            else if (ft == TYPE_STRUCT) fprintf(g->out, "i8*");
            else if (ft == TYPE_U8) fprintf(g->out, "i8");
            else if (ft == TYPE_U16) fprintf(g->out, "i16");
            else if (ft == TYPE_U32) fprintf(g->out, "i32");
            else if (ft == TYPE_U64) fprintf(g->out, "i64");
            else if (ft == TYPE_S8) fprintf(g->out, "i8");
            else if (ft == TYPE_S16) fprintf(g->out, "i16");
            else if (ft == TYPE_S32) fprintf(g->out, "i32");
            else if (ft == TYPE_S64) fprintf(g->out, "i64");
            else fprintf(g->out, "i32");
        }
        fprintf(g->out, " }\n");
    }
    if (g_structs) fprintf(g->out, "\n");

    fprintf(g->out, "%%struct.MazBox = type { i64*, i32, i32 }\n\n");
}

static void ir_emit_runtime_decls(IRGen *g) {
    fprintf(g->out, "; 运行时函数声明\n");
    fprintf(g->out, "declare void @maz_init()\n");
    fprintf(g->out, "declare void @maz_cleanup()\n");
    fprintf(g->out, "declare i8* @malloc(i32)\n");
    fprintf(g->out, "declare i8* @calloc(i64, i64)\n");
    fprintf(g->out, "declare void @free(i8*)\n");
    fprintf(g->out, "declare i8* @maz_str_dup(i8*)\n");
    fprintf(g->out, "declare i8* @maz_str_concat(i8*, i8*)\n");
    fprintf(g->out, "declare i32 @maz_str_cmp(i8*, i8*)\n");
    fprintf(g->out, "declare i32 @maz_str_len(i8*)\n");
    fprintf(g->out, "declare i32 @maz_str_at(i8*, i32)\n");
    fprintf(g->out, "declare i8* @maz_substr(i8*, i32, i32)\n");
    fprintf(g->out, "declare i8* @maz_itos(i32)\n");
    fprintf(g->out, "declare i8* @maz_ltos(i64)\n");
    fprintf(g->out, "declare i8* @maz_dtos(double)\n");
    fprintf(g->out, "declare i32 @maz_atoi(i8*)\n");
    fprintf(g->out, "declare double @maz_atod(i8*)\n");
    fprintf(g->out, "declare i32 @maz_isdigit(i32)\n");
    fprintf(g->out, "declare i32 @maz_isalpha(i32)\n");
    fprintf(g->out, "declare void @maz_print_int(i32)\n");
    fprintf(g->out, "declare void @maz_print_long(i64)\n");
    fprintf(g->out, "declare void @maz_print_double(double)\n");
    fprintf(g->out, "declare void @maz_print_char(i32)\n");
    fprintf(g->out, "declare void @maz_print_str(i8*)\n");
    fprintf(g->out, "declare void @maz_println()\n");
    fprintf(g->out, "declare i32 @maz_scan_int()\n");
    fprintf(g->out, "declare i8* @maz_scan_str()\n");
    fprintf(g->out, "declare i8* @maz_readfile(i8*)\n");
    fprintf(g->out, "declare void @maz_writefile(i8*, i8*)\n");
    fprintf(g->out, "declare i8* @maz_https_get(i8*)\n");
    fprintf(g->out, "declare i8* @maz_https_post(i8*, i8*)\n");
    fprintf(g->out, "declare i32 @maz_kill_process(i64)\n");
    fprintf(g->out, "declare i32 @maz_kill_self()\n");
    fprintf(g->out, "declare %%struct.MazBox* @maz_box_create()\n");
    fprintf(g->out, "declare void @maz_box_push(%%struct.MazBox*, i64)\n");
    fprintf(g->out, "declare i64 @maz_box_at(%%struct.MazBox*, i32)\n");
    fprintf(g->out, "declare i32 @maz_box_len(%%struct.MazBox*)\n");
    fprintf(g->out, "declare void @maz_box_set(%%struct.MazBox*, i32, i64)\n");
    fprintf(g->out, "declare void @maz_box_pop(%%struct.MazBox*)\n");
    fprintf(g->out, "declare void @maz_box_clear(%%struct.MazBox*)\n");
    fprintf(g->out, "declare i8* @maz_str_set_at(i8*, i32, i32)\n");
    fprintf(g->out, "declare void @maz_free(i8*)\n");
    fprintf(g->out, "declare void @maz_box_free(%%struct.MazBox*)\n");
    fprintf(g->out, "declare i32 @__maz_live(i8*)\n");
    fprintf(g->out, "declare i32 @__maz_die(i8*)\n");
    fprintf(g->out, "declare %%struct.MazBox* @__maz_method_push(%%struct.MazBox*, i64)\n");
    fprintf(g->out, "declare %%struct.MazBox* @__maz_method_pop(%%struct.MazBox*)\n");
    fprintf(g->out, "declare %%struct.MazBox* @__maz_method_clear(%%struct.MazBox*)\n");
    fprintf(g->out, "declare i64 @__maz_method_sum(%%struct.MazBox*)\n");
    fprintf(g->out, "declare %%struct.MazBox* @__maz_method_reverse(%%struct.MazBox*)\n");
    fprintf(g->out, "declare i64 @__maz_method_find(i8*, i8*)\n\n");
    fprintf(g->out, "declare i32 @maz_htons(i32)\n");
    fprintf(g->out, "declare i64 @maz_htonl(i64)\n");
    fprintf(g->out, "declare i64 @maz_ntohs(i64)\n");
    fprintf(g->out, "declare i64 @maz_ntohl(i64)\n");
    fprintf(g->out, "declare i8* @maz_sprintf(i8*, ...)\n");
    fprintf(g->out, "declare i32 @maz_str_find(i8*, i8*)\n");
    fprintf(g->out, "declare i8* @maz_str_replace(i8*, i8*, i8*)\n");
    fprintf(g->out, "declare %%struct.MazBox* @maz_str_split(i8*, i8*)\n");
    fprintf(g->out, "declare i8* @maz_str_trim(i8*)\n");
    fprintf(g->out, "declare i32 @maz_str_starts_with(i8*, i8*)\n");
    fprintf(g->out, "declare i32 @maz_str_ends_with(i8*, i8*)\n");
    fprintf(g->out, "declare i32 @maz_regex_match(i8*, i8*)\n");
    fprintf(g->out, "declare i8* @maz_regex_replace(i8*, i8*, i8*)\n");
    fprintf(g->out, "declare %%struct.MazBox* @maz_http_parse_request(i8*)\n");
    fprintf(g->out, "declare i8* @maz_url_encode(i8*)\n");
    fprintf(g->out, "declare i8* @maz_url_decode(i8*)\n");
    fprintf(g->out, "declare i64 @maz_thread_create(i64, i64)\n");
    fprintf(g->out, "declare i64 @maz_thread_join(i64)\n");
    fprintf(g->out, "declare i32 @maz_thread_detach(i64)\n");
    fprintf(g->out, "declare i64 @maz_mutex_create()\n");
    fprintf(g->out, "declare i32 @maz_mutex_lock(i64)\n");
    fprintf(g->out, "declare i32 @maz_mutex_unlock(i64)\n");
    fprintf(g->out, "declare i32 @maz_mutex_destroy(i64)\n\n");
    /* ========== 跨平台网络操作 ========== */
    fprintf(g->out, "declare i32 @maz_net_init()\n");
    fprintf(g->out, "declare void @maz_net_cleanup()\n");
    fprintf(g->out, "declare i32 @maz_net_errno()\n");
    fprintf(g->out, "declare i32 @maz_socket_create(i32, i32, i32)\n");
    fprintf(g->out, "declare i32 @maz_socket_bind(i32, i8*, i32)\n");
    fprintf(g->out, "declare i32 @maz_socket_listen(i32, i32)\n");
    fprintf(g->out, "declare i32 @maz_socket_accept(i32, i8*, i8*)\n");
    fprintf(g->out, "declare i32 @maz_socket_connect(i32, i8*, i32)\n");
    fprintf(g->out, "declare i32 @maz_socket_send(i32, i8*, i32)\n");
    fprintf(g->out, "declare i32 @maz_socket_recv(i32, i8*, i32)\n");
    fprintf(g->out, "declare i32 @maz_socket_close(i32)\n");
    fprintf(g->out, "declare i32 @maz_socket_setopt(i32, i32, i32, i32)\n");
    fprintf(g->out, "declare i32 @maz_dns_resolve(i8*)\n");
    fprintf(g->out, "declare i32 @maz_inet_addr(i8*)\n");
    fprintf(g->out, "declare i8* @maz_inet_ntoa(i32)\n\n");
    /* ========== TLS 加密传输 ========== */
    fprintf(g->out, "declare i32 @maz_tls_init()\n");
    fprintf(g->out, "declare void @maz_tls_cleanup()\n");
    fprintf(g->out, "declare i32 @maz_tls_connect(i8*, i32)\n");
    fprintf(g->out, "declare i32 @maz_tls_server_init(i8*, i8*)\n");
    fprintf(g->out, "declare i32 @maz_tls_server_accept(i32, i32)\n");
    fprintf(g->out, "declare i32 @maz_tls_send(i32, i8*, i32)\n");
    fprintf(g->out, "declare i32 @maz_tls_recv(i32, i8*, i32)\n");
    fprintf(g->out, "declare i32 @maz_tls_close(i32)\n\n");
}

/* 发出用户函数声明 (前向引用) */
static void ir_emit_func_decls(IRGen *g, Stmt *prog) {
    fprintf(g->out, "; 用户函数声明\n");
    for (Stmt *s = prog; s; s = s->next) {
        if (s->type != STMT_FUNCTION) continue;
        VarType ret = s->u.func.ret_type.type;
        if (ret == TYPE_UNKNOWN || ret == 0) ret = TYPE_INT;
        fprintf(g->out, "declare %s @%s(", ir_type_str(ret), s->u.func.name);
        for (int i = 0; i < s->u.func.param_count; i++) {
            if (i > 0) fprintf(g->out, ", ");
            VarType pt = s->u.func.params[i].ts.type;
            if (pt == TYPE_UNKNOWN || pt == 0) pt = TYPE_INT;
            fprintf(g->out, "%s", ir_type_str(pt));
        }
        fprintf(g->out, ")\n");
    }
    fprintf(g->out, "\n");
}

/* 发出字符串常量 */
static void ir_emit_strings(IRGen *g) {
    for (StrConst *c = g->strs; c; c = c->next) {
        fprintf(g->out, "@.str.%d = private unnamed_addr constant [%d x i8] c\"",
                c->id, c->len + 1);
        ir_escape_string(g->out, c->content, c->len);
        fprintf(g->out, "\\00\"\n");
    }
    fprintf(g->out, "\n");
}

/* 发出调试信息元数据头 */
static void ir_emit_dbg_header(IRGen *g) {
    if (!g->debug) return;

    /* 从源文件路径提取目录 */
    char dir[512];
    strncpy(dir, g->src_file, sizeof(dir) - 1);
    dir[sizeof(dir) - 1] = '\0';
    char *slash = strrchr(dir, '/');
    const char *fname = g->src_file;
    if (slash) {
        *slash = '\0';
        fname = slash + 1;
    } else {
        dir[0] = '.';
        dir[1] = '\0';
    }

    fprintf(g->out, "; 调试信息\n");
    fprintf(g->out, "!llvm.dbg.cu = !{!0}\n");
    fprintf(g->out, "!llvm.module.flags = !{!2, !3}\n");
    fprintf(g->out, "!llvm.ident = !{!4}\n\n");

    dbg_append(&g->dbg, "!0 = distinct !DICompileUnit(language: DW_LANG_C99, file: !1, producer: \"mazc LLVM IR\", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)\n");
    dbg_append(&g->dbg, "!1 = !DIFile(filename: \"%s\", directory: \"%s\")\n", fname, dir);
    dbg_append(&g->dbg, "!2 = !{i32 7, !\"Dwarf Version\", i32 4}\n");
    dbg_append(&g->dbg, "!3 = !{i32 2, !\"Debug Info Version\", i32 3}\n");
    dbg_append(&g->dbg, "!4 = !{!\"mazc LLVM IR Generator\"}\n");
    g->dbg_id = 4; /* 头部占用了 !0..!4 */
}


/* ========== 跨平台目标支持 ========== */

typedef enum {
    PLATFORM_LINUX_X86_64,
    PLATFORM_LINUX_AARCH64,
    PLATFORM_LINUX_RISCV64,
    PLATFORM_WINDOWS_X86_64,
    PLATFORM_MACOS_X86_64,
    PLATFORM_MACOS_ARM64,
    PLATFORM_UNKNOWN
} Platform;

static Platform detect_host_platform(void) {
#if defined(_WIN32) || defined(_WIN64)
    return PLATFORM_WINDOWS_X86_64;
#elif defined(__APPLE__)
    #if defined(__aarch64__) || defined(__arm64__)
        return PLATFORM_MACOS_ARM64;
    #else
        return PLATFORM_MACOS_X86_64;
    #endif
#elif defined(__linux__)
    #if defined(__aarch64__)
        return PLATFORM_LINUX_AARCH64;
    #elif defined(__riscv) && (__riscv_xlen == 64)
        return PLATFORM_LINUX_RISCV64;
    #else
        return PLATFORM_LINUX_X86_64;
    #endif
#else
    return PLATFORM_UNKNOWN;
#endif
}

static const char *platform_to_triple(Platform p) {
    switch (p) {
    case PLATFORM_LINUX_X86_64:   return "x86_64-pc-linux-gnu";
    case PLATFORM_LINUX_AARCH64:  return "aarch64-unknown-linux-gnu";
    case PLATFORM_LINUX_RISCV64: return "riscv64-unknown-linux-gnu";
    case PLATFORM_WINDOWS_X86_64: return "x86_64-pc-windows-msvc";
    case PLATFORM_MACOS_X86_64:   return "x86_64-apple-darwin";
    case PLATFORM_MACOS_ARM64:    return "arm64-apple-darwin";
    default:                      return "x86_64-pc-linux-gnu";
    }
}

static const char *platform_to_datalayout(Platform p) {
    switch (p) {
    case PLATFORM_LINUX_X86_64:
        return "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-f80:128-n8:16:32:64-S128";
    case PLATFORM_LINUX_AARCH64:
        return "e-m:e-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128";
    case PLATFORM_LINUX_RISCV64:
        return "e-m:e-p:64:64-i64:64-i128:128-n64-S128";
    case PLATFORM_WINDOWS_X86_64:
        return "e-m:w-p270:32:32-p271:32:32-p272:64:64-i64:64-f80:128-n8:16:32:64-S128";
    case PLATFORM_MACOS_X86_64:
        return "e-m:o-p270:32:32-p271:32:32-p272:64:64-i64:64-f80:128-n8:16:32:64-S128";
    case PLATFORM_MACOS_ARM64:
        return "e-m:o-i64:64-i128:128-n32:64-S128";
    default:
        return "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-f80:128-n8:16:32:64-S128";
    }
}

static Platform parse_target(const char *target) {
    if (!target) return detect_host_platform();
    if (strstr(target, "windows") || strstr(target, "msvc"))
        return PLATFORM_WINDOWS_X86_64;
    if (strstr(target, "darwin") || strstr(target, "macos")) {
        if (strstr(target, "arm64") || strstr(target, "aarch64") || strstr(target, "arm"))
            return PLATFORM_MACOS_ARM64;
        return PLATFORM_MACOS_X86_64;
    }
    if (strstr(target, "aarch64") || strstr(target, "arm64") || strstr(target, "arm"))
        return PLATFORM_LINUX_AARCH64;
    if (strstr(target, "riscv64") || strstr(target, "riscv"))
        return PLATFORM_LINUX_RISCV64;
    return PLATFORM_LINUX_X86_64;
}


/* ================= M1S3: --target 精确解析与「假成功」防线 =================
 * 直译后端实际只支持三种产物: Linux x86-64 ELF / Windows x86-64 PE / WASM。
 * 旧行为是 parse_target() 用 strstr 模糊匹配, linux-aarch64 / riscv64 / macos
 * 都悄悄落回 x86-64 ELF 并打印「编译成功 [Linux ELF 直译后端]」, e_machine 仍是 62。
 * 现在统一为精确表: 支持清单之内产正确文件头, 之外一律 E1094 + 非 0 退出、
 * 不产产物; --target 在直译 / C / LLVM IR 三条路径语义一致 (校验在 main 的
 * 唯一入口完成, 所有 CLI 模式必经)。 */
typedef enum { MAZ_TGT_ELF = 0, MAZ_TGT_PE = 1, MAZ_TGT_WASM = 2 } MazTargetKind;
static const char *maz_target_kind_name(MazTargetKind k) {
    return k == MAZ_TGT_PE ? "Windows PE (x86-64)"
         : k == MAZ_TGT_WASM ? "WebAssembly" : "Linux ELF (x86-64)";
}
typedef struct { const char *name; MazTargetKind kind; const char *canon; } MazTargetEnt;
static const MazTargetEnt g_targets[] = {
    /* 精确规范名 + 常用别名 (含 README/回归历史用法) */
    {"linux-x86_64", MAZ_TGT_ELF, "linux-x86_64"},
    {"linux-amd64", MAZ_TGT_ELF, "linux-x86_64"},
    {"x86_64", MAZ_TGT_ELF, "linux-x86_64"},
    {"linux", MAZ_TGT_ELF, "linux-x86_64"},
    {"windows-x86_64", MAZ_TGT_PE, "windows-x86_64"},
    {"win64", MAZ_TGT_PE, "windows-x86_64"},
    {"mingw", MAZ_TGT_PE, "windows-x86_64"},
    {"windows", MAZ_TGT_PE, "windows-x86_64"},
    {"wasm32", MAZ_TGT_WASM, "wasm32"},
    {"wasm32-wasi", MAZ_TGT_WASM, "wasm32-wasi"},
    {"wasi", MAZ_TGT_WASM, "wasm32-wasi"},
    {"wasm", MAZ_TGT_WASM, "wasm32"}
};
static const int g_ntargets = (int)(sizeof(g_targets) / sizeof(g_targets[0]));

/* 返回 1 = 合法; 0 = 已报 E1094 且调用方须非 0 退出。
 * raw == NULL 表示未显式指定, 按宿主架构推导 (同样不允许悄悄产 x86-64)。 */
static int maz_target_resolve(const char *raw, const char *output,
                              MazTargetKind *out_kind, const char **out_canon) {
    MazTargetKind k = MAZ_TGT_ELF;
    const char *canon = "linux-x86_64";
    if (raw) {
        int found = 0;
        for (int i = 0; i < g_ntargets; i++)
            if (strcmp(raw, g_targets[i].name) == 0) {
                k = g_targets[i].kind; canon = g_targets[i].canon; found = 1; break;
            }
        if (!found) {
            diag_summary(1094, "目标 '%s' 不是直译后端支持的架构, 不会假装成功 (支持: "
                         "linux-x86_64 / windows-x86_64 / wasm32 / wasm32-wasi)", raw);
            return 0;
        }
    } else {
        Platform hp = detect_host_platform();
        if (hp == PLATFORM_WINDOWS_X86_64) { k = MAZ_TGT_PE; canon = "windows-x86_64"; }
        else if (hp != PLATFORM_LINUX_X86_64) {
            diag_summary(1094, "宿主平台 %d 不是直译后端支持的 x86-64 架构, "
                         "不会产出 e_machine=62 的假 ELF (支持: linux-x86_64 / "
                         "windows-x86_64 / wasm32)", (int)hp);
            return 0;
        }
    }
    /* 显式 --target 与输出后缀冲突也是「假成功」的一种: 提前拒绝 */
    if (raw && output) {
        const char *dot = strrchr(output, '.');
        MazTargetKind suffix_kind = (MazTargetKind)-1;
        if (dot && strcmp(dot, ".wasm") == 0) suffix_kind = MAZ_TGT_WASM;
        else if (dot && (strcmp(dot, ".exe") == 0 || strcmp(dot, ".obj") == 0))
            suffix_kind = MAZ_TGT_PE;
        if (suffix_kind != (MazTargetKind)-1 && suffix_kind != k) {
            diag_summary(1094, "--target %s (%s) 与输出后缀 %s 冲突, 拒绝产出"
                         "名不副实的文件", raw, maz_target_kind_name(k), dot);
            return 0;
        }
    }
    *out_kind = k;
    if (out_canon) *out_canon = canon;
    return 1;
}

/* 获取平台对应的 C 编译器：链接 .o 用 gcc/cc 即可，彻底解除 clang 硬依赖。
 * 只有 LLVM IR (.ll) → .o 这一步仍需 clang（属备选模式，界面已标注）。 */
static const char *get_compiler(Platform p) {
    (void)p;
    return MAZ_CC;
}

/* 获取平台对应的对象文件后缀 */
static const char *obj_suffix(Platform p) {
    if (p == PLATFORM_WINDOWS_X86_64) return ".obj";
    return ".o";
}

/* 获取平台对应的可执行文件后缀 */
static const char *exe_suffix(Platform p) {
    if (p == PLATFORM_WINDOWS_X86_64) return ".exe";
    return "";
}

/* 生成静态变量 */
static void ir_gen_static_var(IRGen *g, Stmt *s) {
    const char *name = s->u.static_var.name;
    VarType vt = s->u.static_var.ts.type;
    if (vt == TYPE_UNKNOWN || vt == 0) vt = TYPE_INT;
    const char *ty = ir_type_str(vt);
    
    if (s->u.static_var.init) {
        if (s->u.static_var.init->type == EXPR_NUMBER) {
            if (s->u.static_var.init->u.num.is_int)
                fprintf(g->out, "@%s = global %s %lld\n", name, ty, s->u.static_var.init->u.num.ival);
            else
                fprintf(g->out, "@%s = global %s %g\n", name, ty, s->u.static_var.init->u.num.dval);
        } else {
            fprintf(g->out, "@%s = global %s 0 ; [TODO: complex init]\n", name, ty);
        }
    } else {
        fprintf(g->out, "@%s = global %s 0\n", name, ty);
    }
}

static void ir_gen_entry(IRGen *g, Stmt *prog) {
    Stmt *entry_func = NULL;
    for (Stmt *s = prog; s; s = s->next) {
        if (s->type == STMT_FUNCTION && strcmp(s->u.func.name, g_entry_name) == 0) {
            entry_func = s;
            break;
        }
    }
    if (!entry_func) {
        err_at(1, 1, 1046, "@entry 指定的函数 '%s' 查无此人", g_entry_name);
        return;
    }
    fprintf(g->out, "; 入口函数 %s\n", g_entry_name);
    fprintf(g->out, "define void @%s() #1 {\n", g_entry_name);
    fprintf(g->out, "entry:\n");
    g->reg = 0; g->bb = 0; g->label_count = 0;

    /* 重置借用检查器 (入口包装器重新生成函数体) */
    borrow_check_reset();
    Scope *fsc = get_func_scope(g_entry_name, NULL);
    if (!fsc) fsc = scope_new(NULL);
    Scope *saved_scope = g->scope;
    g->scope = fsc;
    ir_gen_block(g, entry_func->u.func.body);
    /* 借用检查: 验证所有借用已释放 */
    borrow_check_verify_all_freed(entry_func->line, entry_func->col);
    /* naked 函数使用 unreachable 而非 ret (用户负责通过内联汇编返回) */
    ir_emit_nd(g, "unreachable");
    fprintf(g->out, "}\n\n");
    g->scope = saved_scope;
}

static void ir_gen_asm_stmt(IRGen *g, Stmt *s) {
    (void)g; (void)s;
}

/* 生成完整程序 */
/* FFI 声明查重: 避免同一函数在"外部函数声明"和"FFI declare"发两遍 */
static int is_extern_declared(Stmt *prog, const char *name) {
    for (Stmt *s = prog; s; s = s->next)
        if (s->type == STMT_EXTERN && strcmp(s->u.extern_func.name, name) == 0)
            return 1;
    return 0;
}

/* arena 语句可以出现在 main / 函数体 / 嵌套块中; 全局变量必须发在程序级 */
#define MAZ_MAX_ARENAS 64
static void arena_collect_walk(Stmt *s, char names[][128], int *n) {
    if (!s) return;
    if (s->type == STMT_ARENA_CREATE) {
        int dup = 0;
        for (int i = 0; i < *n; i++)
            if (strcmp(names[i], s->u.arena_create.name) == 0) dup = 1;
        if (!dup && *n < MAZ_MAX_ARENAS) {
            snprintf(names[*n], 128, "%s", s->u.arena_create.name);
            (*n)++;
        }
    }
    switch (s->type) {
    case STMT_BLOCK:       arena_collect_walk(s->u.block.body, names, n); break;
    case STMT_RUN_BLOCK:   arena_collect_walk(s->u.run_block.body, names, n); break;    case STMT_LET_TRANSFORM: break;  /* §8: 不涉及 arena */
    case STMT_FUNCTION:    arena_collect_walk(s->u.func.body, names, n); break;
    case STMT_MAIN:        arena_collect_walk(s->u.mainn.body, names, n); break;
    case STMT_IF:          arena_collect_walk(s->u.iff.body, names, n);
                           arena_collect_walk(s->u.iff.else_body, names, n); break;
    case STMT_WHILE:       arena_collect_walk(s->u.whil.body, names, n); break;
    case STMT_FOR:         arena_collect_walk(s->u.forr.init, names, n);
                           arena_collect_walk(s->u.forr.step, names, n);
                           arena_collect_walk(s->u.forr.body, names, n); break;
    case STMT_TRY:         arena_collect_walk(s->u.try_stmt.body, names, n);
                           arena_collect_walk(s->u.try_stmt.catch_body, names, n); break;
    default: break;
    }
}

static int arena_collect(Stmt *prog, char names[][128]) {
    int n = 0;
    for (Stmt *s = prog; s; s = s->next)
        arena_collect_walk(s, names, &n);
    return n;
}

static void ir_gen_program(IRGen *g, Stmt *prog, const char *filename, Platform target) {
    g->src_file = filename;

    /* 设置目标架构 */
    if (target == PLATFORM_LINUX_AARCH64 || target == PLATFORM_MACOS_ARM64)
        g_target_arch = 1;
    else if (target == PLATFORM_LINUX_RISCV64)
        g_target_arch = 2;
    else
        g_target_arch = 0;

    /* 运行类型推断 */
    FuncTable ft = {0};
    g->ft = &ft;
    infer_program(prog, g->ft);

    /* 优化 pass */
    optimize_program(prog, g->opt_level);

    /* 收集结构体定义 */
    struct_collect(prog);

    /* 收集字符串常量 (预扫描) */
    /* 字符串在生成过程中动态收集 */

    /* 头部 */
    fprintf(g->out, "; ModuleID = '%s'\n", filename);
    fprintf(g->out, "source_filename = \"%s\"\n", filename);
    fprintf(g->out, "target datalayout = \"%s\"\n", platform_to_datalayout(target));
    fprintf(g->out, "target triple = \"%s\"\n\n", platform_to_triple(target));

    /* 结构体类型总是发射 (freestanding 内核也需要); 运行时函数声明仅非 freestanding */
    ir_emit_struct_types(g);
    if (!g_freestanding)
        ir_emit_runtime_decls(g);
    /* arena 全局状态放程序级, 不能插在 define { ... } 中间 */
    {
        char names[MAZ_MAX_ARENAS][128];
        int n = arena_collect(prog, names);
        if (n) fprintf(g->out, "; Arena 全局状态\n");
        for (int i = 0; i < n; i++) {
            fprintf(g->out, "@arena_%s_base = global i8* null\n", names[i]);
            fprintf(g->out, "@arena_%s_brk = global i8* null\n", names[i]);
            fprintf(g->out, "@arena_%s_end = global i8* null\n", names[i]);
        }
        if (n) fprintf(g->out, "\n");
    }

    /* 全局错误处理变量 */
    fprintf(g->out, "\n; 错误处理全局变量\n");
    fprintf(g->out, "@maz_error_flag = global i32 0\n");
    fprintf(g->out, "@maz_error_code = global i64 0\n");
    fprintf(g->out, "\n");

    /* 外部函数声明 (其他编译单元定义的函数) */
    {
        int emitted = 0;
        for (FuncEntry *e = g->ft->head; e; e = e->next) {
            if (e->defined) continue; /* 跳过已定义函数 */
            if (is_extern_declared(prog, e->name)) continue; /* 下面 FFI 块统一发 */
            /* 跳过内置函数 (已在运行时声明中发出) */
            if (strcmp(e->name, "itos") == 0 || strcmp(e->name, "ltos") == 0 ||
                strcmp(e->name, "dtos") == 0 || strcmp(e->name, "atoi") == 0 ||
                strcmp(e->name, "atod") == 0 || strcmp(e->name, "isdigit") == 0 ||
                strcmp(e->name, "isalpha") == 0 || strcmp(e->name, "substr") == 0 ||
                strncmp(e->name, "__maz_", 6) == 0)
                continue;
            if (!emitted) { fprintf(g->out, "; 外部函数声明\n"); emitted = 1; }
            fprintf(g->out, "declare %s @%s(", ir_type_str(e->ret_type), e->name);
            for (int i = 0; i < e->param_count; i++) {
                if (i > 0) fprintf(g->out, ", ");
                fprintf(g->out, "%s", ir_type_str(e->param_types[i]));
            }
            fprintf(g->out, ")\n");
        }
        if (emitted) fprintf(g->out, "\n");
    }

    /* 调试信息头 */
    ir_emit_dbg_header(g);

    /* FFI: extern 函数声明 */
    {
        int has_extern = 0;
        for (Stmt *s = prog; s; s = s->next) {
            if (s->type == STMT_EXTERN) {
                if (!has_extern) {
                    fprintf(g->out, "; FFI extern 函数声明\n");
                    has_extern = 1;
                }
                VarType ret = s->u.extern_func.ret_type.type;
                if (ret == TYPE_UNKNOWN || ret == 0) ret = TYPE_INT;
                fprintf(g->out, "declare %s @%s(", ir_type_str(ret), s->u.extern_func.name);
                for (int i = 0; i < s->u.extern_func.param_count; i++) {
                    if (i > 0) fprintf(g->out, ", ");
                    VarType pt = s->u.extern_func.params[i].ts.type;
                    if (pt == TYPE_UNKNOWN || pt == 0) pt = TYPE_INT;
                    fprintf(g->out, "%s", ir_type_str(pt));
                }
                fprintf(g->out, ")\n");
            }
        }
        if (has_extern) fprintf(g->out, "\n");
    }

    /* 生成函数定义 */
    for (Stmt *s = prog; s; s = s->next) {
        if (s->type == STMT_FUNCTION) {
            /* 在 freestanding 模式下跳过入口函数 — 由 ir_gen_entry 统一生成 */
            if (g_freestanding && g_entry_name[0] &&
                strcmp(s->u.func.name, g_entry_name) == 0)
                continue;
            ir_gen_function(g, s);
        }
        if (s->type == STMT_ASM) {
            ir_gen_asm_stmt(g, s);
        }
    }

    /* 生成 main (非 freestanding 模式) */
    if (!g_freestanding) {
        for (Stmt *s = prog; s; s = s->next) {
            if (s->type == STMT_MAIN) {
                ir_gen_main(g, s);
                break;
            }
        }
    }

    /* 生成入口函数 (freestanding 模式) */
    if (g_freestanding && g_entry_name[0]) {
        ir_gen_entry(g, prog);
    }

    /* 生成静态变量 */
    for (Stmt *s = prog; s; s = s->next) {
        if (s->type == STMT_STATIC_VAR) {
            ir_gen_static_var(g, s);
        }
    }

    /* 字符串常量 (放在最后，因为收集是动态的) */
    ir_emit_strings(g);

    /* 调试信息元数据 */
    if (g->debug) {
        fprintf(g->out, "%s\n", g->dbg.buf);
    }

    /* 函数属性 */
    fprintf(g->out, "\n; 函数属性\n");
    if (g_target_arch == 1) {
        /* ARM: interrupt 属性使用 "signal" */
        fprintf(g->out, "attributes #0 = { \"interrupt\", \"signal\" }\n");
    } else {
        /* x86 和 RISC-V: 标准 interrupt */
        fprintf(g->out, "attributes #0 = { \"interrupt\" }\n");
    }
    fprintf(g->out, "attributes #1 = { naked }\n");

    /* Multiboot 头部 (GRUB 可引导) */
    if (g_multiboot) {
        fprintf(g->out, "\n; Multiboot 头部 (GRUB 可引导)\n");
        fprintf(g->out, "@multiboot_magic = private constant i32 0x1BADB002\n");
        fprintf(g->out, "@multiboot_flags = private constant i32 0x00000003\n");
        fprintf(g->out, "@multiboot_checksum = private constant i32 -(0x1BADB002 + 0x00000003)\n");
    }

    /* UEFI 支持 */
    if (g_uefi) {
        fprintf(g->out, "\n; UEFI 支持 (PE32+ 格式需外部工具转换)\n");
    }

    /* 内置内存分配器 kmalloc/kfree */
    if (g_with_kmalloc && g_freestanding) {
        fprintf(g->out, "\n; 内置内存分配器 kmalloc/kfree\n");
        fprintf(g->out, "@kmalloc_heap_start = global i8* null\n");
        fprintf(g->out, "@kmalloc_heap_end = global i8* null\n");
        fprintf(g->out, "@kmalloc_brk = global i8* null\n");
        fprintf(g->out, "\n");
        fprintf(g->out, "define i8* @kmalloc(i64 %%size) {\n");
        fprintf(g->out, "entry:\n");
        fprintf(g->out, "  ; 首次调用时初始化堆 (使用 1MB 固定地址)\n");
        fprintf(g->out, "  %%v0 = load i8*, i8** @kmalloc_heap_start\n");
        fprintf(g->out, "  %%v1 = icmp eq i8* %%v0, null\n");
        fprintf(g->out, "  br i1 %%v1, label %%init, label %%alloc\n");
        fprintf(g->out, "init:\n");
        fprintf(g->out, "  store i8* inttoptr (i64 1048576 to i8*), i8** @kmalloc_heap_start\n");
        fprintf(g->out, "  store i8* inttoptr (i64 2097152 to i8*), i8** @kmalloc_heap_end\n");
        fprintf(g->out, "  store i8* inttoptr (i64 1048576 to i8*), i8** @kmalloc_brk\n");
        fprintf(g->out, "  br label %%alloc\n");
        fprintf(g->out, "alloc:\n");
        fprintf(g->out, "  %%v2 = load i8*, i8** @kmalloc_brk\n");
        fprintf(g->out, "  %%v3 = ptrtoint i8* %%v2 to i64\n");
        fprintf(g->out, "  %%v4 = add i64 %%v3, %%size\n");
        fprintf(g->out, "  %%v5 = inttoptr i64 %%v4 to i8*\n");
        fprintf(g->out, "  %%v6 = load i8*, i8** @kmalloc_heap_end\n");
        fprintf(g->out, "  %%v7 = icmp ugt i8* %%v5, %%v6\n");
        fprintf(g->out, "  br i1 %%v7, label %%oom, label %%ok\n");
        fprintf(g->out, "oom:\n");
        fprintf(g->out, "  ret i8* null\n");
        fprintf(g->out, "ok:\n");
        fprintf(g->out, "  store i8* %%v5, i8** @kmalloc_brk\n");
        fprintf(g->out, "  ret i8* %%v2\n");
        fprintf(g->out, "}\n");
        fprintf(g->out, "\n");
        fprintf(g->out, "define void @kfree(i8* %%ptr) {\n");
        fprintf(g->out, "entry:\n");
        fprintf(g->out, "  ; 简单 bump 分配器，kfree 是空操作\n");
        fprintf(g->out, "  ret void\n");
        fprintf(g->out, "}\n");
    }
}

/* ========== 编译驱动 ========== */

static char *read_file(const char *path, long *size_out) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0) sz = 0;  /* 处理特殊文件 (如 /proc/xxx) */
    char *buf = (char*)malloc(sz + 1);
    if (!buf) { fclose(f); return NULL; }
    long nread = (long)fread(buf, 1, sz, f);
    buf[nread] = '\0';
    fclose(f);
    /* 内容优于魔数: 容忍 UTF-8 BOM (EF BB BF), 不让文本编码标记挡住合法源码 */
    if (nread >= 3 && (unsigned char)buf[0] == 0xEF &&
        (unsigned char)buf[1] == 0xBB && (unsigned char)buf[2] == 0xBF) {
        memmove(buf, buf + 3, (size_t)(nread - 2)); /* 连同结尾 '\0' 一起前移 */
        nread -= 3;
    }
    if (size_out) *size_out = nread;
    return buf;
}

/* 按内容识别二进制目标文件/归档。
 * maz 源码不规定后缀与魔数, 因此输入分类只看字节内容, 绝不看文件名后缀;
 * 只有本身就是目标文件 (ELF/PE/COFF/Mach-O/ar/WASM) 的输入才走链接路径。 */
static int input_is_object(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    unsigned char h[8] = {0};
    size_t n = fread(h, 1, sizeof(h), f);
    fclose(f);
    if (n < 4) return 0;
    if (h[0] == 0x7F && h[1] == 'E' && h[2] == 'L' && h[3] == 'F') return 1; /* ELF */
    if (h[0] == 0x00 && h[1] == 'a' && h[2] == 's' && h[3] == 'm') return 1; /* WASM */
    if (n >= 8 && memcmp(h, "!<arch>\n", 8) == 0) return 1;                  /* ar 归档 */
    if (h[0] == 'M' && h[1] == 'Z') return 1;                                 /* PE / DOS MZ */
    unsigned int machine = (unsigned int)(h[0] | (h[1] << 8));                /* 裸 COFF */
    if (machine == 0x014c || machine == 0x8664 || machine == 0xAA64 ||
        machine == 0x01c0 || machine == 0x01c4 || machine == 0x0200) return 1;
    if ((h[0] == 0xFE && h[1] == 0xED && h[2] == 0xFA) ||                    /* Mach-O */
        (h[0] == 0xFA && h[1] == 0xED && h[2] == 0xFE) ||
        (h[0] == 0xCA && h[1] == 0xFE && h[2] == 0xBA && h[3] == 0xBE)) return 1;
    return 0;
}

/* 自动构建 libmaz.a 静态库 (如果源码存在但库不存在) */
static void auto_build_libmaz(void) {
    /* exe 所在目录（双击 exe 时工作目录可能与之不同） */
    char exedir[512];
    maz_exe_dir(exedir, sizeof(exedir));

    /* 查找已存在的 libmaz.a（exe 目录优先，兼顾当前目录与旧路径） */
    char lib_in_exe[512];
    snprintf(lib_in_exe, sizeof(lib_in_exe), "%s%clibmaz.a", exedir, MAZ_PATH_SEP);
    const char *lib_paths[] = {lib_in_exe, "./libmaz.a", "/workspace/libmaz.a", NULL};
    for (int i = 0; lib_paths[i]; i++) {
        FILE *f = fopen(lib_paths[i], "r");
        if (f) { fclose(f); return; } /* 已存在 */
    }

    /* 查找源码：exe 目录优先（发布包把源码放到 exe 同目录） */
    char src_candidates[3][512];
    snprintf(src_candidates[0], sizeof(src_candidates[0]), "%s%ctmp_maz_runtime.c", exedir, MAZ_PATH_SEP);
    snprintf(src_candidates[1], sizeof(src_candidates[1]), "%s%cmaz_runtime.c", exedir, MAZ_PATH_SEP);
    snprintf(src_candidates[2], sizeof(src_candidates[2]), "./%s", "maz_runtime.c");
    const char *src = NULL;
    for (int i = 0; i < 3; i++) {
        FILE *f = fopen(src_candidates[i], "r");
        if (f) { fclose(f); src = src_candidates[i]; break; }
    }
    /* 兼容旧硬编码路径 */
    if (!src) {
        FILE *f = fopen("/workspace/maz_runtime.c", "r");
        if (f) { fclose(f); src = "/workspace/maz_runtime.c"; }
    }
    if (!src) return;
    /* 安全检查: 路径来源固定但加一层防御（Windows 反斜杠也视为危险，避免命令注入） */
#if MAZ_WINDOWS
    /* Windows 路径含反斜杠与冒号，path_is_safe 会误报；这里路径由 maz_exe_dir 生成，可信 */
    (void)path_is_safe;
#else
    if (!path_is_safe(src)) {
        diag_summary(3008, "源码路径不安全, 跳过自动构建");
        return;
    }
#endif
    /* 构建：用 MAZ_CC(gcc/cc) 而非 clang，Windows 只装了 g++ 也能用 */
    char dir[512];
    maz_dirname(dir, sizeof(dir), src);
    char obj[512], lib[512];
    snprintf(obj, sizeof(obj), "%s%cmaz_runtime.o", dir, MAZ_PATH_SEP);
    snprintf(lib, sizeof(lib), "%s%clibmaz.a", dir, MAZ_PATH_SEP);
    char cmd[1600];
    snprintf(cmd, sizeof(cmd),
             MAZ_CC " -c -O2 %s -o %s 2>" MAZ_NULLDEV " && "
             MAZ_AR " rcs %s %s 2>" MAZ_NULLDEV " && "
             MAZ_RM " %s 2>" MAZ_NULLDEV,
             src, obj, lib, obj, obj);
    int rc = system(cmd);
    if (rc == 0) {
        fprintf(stderr, "[mazc] 自动构建 libmaz.a 成功\n");
    } else {
        /* 不再静默: 记录失败, 让找不到运行时库时的诊断给出线索 */
        static int warned = 0;
        if (!warned) {
            warned = 1;
            diag_summary(3004, "自动构建 libmaz.a 失败 (C 工具链返回 %d), "
                            "后续链接可能因缺运行时库报错", tool_fail_status(rc));
        }
    }
}

/* 查找运行时库路径 - 优先使用静态库 libmaz.a，回退到源码 */
static const char *find_runtime_lib(void) {
    static int tried_build = 0;
    if (!tried_build) {
        tried_build = 1;
        auto_build_libmaz();
    }
    /* exe 所在目录（双击 exe 时工作目录可能不同） */
    static char exedir[512];
    static int exedir_done = 0;
    if (!exedir_done) { maz_exe_dir(exedir, sizeof(exedir)); exedir_done = 1; }
    static char lib_exe[512], src_exe[512];
    snprintf(lib_exe, sizeof(lib_exe), "%s%clibmaz.a", exedir, MAZ_PATH_SEP);
    snprintf(src_exe, sizeof(src_exe), "%s%cmaz_runtime.c", exedir, MAZ_PATH_SEP);

    /* 优先: 已编译的静态库 libmaz.a（exe 目录优先） */
    const char *lib_candidates[] = {
        lib_exe,
        "./libmaz.a",
        "/workspace/libmaz.a",
        "/usr/local/lib/libmaz.a",
        NULL
    };
    for (int i = 0; lib_candidates[i]; i++) {
        FILE *f = fopen(lib_candidates[i], "r");
        if (f) { fclose(f); return lib_candidates[i]; }
    }
    /* 回退: 运行时源码（exe 目录优先） */
    const char *src_candidates[] = {
        src_exe,
        "./maz_runtime.c",
        "/workspace/maz_runtime.c",
        NULL
    };
    for (int i = 0; src_candidates[i]; i++) {
        FILE *f = fopen(src_candidates[i], "r");
        if (f) { fclose(f); return src_candidates[i]; }
    }
    return NULL;
}

/* 校验路径是否安全（不含 shell 元字符），防止命令注入 */
static int path_is_safe(const char *path) {
    if (g_maz_trust_programmer) return 1;
    if (!path) return 0;
    /* 拒绝包含 shell 危险字符的路径 */
    const char *dangerous = "|&;`$(){}[]<>!?*~'\"\\\n\r\t";
    for (const char *p = path; *p; p++) {
        if (strchr(dangerous, *p)) return 0;
    }
    return 1;
}

/* 判断路径是否为静态库 (.a) */
static int is_static_lib(const char *path) {
    size_t len = strlen(path);
    return len > 2 && strcmp(path + len - 2, ".a") == 0;
}


/* 查找运行时头文件路径 */
static const char *find_runtime_header(void) {
    static char path[512];
    static char hdr_exe[512];
    static int hdr_exe_done = 0;
    if (!hdr_exe_done) {
        char exedir[512];
        maz_exe_dir(exedir, sizeof(exedir));
        snprintf(hdr_exe, sizeof(hdr_exe), "%s%cmaz_runtime.h", exedir, MAZ_PATH_SEP);
        hdr_exe_done = 1;
    }
    const char *candidates[] = {
        hdr_exe,
        "./maz_runtime.h",
        "/workspace/maz_runtime.h",
        "/usr/local/include/maz_runtime.h",
        NULL
    };
    for (int i = 0; candidates[i]; i++) {
        FILE *f = fopen(candidates[i], "r");
        if (f) { fclose(f); return candidates[i]; }
    }
    /* 从运行时库/源码路径推断头文件位置: 同目录下的 maz_runtime.h */
    const char *rt = find_runtime_lib();
    if (rt) {
        strncpy(path, rt, sizeof(path) - 1);
        path[sizeof(path) - 1] = 0;
        char *slash = NULL;
        for (char *p = path; *p; ++p)
            if (*p == MAZ_PATH_SEP || *p == '/') slash = p;
        if (slash)
            strcpy(slash + 1, "maz_runtime.h");
        else
            strcpy(path, "maz_runtime.h");
        FILE *f = fopen(path, "r");
        if (f) { fclose(f); return path; }
    }
    return NULL;
}


/* ========== C 代码生成器 (后备) ========== */

/* C 后端字符串常量池 (去重): 相同字符串共用一个 __maz_cstr_N 全局变量 */
static StrConst *c_strs = NULL;
static int c_str_count = 0;

static int c_get_string(const char *s) {
    int len = (int)strlen(s);
    for (StrConst *c = c_strs; c; c = c->next) {
        if (c->len == len && memcmp(c->content, s, len) == 0)
            return c->id;
    }
    StrConst *c = (StrConst*)calloc(1, sizeof(StrConst));
    c->content = strdup(s);
    c->len = len;
    c->id = c_str_count++;
    c->next = c_strs;
    c_strs = c;
    return c->id;
}

static void c_free_strings(void) {
    StrConst *c = c_strs;
    while (c) { StrConst *n = c->next; free(c->content); free(c); c = n; }
    c_strs = NULL;
    c_str_count = 0;
}

static void c_emit_escaped_string(FILE *out, const char *s) {
    fputc('"', out);
    for (const char *p = s; *p; p++) {
        if (*p == '"') fprintf(out, "\\\"");
        else if (*p == '\\') fprintf(out, "\\\\");
        else if (*p == '\n') fprintf(out, "\\n");
        else if (*p == '\t') fprintf(out, "\\t");
        else if ((unsigned char)*p < 32) fprintf(out, "\\x%02x", (unsigned char)*p);
        else fputc(*p, out);
    }
    fputc('"', out);
}

/* 预扫描: 收集所有字符串常量到池中 */
static void c_collect_strings_stmt(Stmt *s);

static void c_collect_strings_block(Stmt *blk) {
    if (!blk) return;
    if (blk->type == STMT_BLOCK) {
        for (Stmt *s = blk->u.block.body; s; s = s->next)
            c_collect_strings_stmt(s);
    } else {
        c_collect_strings_stmt(blk);
    }
}

static void c_collect_strings_expr(Expr *e) {
    if (!e) return;
    switch (e->type) {
    case EXPR_STRING:
        c_get_string(e->u.str.s);
        break;
    case EXPR_BINARY:
        c_collect_strings_expr(e->u.binary.left);
        c_collect_strings_expr(e->u.binary.right);
        break;
    case EXPR_UNARY:
        c_collect_strings_expr(e->u.unary.operand);
        break;
    case EXPR_CALL:
        for (int i = 0; i < e->u.call.argc; i++)
            c_collect_strings_expr(e->u.call.args[i]);
        break;
    case EXPR_INDEX:
        c_collect_strings_expr(e->u.index.base);
        c_collect_strings_expr(e->u.index.index);
        break;
    case EXPR_LEN:
        c_collect_strings_expr(e->u.len.expr);
        break;
    case EXPR_DEREF:
        c_collect_strings_expr(e->u.deref.ptr);
        break;
    case EXPR_ARENA_ALLOC:
        c_collect_strings_expr(e->u.arena_alloc.size_expr);
        break;
    case EXPR_ADDRESSOF:
        break;
    default: break;
    }
}

static void c_collect_strings_stmt(Stmt *s) {
    if (!s) return;
    switch (s->type) {
    case STMT_ASSIGN:
        c_collect_strings_expr(s->u.assign.value);
        break;
    case STMT_INDEX_ASSIGN:
        c_collect_strings_expr(s->u.index_assign.index);
        c_collect_strings_expr(s->u.index_assign.value);
        break;
    case STMT_DEREF_ASSIGN:
        c_collect_strings_expr(s->u.deref_assign.ptr);
        c_collect_strings_expr(s->u.deref_assign.value);
        break;
    case STMT_RETURN:
        if (s->u.ret.value) c_collect_strings_expr(s->u.ret.value);
        break;
    case STMT_OUT:
        for (int i = 0; i < s->u.io.count; i++) {
            if (s->u.io.items[i].kind == OUT_STRING)
                c_get_string(s->u.io.items[i].str);
            else if (io_has_expr(&s->u.io.items[i]))
                c_collect_strings_expr(s->u.io.items[i].expr);
        }
        break;
    case STMT_READFILE:
        c_get_string(s->u.io.arg);
        break;
    case STMT_WRITEFILE:
        c_get_string(s->u.io.arg);
        for (int i = 0; i < s->u.io.count; i++) {
            IOItem *it = &s->u.io.items[i];
            if (it->kind == OUT_STRING) c_get_string(it->str);
            else if (it->kind == OUT_NEXT) c_get_string("\n");
            else if (io_has_expr(it)) c_collect_strings_expr(it->expr);
        }
        break;
    case STMT_HTTPS_GET:
    case STMT_HTTPS_POST:
        c_get_string(s->u.io.arg);
        break;
    case STMT_IF:
        c_collect_strings_expr(s->u.iff.cond);
        c_collect_strings_block(s->u.iff.body);
        if (s->u.iff.else_body) c_collect_strings_block(s->u.iff.else_body);
        break;
    case STMT_WHILE:
        c_collect_strings_expr(s->u.whil.cond);
        c_collect_strings_block(s->u.whil.body);
        break;
    case STMT_FOR:
        if (s->u.forr.init) c_collect_strings_stmt(s->u.forr.init);
        if (s->u.forr.cond) c_collect_strings_expr(s->u.forr.cond);
        if (s->u.forr.step) c_collect_strings_stmt(s->u.forr.step);
        c_collect_strings_block(s->u.forr.body);
        break;
    case STMT_EXPR:
        c_collect_strings_expr(s->u.expr.expr);
        break;
    case STMT_BLOCK:
        c_collect_strings_block(s);
        break;
    case STMT_FUNCTION:
        c_collect_strings_block(s->u.func.body);
        break;
    case STMT_MAIN:
        c_collect_strings_block(s->u.mainn.body);
        break;
    /* 以下语句同样会发射含字符串常量的表达式/子块, 必须一并预扫描;
     * 漏掉 TRY 曾导致 __maz_cstr_N 未声明 (E4001)。 */
    case STMT_TRY:
        c_collect_strings_block(s->u.try_stmt.body);
        c_collect_strings_block(s->u.try_stmt.catch_body);
        break;
    case STMT_RUN_BLOCK: {
        /* P1/P2: 通道块内复用同一套 in/out 项解析, 字符串常量同样要预扫描。
         * 字面量路径要登记进字符串池, 否则生成阶段会漏 __maz_cstr_N 声明 (B1 同类坑)。
         * §9: 变量形式没有字面量可登记, 只登记确实存在的那几项。 */
        if (!s->u.run_block.script_is_var)
            c_get_string(s->u.run_block.script);
        int ai = runtime_alias_find_scoped(s->u.run_block.alias, g_c_cur_func);
        if (ai >= 0 && !g_runtime_aliases[ai].is_var && g_runtime_aliases[ai].path)
            c_get_string(g_runtime_aliases[ai].path);
        c_collect_strings_block(s->u.run_block.body);
        break;
    }
    case STMT_FIELD_ASSIGN:
        c_collect_strings_expr(s->u.field_assign.value);
        break;
    case STMT_ATOMIC:
        c_collect_strings_expr(s->u.atomic.ptr);
        c_collect_strings_expr(s->u.atomic.val);
        c_collect_strings_expr(s->u.atomic.cmp);
        break;
    case STMT_CPU_REG:
        c_collect_strings_expr(s->u.cpu_reg.val);
        break;
    case STMT_DEBUG_OUT:
        c_collect_strings_expr(s->u.debug_out.val);
        break;
    case STMT_SPINLOCK:
        c_collect_strings_expr(s->u.spinlock.lock_var);
        break;
    case STMT_ARENA_ALLOC:
        c_collect_strings_expr(s->u.arena_alloc.size_expr);
        break;
    case STMT_STATIC_VAR:
        c_collect_strings_expr(s->u.static_var.init);
        break;
    /* 显式登记"不含字符串"的语句类型: 新增 StmtType 时若忘了在上面补 case,
     * 下面 default 会发 E1059 而非静默漏收集 (B1 复发防线)。 */
    case STMT_CREATE:      case STMT_KILL:        case STMT_SIMPLE_CMD:
    case STMT_GOTO:        case STMT_LABEL:       case STMT_IN:
    case STMT_MAZ:         case STMT_BREAK:       case STMT_CONTINUE:
    case STMT_STRUCT:      case STMT_ASM:         case STMT_ENTRY:
    case STMT_MEMBAR:      case STMT_BORROW:      case STMT_BORROW_MUT:
    case STMT_DROP:        case STMT_ARENA_CREATE: case STMT_ARENA_FREE:
    case STMT_IMPORT:      case STMT_USE:         case STMT_EXTERN:
    case STMT_LET_TRANSFORM: /* §8: 无字符串常量 */
    case STMT_SET_RUNTIME: /* 编译期别名表登记, 不发射字符串 */
        break;
    default:
        err_at(s->line, s->col, 1059,
               "C 字符串预扫描未登记语句类型 %d, 可能漏收集字符串常量", (int)s->type);
        break;
    }
}

static const char *c_type_str(VarType t) {
    switch (t) {
    case TYPE_INT:       return "int";
    case TYPE_LONG_LONG: return "long long";
    case TYPE_DOUBLE:    return "double";
    case TYPE_CHAR:      return "int";
    case TYPE_TXT:      return "char*";
    case TYPE_BOX:       return "MazBox*";
    case TYPE_POINTER:   return "long long";
    case TYPE_U8:        return "uint8_t";
    case TYPE_U16:       return "uint16_t";
    case TYPE_U32:       return "uint32_t";
    case TYPE_U64:       return "uint64_t";
    case TYPE_S8:        return "int8_t";
    case TYPE_S16:       return "int16_t";
    case TYPE_S32:       return "int32_t";
    case TYPE_S64:       return "int64_t";
    default:             return "int";
    }
}

/* 发射所有 struct 的 C 类型定义 (放在函数/全局变量之前) */
static void c_emit_struct_defs(FILE *out) {
    for (StructDef *sd = g_structs; sd; sd = sd->next) {
        if (sd->count == 0) continue;
        fprintf(out, "typedef struct {\n");
        for (int i = 0; i < sd->count; i++)
            fprintf(out, "    %s %s;\n", c_type_str((VarType)sd->fields[i].type), sd->fields[i].name);
        fprintf(out, "} %s;\n", sd->name);
    }
}

/* C 后端变量名修饰: 同名不同型变量加上类型后缀避免 C 代码冲突 */
static const char *c_var_name(const char *name, VarType type) {
    if (type == TYPE_UNKNOWN)
        return name;
    char buf[256];
    snprintf(buf, sizeof(buf), "%s__t%d", name, (int)type);
    return arena_strdup(&g_arena, buf);
}

static void c_gen_expr(FILE *out, Expr *e, Scope *sc);

static void c_gen_expr(FILE *out, Expr *e, Scope *sc) {
    if (!e) { fprintf(out, "0"); return; }
    switch (e->type) {
    case EXPR_NUMBER:
        if (e->u.num.is_int)
            fprintf(out, "%lldLL", e->u.num.ival);
        else {
            /* 双精度: %.17g 保证 IEEE754 round-trip, 避免 %g 的 6 位有效数字
             * 把 13214226602.56652 悄悄截断成 1.32142e+10 (直译/C 回退路径等价) */
            char buf[64];
            snprintf(buf, sizeof(buf), "%.17g", e->u.num.dval);
            /* 确保包含小数点或科学计数法 */
            if (!strchr(buf, '.') && !strchr(buf, 'e') && !strchr(buf, 'E') && !strchr(buf, 'n'))
                strcat(buf, ".0");
            fprintf(out, "%s", buf);
        }
        break;
    case EXPR_STRING: {
        int sid = c_get_string(e->u.str.s);
        /* freestanding 不链接运行时库: 直接引用静态字符串常量 */
        if (g_freestanding)
            fprintf(out, "(char*)__maz_cstr_%d", sid);
        else
            fprintf(out, "maz_str_dup(__maz_cstr_%d)", sid);
        break;
    }
    case EXPR_IDENT: {
        SymEntry *v = scope_lookup(sc, e->u.ident.name, e->u.ident.explicit_type.type);
        fprintf(out, "%s", c_var_name(e->u.ident.name, v ? v->type : TYPE_UNKNOWN));
        break;
    }
    case EXPR_BINARY: {
        VarType lt = e->u.binary.left->value_type;
        VarType rt = e->u.binary.right->value_type;
        int is_str = (lt == TYPE_TXT || rt == TYPE_TXT);

        if (is_str && e->u.binary.op == TOK_PLUS) {
            fprintf(out, "maz_str_concat(");
            c_gen_expr(out, e->u.binary.left, sc);
            fprintf(out, ", ");
            c_gen_expr(out, e->u.binary.right, sc);
            fprintf(out, ")");
            return;
        }
        if (is_str && (e->u.binary.op == TOK_EQ || e->u.binary.op == TOK_NE ||
                       e->u.binary.op == TOK_GT_OP || e->u.binary.op == TOK_LT_OP ||
                       e->u.binary.op == TOK_GE || e->u.binary.op == TOK_LE)) {
            fprintf(out, "(maz_str_cmp(");
            c_gen_expr(out, e->u.binary.left, sc);
            fprintf(out, ", ");
            c_gen_expr(out, e->u.binary.right, sc);
            const char *op = "==0";
            switch (e->u.binary.op) {
        case TOK_EQ: op = "==0"; break;
        case TOK_NE: op = "!=0"; break;
        case TOK_GT_OP: op = ">0"; break;
        case TOK_LT_OP: op = "<0"; break;
        case TOK_GE: op = ">=0"; break;
        case TOK_LE: op = "<=0"; break;
        default: break;
        }
            fprintf(out, ")%s)", op);
            return;
        }

        fprintf(out, "(");
        c_gen_expr(out, e->u.binary.left, sc);
        const char *op = "+";
        switch (e->u.binary.op) {
        case TOK_PLUS:    op = "+"; break;
        case TOK_MINUS: case TOK_MINUS_OP: op = "-"; break;
        case TOK_MUL:     op = "*"; break;
        case TOK_DIV:     op = "/"; break;
        case TOK_MOD:     op = "%"; break;
        case TOK_EQ:      op = "=="; break;
        case TOK_NE:      op = "!="; break;
        case TOK_GE:      op = ">="; break;
        case TOK_LE:      op = "<="; break;
        case TOK_GT_OP:   op = ">"; break;
        case TOK_LT_OP:   op = "<"; break;
        case TOK_AMPERSAND: op = "&"; break;
        case TOK_BIT_OR:  op = "|"; break;
        case TOK_BIT_XOR: op = "^"; break;
        case TOK_SHL:     op = "<<"; break;
        case TOK_SHR:     op = ">>"; break;
        case TOK_LAND:    op = "&&"; break;
        case TOK_LOR:     op = "||"; break;
        default: break;
        }
        fprintf(out, " %s ", op);
        c_gen_expr(out, e->u.binary.right, sc);
        fprintf(out, ")");
        break;
    }
    case EXPR_UNARY:
        if (e->u.unary.op == TOK_NOT) {
            fprintf(out, "(!");
            c_gen_expr(out, e->u.unary.operand, sc);
            fprintf(out, ")");
        } else if (e->u.unary.op == TOK_BIT_NOT) {
            fprintf(out, "(~");
            c_gen_expr(out, e->u.unary.operand, sc);
            fprintf(out, ")");
        } else {
            fprintf(out, "(-");
            c_gen_expr(out, e->u.unary.operand, sc);
            fprintf(out, ")");
        }
        break;
    case EXPR_CALL: {
        /* 检查 use 别名 */
        char *c_alias = namespace_lookup_alias(e->u.call.name);
        if (c_alias) e->u.call.name = c_alias;

        /* 特殊处理: read_cr0/read_cr2/read_cr3/read_cr4 */
        if (strcmp(e->u.call.name, "read_cr0") == 0 ||
            strcmp(e->u.call.name, "read_cr2") == 0 ||
            strcmp(e->u.call.name, "read_cr3") == 0 ||
            strcmp(e->u.call.name, "read_cr4") == 0) {
            const char *cr = e->u.call.name + 5;
            fprintf(out, "({ uint64_t __maz_val; __asm__ volatile(\"mov %%%s, %%0\" : \"=r\"(__maz_val)); __maz_val; })", cr);
            break;
        }
        /* 特殊处理: rdmsr */
        if (strcmp(e->u.call.name, "rdmsr") == 0) {
            fprintf(out, "({ uint32_t __maz_ecx = (uint32_t)(");
            c_gen_expr(out, e->u.call.args[0], sc);
            fprintf(out, "); uint64_t __maz_val; __asm__ volatile(\"rdmsr\" : \"=A\"(__maz_val) : \"c\"(__maz_ecx)); __maz_val; })");
            break;
        }
        fprintf(out, "%s(", e->u.call.name);
        for (int i = 0; i < e->u.call.argc; i++) {
            if (i > 0) fprintf(out, ", ");
            c_gen_expr(out, e->u.call.args[i], sc);
        }
        fprintf(out, ")");
        break;
    }
    case EXPR_INDEX: {
        VarType bt = e->u.index.base->value_type;
        if (bt == TYPE_BOX) {
            fprintf(out, "maz_box_at(");
            c_gen_expr(out, e->u.index.base, sc);
            fprintf(out, ", ");
            c_gen_expr(out, e->u.index.index, sc);
            fprintf(out, ")");
        } else if (bt == TYPE_BUF) {
            /* buf 下标读取: 内联数组字节, 零扩展为 int */
            fprintf(out, "((int)(unsigned char)(");
            c_gen_expr(out, e->u.index.base, sc);
            fprintf(out, ")[");
            c_gen_expr(out, e->u.index.index, sc);
            fprintf(out, "])");
        } else {
            fprintf(out, "maz_str_at(");
            c_gen_expr(out, e->u.index.base, sc);
            fprintf(out, ", ");
            c_gen_expr(out, e->u.index.index, sc);
            fprintf(out, ")");
        }
        break;
    }
    case EXPR_LEN:
        if (e->u.len.expr->value_type == TYPE_BUF) {
            /* len(buf) 返回声明容量 N */
            SymEntry *bv = (e->u.len.expr->type == EXPR_IDENT)
                ? scope_lookup(sc, e->u.len.expr->u.ident.name,
                               e->u.len.expr->u.ident.explicit_type.type) : NULL;
            fprintf(out, "%d", (bv && bv->type == TYPE_BUF && bv->buf_len > 0) ? bv->buf_len : 0);
        } else if (e->u.len.expr->value_type == TYPE_BOX) {
            fprintf(out, "maz_box_len(");
            c_gen_expr(out, e->u.len.expr, sc);
            fprintf(out, ")");
        } else {
            fprintf(out, "maz_str_len(");
            c_gen_expr(out, e->u.len.expr, sc);
            fprintf(out, ")");
        }
        break;
    case EXPR_ARENA_ALLOC: {
        /* GNU 语句表达式: 保存旧 brk → 推进 size → 以指针整数值返回 */
        static int av_id = 0;
        int id = ++av_id;
        const char *an = e->u.arena_alloc.arena_name;
        fprintf(out, "({ void *__maz_av%d = (void*)arena_%s_brk; "
                     "arena_%s_brk += (size_t)(", id, an, an);
        if (e->u.arena_alloc.size_expr)
            c_gen_expr(out, e->u.arena_alloc.size_expr, sc);
        else
            fprintf(out, "0");
        fprintf(out, "); (long long)(uintptr_t)__maz_av%d; })", id);
        break;
    }
    case EXPR_ADDRESSOF:
        { SymEntry *v = scope_lookup(sc, e->u.addr.name, TYPE_UNKNOWN);
        fprintf(out, "((long long)(uintptr_t)&%s)", c_var_name(e->u.addr.name, v ? v->type : TYPE_UNKNOWN)); }
        break;
    case EXPR_DEREF: {
        VarType base = e->ptr_base;
        if (base == TYPE_UNKNOWN || base == 0) base = TYPE_INT;
        fprintf(out, "(*(%s*)(uintptr_t)", c_type_str(base));
        c_gen_expr(out, e->u.deref.ptr, sc);
        fprintf(out, ")");
        break;
    }
    case EXPR_FIELD: {
        c_gen_expr(out, e->u.field.base, sc);
        fprintf(out, ".%s", e->u.field.name);
        break;
    }
    case EXPR_TRY_MARK: {
        /* ? 操作符: 错误传播 */
        /* 生成表达式并检查错误 */
        fprintf(out, "({ __auto_type __maz_tmp = ");
        c_gen_expr(out, e->u.try_mark.expr, sc);
        fprintf(out, "; if (maz_error_flag) return maz_error_code; __maz_tmp; })");
        break;
    }
    }
}

static void c_gen_stmt(FILE *out, Stmt *s, Scope *sc, int indent);
static void c_gen_block(FILE *out, Stmt *blk, Scope *sc, int indent);

static void c_emit_indent(FILE *out, int indent) {
    for (int i = 0; i < indent; i++) fprintf(out, "    ");
}

/* Generate the inline expression form of a statement (for for-loop headers).
   Outputs the expression without trailing ';' or newline. */
static void c_gen_stmt_inline(FILE *out, Stmt *s, Scope *sc) {
    if (!s) return;
    if (s->type == STMT_ASSIGN) {
        SymEntry *v = scope_lookup(sc, s->u.assign.name, s->u.assign.explicit_type.type);
        VarType vt = v ? v->type : s->u.assign.explicit_type.type;
        if (vt == TYPE_UNKNOWN || vt == 0) vt = TYPE_INT;
        fprintf(out, "%s = ", c_var_name(s->u.assign.name, vt));
        c_gen_expr(out, s->u.assign.value, sc);
    } else if (s->type == STMT_INDEX_ASSIGN) {
        SymEntry *v = scope_lookup(sc, s->u.index_assign.name, TYPE_UNKNOWN);
        if (v && v->type == TYPE_BOX) {
            fprintf(out, "maz_box_set(%s, ", c_var_name(s->u.index_assign.name, v ? v->type : TYPE_UNKNOWN));
            c_gen_expr(out, s->u.index_assign.index, sc);
            fprintf(out, ", ");
            c_gen_expr(out, s->u.index_assign.value, sc);
            fprintf(out, ")");
        } else if (v && (v->type == TYPE_TXT)) {
            { const char *vn = c_var_name(s->u.index_assign.name, v ? v->type : TYPE_UNKNOWN);
            fprintf(out, "%s = maz_str_set_at(%s, ", vn, vn); }
            c_gen_expr(out, s->u.index_assign.index, sc);
            fprintf(out, ", ");
            c_gen_expr(out, s->u.index_assign.value, sc);
            fprintf(out, ")");
        }
    }
}

/* 原子操作按被指向对象的真实宽度生成, 不再硬编码 int*:
 * &long long 变量 → (long long*), &u8 → (uint8_t*), 指针表达式 → ptr_base。 */
static const char *c_atomic_pointee(Expr *ptr) {
    VarType base = TYPE_UNKNOWN;
    if (ptr && ptr->type == EXPR_ADDRESSOF && ptr->ptr_base != TYPE_UNKNOWN)
        base = ptr->ptr_base;
    else if (ptr && ptr->ptr_base != TYPE_UNKNOWN)
        base = ptr->ptr_base;
    switch (base) {
    case TYPE_LONG_LONG: case TYPE_U64: case TYPE_S64: return "long long";
    case TYPE_U32: case TYPE_S32: return "int";
    case TYPE_U16: case TYPE_S16: return "uint16_t";
    case TYPE_U8:  case TYPE_S8:  return "uint8_t";
    case TYPE_DOUBLE: return "double";
    default: return "int";
    }
}

/* ========== P2: 外部运行时编排的 C 生成 ==========
 * 运行期核心在 maz_runtime.c 的 maz_foreign_exec; 这里按 maz 类型把块内
 * out 链格式化成一行一值的输入文本, 调用后按 in 链顺序解析回填。
 * 块内 in/out 与块外共用 P0.5 的统一项结构 (IOChain / IOItem)。 */

static int c_io_is_strtype(VarType vt) {
    return vt == TYPE_TXT;
}

static int c_io_is_intlike(VarType vt) {
    switch (vt) {
    case TYPE_INT: case TYPE_LONG_LONG: case TYPE_CHAR: case TYPE_POINTER:
    case TYPE_U8: case TYPE_U16: case TYPE_U32: case TYPE_U64:
    case TYPE_S8: case TYPE_S16: case TYPE_S32: case TYPE_S64:
        return 1;
    default: return 0;
    }
}

static void c_gen_run_block(FILE *out, Stmt *s, Scope *sc, int indent) {
    /* §9: 字面量形式走编译期全局表 + 字符串池; 变量形式走函数内隐藏 C 变量 /
     * maz 变量 (c_var_name 的 __tN 槽)。别名按作用域查找, 跨函数不可见。 */
    int ai = runtime_alias_find_scoped(s->u.run_block.alias, g_c_cur_func);
    if (ai < 0)
        err_at(s->line, s->col, 1070,
               "运行时别名 '%s' 还没 set 过 (或跨函数不可见), 编译器小姐不认识它",
               s->u.run_block.alias);
    char ibuf[256], sbuf[256];
    if (ai >= 0 && g_runtime_aliases[ai].is_var)
        snprintf(ibuf, sizeof(ibuf), "__maz_rt_%s", s->u.run_block.alias);
    else
        snprintf(ibuf, sizeof(ibuf), "__maz_cstr_%d",
                 c_get_string((ai >= 0 && g_runtime_aliases[ai].path)
                              ? g_runtime_aliases[ai].path : ""));
    if (s->u.run_block.script_is_var)
        snprintf(sbuf, sizeof(sbuf), "%s",
                 c_var_name(s->u.run_block.script_var,
                            s->u.run_block.script_var_type));
    else
        snprintf(sbuf, sizeof(sbuf), "__maz_cstr_%d",
                 c_get_string(s->u.run_block.script ? s->u.run_block.script : ""));
    Stmt *inner = (s->u.run_block.body && s->u.run_block.body->type == STMT_BLOCK)
                  ? s->u.run_block.body->u.block.body : s->u.run_block.body;

    /* in 链总项数 (供 E1072 诊断) */
    int nin = 0;
    for (Stmt *p = inner; p; p = p->next)
        if (p->type == STMT_IN)
            for (int i = 0; i < p->u.io.count; i++)
                if (p->u.io.items[i].kind == OUT_VAR) nin++;

    c_emit_indent(out, indent);
    fprintf(out, "{\n");
    c_emit_indent(out, indent + 1);
    fprintf(out, "MazFBuffer __maz_fb; maz_fbuf_init(&__maz_fb);\n");

    /* ---- 写侧: out 链每个值 item 各占一行; next 为 no-op ---- */
    for (Stmt *p = inner; p; p = p->next) {
        if (p->type != STMT_OUT) continue;
        for (int i = 0; i < p->u.io.count; i++) {
            IOItem *it = &p->u.io.items[i];
            c_emit_indent(out, indent + 1);
            if (it->kind == OUT_NEXT) { fprintf(out, "/* next: no-op (换行由协议保证) */\n"); continue; }
            if (it->kind == OUT_STRING) {
                if (strchr(it->str, '\n')) {
                    err_at(s->line, s->col, 1071,
                           "out 项的字符串值含换行, 会破坏一行一值协议");
                    fprintf(out, "/* 含换行的字面量已报 E1071 */\n");
                    continue;
                }
                int ssid = c_get_string(it->str);
                fprintf(out, "maz_fbuf_add_line(&__maz_fb, __maz_cstr_%d);\n", ssid);
                continue;
            }
            if (!io_has_expr(it)) { fprintf(out, "/* 空 I/O 项 */\n"); continue; }
            Expr *ex = it->expr;
            VarType vt = ex ? ex->value_type : TYPE_UNKNOWN;
            if (c_io_is_strtype(vt)) {
                fprintf(out, "if (!maz_fbuf_add_line(&__maz_fb, ");
                c_gen_expr(out, ex, sc);
                fprintf(out, ")) maz_foreign_fail(1071, %d, %d, "
                        "\"out 项的字符串值含换行, 会破坏一行一值协议\");\n",
                        s->line, s->col);
            } else if (vt == TYPE_DOUBLE) {
                fprintf(out, "maz_fbuf_add_double(&__maz_fb, ");
                c_gen_expr(out, ex, sc);
                fprintf(out, ");\n");
            } else {
                fprintf(out, "maz_fbuf_add_long(&__maz_fb, (long long)(");
                c_gen_expr(out, ex, sc);
                fprintf(out, "));\n");
            }
        }
    }

    c_emit_indent(out, indent + 1);
    fprintf(out, "char *__maz_fo = NULL;\n");
    c_emit_indent(out, indent + 1);
    fprintf(out, "maz_foreign_exec(%s, %s, "
            "__maz_fb.p ? __maz_fb.p : \"\", &__maz_fo, %d, %d);\n",
            ibuf, sbuf, s->line, s->col);
    c_emit_indent(out, indent + 1);
    fprintf(out, "MazLineReader __maz_lr; maz_foreign_lines_init(&__maz_lr, __maz_fo);\n");
    c_emit_indent(out, indent + 1);
    fprintf(out, "char *__maz_ln;\n");

    /* ---- 读侧: in 链每个变量消费一行, 按类型回填 ---- */
    for (Stmt *p = inner; p; p = p->next) {
        if (p->type != STMT_IN) continue;
        for (int i = 0; i < p->u.io.count; i++) {
            IOItem *it = &p->u.io.items[i];
            if (it->kind != OUT_VAR) continue;
            SymEntry *v = scope_lookup(sc, it->str ? it->str : "", it->ts.type);
            VarType vt = v ? v->type : it->ts.type;
            const char *cv = c_var_name(it->str, vt);
            c_emit_indent(out, indent + 1);
            fprintf(out, "__maz_ln = maz_foreign_next_line(&__maz_lr);\n");
            c_emit_indent(out, indent + 1);
            fprintf(out, "if (!__maz_ln) maz_foreign_fail(1072, %d, %d, "
                    "\"stdout 行数不足: in 链需要 %d 行\", %d);\n",
                    s->line, s->col, nin, nin);
            c_emit_indent(out, indent + 1);
            if (c_io_is_strtype(vt)) {
                fprintf(out, "%s = maz_str_dup(__maz_ln);\n", cv);
            } else if (vt == TYPE_DOUBLE) {
                fprintf(out, "%s = maz_foreign_parse_double(__maz_ln, %d, %d);\n",
                        cv, s->line, s->col);
            } else if (vt == TYPE_CHAR) {
                fprintf(out, "%s = maz_foreign_parse_char(__maz_ln, %d, %d);\n",
                        cv, s->line, s->col);
            } else {
                fprintf(out, "%s = (%s)maz_foreign_parse_ll(__maz_ln, %d, %d);\n",
                        cv, c_type_str(vt), s->line, s->col);
            }
            c_emit_indent(out, indent + 1);
            fprintf(out, "free(__maz_ln);\n");
        }
    }

    /* ---- 多余行: E1073 警告, 尾部忽略 ---- */
    c_emit_indent(out, indent + 1);
    fprintf(out, "if ((__maz_ln = maz_foreign_next_line(&__maz_lr)) != NULL) {\n");
    c_emit_indent(out, indent + 2);
    fprintf(out, "maz_foreign_warn(1073, %d, %d, \"stdout 多余行, 尾部忽略\");\n",
            s->line, s->col);
    c_emit_indent(out, indent + 2);
    fprintf(out, "free(__maz_ln);\n");
    c_emit_indent(out, indent + 1);
    fprintf(out, "}\n");
    c_emit_indent(out, indent + 1);
    fprintf(out, "maz_fbuf_free(&__maz_fb); free(__maz_fo);\n");
    c_emit_indent(out, indent);
    fprintf(out, "}\n");
}

static void c_gen_stmt(FILE *out, Stmt *s, Scope *sc, int indent) {
    if (!s) return;
    c_emit_indent(out, indent);
    switch (s->type) {
    case STMT_CREATE:
        for (int i = 0; i < s->u.create.count; i++) {
            VarType vt = s->u.create.vars[i].ts.type;
            if (vt == TYPE_UNKNOWN) vt = TYPE_INT;
            if (vt == TYPE_BUF) {
                /* buf(N): 固定长度内联字符缓冲区, 全 0 初始化 (保证 NUL 结尾) */
                int bl = s->u.create.vars[i].ts.buf_len;
                if (bl < 1) bl = 1;
                fprintf(out, "char %s[%d] = {0};\n",
                        c_var_name(s->u.create.vars[i].name, vt), bl);
            } else if (vt == TYPE_STRUCT) {
                const char *sn = s->u.create.vars[i].ts.struct_name;
                fprintf(out, "%s %s = {0};\n", sn ? sn : "int",
                        c_var_name(s->u.create.vars[i].name, vt));
            } else {
                fprintf(out, "%s %s = ", c_type_str(vt), c_var_name(s->u.create.vars[i].name, vt));
                if (vt == TYPE_BOX) fprintf(out, "maz_box_create()");
                else if (vt == TYPE_TXT)
                    fprintf(out, g_freestanding ? "(char*)\"\"" : "maz_str_dup(\"\")");
                else if (vt == TYPE_DOUBLE) fprintf(out, "0.0");
                else fprintf(out, "0");
                fprintf(out, ";\n");
            }
            /* 标记为已声明 */
            SymEntry *sv = scope_lookup(sc, s->u.create.vars[i].name, vt);
            if (sv) sv->alloca_reg = 1;
            if (i < s->u.create.count - 1) c_emit_indent(out, indent);
        }
        break;
    case STMT_ASSIGN: {
        SymEntry *v = scope_lookup(sc, s->u.assign.name, s->u.assign.explicit_type.type);
        VarType vt = v ? v->type : s->u.assign.explicit_type.type;
        if (vt == TYPE_UNKNOWN) vt = TYPE_INT;
        if (!v || v->alloca_reg < 0) {
            /* 首次赋值: 声明变量 (自动创建或 create 未声明的情况) */
            if (!v) v = scope_add(sc, s->u.assign.name, vt);
            v->alloca_reg = 1;
            fprintf(out, "%s %s = ", c_type_str(vt), c_var_name(s->u.assign.name, vt));
        } else {
            fprintf(out, "%s = ", c_var_name(s->u.assign.name, vt));
        }
        c_gen_expr(out, s->u.assign.value, sc);
        fprintf(out, ";\n");
        break;
    }
    case STMT_FIELD_ASSIGN: {
        SymEntry *v = scope_lookup(sc, s->u.field_assign.base, TYPE_UNKNOWN);
        fprintf(out, "%s.%s = ", c_var_name(s->u.field_assign.base, v ? v->type : TYPE_UNKNOWN),
                s->u.field_assign.field);
        c_gen_expr(out, s->u.field_assign.value, sc);
        fprintf(out, ";\n");
        break;
    }
    case STMT_INDEX_ASSIGN: {
        SymEntry *v = scope_lookup(sc, s->u.index_assign.name, TYPE_UNKNOWN);
        if (v && v->type == TYPE_BOX) {
            fprintf(out, "maz_box_set(%s, ", c_var_name(s->u.index_assign.name, v->type));
            c_gen_expr(out, s->u.index_assign.index, sc);
            fprintf(out, ", ");
            c_gen_expr(out, s->u.index_assign.value, sc);
            fprintf(out, ");\n");
        } else if (v && (v->type == TYPE_TXT)) {
            /* 字符串索引赋值: 带边界检查，越界时跳过 */
            fprintf(out, "{ int __maz_idx = ");
            c_gen_expr(out, s->u.index_assign.index, sc);
            { const char *vn = c_var_name(s->u.index_assign.name, v ? v->type : TYPE_UNKNOWN);
            fprintf(out, "; if (__maz_idx >= 0 && __maz_idx < maz_str_len(%s)) %s = maz_str_set_at(%s, __maz_idx, ",
                    vn, vn, vn); }
            c_gen_expr(out, s->u.index_assign.value, sc);
            fprintf(out, "); }\n");
        } else if (v && v->type == TYPE_BUF) {
            /* buf 下标赋值: 内联数组, 取低 8 位; 保留末字节为 NUL */
            const char *vn = c_var_name(s->u.index_assign.name, v->type);
            int bl = v->buf_len > 0 ? v->buf_len : 1;
            fprintf(out, "{ int __maz_idx = ");
            c_gen_expr(out, s->u.index_assign.index, sc);
            fprintf(out, "; if (__maz_idx >= 0 && __maz_idx < %d) %s[__maz_idx] = (char)(",
                    bl - 1, vn);
            c_gen_expr(out, s->u.index_assign.value, sc);
            fprintf(out, "); }\n");
        }
        break;
    }
    case STMT_DEREF_ASSIGN: {
        /* 显式类型标注优先, 其次使用指针的 ptr_base */
        VarType base = s->u.deref_assign.explicit_base;
        if (base == TYPE_UNKNOWN || base == 0) base = s->u.deref_assign.ptr->ptr_base;
        if (base == TYPE_UNKNOWN || base == 0) base = TYPE_INT;
        fprintf(out, "(*(%s*)(uintptr_t)", c_type_str(base));
        c_gen_expr(out, s->u.deref_assign.ptr, sc);
        fprintf(out, ") = ");
        c_gen_expr(out, s->u.deref_assign.value, sc);
        fprintf(out, ";\n");
        break;
    }
    case STMT_RETURN:
        if (s->u.ret.value) {
            fprintf(out, "return ");
            c_gen_expr(out, s->u.ret.value, sc);
            fprintf(out, ";\n");
        } else {
            fprintf(out, "return 0;\n");
        }
        break;
    case STMT_OUT:
        for (int i = 0; i < s->u.io.count; i++) {
            if (s->u.io.items[i].kind == OUT_STRING) {
                int sid = c_get_string(s->u.io.items[i].str);
                fprintf(out, "maz_print_str(__maz_cstr_%d);\n", sid);
            } else if (s->u.io.items[i].kind == OUT_NEXT) {
                fprintf(out, "maz_println();\n");
            } else {
                Expr *ex = s->u.io.items[i].expr;
                VarType vt = ex->value_type;
                const char *fn = "maz_print_int";
                if (vt == TYPE_DOUBLE) fn = "maz_print_double";
                else if (vt == TYPE_LONG_LONG) fn = "maz_print_long";
                else if (vt == TYPE_TXT || vt == TYPE_BUF) fn = "maz_print_str";
                else if (vt == TYPE_CHAR) fn = "maz_print_char";
                else if (vt == TYPE_BOX) fn = "maz_print_str";
                c_emit_indent(out, indent);
                fprintf(out, "%s(", fn);
                c_gen_expr(out, ex, sc);
                fprintf(out, ");\n");
            }
        }
        break;
    case STMT_IF:
        fprintf(out, "if (");
        c_gen_expr(out, s->u.iff.cond, sc);
        fprintf(out, ") {\n");
        c_gen_block(out, s->u.iff.body, sc, indent + 1);
        c_emit_indent(out, indent);
        if (s->u.iff.else_body) {
            fprintf(out, "} else ");
            if (s->u.iff.else_body->type == STMT_IF) {
                /* else if: 直接递归生成, 不额外打大括号 */
                c_gen_stmt(out, s->u.iff.else_body, sc, indent);
            } else {
                fprintf(out, "{\n");
                c_gen_block(out, s->u.iff.else_body, sc, indent + 1);
                c_emit_indent(out, indent);
                fprintf(out, "}\n");
            }
        } else {
            fprintf(out, "}\n");
        }
        break;
    case STMT_WHILE:
        fprintf(out, "while (");
        c_gen_expr(out, s->u.whil.cond, sc);
        fprintf(out, ") {\n");
        c_gen_block(out, s->u.whil.body, sc, indent + 1);
        c_emit_indent(out, indent);
        fprintf(out, "}\n");
        break;
    case STMT_FOR: {
        /* Use C native for(init; cond; step) so that 'continue'
           correctly jumps to the step expression. */
        fprintf(out, "for (");
        if (s->u.forr.init) c_gen_stmt_inline(out, s->u.forr.init, sc);
        fprintf(out, "; ");
        if (s->u.forr.cond) c_gen_expr(out, s->u.forr.cond, sc);
        else fprintf(out, "1");
        fprintf(out, "; ");
        if (s->u.forr.step) c_gen_stmt_inline(out, s->u.forr.step, sc);
        fprintf(out, ") {\n");
        c_gen_block(out, s->u.forr.body, sc, indent + 1);
        c_emit_indent(out, indent);
        fprintf(out, "}\n");
        break;
    }
    case STMT_EXPR:
        c_gen_expr(out, s->u.expr.expr, sc);
        fprintf(out, ";\n");
        break;
    case STMT_BLOCK:
        fprintf(out, "{\n");
        {
            Scope *child = scope_new(sc);
            c_gen_block(out, s, child, indent + 1);
        }
        c_emit_indent(out, indent);
        fprintf(out, "}\n");
        break;
    case STMT_BREAK:
        fprintf(out, "break;\n");
        break;
    case STMT_CONTINUE:
        fprintf(out, "continue;\n");
        break;
    case STMT_GOTO:
        fprintf(out, "goto __maz_label_%s;\n", s->u.jump.name);
        break;
    case STMT_LABEL:
        fprintf(out, "__maz_label_%s:;\n", s->u.jump.name);
        break;
    case STMT_IN: {
        /* 长链: 每个 <== 项各读一次, 按类型选 scan_str/scan_int */
        for (int i = 0; i < s->u.io.count; i++) {
            IOItem *it = &s->u.io.items[i];
            if (it->kind != OUT_VAR) continue;
            SymEntry *v = scope_lookup(sc, it->str ? it->str : "", it->ts.type);
            VarType vt = v ? v->type : TYPE_INT;
            if (vt == TYPE_TXT)
                fprintf(out, "%s = maz_scan_str();\n", c_var_name(it->str, vt));
            else
                fprintf(out, "%s = maz_scan_int();\n", c_var_name(it->str, vt));
        }
        break;
    }
    case STMT_READFILE: {
        int sid = c_get_string(s->u.io.arg);
        /* 长链语义: 同一份读入内容依次赋给链上每个变量 (首项接管, 其余 dup) */
        fprintf(out, "{ char *__maz_io_rd = maz_readfile(__maz_cstr_%d);\n", sid);
        int first = 1;
        for (int i = 0; i < s->u.io.count; i++) {
            IOItem *it = &s->u.io.items[i];
            if (it->kind != OUT_VAR) continue;
            SymEntry *v = scope_lookup(sc, it->str ? it->str : "", it->ts.type);
            VarType vt = v ? v->type : TYPE_TXT;
            const char *src = first ? "__maz_io_rd" : "maz_str_dup(__maz_io_rd)";
            if (vt == TYPE_TXT)
                fprintf(out, "%s = %s;\n", c_var_name(it->str, vt), src);
            else
                fprintf(out, "%s = maz_atoi(%s);\n", c_var_name(it->str, vt), src);
            first = 0;
        }
        fprintf(out, "}\n");
        break;
    }
    case STMT_WRITEFILE: {
        int sid = c_get_string(s->u.io.arg);
        /* maz_writefile(path, NULL) 截断; 之后每项追加写, 即"依次写入各项" */
        fprintf(out, "maz_writefile(__maz_cstr_%d, NULL);\n", sid);
        for (int i = 0; i < s->u.io.count; i++) {
            IOItem *it = &s->u.io.items[i];
            if (it->kind == OUT_NEXT) {
                fprintf(out, "maz_writefile(__maz_cstr_%d, \"\\n\");\n", sid);
                continue;
            }
            if (it->kind == OUT_STRING) {
                int ssid = c_get_string(it->str);
                fprintf(out, "maz_writefile(__maz_cstr_%d, __maz_cstr_%d);\n", sid, ssid);
                continue;
            }
            if (it->kind != OUT_VAR) continue;
            Expr *ex = it->expr;
            VarType vt = ex->value_type;
            fprintf(out, "maz_writefile(__maz_cstr_%d, ", sid);
            if (vt == TYPE_DOUBLE) { fprintf(out, "maz_dtos("); c_gen_expr(out, ex, sc); fprintf(out, ")"); }
            else if (vt == TYPE_LONG_LONG) { fprintf(out, "maz_ltos("); c_gen_expr(out, ex, sc); fprintf(out, ")"); }
            else if (vt == TYPE_TXT) { c_gen_expr(out, ex, sc); }
            else { fprintf(out, "maz_itos("); c_gen_expr(out, ex, sc); fprintf(out, ")"); }
            fprintf(out, ");\n");
        }
        break;
    }
    case STMT_HTTPS_GET:
    case STMT_HTTPS_POST: {
        int sid = c_get_string(s->u.io.arg);
        const char *func = (s->type == STMT_HTTPS_POST) ? "maz_https_post" : "maz_https_get";
        /* 一次请求, 依次赋给链上每个变量 */
        fprintf(out, "{ char *__maz_io_http = %s(__maz_cstr_%d", func, sid);
        if (s->type == STMT_HTTPS_POST) fprintf(out, ", \"\"");
        fprintf(out, ");\n");
        int first = 1;
        for (int i = 0; i < s->u.io.count; i++) {
            IOItem *it = &s->u.io.items[i];
            if (it->kind != OUT_VAR) continue;
            SymEntry *v = scope_lookup(sc, it->str ? it->str : "", it->ts.type);
            VarType vt = v ? v->type : TYPE_TXT;
            if (!v || v->alloca_reg < 0) {
                if (!v) v = scope_add(sc, it->str, vt);
                v->alloca_reg = 1;
                fprintf(out, "%s %s = ", c_type_str(vt), c_var_name(it->str, vt));
            } else {
                fprintf(out, "%s = ", c_var_name(it->str, vt));
            }
            fprintf(out, "%s;\n", first ? "__maz_io_http" : "maz_str_dup(__maz_io_http)");
            first = 0;
        }
        fprintf(out, "}\n");
        break;
    }
    case STMT_KILL: {
        if (s->u.kill.kill_maz) {
            fprintf(out, "maz_kill_self();\n");
        } else if (s->u.kill.name) {
            SymEntry *v = scope_lookup(sc, s->u.kill.name, s->u.kill.explicit_type.type);
            VarType vt = v ? v->type : TYPE_UNKNOWN;
            const char *vn = c_var_name(s->u.kill.name, vt);
            if (vt == TYPE_TXT) {
                fprintf(out, "maz_kill_process((long long)maz_atoi(%s));\n", vn);
            } else if (vt == TYPE_INT || vt == TYPE_LONG_LONG || vt == TYPE_CHAR || vt == TYPE_UNKNOWN) {
                fprintf(out, "maz_kill_process((long long)(%s));\n", vn);
            }
            /* box/指针等类型不生成调用 */
        }
        /* kill. (无目标): 无操作 */
        break;
    }
    case STMT_SIMPLE_CMD:
    case STMT_MAZ:
    case STMT_STRUCT:
    case STMT_STATIC_VAR:
    case STMT_ENTRY:
        fprintf(out, "/* %d: no-op */\n", s->type);
        break;
    case STMT_ASM: {
        /* 内联汇编: 生成 __asm__ 块 */
        if (s->u.asm_stmt.is_volatile)
            fprintf(out, "__asm__ volatile(\"%s\");\n", s->u.asm_stmt.asm_str);
        else
            fprintf(out, "__asm__(\"%s\");\n", s->u.asm_stmt.asm_str);
        break;
    }
    case STMT_ATOMIC: {
        const char *apty = c_atomic_pointee(s->u.atomic.ptr);
        if (strcmp(s->u.atomic.op, "add") == 0) {
            fprintf(out, "__atomic_fetch_add((%s*)(uintptr_t)", apty);
            c_gen_expr(out, s->u.atomic.ptr, sc);
            fprintf(out, ", ");
            c_gen_expr(out, s->u.atomic.val, sc);
            fprintf(out, ", __ATOMIC_SEQ_CST);\n");
        } else if (strcmp(s->u.atomic.op, "cmpxchg") == 0) {
            fprintf(out, "{ %s __maz_expected = (", apty);
            c_gen_expr(out, s->u.atomic.cmp, sc);
            fprintf(out, "); __atomic_compare_exchange_n((%s*)(uintptr_t)", apty);
            c_gen_expr(out, s->u.atomic.ptr, sc);
            fprintf(out, ", &__maz_expected, ");
            c_gen_expr(out, s->u.atomic.val, sc);
            fprintf(out, ", 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); }\n");
        } else {
            /* xchg */
            fprintf(out, "__atomic_exchange_n((%s*)(uintptr_t)", apty);
            c_gen_expr(out, s->u.atomic.ptr, sc);
            fprintf(out, ", ");
            c_gen_expr(out, s->u.atomic.val, sc);
            fprintf(out, ", __ATOMIC_SEQ_CST);\n");
        }
        break;
    }
    case STMT_MEMBAR: {
        if (strcmp(s->u.membar.kind, "mb") == 0)
            fprintf(out, "__sync_synchronize();\n");
        else if (strcmp(s->u.membar.kind, "rmb") == 0)
            fprintf(out, "__atomic_thread_fence(__ATOMIC_ACQUIRE);\n");
        else
            fprintf(out, "__atomic_thread_fence(__ATOMIC_RELEASE);\n");
        break;
    }
    case STMT_CPU_REG: {
        if (strcmp(s->u.cpu_reg.reg, "cr0") == 0 ||
            strcmp(s->u.cpu_reg.reg, "cr2") == 0 ||
            strcmp(s->u.cpu_reg.reg, "cr3") == 0 ||
            strcmp(s->u.cpu_reg.reg, "cr4") == 0) {
            if (s->u.cpu_reg.val == NULL) {
                /* read_crX */
                fprintf(out, "{ uint64_t __maz_val; __asm__ volatile(\"mov %%%s, %%0\" : \"=r\"(__maz_val)); (void)__maz_val; }\n",
                        s->u.cpu_reg.reg);
            } else {
                /* write_crX */
                fprintf(out, "__asm__ volatile(\"mov %%0, %%%s\" :: \"r\"((uint64_t)(",
                        s->u.cpu_reg.reg);
                c_gen_expr(out, s->u.cpu_reg.val, sc);
                fprintf(out, ")));\n");
            }
        } else if (strcmp(s->u.cpu_reg.reg, "msr") == 0) {
            /* rdmsr */
            fprintf(out, "{ uint32_t __maz_ecx = (uint32_t)(");
            c_gen_expr(out, s->u.cpu_reg.val, sc);
            fprintf(out, "); uint64_t __maz_val; __asm__ volatile(\"rdmsr\" : \"=A\"(__maz_val) : \"c\"(__maz_ecx)); (void)__maz_val; }\n");
        } else if (strcmp(s->u.cpu_reg.reg, "msr_val") == 0) {
            /* wrmsr */
            fprintf(out, "{ uint32_t __maz_ecx = (uint32_t)(");
            c_gen_expr(out, s->u.cpu_reg.val, sc);
            fprintf(out, "); uint32_t __maz_eax = (uint32_t)(");
            c_gen_expr(out, s->u.atomic.ptr, sc);
            fprintf(out, "); __asm__ volatile(\"wrmsr\" :: \"c\"(__maz_ecx), \"a\"(__maz_eax)); }\n");
        }
        break;
    }
    case STMT_DEBUG_OUT: {
        /* maz_putchar: 通过 COM1 输出字符 */
        /* COM1 端口 0x3FD/0x3F8 > 255 须经 dx; inb 会覆盖 al, 故先把待输出字符存到内存,
         * 等发送缓冲区就绪后再载入 al, 避免输出状态字节而非字符本身 */
        fprintf(out, "{ unsigned char __maz_ch = (unsigned char)(");
        c_gen_expr(out, s->u.debug_out.val, sc);
        fprintf(out, "); __asm__ volatile(\"1: mov $0x3FD, %%%%dx; inb %%%%dx, %%%%al; testb $0x20, %%%%al; jz 1b; "
                     "movb %%0, %%%%al; mov $0x3F8, %%%%dx; outb %%%%al, %%%%dx\" :: \"m\"(__maz_ch) "
                     ": \"ax\", \"dx\", \"memory\"); }\n");
        break;
    }
    case STMT_SPINLOCK: {
        const char *lpty = c_atomic_pointee(s->u.spinlock.lock_var);
        if (strcmp(s->u.spinlock.op, "lock") == 0) {
            fprintf(out, "while (__atomic_exchange_n((%s*)(uintptr_t)", lpty);
            c_gen_expr(out, s->u.spinlock.lock_var, sc);
            fprintf(out, ", 1, __ATOMIC_SEQ_CST)) __asm__ volatile(\"pause\");\n");
        } else if (strcmp(s->u.spinlock.op, "unlock") == 0) {
            fprintf(out, "__atomic_store_n((%s*)(uintptr_t)", lpty);
            c_gen_expr(out, s->u.spinlock.lock_var, sc);
            fprintf(out, ", 0, __ATOMIC_SEQ_CST);\n");
        } else {
            /* create: no-op in C backend */
            fprintf(out, "/* spinlock created */\n");
        }
        break;
    }
    case STMT_ARENA_CREATE: {
        fprintf(out, "/* arena %s (%d bytes) */\n", s->u.arena_create.name, s->u.arena_create.size);
        fprintf(out, "arena_%s_base = (uint8_t*)calloc(1, %d);\n", s->u.arena_create.name, s->u.arena_create.size);
        fprintf(out, "arena_%s_brk = arena_%s_base;\n", s->u.arena_create.name, s->u.arena_create.name);
        break;
    }
    case STMT_ARENA_ALLOC: {
        fprintf(out, "/* arena_alloc(%s, size) */\n", s->u.arena_alloc.arena_name);
        fprintf(out, "void *%s = (void*)arena_%s_brk;\n", s->u.arena_alloc.var_name, s->u.arena_alloc.arena_name);
        fprintf(out, "arena_%s_brk += (size_t)(", s->u.arena_alloc.arena_name);
        if (s->u.arena_alloc.size_expr)
            c_gen_expr(out, s->u.arena_alloc.size_expr, sc);
        else
            fprintf(out, "0");
        fprintf(out, ");\n");
        break;
    }
    case STMT_ARENA_FREE: {
        fprintf(out, "free(arena_%s_base);\n", s->u.arena_free.name);
        fprintf(out, "arena_%s_base = NULL;\n", s->u.arena_free.name);
        fprintf(out, "arena_%s_brk = NULL;\n", s->u.arena_free.name);
        break;
    }
    case STMT_BORROW:
    case STMT_BORROW_MUT: {
        borrow_check_add(s->u.borrow.var_name, s->u.borrow.is_mut, s->line, s->col);
        fprintf(out, "/* borrow(%s%s) */\n", s->u.borrow.is_mut ? "mut " : "", s->u.borrow.var_name);
        break;
    }
    case STMT_DROP: {
        borrow_check_remove(s->u.drop.var_name, s->line, s->col);
        fprintf(out, "/* drop(%s) */\n", s->u.drop.var_name);
        break;
    }
    case STMT_TRY: {
        /* try/catch 错误处理 */
        fprintf(out, "{\n");
        c_emit_indent(out, indent + 1);
        fprintf(out, "int __maz_saved_flag = maz_error_flag;\n");
        c_emit_indent(out, indent + 1);
        fprintf(out, "int64_t __maz_saved_code = maz_error_code;\n");
        c_emit_indent(out, indent + 1);
        fprintf(out, "maz_error_flag = 0;\n");
        /* try 体 */
        c_gen_block(out, s->u.try_stmt.body, sc, indent + 1);
        /* 检查错误标志 */
        c_emit_indent(out, indent + 1);
        fprintf(out, "if (maz_error_flag) {\n");
        if (s->u.try_stmt.catch_body) {
            c_gen_block(out, s->u.try_stmt.catch_body, sc, indent + 2);
        }
        c_emit_indent(out, indent + 1);
        fprintf(out, "}\n");
        /* 恢复错误状态 */
        c_emit_indent(out, indent + 1);
        fprintf(out, "maz_error_flag = __maz_saved_flag;\n");
        c_emit_indent(out, indent + 1);
        fprintf(out, "maz_error_code = __maz_saved_code;\n");
        c_emit_indent(out, indent);
        fprintf(out, "}\n");
        break;
    }
    case STMT_EXTERN:
        /* extern 声明: 在 c_gen_program 中生成, 此处无需处理 */
        break;
    case STMT_LET_TRANSFORM: {
        /* §8: 值转换/拷贝。仅浮点→整型需要舍入; 用 ±0.5 + 向零截断展开
         * 默认四舍五入 (half away from zero), 不依赖 libm 的 round/floor。 */
        TypeSpec *sts = &s->u.let_transform.src_ts;
        TypeSpec *dts = &s->u.let_transform.dst_ts;
        SymEntry *sv = scope_lookup(sc, s->u.let_transform.src_name, sts->type);
        SymEntry *dv = scope_lookup(sc, s->u.let_transform.dst_name, dts->type);
        if (!sv || !dv) break;   /* infer_stmt 已给 E1082, 这里不重复报 */
        const char *sn = c_var_name(s->u.let_transform.src_name, sv->type);
        const char *dn = c_var_name(s->u.let_transform.dst_name, dv->type);
        c_emit_indent(out, indent);
        if (sv->type == TYPE_DOUBLE && dv->type != TYPE_DOUBLE) {
            fprintf(out, "{\n  double __maz_x = (double)%s;\n  long long __maz_r;\n", sn);
            if (s->u.let_transform.has_rule) {
                static const char *ops[] = { "", ">", ">=", "<", "<=" };
                int k = s->u.let_transform.cmp_kind;
                int N = s->u.let_transform.frac_digits;
                int d = s->u.let_transform.digit;
                fprintf(out,
                    "  if (__maz_x < 0) { fprintf(stderr, "
                    "\"编译器小姐[E1080][%d:%d]: 自定义进位 (§8) 遇到负数源值, 编译器小姐拒绝处理\\n\"); exit(1); }\n"
                    "  double __maz_b = (double)(long long)__maz_x;\n"
                    "  double __maz_frac = __maz_x - __maz_b;\n"
                    "  double __maz_pw = 1.0;\n"
                    "  for (int __maz_i = 0; __maz_i < %d; __maz_i++) __maz_pw *= 10.0;\n"
                    "  long long __maz_dig = ((long long)(__maz_frac * __maz_pw)) %% 10;\n"
                    "  int __maz_carry = (__maz_dig %s %d);\n"
                    "  if (!__maz_carry && __maz_dig == %d && %d) __maz_r = (long long)(__maz_x + 0.5);\n"
                    "  else __maz_r = (long long)__maz_b + (__maz_carry ? 1 : 0);\n",
                    s->line, s->col, N, ops[k > 0 && k < 5 ? k : 0], d,
                    d, (k == 1 || k == 3) ? 1 : 0);
            } else {
                fprintf(out,
                    "  __maz_r = __maz_x >= 0 ? (long long)(__maz_x + 0.5) "
                    ": -((long long)(-__maz_x + 0.5));\n");
            }
            c_emit_indent(out, indent);
            fprintf(out, "  %s = (%s)__maz_r;\n", dn, c_type_str(dv->type));
            c_emit_indent(out, indent);
            fprintf(out, "}\n");
        } else if (sv->type != TYPE_DOUBLE && dv->type == TYPE_DOUBLE) {
            fprintf(out, "%s = (double)(long long)%s;\n", dn, sn);
        } else {
            fprintf(out, "%s = (%s)%s;\n", dn, c_type_str(dv->type), sn);
        }
        break;
    }
    case STMT_SET_RUNTIME:
        /* §9: 字面量形式仍是编译期登记 (no-op); 变量形式发射函数内隐藏 C 变量,
         * 因此别名跨函数不可见 (生成层天然按 C 作用域)。 */
        if (s->u.set_runtime.path_is_var) {
            c_emit_indent(out, indent);
            fprintf(out, "char *__maz_rt_%s = maz_str_dup(%s);\n",
                    s->u.set_runtime.alias,
                    c_var_name(s->u.set_runtime.path_var,
                               s->u.set_runtime.path_var_type));
        }
        break;
    case STMT_RUN_BLOCK:
        /* P2: 只对 RUN_BLOCK 发射 maz_foreign_exec; SET_RUNTIME 是编译期登记 (no-op) */
        c_gen_run_block(out, s, sc, indent);
        break;
    default:
        /* 新增 StmtType 必须显式登记生成逻辑, 否则报错而不是静默丢语句 */
        err_at(s->line, s->col, 1061,
               "C 代码生成未登记语句类型 %d", (int)s->type);
        fprintf(out, "/* unhandled stmt %d */\n", s->type);
        break;
    case STMT_IMPORT:
    case STMT_USE:
        /* 模块导入/别名: 无代码生成 */
        break;
    }
}

static void c_gen_block(FILE *out, Stmt *blk, Scope *sc, int indent) {
    if (!blk) return;
    if (blk->type == STMT_BLOCK) {
        for (Stmt *s = blk->u.block.body; s; s = s->next)
            c_gen_stmt(out, s, sc, indent);
    } else {
        c_gen_stmt(out, blk, sc, indent);
    }
}

static void c_gen_function(FILE *out, Stmt *func, FuncTable *ft) {
    (void)ft;
    g_c_cur_func = func->u.func.name;
    VarType ret = func->u.func.ret_type.type;
    if (ret == TYPE_UNKNOWN || ret == 0) ret = TYPE_INT;
    if (func->u.func.is_interrupt) {
        if (g_target_arch == 1)
            fprintf(out, "__attribute__((interrupt(\"IRQ\"))) ");
        else
            fprintf(out, "__attribute__((interrupt)) ");
    }
    fprintf(out, "%s %s(", c_type_str(ret), func->u.func.name);
    for (int i = 0; i < func->u.func.param_count; i++) {
        if (i > 0) fprintf(out, ", ");
        VarType pt = func->u.func.params[i].ts.type;
        if (pt == TYPE_UNKNOWN || pt == 0) pt = TYPE_INT;
        fprintf(out, "%s %s", c_type_str(pt), c_var_name(func->u.func.params[i].name, pt));
    }
    fprintf(out, ") {\n");

    Scope *fsc = get_func_scope(func->u.func.name, NULL);
    if (!fsc) fsc = scope_new(NULL);
    c_gen_block(out, func->u.func.body, fsc, 1);
    fprintf(out, "    return 0;\n");
    fprintf(out, "}\n\n");
}

static void c_gen_program(FILE *out, Stmt *prog, const char *filename, int opt_level) {
    FuncTable ft = {0};
    infer_program(prog, &ft);
    if (opt_level > 0) optimize_program(prog, opt_level);

    /* 预扫描: 收集所有字符串常量到池中 (去重) */
    for (Stmt *s = prog; s; s = s->next)
        c_collect_strings_stmt(s);

    fprintf(out, "/* Generated by mazc from %s */\n", filename);
    fprintf(out, "#include <stdint.h>\n");
    fprintf(out, "#include <stdio.h>\n");  /* §8 E1080 运行期诊断用 fprintf(stderr, ...) */
    fprintf(out, "#include <stddef.h>\n");  /* NULL / size_t */
    fprintf(out, "#include <stdlib.h>\n"); /* calloc / free: arena 需要 */
    if (!g_freestanding)
        fprintf(out, "#include \"maz_runtime.h\"\n");
    fprintf(out, "\n");
    /* 全局错误处理变量 */
    fprintf(out, "int maz_error_flag = 0;\n");
    fprintf(out, "int64_t maz_error_code = 0;\n");
    fprintf(out, "\n");
    c_emit_struct_defs(out);

    static int has_static_emitted = 0;
    /* 静态变量 */
    for (Stmt *s = prog; s; s = s->next) {
        if (s->type == STMT_STATIC_VAR) {
            VarType vt = s->u.static_var.ts.type;
            if (vt == TYPE_UNKNOWN || vt == 0) vt = TYPE_INT;
            fprintf(out, "static %s %s", c_type_str(vt), s->u.static_var.name);
            if (s->u.static_var.init) {
                if (s->u.static_var.init->type == EXPR_NUMBER) {
                    if (s->u.static_var.init->u.num.is_int)
                        fprintf(out, " = %lldLL", s->u.static_var.init->u.num.ival);
                    else
                        fprintf(out, " = %g", s->u.static_var.init->u.num.dval);
                } else {
                    fprintf(out, " = 0");
                }
            } else {
                fprintf(out, " = 0");  /* 零初始化 -> .bss */
            }
            fprintf(out, ";\n");
            has_static_emitted = 1;
        }
    }
    if (has_static_emitted) fprintf(out, "\n");

    /* Arena 静态状态必须在文件作用域发, 不能塞进函数体 (static 初始化器非法) */
    {
        char names[MAZ_MAX_ARENAS][128];
        int n = arena_collect(prog, names);
        if (n) fprintf(out, "/* Arena 全局状态 */\n");
        for (int i = 0; i < n; i++) {
            fprintf(out, "static uint8_t *arena_%s_base = NULL;\n", names[i]);
            fprintf(out, "static uint8_t *arena_%s_brk = NULL;\n", names[i]);
        }
        if (n) fprintf(out, "\n");
    }

    /* 发出共享字符串常量 (相同字符串共用一个全局变量) */
    if (c_strs) {
        for (StrConst *c = c_strs; c; c = c->next) {
            fprintf(out, "static const char __maz_cstr_%d[] = ", c->id);
            c_emit_escaped_string(out, c->content);
            fprintf(out, ";\n");
        }
        fprintf(out, "\n");
    }

    /* 前向声明 (entry 函数由下方 naked wrapper 定义为 void, 不能再声明成 int) */
    for (Stmt *s = prog; s; s = s->next) {
        if (s->type == STMT_FUNCTION) {
            if (g_freestanding && g_entry_name[0] &&
                strcmp(s->u.func.name, g_entry_name) == 0)
                continue;
            VarType ret = s->u.func.ret_type.type;
            if (ret == TYPE_UNKNOWN || ret == 0) ret = TYPE_INT;
            fprintf(out, "%s %s(", c_type_str(ret), s->u.func.name);
            for (int i = 0; i < s->u.func.param_count; i++) {
                if (i > 0) fprintf(out, ", ");
                VarType pt = s->u.func.params[i].ts.type;
                if (pt == TYPE_UNKNOWN || pt == 0) pt = TYPE_INT;
                fprintf(out, "%s", c_type_str(pt));
            }
            fprintf(out, ");\n");
        }
    }
    fprintf(out, "\n");

    /* FFI: extern 函数声明 */
    {
        int has_extern = 0;
        for (Stmt *s = prog; s; s = s->next) {
            if (s->type == STMT_EXTERN) {
                if (!has_extern) {
                    fprintf(out, "/* FFI extern 函数声明 */\n");
                    has_extern = 1;
                }
                VarType ret = s->u.extern_func.ret_type.type;
                if (ret == TYPE_UNKNOWN || ret == 0) ret = TYPE_INT;
                fprintf(out, "extern %s %s(", c_type_str(ret), s->u.extern_func.name);
                for (int i = 0; i < s->u.extern_func.param_count; i++) {
                    if (i > 0) fprintf(out, ", ");
                    VarType pt = s->u.extern_func.params[i].ts.type;
                    if (pt == TYPE_UNKNOWN || pt == 0) pt = TYPE_INT;
                    fprintf(out, "%s %s", c_type_str(pt), s->u.extern_func.params[i].name);
                }
                fprintf(out, ");\n");
            }
        }
        if (has_extern) fprintf(out, "\n");
    }

    /* 函数定义 */
    for (Stmt *s = prog; s; s = s->next) {
        if (s->type == STMT_FUNCTION) {
            /* 在 freestanding 模式下跳过入口函数 — 由 naked wrapper 统一生成 */
            if (g_freestanding && g_entry_name[0] &&
                strcmp(s->u.func.name, g_entry_name) == 0)
                continue;
            c_gen_function(out, s, &ft);
        }
    }

    /* main 函数 */
    if (!g_freestanding) {
        for (Stmt *s = prog; s; s = s->next) {
            if (s->type == STMT_MAIN) {
                Scope *fsc = get_func_scope("__main__", NULL);
                if (!fsc) fsc = scope_new(NULL);
                fprintf(out, "int main() {\n");
                g_c_cur_func = "__main__";
                fprintf(out, "    maz_init();\n");
                c_gen_block(out, s->u.mainn.body, fsc, 1);
                fprintf(out, "    maz_cleanup();\n");
                g_c_cur_func = NULL;
                fprintf(out, "    return 0;\n");
                fprintf(out, "}\n");
                break;
            }
        }
    }

    /* 独立环境: 生成入口函数 (naked wrapper) */
    if (g_freestanding && g_entry_name[0]) {
        for (Stmt *s = prog; s; s = s->next) {
            if (s->type == STMT_FUNCTION && strcmp(s->u.func.name, g_entry_name) == 0) {
                Scope *fsc = get_func_scope(g_entry_name, NULL);
                if (!fsc) fsc = scope_new(NULL);
                fprintf(out, "__attribute__((naked)) void %s() {\n", g_entry_name);
                c_gen_block(out, s->u.func.body, fsc, 1);
                fprintf(out, "}\n");
                break;
            }
        }
    }

    /* 释放字符串常量池 */
    c_free_strings();
}

/* 编译源码到 C 代码并编译为可执行文件 */
#include "maz_native.h"   /* 主力后端: 直接代码生成 (ELF/PE/WASM), 零外部依赖 */

/* ========== M2S9: 标准库能力矩阵 (单一数据源) ==========
 * 三态: CAP_NATIVE (直译后端原生, via 给出 helper/语句载体),
 *       CAP_FALLBACK (合法但未在直译实现, E2001 回退 C, 必须写明构造与原因),
 *       CAP_UNSUPPORTED (目标不支持, E1096 + 替代方案, 非 0 退出、不产产物)。
 * --list-stdlib / docs/STDLIB.md(.en.md) / test_stdlib_matrix.py 均对照本表。
 * 注意: 表里的 maz_* 是 §16 的 C 接口名; 语言层的 六类 I/O 语句是另一层入口,
 * 例如 https_get/https_post 语句三目标原生, 而同名 C 接口调用属于 std 层。 */
typedef enum { CAP_NATIVE = 0, CAP_FALLBACK = 1, CAP_UNSUPPORTED = 2 } CapState;
static const char *cap_state_name(CapState s) {
    return s == CAP_NATIVE ? "native" : s == CAP_FALLBACK ? "fallback-c" : "unsupported";
}
struct StdlibCap {
    const char *api, *layer;     /* layer: "core" / "std" */
    CapState elf, pe, wasm;
    const char *via;             /* 直译侧载体 */
    const char *alt;             /* 不支持/回退时的替代方案 */
    int ecode;                   /* 专属 E 码 */
    const char *test;            /* 绑定回归脚本 */
};

#define ALT_C "用 --force-c 走 C 运行时库 (需 gcc), 或用 let ... run 编排外部脚本处理"
static const StdlibCap g_stdlib_caps[] = {
    /* ---- core: 字符串 / 容器 / I/O / 数学 (直译三目标原生) ---- */
    {"maz_print_int", "core", CAP_NATIVE, CAP_NATIVE, CAP_NATIVE,
     "out 语句 + mh_itoa/WH_ITOA (含 long/double/char/str/println 同族)", "", 0, "test_io_unified.py"},
    {"maz_scan_int", "core", CAP_NATIVE, CAP_NATIVE, CAP_NATIVE,
     "in 语句 + mh_scan_int/WH_SCAN_STR (含 maz_scan_str)", "", 0, "test_io_unified.py"},
    {"maz_str_concat", "core", CAP_NATIVE, CAP_NATIVE, CAP_NATIVE,
     "mh_str_concat / WH_STR_CONCAT", "", 0, "test_heap_builder.py"},
    {"maz_str_cmp", "core", CAP_NATIVE, CAP_NATIVE, CAP_NATIVE,
     "mh_str_cmp / WH_STR_CMP", "", 0, "test_io_unified.py"},
    {"maz_str_len", "core", CAP_NATIVE, CAP_NATIVE, CAP_NATIVE,
     "txt 的 (ptr,len) 双槽 / WASM 线性内存帧", "", 0, "test_buf_type.py"},
    {"maz_itos", "core", CAP_NATIVE, CAP_NATIVE, CAP_NATIVE,
     "mh_itoa / WH_ITOA (含 maz_ltos)", "", 0, "test_io_unified.py"},
    {"maz_dtos", "core", CAP_NATIVE, CAP_NATIVE, CAP_NATIVE,
     "mh_ftoa / WH_FTOA", "", 0, "test_io_unified.py"},
    {"maz_atoi", "core", CAP_NATIVE, CAP_NATIVE, CAP_NATIVE,
     "mh_foreign_atoi / WH_FOREIGN_ATOI", "", 0, "test_foreign_elf.py"},
    {"maz_atod", "core", CAP_NATIVE, CAP_NATIVE, CAP_NATIVE,
     "mh_foreign_atod / WH_FOREIGN_ATOD", "", 0, "test_foreign_elf.py"},
    {"maz_box_create", "core", CAP_NATIVE, CAP_NATIVE, CAP_NATIVE,
     "mh_box_* helper / WH_BOX_* + __maz_method_push/pop/clear (含 at/len/set/pop/clear/free; S10 另加 sum/reverse)", "", 0, "test_same_name_multitype.py"},
    {"maz_readfile", "core", CAP_NATIVE, CAP_NATIVE, CAP_NATIVE,
     "readfile 语句 + mh_readfile / WH_READFILE", "", 0, "test_io_unified.py"},
    {"maz_writefile", "core", CAP_NATIVE, CAP_NATIVE, CAP_NATIVE,
     "writefile 语句 + mh_writefile / WH_WRITEFILE", "", 0, "test_io_unified.py"},
    {"maz_https_get", "core", CAP_NATIVE, CAP_NATIVE, CAP_NATIVE,
     "https_get/https_post 语句三目标原生 (ELF 裸 syscall / PE curl.exe / WASM 宿主 import); C 接口直接调用仍属 std", "", 0, "test_compile_cmd_https.py"},
    {"maz_free", "core", CAP_NATIVE, CAP_NATIVE, CAP_UNSUPPORTED,
     "mh_free / mh_heap_map / mh_heap_unmap (S8+ 堆复用与增长); WASM 仍 8MB bump",
     "WASM 侧改用短生命周期 box, 或走 --force-c", 1096, "test_heap_builder.py"},
    {"maz_str_assign", "core", CAP_NATIVE, CAP_NATIVE, CAP_NATIVE,
     "txt 双槽赋值 + mh_str_dup_n / WH_STR_DUP_N", "", 0, "test_io_unified.py"},
    {"maz_foreign_exec", "core", CAP_NATIVE, CAP_NATIVE, CAP_UNSUPPORTED,
     "let ... run 编排 (ELF 裸 syscall / PE 17 项 IAT); WASM 沙箱明确排除",
     "WASM 请把逻辑写成 maz 语句, 或让宿主侧用 https_get/post 转发", 1096, "test_foreign_pe.py"},
    {"maz_kill_process", "core", CAP_NATIVE, CAP_NATIVE, CAP_UNSUPPORTED,
     "ELF syscall / PE TerminateProcess IAT; WASM 无进程",
     "WASM 目标不支持进程操作", 1096, "test_foreign_pe.py"},
    /* ---- std: 需 C 运行时或宿主能力, 编译期明确标注 + 替代方案 ---- */
    {"maz_sprintf", "std", CAP_FALLBACK, CAP_FALLBACK, CAP_FALLBACK,
     "合法构造但直译后端未实现格式化串 (IR/C 路径有 declare)",
     "E2001 回退 C (明确写出构造); 或改用 out 语句逐项输出", 2001, "test_stdlib_matrix.py"},
    {"maz_substr", "std", CAP_UNSUPPORTED, CAP_UNSUPPORTED, CAP_UNSUPPORTED,
     "需 C 运行时堆与字符串族", ALT_C, 1096, "test_stdlib_matrix.py"},
    {"maz_str_find", "core", CAP_NATIVE, CAP_NATIVE, CAP_NATIVE,
     "mh_str_find / WH_STR_FIND + __maz_method_find (S10 字符串扩展: 首次下标, 找不到 -1); replace/split/trim/starts_with/ends_with 仍属 std", "", 0, "test_stdlib_matrix.py"},
    {"maz_box_sum", "core", CAP_NATIVE, CAP_NATIVE, CAP_NATIVE,
     "mh_box_sum / WH_BOX_SUM + __maz_method_sum (S10 数学归约: box 元素求和)", "", 0, "test_stdlib_matrix.py"},
    {"maz_box_reverse", "core", CAP_NATIVE, CAP_NATIVE, CAP_NATIVE,
     "mh_box_reverse / WH_BOX_REVERSE + __maz_method_reverse (S10 容器扩展: 原地逆序)", "", 0, "test_stdlib_matrix.py"},
    {"maz_regex_match", "std", CAP_UNSUPPORTED, CAP_UNSUPPORTED, CAP_UNSUPPORTED,
     "需正则引擎 (含 maz_regex_replace)", ALT_C, 1096, "test_stdlib_matrix.py"},
    {"maz_thread_create", "std", CAP_UNSUPPORTED, CAP_UNSUPPORTED, CAP_UNSUPPORTED,
     "需 pthread/Win32 线程 (含 join/detach)", ALT_C, 1096, "test_stdlib_matrix.py"},
    {"maz_mutex_create", "std", CAP_UNSUPPORTED, CAP_UNSUPPORTED, CAP_UNSUPPORTED,
     "需线程同步原语 (含 lock/unlock/destroy)", ALT_C, 1096, "test_stdlib_matrix.py"},
    {"maz_htons", "std", CAP_UNSUPPORTED, CAP_UNSUPPORTED, CAP_UNSUPPORTED,
     "需 socket/TLS 系列 (含 htonl/ntohs/ntohl)", ALT_C, 1096, "test_stdlib_matrix.py"},
    {"maz_http_parse_request", "std", CAP_UNSUPPORTED, CAP_UNSUPPORTED, CAP_UNSUPPORTED,
     "需 HTTP 解析与 socket/TLS 系列; https_get/post 语句已三目标原生",
     "改用 https_get/https_post 语句; 解析需求" ALT_C, 1096, "test_stdlib_matrix.py"},
    {"maz_url_encode", "std", CAP_UNSUPPORTED, CAP_UNSUPPORTED, CAP_UNSUPPORTED,
     "需 URL 编解码 (含 maz_url_decode)", ALT_C, 1096, "test_stdlib_matrix.py"},
};
#undef ALT_C
#define N_STDLIB_CAPS ((int)(sizeof(g_stdlib_caps)/sizeof(g_stdlib_caps[0])))

static const StdlibCap *stdlib_cap_lookup(const char *name) {
    if (!name) return NULL;
    for (int i = 0; i < N_STDLIB_CAPS; i++)
        if (strcmp(g_stdlib_caps[i].api, name) == 0) return &g_stdlib_caps[i];
    return NULL;
}

static void diag_list_stdlib(void) {
    printf("# api\tlayer\telf\tpe\twasm\tecode\ttest\tvia\talt\n");
    for (int i = 0; i < N_STDLIB_CAPS; i++) {
        const StdlibCap *c = &g_stdlib_caps[i];
        printf("%s\t%s\t%s\t%s\t%s\t%d\t%s\t%s\t%s\n",
               c->api, c->layer, cap_state_name(c->elf), cap_state_name(c->pe),
               cap_state_name(c->wasm), c->ecode, c->test, c->via, c->alt);
    }
}

static CapState stdlib_cap_of(const StdlibCap *c, MazNativeKind kind) {
    return kind == MAZ_NATIVE_WASM ? c->wasm : kind == MAZ_NATIVE_PE ? c->pe : c->elf;
}

/* 编译期能力检查: 递归遍历 AST 的调用与外部运行时编排块。
 * 只对直译路径执行 (compile_native_mode 知道目标 kind); C/IR 路径不受影响。 */
static void stdlib_cap_walk_expr(Expr *e, MazNativeKind kind, int *bad);
static void stdlib_cap_walk_stmt(Stmt *s, MazNativeKind kind, int *bad) {
    for (; s; s = s->next) {
        switch (s->type) {
        case STMT_ASSIGN: stdlib_cap_walk_expr(s->u.assign.value, kind, bad); break;
        case STMT_INDEX_ASSIGN:
            stdlib_cap_walk_expr(s->u.index_assign.index, kind, bad);
            stdlib_cap_walk_expr(s->u.index_assign.value, kind, bad); break;
        case STMT_DEREF_ASSIGN:
            stdlib_cap_walk_expr(s->u.deref_assign.ptr, kind, bad);
            stdlib_cap_walk_expr(s->u.deref_assign.value, kind, bad); break;
        case STMT_FIELD_ASSIGN: stdlib_cap_walk_expr(s->u.field_assign.value, kind, bad); break;
        case STMT_RETURN: stdlib_cap_walk_expr(s->u.ret.value, kind, bad); break;
        case STMT_EXPR: stdlib_cap_walk_expr(s->u.expr.expr, kind, bad); break;
        case STMT_OUT: case STMT_IN: case STMT_READFILE: case STMT_WRITEFILE:
        case STMT_HTTPS_GET: case STMT_HTTPS_POST:
            for (int i = 0; i < s->u.io.count; i++)
                if (io_has_expr(&s->u.io.items[i]))
                    stdlib_cap_walk_expr(s->u.io.items[i].expr, kind, bad);
            break;
        case STMT_IF:
            stdlib_cap_walk_expr(s->u.iff.cond, kind, bad);
            stdlib_cap_walk_stmt(s->u.iff.body, kind, bad);
            stdlib_cap_walk_stmt(s->u.iff.else_body, kind, bad); break;
        case STMT_WHILE:
            stdlib_cap_walk_expr(s->u.whil.cond, kind, bad);
            stdlib_cap_walk_stmt(s->u.whil.body, kind, bad); break;
        case STMT_FOR:
            stdlib_cap_walk_stmt(s->u.forr.init, kind, bad);
            stdlib_cap_walk_expr(s->u.forr.cond, kind, bad);
            stdlib_cap_walk_stmt(s->u.forr.step, kind, bad);
            stdlib_cap_walk_stmt(s->u.forr.body, kind, bad); break;
        case STMT_BLOCK: stdlib_cap_walk_stmt(s->u.block.body, kind, bad); break;
        case STMT_FUNCTION: stdlib_cap_walk_stmt(s->u.func.body, kind, bad); break;
        case STMT_MAIN: stdlib_cap_walk_stmt(s->u.mainn.body, kind, bad); break;
        case STMT_TRY:
            stdlib_cap_walk_stmt(s->u.try_stmt.body, kind, bad);
            stdlib_cap_walk_stmt(s->u.try_stmt.catch_body, kind, bad); break;
        case STMT_RUN_BLOCK:
            /* WASM 沙箱不提供进程; 统一到能力表的专属 E 码与替代方案 */
            if (kind == MAZ_NATIVE_WASM) {
                const StdlibCap *c = stdlib_cap_lookup("maz_foreign_exec");
                err_at(s->line, s->col, 1096,
                    "标准库能力 '%s' 在 WebAssembly 上不支持 (沙箱无法 spawn 进程); 替代方案: %s",
                    c->api, c->alt);
                *bad = 1;
            }
            stdlib_cap_walk_stmt(s->u.run_block.body, kind, bad); break;
        default: break;
        }
    }
}
static void stdlib_cap_walk_expr(Expr *e, MazNativeKind kind, int *bad) {
    if (!e) return;
    switch (e->type) {
    case EXPR_CALL: {
        const StdlibCap *c = stdlib_cap_lookup(e->u.call.name);
        if (c) {
            CapState st = stdlib_cap_of(c, kind);
            const char *tgt = kind == MAZ_NATIVE_WASM ? "WebAssembly" :
                              kind == MAZ_NATIVE_PE ? "Windows PE" : "Linux ELF";
            if (st == CAP_UNSUPPORTED) {
                err_at(e->line, e->col, 1096,
                    "标准库 API '%s' 在 %s 目标上不支持 (%s 层); 替代方案: %s",
                    c->api, tgt, c->layer, c->alt);
                *bad = 1;
            } else if (st == CAP_NATIVE) {
                /* core 能力的原生实现走语言层入口 (语句/helper), C 接口名不是
                 * maz 语言层 API; 明确拒绝, 不让 nc_check 静默 E2001 回退 C。 */
                err_at(e->line, e->col, 1096,
                    "标准库能力 '%s' 在 %s 上经语言层入口原生支持, 但 C 接口名不是 maz 语言层 API; 替代方案: %s",
                    c->api, tgt, c->via);
                *bad = 1;
            }
            /* CAP_FALLBACK: 交给 E2001 明确写出构造与原因后再回退 C */
        }
        for (int i = 0; i < e->u.call.argc; i++)
            stdlib_cap_walk_expr(e->u.call.args[i], kind, bad);
        break;
    }
    case EXPR_BINARY:
        stdlib_cap_walk_expr(e->u.binary.left, kind, bad);
        stdlib_cap_walk_expr(e->u.binary.right, kind, bad); break;
    case EXPR_UNARY: stdlib_cap_walk_expr(e->u.unary.operand, kind, bad); break;
    case EXPR_INDEX:
        stdlib_cap_walk_expr(e->u.index.base, kind, bad);
        stdlib_cap_walk_expr(e->u.index.index, kind, bad); break;
    case EXPR_LEN: stdlib_cap_walk_expr(e->u.len.expr, kind, bad); break;
    case EXPR_DEREF: stdlib_cap_walk_expr(e->u.deref.ptr, kind, bad); break;
    case EXPR_FIELD: stdlib_cap_walk_expr(e->u.field.base, kind, bad); break;
    default: break;
    }
}
static int stdlib_cap_check_program(Stmt *prog, MazNativeKind kind) {
    int bad = 0;
    stdlib_cap_walk_stmt(prog, kind, &bad);
    return bad;
}


/* 直译后端编译入口: 解析源码 → 直接生成目标 */
static int compile_native_mode(const char *input, const char *output, MazNativeKind kind, int opt_level) {
    long size;
    char *src = read_file(input, &size);
    if (!src) {
        diag_summary(3001, "源文件 %s 打不开 (翻遍了抽屉也没有)", input);
        return 1;
    }
    arena_init(&g_arena); runtime_alias_reset();  /* P1: 每次编译重置外部运行时注册表 */
    g_atomic_sem_checked = 0;
    memset(&g_lex, 0, sizeof(g_lex));
    g_lex.src = src;
    g_lex.size = size;
    g_lex.line = 1; g_lex.col = 0;
    g_structs = NULL;              /* 每次编译重置 struct 表, 避免 GUI 多次调用残留 */
    precollect_struct_names(src);  /* 解析前识别自定义 struct 类型名 */
    Stmt *prog = parse_program();
    struct_collect(prog);
    if (g_error_count > 0) {
        diag_summary(1002, "解析阶段发现 %d 个错误, 先把语法扶正再谈别的", g_error_count);
        free(src);
        return 1;
    }
    /* M1S1: 语义分析 pass (后端无关, 生成前统一执行) */
    if (semantic_check_program(prog) != 0) {
        diag_summary(1045, "语义检查翻车 (%d 个错误), 详见上面的案发现场", g_error_count);
        free(src);
        return 1;
    }
    /* M2S9: 标准库能力矩阵检查 (只对直译路径按目标 kind 执行)。
     * 不支持项报 E1096 + 替代方案, error 级 → compile_c_mode 不回退, 不产产物。 */
    if (stdlib_cap_check_program(prog, kind) != 0) {
        diag_summary(1045, "标准库能力检查翻车 (%d 个错误), 详见上面的案发现场", g_error_count);
        free(src);
        return 1;
    }
    char nerr[512];
    int rc = maz_native_compile_program(prog, output, kind, opt_level, nerr, sizeof(nerr));
    if (rc == 0) {
        const char *kname = (kind == MAZ_NATIVE_WASM) ? "WebAssembly" :
                            (kind == MAZ_NATIVE_PE) ? "Windows PE" : "Linux ELF";
        printf("编译成功 [%s 直译后端]: %s -> %s\n", kname, input, output);
    } else if (nerr[0]) {
        diag_native(nerr);
    }
    free(src);
    return rc;
}

static int g_maz_force_c_backend = 0; /* GUI 备选模式: 强制走 C 工具链 */
static int g_target_wasm = 0;         /* 显式指定 WASM 目标, 输出名不必带 .wasm 后缀 */
static int g_target_wasi = 0;         /* M2S11: 标准 WASI 目标 (纯 preview1 import) */

/* 产物文件头校验兜底: 不看「编译成功」文案, 直接读魔数/架构字段。
 * 失败报 E1095 + 删除产物 + 非 0 退出, 绝不回退 C 掩盖。 */
static int maz_verify_output_header(const char *path, MazNativeKind kind) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        diag_summary(1095, "产物 %s 打不开, 没法核对文件头", path);
        return 0;
    }
    unsigned char h[64];
    size_t n = fread(h, 1, sizeof(h), f);
    int ok = 0;
    const char *want = maz_target_kind_name((MazTargetKind)kind);
    if (kind == MAZ_NATIVE_ELF) {
        /* ELF64 little-endian, e_machine = EM_X86_64 (62) */
        ok = (n >= 20 && h[0] == 0x7f && h[1] == 'E' && h[2] == 'L' && h[3] == 'F'
              && h[4] == 2 && h[5] == 1 && h[18] == 62 && h[19] == 0);
    } else if (kind == MAZ_NATIVE_WASM) {
        ok = (n >= 8 && h[0] == 0 && h[1] == 'a' && h[2] == 's' && h[3] == 'm'
              && h[4] == 1 && h[5] == 0 && h[6] == 0 && h[7] == 0);
    } else {
        /* PE32+: MZ -> e_lfanew -> "PE\0\0" + Machine == IMAGE_FILE_MACHINE_AMD64 */
        if (n >= 64 && h[0] == 'M' && h[1] == 'Z') {
            uint32_t off = (uint32_t)h[0x3c] | ((uint32_t)h[0x3d] << 8)
                         | ((uint32_t)h[0x3e] << 16) | ((uint32_t)h[0x3f] << 24);
            unsigned char ph[8];
            if (off + 8 < 0x100000 && fseek(f, (long)off, SEEK_SET) == 0
                && fread(ph, 1, 8, f) == 8)
                ok = (ph[0] == 'P' && ph[1] == 'E' && ph[2] == 0 && ph[3] == 0
                      && ph[4] == 0x64 && ph[5] == 0x86);
        }
    }
    fclose(f);
    if (!ok) {
        diag_summary(1095, "产物 %s 的文件头不是 %s, 拒绝把假成功交到用户手上", path, want);
        remove(path);
        return 0;
    }
    return 1;
}

static int compile_c_mode(const char *input, const char *output, int debug, int opt_level, Platform target) {
    /* ===== 主力路径: 直译后端 (零外部依赖) =====
     * 输出目标由 --target wasm 或输出名后缀 (.wasm/.exe) 决定, 均属输出约定;
     * 输入源码本身不规定后缀与魔数, 只看内容合不合乎 maz 语法。
     * 不支持的语言构造 → 自动回退到下方 C 工具链路径 (备选)。 */
    if (!g_freestanding && !g_maz_force_c_backend) {
        MazNativeKind nkind;
        const char *ndot = strrchr(output ? output : "", '.');
        if (g_target_wasm || (ndot && strcmp(ndot, ".wasm") == 0))
            nkind = MAZ_NATIVE_WASM;
        else if (target == PLATFORM_WINDOWS_X86_64 ||
                 (ndot && strcmp(ndot, ".exe") == 0))
            nkind = MAZ_NATIVE_PE;
        else
            nkind = MAZ_NATIVE_ELF;
        if (compile_native_mode(input, output, nkind, opt_level) == 0) {
            /* M1S3: 文案不算数, 直接核对产物头 (魔数 / e_machine / Machine)。 */
            if (!maz_verify_output_header(output, nkind)) return 1;
            return 0;
        }
        if (g_error_count > 0)
            return 1; /* 真报错 (作用域/解析错误), 不回退 — 案发现场已经定位 */
        if (nkind == MAZ_NATIVE_WASM)
            return 1; /* WASM 目标无 C 回退路径, 也不打"自动回退 C"的误导文案 */
        fprintf(stderr, "[mazc] 直译后端不支持这段代码, 自动回退到 C 工具链模式 (备选)\n");
    }
    long size;
    char *src = read_file(input, &size);
    if (!src) {
        diag_summary(3001, "源文件 %s 打不开 (翻遍了抽屉也没有)", input);
        return 1;
    }

    arena_init(&g_arena); runtime_alias_reset();  /* P1: 每次编译重置外部运行时注册表 */
    g_atomic_sem_checked = 0;
    memset(&g_lex, 0, sizeof(g_lex));
    g_lex.src = src;
    g_lex.size = size;
    g_lex.line = 1; g_lex.col = 0;
    g_structs = NULL;              /* 每次编译重置 struct 表, 避免 GUI 多次调用残留 */
    precollect_struct_names(src);  /* 解析前识别自定义 struct 类型名 */

    Stmt *prog = parse_program();
    struct_collect(prog);

    /* 生成 C 代码 */
    if (semantic_check_program(prog) != 0) {
        diag_summary(1045, "作用域检查翻车 (%d 个错误), 详见上面的案发现场", g_error_count);
        free(src);
        return 1;
    }
    char c_path[512];
    maz_temp_path(c_path, sizeof(c_path), "mazc", (int)maz_getpid(), ".c");
    FILE *c_file = fopen(c_path, "w");
    if (!c_file) {
        diag_summary(3002, "临时 C 文件 %s 创建失败 (磁盘: 你礼貌吗)", c_path);
        free(src);
        return 1;
    }

    c_gen_program(c_file, prog, input, opt_level);
    fclose(c_file);
    free(src);
    if (g_error_count > 0) {
        diag_summary(1045, "代码生成阶段翻车 (%d 个错误), 详见上面的案发现场", g_error_count);
        remove(c_path);
        return 1;
    }

    const char *out_name = output ? output : "a.out";

    /* 独立环境模式: 不链接运行时库 */
    if (g_freestanding) {
        char cmd[2048];
        char target_flag[256] = "";
        if (target != detect_host_platform())
            snprintf(target_flag, sizeof(target_flag), "--target=%s", platform_to_triple(target));
        char linker_opt[600] = "";
        if (g_linker_script[0])
            snprintf(linker_opt, sizeof(linker_opt), "-T %s", g_linker_script);
        char entry_opt[300] = "";
        if (g_entry_name[0])
            snprintf(entry_opt, sizeof(entry_opt), "-Wl,-e,%s", g_entry_name);
        snprintf(cmd, sizeof(cmd), MAZ_CC " %s %s %s %s %s -o %s -nostdlib -nostartfiles 2>&1",
                 c_path, target_flag, linker_opt, entry_opt,
                 debug ? "-g" : "", out_name);
        int rc = system(cmd);
        if (rc != 0) {
            diag_summary(4001, "C 工具链翻车 (freestanding), 零件没拼上");
            remove(c_path);
            return tool_fail_status(rc);
        }
        remove(c_path);
        printf("C 代码编译成功: %s -> %s (freestanding)\n", input, out_name);
        return 0;
    }

    /* 查找运行时库 */
    const char *runtime = find_runtime_lib();

    /* 交叉编译: 传递 --target=<triple> */
    char target_flag[256] = "";
    if (target != detect_host_platform())
        snprintf(target_flag, sizeof(target_flag), "--target=%s", platform_to_triple(target));

    /* 用 cc/gcc 编译 */
    char cmd[2048];
    if (runtime && is_static_lib(runtime)) {
        char libdir[512];
        maz_dirname(libdir, sizeof(libdir), runtime);
        /* 同时需要头文件路径 */
        char incdir[512];
        const char *hdr = find_runtime_header();
        if (hdr) maz_dirname(incdir, sizeof(incdir), hdr);
        else strcpy(incdir, ".");
        snprintf(cmd, sizeof(cmd), MAZ_CC " %s %s -I%s -L%s -lmaz %s -o %s -lm " MAZ_NET_LIBS " 2>&1",
                 c_path, target_flag, incdir, libdir,
                 debug ? "-g" : "", out_name);
    } else if (runtime) {
        char incdir[512];
        const char *hdr = find_runtime_header();
        if (hdr) maz_dirname(incdir, sizeof(incdir), hdr);
        else strcpy(incdir, ".");
        snprintf(cmd, sizeof(cmd), MAZ_CC " %s %s %s -I%s %s -o %s -lm " MAZ_NET_LIBS " 2>&1",
                 c_path, target_flag, runtime, incdir,
                 debug ? "-g" : "", out_name);
    } else {
        char incdir[512];
        const char *hdr = find_runtime_header();
        if (hdr) maz_dirname(incdir, sizeof(incdir), hdr);
        else strcpy(incdir, ".");
        snprintf(cmd, sizeof(cmd), MAZ_CC " %s %s %s -I%s -o %s -lm " MAZ_NET_LIBS " 2>&1",
                 c_path, target_flag, debug ? "-g" : "", incdir, out_name);
    }

    int rc = system(cmd);
    if (rc != 0) {
        diag_summary(4001, "C 工具链翻车, 零件没拼上");
        remove(c_path);
        return tool_fail_status(rc);
    }

    remove(c_path);
    printf("C 代码编译成功: %s -> %s\n", input, out_name);
    return 0;
}

/* 备选路径: 生成 C 代码再用宿主机 C 编译器编成 .o (不依赖 clang)。
 * 与 LLVM IR 路径语义等价, 供多文件链接在缺 clang 的环境使用。 */
static int compile_c_to_object(const char *input, const char *obj_path,
                               int debug, int opt_level) {
    if (g_freestanding) {
        diag_summary(4002, "freestanding 内核按设计走 LLVM IR 路径, "
                        "需要 clang 汇编 .ll (C 后端不生成内核入口/特权指令)");
        return 1;
    }
    long size;
    char *src = read_file(input, &size);
    if (!src) {
        diag_summary(3001, "源文件 %s 打不开 (翻遍了抽屉也没有)", input);
        return 1;
    }
    arena_init(&g_arena); runtime_alias_reset();  /* P1: 每次编译重置外部运行时注册表 */
    /* 二次解析 (IR 路径已 parse 过一次): 清空模块/别名表, 否则 use 别名重复报 E1055 */
    g_alias_count = 0; g_export_count = 0; g_module_count = 0;
    g_import_chain_depth = 0;
    memset(&g_lex, 0, sizeof(g_lex));
    g_lex.src = src; g_lex.size = size; g_lex.line = 1; g_lex.col = 0;
    g_structs = NULL;
    precollect_struct_names(src);
    g_atomic_sem_checked = 0;
    Stmt *prog = parse_program();
    struct_collect(prog);
    if (g_error_count > 0 || semantic_check_program(prog) != 0) {
        free(src);
        return 1;
    }
    char c_path[512];
    maz_temp_path(c_path, sizeof(c_path), "mazc", (int)maz_getpid(), "_obj.c");
    FILE *f = fopen(c_path, "w");
    if (!f) {
        diag_summary(3002, "临时 C 文件 %s 创建失败", c_path);
        free(src);
        return 1;
    }
    c_gen_program(f, prog, input, opt_level);
    fclose(f);
    free(src);
    if (g_error_count > 0) { remove(c_path); return 1; }
    const char *hdr = find_runtime_header();
    char incdir[512];
    if (hdr) maz_dirname(incdir, sizeof(incdir), hdr);
    else strcpy(incdir, ".");
    char cmd[1024];
    snprintf(cmd, sizeof(cmd), MAZ_CC " -c %s -I%s %s -o %s 2>&1",
             c_path, incdir, debug ? "-g" : "", obj_path);
    int rc = system(cmd);
    remove(c_path);
    if (rc != 0) {
        diag_summary(4002, "C 工具链编译 .o 失败 (clang 也不在, 两条路都没走通)");
        return tool_fail_status(rc);
    }
    return 0;
}

/* 编译单个 .txt 文件到 .ll 或 .o */
static int compile_file(const char *input, const char *output, int emit_ir, int debug, int opt_level, Platform target) {
    /* 安全检查 */
    if (!path_is_safe(input)) {
        diag_summary(3008, "输入路径不安全, 拒绝编译 '%s' (安全红线, 没得商量)", input);
        return 1;
    }
    long size;
    char *src = read_file(input, &size);
    if (!src) {
        diag_summary(3001, "源文件 %s 打不开 (翻遍了抽屉也没有)", input);
        return 1;
    }

    arena_init(&g_arena); runtime_alias_reset();  /* P1: 每次编译重置外部运行时注册表 */
    g_atomic_sem_checked = 0;
    memset(&g_lex, 0, sizeof(g_lex));
    g_lex.src = src;
    g_lex.size = size;
    g_lex.line = 1; g_lex.col = 0;
    g_structs = NULL;              /* 每次编译重置 struct 表, 避免 GUI 多次调用残留 */
    precollect_struct_names(src);  /* 解析前识别自定义 struct 类型名 */

    Stmt *prog = parse_program();
    struct_collect(prog);

    if (g_error_count > 0) {
        diag_summary(1002, "解析阶段发现 %d 个错误, 先把语法扶正再谈别的", g_error_count);
        free(src);
        return 1;
    }
    if (semantic_check_program(prog) != 0) {
        diag_summary(1045, "作用域检查翻车 (%d 个错误), 详见上面的案发现场", g_error_count);
        free(src);
        return 1;
    }

    /* 生成 IR */
    IRGen gen = {0};
    gen.debug = debug;
    gen.opt_level = opt_level;
    gen.try_error_bb = -1;  /* 没有活跃的 try/catch */
    gen.try_merge_bb = -1;
    dbg_init(&gen.dbg);

    /* 确定输出文件名 */
    char ll_path[512];
    if (emit_ir && output) {
        strncpy(ll_path, output, sizeof(ll_path) - 1);
        ll_path[sizeof(ll_path) - 1] = '\0';
    } else {
        maz_temp_path(ll_path, sizeof(ll_path), "mazc", (int)maz_getpid(), ".ll");
    }

    FILE *ll_file = fopen(ll_path, "w");
    if (!ll_file) {
        diag_summary(3003, "输出文件 %s 创建失败 (磁盘: 你礼貌吗)", ll_path);
        free(src);
        return 1;
    }
    gen.out = ll_file;

    ir_gen_program(&gen, prog, input, target);
    fclose(ll_file);
    free(src);
    if (g_error_count > 0) {
        diag_summary(1045, "IR 生成阶段翻车 (%d 个错误), 详见上面的案发现场", g_error_count);
        if (!emit_ir) remove(ll_path);
        free(gen.dbg.buf);
        return 1;
    }

    if (emit_ir) {
        printf("生成 LLVM IR: %s\n", ll_path);
        free(gen.dbg.buf);
        /* 释放字符串常量 */
        StrConst *c = gen.strs;
        while (c) { StrConst *n = c->next; free(c->content); free(c); c = n; }
        return 0;
    }

    /* 用 clang 编译 .ll 到 .o */
    char cmd[1024];
    /* 如果没有 -o，替换扩展名 */
    char obj_path[512];
    if (output) {
        strncpy(obj_path, output, sizeof(obj_path) - 1);
        obj_path[sizeof(obj_path) - 1] = '\0';
    } else {
        /* 从输入文件名生成 .o */
        strncpy(obj_path, input, sizeof(obj_path) - 1);
        obj_path[sizeof(obj_path) - 1] = '\0';
        char *dot = strrchr(obj_path, '.');
        if (dot) strcpy(dot, ".o");
        else strcat(obj_path, ".o");
    }

    /* 缺 clang 时降级: 生成 C 并用 MAZ_CC -c 编成 .o (纯源码 clone 也能多文件链接) */
    {
        char probe[256];
        snprintf(probe, sizeof(probe), MAZ_CLANG " --version > " MAZ_NULLDEV " 2>&1");
        if (system(probe) != 0) {
            remove(ll_path);
            return compile_c_to_object(input, obj_path, debug, opt_level);
        }
    }

    char opt_flag[16] = "";
    if (opt_level > 0) snprintf(opt_flag, sizeof(opt_flag), "-O%d", opt_level);
    /* 真正的交叉编译: 传递 --target=<triple> 给 clang */
    char target_flag[256] = "";
    if (target != detect_host_platform())
        snprintf(target_flag, sizeof(target_flag), "--target=%s", platform_to_triple(target));
    snprintf(cmd, sizeof(cmd), MAZ_CLANG " -c %s -o %s %s %s %s 2>&1",
             ll_path, obj_path,
             debug ? "-g" : "", opt_flag, target_flag);
    int rc = system(cmd);
    if (rc != 0) {
        diag_summary(4002, "clang 罢工了 (装个 clang, 或者体谅她用 C 模式)");
        remove(ll_path);
        free(gen.dbg.buf);
        return tool_fail_status(rc);
    }

    remove(ll_path);
    printf("编译成功: %s -> %s\n", input, obj_path);

    free(gen.dbg.buf);
    StrConst *c = gen.strs;
    while (c) { StrConst *n = c->next; free(c->content); free(c); c = n; }
    return 0;
}

/* 链接多个 .o 文件 */
static int link_files(char **files, int nfiles, const char *output, int debug, Platform target) {
    (void)debug;
    /* 安全检查: 拒绝包含 shell 危险字符的路径 */
    for (int i = 0; i < nfiles; i++) {
        if (!path_is_safe(files[i])) {
            diag_summary(3008, "文件路径不安全, 拒绝链接 '%s'", files[i]);
            return 1;
        }
    }
    if (output && !path_is_safe(output)) {
        diag_summary(3008, "输出路径不安全, 拒绝链接");
        return 1;
    }
    if (g_freestanding) {
        /* 独立环境模式: 直接链接，不依赖运行时库 */
        char cmd[4096];
        const char *cc = get_compiler(target);
        char target_flag[256] = "";
        if (target != detect_host_platform())
            snprintf(target_flag, sizeof(target_flag), "--target=%s", platform_to_triple(target));
        int pos = snprintf(cmd, sizeof(cmd), "%s %s", cc, target_flag);
        for (int i = 0; i < nfiles && pos < (int)sizeof(cmd) - 200; i++) {
            pos += snprintf(cmd + pos, sizeof(cmd) - pos, " %s", files[i]);
        }
        /* 链接器脚本 */
        if (g_linker_script[0]) {
            pos += snprintf(cmd + pos, sizeof(cmd) - pos, " -T %s", g_linker_script);
        }
        /* 入口点 */
        if (g_entry_name[0]) {
            pos += snprintf(cmd + pos, sizeof(cmd) - pos, " -Wl,-e,%s", g_entry_name);
        }
        pos += snprintf(cmd + pos, sizeof(cmd) - pos, " -o %s -nostdlib -nostartfiles 2>&1", output);
        int rc = system(cmd);
        if (rc != 0) {
            diag_summary(4003, "链接翻车, 几个零件拼不上 (八成是少了函数定义)");
            return tool_fail_status(rc);
        }
        printf("链接成功: %s (freestanding)\n", output);
        return 0;
    }

    const char *runtime = find_runtime_lib();
    if (!runtime) {
        diag_summary(3004, "运行时库走丢了 (libmaz.a / maz_runtime.c 二选一, 总得给一个)");
        return 1;
    }

    /* 构建链接命令 */
    char cmd[4096];
    const char *cc = get_compiler(target);
    /* 交叉编译: 链接时也传递 --target=<triple> */
    char target_flag[256] = "";
    if (target != detect_host_platform())
        snprintf(target_flag, sizeof(target_flag), "--target=%s", platform_to_triple(target));
    int pos = snprintf(cmd, sizeof(cmd), "%s %s", cc, target_flag);
    for (int i = 0; i < nfiles && pos < (int)sizeof(cmd) - 200; i++) {
        pos += snprintf(cmd + pos, sizeof(cmd) - pos, " %s", files[i]);
    }
    if (is_static_lib(runtime)) {
        /* 使用静态库: -L<dir> -lmaz */
        char libdir[512];
        maz_dirname(libdir, sizeof(libdir), runtime);
        pos += snprintf(cmd + pos, sizeof(cmd) - pos, " -L%s -lmaz -o %s -lm " MAZ_NET_LIBS " 2>&1",
                        libdir, output);
    } else {
        /* 使用源码: 直接编译链接 */
        pos += snprintf(cmd + pos, sizeof(cmd) - pos, " %s -o %s -lm " MAZ_NET_LIBS " 2>&1",
                        runtime, output);
    }
    int rc = system(cmd);
    if (rc != 0) {
        diag_summary(4003, "链接翻车, 几个零件拼不上 (八成是少了函数定义)");
        return tool_fail_status(rc);
    }
    printf("链接成功: %s\n", output);
    return 0;
}

/* ========== 主函数 ========== */

static void print_usage(const char *prog) {
    fprintf(stderr, "用法: %s [选项] 文件...\n", prog);
    fprintf(stderr, "选项:\n");
    fprintf(stderr, "  -o <文件>      指定输出文件\n");
    fprintf(stderr, "  -c             编译为目标文件 (.o)，不链接\n");
    fprintf(stderr, "  -S             仅生成 LLVM IR (.ll)\n");
    fprintf(stderr, "  -C             生成 C 代码作为后备 (使用 cc/gcc 编译)\n");
    fprintf(stderr, "  --emit-c-only  仅生成 C 源码 (.c), 不编译; GUI C 代码模式同源\n");
    fprintf(stderr, "  -g             生成调试信息\n");
    fprintf(stderr, "  -O<级别>       优化级别 (0-3, 默认 1 保守; -O2/-O3 激进但严格等价)\n");
    fprintf(stderr, "  --target <目标> 指定目标架构 (linux-x86_64 / windows-x86_64 / wasm32;\n");
    fprintf(stderr, "                   wasm32-wasi; 别名 linux / windows / wasm / wasi;\n");
    fprintf(stderr, "                   不支持的架构明确报 E1094)\n");
    fprintf(stderr, "  --force-c       强制走 C 工具链回退 (默认优先直译后端)\n");
    fprintf(stderr, "  --trust-me      信任程序员模式: 关闭全部编译期检查 (默认关闭)\n");
    fprintf(stderr, "  --allow-runtime 允许 set / let...run 调外部运行时 (默认关闭, 不复用 --trust-me)\n");
    fprintf(stderr, "  --freestanding  独立环境模式 (不链接运行时, 不生成 main)\n");
    fprintf(stderr, "  -e <函数名>     指定入口函数 (自动启用 freestanding)\n");
    fprintf(stderr, "  -T <脚本>       指定链接器脚本\n");
    fprintf(stderr, "  --multiboot     生成 Multiboot 头部 (GRUB 引导)\n");
    fprintf(stderr, "  --uefi          生成 UEFI 注释标记\n");
    fprintf(stderr, "  --with-kmalloc  内置 kmalloc/kfree 内存分配器\n");
    fprintf(stderr, "  --error-format <text|json> 诊断输出格式 (默认 text, CI/编辑器用 json)\n");
    fprintf(stderr, "  --list-error-codes  列出稳定 E 码表与文档条目\n");    fprintf(stderr, "  --list-stdlib       列出标准库能力矩阵 (core/std 三态与替代方案)\n");
    fprintf(stderr, "  --version      显示编译器版本\n");
    fprintf(stderr, "  -h, --help     显示本帮助\n");
    fprintf(stderr, "  --manifest <file> / --no-manifest / --show-manifest  项目清单 (M2S14)\n");
    fprintf(stderr, "  build [--locked] [--update-lock]  单命令构建 + 离线锁 maz.lock (M2S15)\n");
    fprintf(stderr, "\n诊断格式 (默认 text, 保留 maz 特色文案):\n");
    fprintf(stderr, "  编译器小姐[error][E1090][3:20]: 类型不匹配: 'x' 期望 int, 实际 txt\n");
    fprintf(stderr, "  [severity] 三值: error / warning / note (严谨性底线, 恒定输出)\n");
    fprintf(stderr, "  --error-format=json 时每行一个 JSON 对象, 字段:\n");
    fprintf(stderr, "  severity, code, line, col, message, title, doc\n");
    fprintf(stderr, "  E 码表见 docs/DIAGNOSTICS.md (或 --list-error-codes)\n");
    fprintf(stderr, "\n项目清单 (M2S14):\n");
    fprintf(stderr, "  --manifest <file>   指定 maz.toml (默认从当前目录向上查找)\n");
    fprintf(stderr, "  --no-manifest       忽略清单, 只用默认模块搜索路径\n");
    fprintf(stderr, "  --show-manifest     打印清单解析结果后退出\n");
    fprintf(stderr, "\n示例:\n");
    fprintf(stderr, "  %s -c hello.txt -o hello.o      # 编译为目标文件\n", prog);
    fprintf(stderr, "  %s -S hello.txt -o hello.ll     # 生成 LLVM IR\n", prog);
    fprintf(stderr, "  %s -C hello.txt -o hello        # 生成 C 代码并编译\n", prog);
    fprintf(stderr, "  %s a.txt b.txt -o program        # 编译并链接多个文件\n", prog);
    fprintf(stderr, "  %s -g -O2 hello.txt -o hello     # 带调试和优化编译\n", prog);
    fprintf(stderr, "  %s --target windows hello.txt   # 交叉编译到 Windows\n", prog);
    fprintf(stderr, "  %s --freestanding -e _start kernel.txt -T linker.ld -o kernel.elf\n", prog);
    fprintf(stderr, "  %s hello.anything -o hello      # 输入不限后缀与魔数, 只看 maz 语法\n", prog);
    fprintf(stderr, "  %s hello.txt --target wasm -o hello.bin  # 输出目标可显式指定, 不靠后缀\n", prog);
    fprintf(stderr, "  %s --freestanding -e _start examples/kernel.txt -o kernel.elf  # 编译迷你内核\n", prog);
}

/* ========== M2S14: 项目清单 maz.toml ==========
 * 极简 TOML 子集, 不引第三方解析库 (零依赖哲学):
 *   [package]  name = "demo" / version = "0.1.0" / entry = "main.mz"
 *   [modules]  paths = ["lib/", "vendor/"]   (也接受 root = "src")
 * 整行 # 注释、空行忽略; 语法错 E1097, 路径/语义错 E1098, 都带 [行:列]。
 * 清单路径按清单所在目录解析, 并自动补目录分隔符 (module_resolve_path
 * 用 "%s%s" 直接拼接, 缺尾部 '/' 会把目录名和模块名粘成一个文件名)。 */
static char *manifest_trim(char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\r') p++;
    char *e = p + strlen(p);
    while (e > p && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) *--e = '\0';
    return p;
}

static int manifest_quoted(const char *s, char *out, size_t cap) {
    size_t n = strlen(s);
    if (n < 2 || s[0] != '"' || s[n - 1] != '"') return 0;
    if (n - 2 >= cap) return 0;
    memcpy(out, s + 1, n - 2);
    out[n - 2] = '\0';
    return 1;
}

/* 拒绝 .. 段 (逃逸清单目录) / 控制字符 / 空串 / 过长路径 */
static int manifest_path_ok(const char *p) {
    size_t n = strlen(p);
    if (!n || n >= 400) return 0;
    const char *seg = p;
    for (const char *q = p;; q++) {
        if (*q == '/' || *q == MAZ_PATH_SEP || *q == '\0') {
            if (q - seg == 2 && seg[0] == '.' && seg[1] == '.') return 0;
            seg = q + 1;
            if (*q == '\0') break;
        }
        if ((unsigned char)*q < 0x20) return 0;
    }
    return 1;
}

static int manifest_add_path(const char *raw, int line, int col) {
    if (g_manifest_npaths >= MAX_MANIFEST_PATHS) {
        err_at(line, col, 1098, "清单搜索路径超过 %d 项, 编译器小姐的抽屉塞不下了",
               MAX_MANIFEST_PATHS);
        return 1;
    }
    if (!manifest_path_ok(raw)) {
        err_at(line, col, 1098, "清单搜索路径 '%s' 不安全或非法 (不许 .. 逃逸/控制字符/空路径)", raw);
        return 1;
    }
    char full[512], tmp[512];
    size_t n = strlen(raw);
    int need_sep = (raw[n - 1] != '/' && raw[n - 1] != MAZ_PATH_SEP);
    snprintf(tmp, sizeof(tmp), "%s%s", raw, need_sep ? "/" : "");
    if (tmp[0] == '/' || g_manifest_dir[0] == '\0')
        snprintf(full, sizeof(full), "%s", tmp);
    else
        snprintf(full, sizeof(full), "%s%s", g_manifest_dir, tmp);
    strcpy(g_manifest_paths[g_manifest_npaths++], full);
    return 0;
}

/* 解析 paths = ["a/", "b/"]: 返回 0 成功, 非 0 已发诊断 */
static int manifest_parse_paths(const char *v, int line, int col) {
    size_t n = strlen(v);
    if (n < 2 || v[0] != '[' || v[n - 1] != ']') {
        err_at(line, col, 1097, "paths 需要字符串数组, 如 paths = [\"lib/\"]");
        return 1;
    }
    char inner[1024];
    if (n - 2 >= sizeof(inner)) {
        err_at(line, col, 1098, "paths 数组过长, 编译器小姐拒绝展开");
        return 1;
    }
    memcpy(inner, v + 1, n - 2);
    inner[n - 2] = '\0';
    int bad = 0;
    char *p = inner;
    while (*p) {
        char *comma = strchr(p, ',');
        if (comma) *comma = '\0';
        char *item = manifest_trim(p);
        char val[512];
        if (!manifest_quoted(item, val, sizeof(val))) {
            err_at(line, col, 1097, "paths 数组元素必须是用双引号包住的字符串: '%s'", item);
            bad = 1;
        } else if (manifest_add_path(val, line, col)) {
            bad = 1;
        }
        if (!comma) break;
        p = comma + 1;
        if (!*manifest_trim(p)) { /* 尾逗号 */
            err_at(line, col, 1097, "paths 数组末尾多了个逗号, 编译器小姐强迫症犯了");
            bad = 1;
            break;
        }
    }
    return bad;
}

static int manifest_parse_file(const char *path) {
    long size;
    char *text = read_file(path, &size);
    if (!text) {
        err_at(1, 1, 1098, "项目清单 '%s' 打不开, 翻遍了抽屉也没有", path);
        return 1;
    }
    /* 清单所在目录 (带尾部分隔符), 供相对路径前缀使用 */
    g_manifest_dir[0] = '\0';
    const char *slash = NULL;
    for (const char *q = path; *q; q++)
        if (*q == '/' || *q == MAZ_PATH_SEP) slash = q;
    if (slash) {
        size_t d = (size_t)(slash - path) + 1;
        if (d < sizeof(g_manifest_dir)) {
            memcpy(g_manifest_dir, path, d);
            g_manifest_dir[d] = '\0';
        }
    }
    snprintf(g_manifest_file, sizeof(g_manifest_file), "%s", path);

    char *buf = (char *)malloc((size_t)size + 1);
    if (!buf) { free(text); return 1; }
    memcpy(buf, text, (size_t)size);
    buf[size] = '\0';
    free(text);

    int section = 0;  /* 0=未定 1=package 2=modules */
    int bad = 0, line = 0;
    char *cur = buf;
    while (*cur || line == 0) {
        char *nl = strchr(cur, '\n');
        if (nl) *nl = '\0';
        char *ln = manifest_trim(cur);
        line++;
        if (*ln && *ln != '#') {
            int col = 1;
            if (*ln == '[') {
                char *end = strrchr(ln, ']');
                if (!end || end[1] != '\0') {
                    err_at(line, col, 1097, "清单节名格式不对, 要写成 [package] / [modules] / [build]");
                    bad = 1;
                } else if (strncmp(ln, "[package]", 9) == 0 && end == ln + 8) {
                    section = 1;
                } else if (strncmp(ln, "[modules]", 9) == 0 && end == ln + 8) {
                    section = 2;
                } else if (strncmp(ln, "[build]", 7) == 0 && end == ln + 6) {
                    section = 3;
                } else {
                    err_at(line, col, 1097, "不认识的清单节 '%s', 只认 [package] / [modules] / [build]", ln);
                    bad = 1;
                    section = -1;  /* 无效节: 后续行不再连锁报「请先写节名」 */
                }
            } else if (section < 0) {
                /* 无效节内的行: 节名已报 E1097, 静默跳过避免连锁误报 */
            } else {
                char *eq = strchr(ln, '=');
                if (!eq || section == 0) {
                    err_at(line, col, 1097, "清单这行看不懂: '%s' (需要 键 = 值, 且先写节名)", ln);
                    bad = 1;
                } else {
                    *eq = '\0';
                    char *key = manifest_trim(ln);
                    char *val = manifest_trim(eq + 1);
                    char qv[512];
                    if (section == 1 && strcmp(key, "name") == 0) {
                        if (manifest_quoted(val, qv, sizeof(qv)))
                            snprintf(g_manifest_name, sizeof(g_manifest_name), "%s", qv);
                        else { err_at(line, col, 1097, "package.name 需要双引号字符串"); bad = 1; }
                    } else if (section == 1 && strcmp(key, "version") == 0) {
                        if (manifest_quoted(val, qv, sizeof(qv)))
                            snprintf(g_manifest_version, sizeof(g_manifest_version), "%s", qv);
                        else { err_at(line, col, 1097, "package.version 需要双引号字符串"); bad = 1; }
                    } else if (section == 1 && strcmp(key, "entry") == 0) {
                        if (manifest_quoted(val, qv, sizeof(qv)) && manifest_path_ok(qv))
                            snprintf(g_manifest_entry, sizeof(g_manifest_entry), "%s", qv);
                        else { err_at(line, col, 1098, "package.entry 路径不安全或格式不对"); bad = 1; }
                    } else if (section == 2 && strcmp(key, "paths") == 0) {
                        bad |= manifest_parse_paths(val, line, col);
                    } else if (section == 2 && strcmp(key, "root") == 0) {
                        if (manifest_quoted(val, qv, sizeof(qv)))
                            bad |= manifest_add_path(qv, line, col);
                        else { err_at(line, col, 1097, "modules.root 需要双引号字符串"); bad = 1; }
                    } else if (section == 3 && strcmp(key, "out") == 0) {
                        if (manifest_quoted(val, qv, sizeof(qv)) && manifest_path_ok(qv))
                            snprintf(g_build_out, sizeof(g_build_out), "%s", qv);
                        else { err_at(line, col, 1098, "build.out 路径不安全或格式不对"); bad = 1; }
                    } else if (section == 3 && strcmp(key, "target") == 0) {
                        if (manifest_quoted(val, qv, sizeof(qv)))
                            snprintf(g_build_target, sizeof(g_build_target), "%s", qv);
                        else { err_at(line, col, 1097, "build.target 需要双引号字符串"); bad = 1; }
                    } else if (section == 3 && strcmp(key, "opt") == 0) {
                        /* opt 允许不带引号的 0..3 数字, 也接受 "2" 形式 */
                        char ov[16];
                        int qok = manifest_quoted(val, ov, sizeof(ov));
                        const char *o = qok ? ov : val;
                        if (strlen(o) == 1 && o[0] >= '0' && o[0] <= '3')
                            snprintf(g_build_opt, sizeof(g_build_opt), "%s", o);
                        else { err_at(line, col, 1097, "build.opt 只认 0..3"); bad = 1; }
                    } else {
                        err_at(line, col, 1097, "清单里不认识的键 '%s', 编译器小姐查无此条", key);
                        bad = 1;
                    }
                }
            }
        }
        if (!nl) break;
        cur = nl + 1;
    }
    free(buf);
    return bad;
}

/* 从 start_dir (NULL = 当前目录) 向上最多 8 层找 maz.toml */
static int manifest_find_up(const char *start_dir, char *out, size_t cap) {
    char dir[512];
    if (start_dir && *start_dir) {
        size_t n = strlen(start_dir);
        snprintf(dir, sizeof(dir), "%s%s", start_dir,
                 (start_dir[n - 1] == '/' || start_dir[n - 1] == MAZ_PATH_SEP) ? "" : "/");
    } else {
        snprintf(dir, sizeof(dir), "./");
    }
    for (int up = 0; up < 8; up++) {
        snprintf(out, cap, "%s%s", dir, MANIFEST_NAME);
        long sz;
        char *t = read_file(out, &sz);
        if (t) { free(t); return 1; }
        size_t d = strlen(dir);
        if (d <= 1) break;
        /* 去掉尾部 '/', 再截到上一级 '/' 之后 */
        dir[d - 1] = '\0';
        char *last = NULL;
        for (char *q = dir; *q; q++)
            if (*q == '/' || *q == MAZ_PATH_SEP) last = q;
        if (!last) { dir[0] = '\0'; snprintf(out, cap, "%s", MANIFEST_NAME);
                     long s2; char *t2 = read_file(out, &s2);
                     if (t2) { free(t2); return 1; }
                     break; }
        last[1] = '\0';
    }
    return 0;
}

static int manifest_load_cli(const char *explicit_path, int no_manifest,
                             const char *first_input) {
    manifest_reset();
    if (no_manifest) return 0;
    char found[512];
    if (explicit_path) {
        /* 不带目录部分的路径按当前目录处理, 与自动发现的 "./maz.toml" 同形,
         * 保证 --manifest maz.toml 与自动发现得到完全一致的搜索路径表。 */
        const char *last_sep = NULL;
        for (const char *q = explicit_path; *q; q++)
            if (*q == '/' || *q == MAZ_PATH_SEP) last_sep = q;
        if (!last_sep)
            snprintf(found, sizeof(found), "./%s", explicit_path);
        else
            snprintf(found, sizeof(found), "%s", explicit_path);
        long sz;
        char *t = read_file(found, &sz);
        if (!t) {
            err_at(1, 1, 1098, "--manifest 指定的清单 '%s' 不存在, 编译器小姐找不到", found);
            return 1;
        }
        free(t);
    } else if (manifest_find_up(NULL, found, sizeof(found))) {
        /* 当前目录向上命中 */
    } else if (first_input) {
        char idir[512];
        const char *slash = NULL;
        for (const char *q = first_input; *q; q++)
            if (*q == '/' || *q == MAZ_PATH_SEP) slash = q;
        if (slash) {
            size_t d = (size_t)(slash - first_input) + 1;
            memcpy(idir, first_input, d); idir[d] = '\0';
            if (!manifest_find_up(idir, found, sizeof(found))) return 0;
        } else return 0;
    } else return 0;

    if (manifest_parse_file(found)) return 1;
    manifest_rebuild_paths();
    g_manifest_loaded = 1;
    return 0;
}

static void manifest_show(void) {
    if (!g_manifest_loaded) { printf("manifest: (none)\n"); return; }
    printf("manifest: file=%s name=%s version=%s entry=%s\n",
           g_manifest_file, g_manifest_name, g_manifest_version, g_manifest_entry);
    for (int i = 0; i < g_manifest_npaths; i++)
        printf("  path[%d]=%s\n", i, g_manifest_paths[i]);
    int n = 0;
    while (g_module_search_paths[n]) n++;
    printf("  search=%d paths (manifest first, then defaults)\n", n);
    printf("  build: out=%s target=%s opt=%s\n",
           g_build_out[0] ? g_build_out : "(default)",
           g_build_target[0] ? g_build_target : "(host)",
           g_build_opt[0] ? g_build_opt : "1");
}

/* ========== M2S15: 单命令 build + 离线可复现锁 maz.lock ==========
 * mazc build 读清单 → 构造与 CLI 完全同形的 argv → 走同一个 maz_cli_main
 * (S12 同源驱动), 因此语义检查 / 诊断 / target 校验 / 后端选择一字不差。
 * 多模块不靠外部链接器: import 经 [modules].paths 内联 AST, 直译后端仍零依赖。
 * 锁记录清单 + 入口 + 递归 import 到的每个模块文件的 size 与 FNV-1a 64 哈希,
 * 编译前校验、编译成功后生成; 全程只读本地文件, 不联网、不下载依赖。 */
static int maz_cli_main(int argc, char **argv);
static void maz_cli_reset_state(void);

#define MAX_LOCK_FILES 64
static char g_lock_files[MAX_LOCK_FILES][512];
static int g_lock_nfiles = 0;

static unsigned long long lock_hash(const unsigned char *p, size_t n) {
    unsigned long long h = 1469598103934665603ULL;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ULL; }
    return h;
}

/* 锁里的条目一律是「相对清单所在目录」的路径, 与 cwd 无关;
 * 读磁盘时再拼回 g_manifest_dir, 这样从别处 --manifest 指定项目也能复现。 */
static void lock_relativize(const char *path, char *out, size_t cap) {
    size_t d = strlen(g_manifest_dir);
    if (d && strncmp(path, g_manifest_dir, d) == 0)
        snprintf(out, cap, "%s", path + d);
    else if (strncmp(path, "./", 2) == 0)
        snprintf(out, cap, "%s", path + 2);
    else
        snprintf(out, cap, "%s", path);
}

static void lock_full(const char *rel, char *out, size_t cap) {
    if (rel[0] == '/' || !g_manifest_dir[0])
        snprintf(out, cap, "%s", rel);
    else
        snprintf(out, cap, "%s%s", g_manifest_dir, rel);
}

static int lock_add(const char *p) {
    char rel[512];
    lock_relativize(p, rel, sizeof(rel));
    for (int i = 0; i < g_lock_nfiles; i++)
        if (strcmp(g_lock_files[i], rel) == 0) return 0;
    if (g_lock_nfiles >= MAX_LOCK_FILES) return 1;
    snprintf(g_lock_files[g_lock_nfiles++], 512, "%s", rel);
    return 0;
}

/* 与 module_resolve_path 同序: 直接路径 → 每个搜索路径的 原样/.txt/.mz */
static int manifest_resolve_file(const char *rel, char *out, size_t cap) {
    long sz;
    char *t = read_file(rel, &sz);
    if (t) { free(t); snprintf(out, cap, "%s", rel); return 1; }
    for (int i = 0; g_module_search_paths[i]; i++) {
        char full[512];
        const char *suf[3] = {"", ".txt", ".mz"};
        for (int k = 0; k < 3; k++) {
            snprintf(full, sizeof(full), "%s%s%s", g_module_search_paths[i], rel, suf[k]);
            t = read_file(full, &sz);
            if (t) { free(t); snprintf(out, cap, "%s", full); return 1; }
        }
    }
    return 0;
}

/* 把清单相对路径展开成相对 cwd 的路径 (与 g_manifest_dir 拼接) */
static void manifest_abs(const char *rel, char *out, size_t cap) {
    if (rel[0] == '/' || g_manifest_dir[0] == '\0')
        snprintf(out, cap, "%s", rel);
    else
        snprintf(out, cap, "%s%s", g_manifest_dir, rel);
}

/* 递归扫描源码里的 import "xxx", 收集实际解析到的文件路径 */
static int lock_collect_from(const char *path, int depth) {
    if (depth > 8) return 0;
    long sz;
    char *src = read_file(path, &sz);
    if (!src) return 0;
    char *p = src;
    while ((p = strstr(p, "import")) != NULL) {
        char *q = p + 6;
        while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') q++;
        if (*q == '"') {
            char rel[512];
            char *e = strchr(q + 1, '"');
            if (e && (size_t)(e - q - 1) < sizeof(rel)) {
                memcpy(rel, q + 1, (size_t)(e - q - 1));
                rel[e - q - 1] = '\0';
                char full[512];
                if (manifest_resolve_file(rel, full, sizeof(full))) {
                    int was = g_lock_nfiles;
                    if (lock_add(full)) {
                        free(src);
                        err_at(1, 1, 1098, "锁文件条目超过 %d 项, 先把模块拆一拆", MAX_LOCK_FILES);
                        return 1;
                    }
                    if (g_lock_nfiles != was && lock_collect_from(full, depth + 1)) {
                        free(src); return 1;
                    }
                }
                p = e + 1;
                continue;
            }
        }
        p = q > p ? q : p + 6;
    }
    free(src);
    return 0;
}

static int lock_collect(char *lockpath, size_t cap) {
    g_lock_nfiles = 0;
    if (lock_add(g_manifest_file)) return 1;
    char entry[512];
    manifest_abs(g_manifest_entry, entry, sizeof(entry));
    if (lock_add(entry)) return 1;
    lock_full("maz.lock", lockpath, cap);
    return lock_collect_from(entry, 0);
}

static int lock_read_hash(const char *path, long *size, unsigned long long *hash) {
    long sz;
    char *buf = read_file(path, &sz);
    if (!buf) return 0;
    *size = sz;
    *hash = lock_hash((const unsigned char *)buf, (size_t)sz);
    free(buf);
    return 1;
}

/* 返回 0 = 一致, 1 = 不一致/损坏 (已发 E1098 诊断) */
static int lock_check(const char *lockpath) {
    long sz;
    char *text = read_file(lockpath, &sz);
    if (!text) {
        err_at(1, 1, 1098, "锁文件 '%s' 不存在, 用 --update-lock 生成, 或去掉 --locked", lockpath);
        return 1;
    }
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { free(text); return 1; }
    memcpy(buf, text, (size_t)sz); buf[sz] = '\0'; free(text);

    int seen = 0, bad = 0;
    char *cur = buf;
    while (*cur) {
        char *nl = strchr(cur, '\n');
        if (nl) *nl = '\0';
        char *ln = manifest_trim(cur);
        if (strncmp(ln, "file ", 5) == 0) {
            char path[512], hs[64];
            long fsz = -1;
            unsigned long long hh = 0;
            if (sscanf(ln + 5, "%511s %ld %63s", path, &fsz, hs) == 3) {
                seen++;
                int found = 0;
                for (int i = 0; i < g_lock_nfiles; i++)
                    if (strcmp(g_lock_files[i], path) == 0) found = 1;
                long real_sz; unsigned long long real_h;
                char full[512]; lock_full(path, full, sizeof(full));
                if (!found || !lock_read_hash(full, &real_sz, &real_h)
                    || real_sz != fsz || strtoull(hs, NULL, 16) != real_h) {
                    err_at(1, 1, 1098, "锁文件与磁盘不一致: '%s' (内容变了或不在清单里), 用 --update-lock 刷新", path);
                    bad = 1;
                }
            } else {
                err_at(1, 1, 1098, "锁文件有一行看不懂: '%s', 编译器小姐拒绝猜", ln);
                bad = 1;
            }
        } else if (strncmp(ln, "compiler ", 9) == 0 && strcmp(ln + 9, MAZC_VERSION) != 0) {
            err_at(1, 1, 1098, "锁文件记录的编译器版本是 %s, 当前 %s, 用 --update-lock 刷新", ln + 9, MAZC_VERSION);
            bad = 1;
        }
        if (!nl) break;
        cur = nl + 1;
    }
    free(buf);
    if (seen != g_lock_nfiles) {
        err_at(1, 1, 1098, "锁文件有 %d 个条目, 项目实际需要 %d 个 (模块增删?), 用 --update-lock 刷新",
               seen, g_lock_nfiles);
        bad = 1;
    }
    return bad;
}

static int lock_write(const char *lockpath) {
    FILE *f = fopen(lockpath, "w");
    if (!f) {
        err_at(1, 1, 1098, "锁文件 '%s' 写不开, 检查目录权限", lockpath);
        return 1;
    }
    fprintf(f, "# maz.lock — 离线可复现锁, 由 mazc build 生成; 请勿手改\n");
    fprintf(f, "maz-lock 1\ncompiler %s\nmanifest maz.toml\nentry %s\ntarget %s\nopt %s\n",
            MAZC_VERSION, g_manifest_entry,
            g_build_target[0] ? g_build_target : "(host)", g_build_opt[0] ? g_build_opt : "1");
    for (int i = 0; i < g_lock_nfiles; i++) {
        long sz; unsigned long long hh;
        char full[512]; lock_full(g_lock_files[i], full, sizeof(full));
        if (!lock_read_hash(full, &sz, &hh)) {
            fclose(f);
            err_at(1, 1, 1098, "锁文件要登记 '%s', 但这文件读不出来", g_lock_files[i]);
            return 1;
        }
        fprintf(f, "file %s %ld %016llx\n", g_lock_files[i], sz, hh);
    }
    fclose(f);
    return 0;
}

static int maz_build_command(int argc, char **argv) {
    int locked = 0, update_lock = 0, no_manifest = 0;
    const char *explicit_manifest = NULL;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--locked") == 0) locked = 1;
        else if (strcmp(argv[i], "--update-lock") == 0) update_lock = 1;
        else if (strcmp(argv[i], "--no-manifest") == 0) no_manifest = 1;
        else if (strcmp(argv[i], "--manifest") == 0 && i + 1 < argc) explicit_manifest = argv[++i];
        else {
            err_at(1, 1, 1097, "build 不认识 '%s' (只认 --locked / --update-lock / --manifest / --no-manifest)", argv[i]);
            return 1;
        }
    }
    if (manifest_load_cli(explicit_manifest, no_manifest, NULL)) return 1;
    if (!g_manifest_loaded) {
        err_at(1, 1, 1098, "mazc build 需要 maz.toml (当前目录向上最多 8 层没找到)");
        return 1;
    }
    if (!g_manifest_entry[0]) {
        err_at(1, 1, 1098, "mazc build 需要 [package].entry 指定入口");
        return 1;
    }

    char lockpath[512];
    if (lock_collect(lockpath, sizeof(lockpath))) return 1;
    long lsz; char *probe = read_file(lockpath, &lsz);
    int has_lock = probe != NULL;
    free(probe);
    if (has_lock && !update_lock && lock_check(lockpath)) return 1;
    if (locked && !has_lock) {
        err_at(1, 1, 1098, "--locked 要求锁文件存在: '%s' 不在, 先跑 mazc build --update-lock", lockpath);
        return 1;
    }

    /* 构造与 CLI 完全同形的 argv, 走同一个 maz_cli_main。
     * 所有字符串先复制到本函数栈上: 下面的 maz_cli_reset_state() 会
     * manifest_reset() 清空 g_manifest_file / g_build_* 等全局缓冲,
     * 若直接让 argv 指向它们, reset 后全变成空串 (S15 实测踩过)。 */
    char mf[512], tgt[64], optbuf[8], entry[512], out[512];
    int have_out = g_build_out[0] != 0, have_opt = g_build_opt[0] != 0;
    snprintf(mf, sizeof(mf), "%s", g_manifest_file);
    snprintf(tgt, sizeof(tgt), "%s", g_build_target);
    snprintf(optbuf, sizeof(optbuf), "-O%s", g_build_opt[0] ? g_build_opt : "1");
    manifest_abs(g_manifest_entry, entry, sizeof(entry));
    if (g_build_out[0]) manifest_abs(g_build_out, out, sizeof(out));

    maz_cli_reset_state();   /* 长驻进程 (GUI) 里 build 与普通编译同样不残留状态 */

    char *nargv[24];
    int n = 0;
    nargv[n++] = argv[0];
    nargv[n++] = (char *)"--manifest";
    nargv[n++] = mf;
    if (have_out) { nargv[n++] = (char *)"-o"; nargv[n++] = out; }
    if (tgt[0]) { nargv[n++] = (char *)"--target"; nargv[n++] = tgt; }
    if (have_opt) nargv[n++] = optbuf;
    nargv[n++] = entry;
    nargv[n] = NULL;
    int rc = maz_cli_main(n, nargv);
    if (rc == 0 && (update_lock || !has_lock)) rc = lock_write(lockpath);
    return rc;
}

/* M2S12: maz_emit_c_source 定义在下方 (GUI 兼容接口区), 但 --emit-c-only
 * 在 maz_cli_main 内调用它。C99 隐式声明在 gcc 只是 warning, clang 16+
 * 直接 error (ubuntu-latest 预装 clang, test_kernel.py 的 HOST_CC 也优先选它),
 * 所以必须显式前置声明, 否则 CI 上编译器本体直接编不过。 */
int maz_emit_c_source(const char *input_path, const char *output_path, int opt_level);

/* M2S12: CLI 与 GUI 共用的唯一驱动。GUI 编 mazc.c 时带 -DMAZC_AS_LIBRARY
 * 去掉入口 main, 但保留本函数, 由 mazc_gui_run_cli 原样调用同一套选项解析、
 * 语义检查、目标分派、后端选择与诊断输出 —— 不再有两套能力边界。 */
static int maz_cli_main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "build") == 0)
        return maz_build_command(argc, argv);
    const char *output = NULL;
    int compile_only = 0;
    int emit_ir = 0;
    int emit_c = 0;
    int emit_c_only = 0;   /* M2S12: 仅生成 C 源码, 不编译 (GUI "C 代码(.c)" 模式同源) */
    int debug = 0;
    int opt_level = 1;  /* 默认开启基本优化 */
    const char *target_str = NULL;
    const char *target_raw = NULL;
    const char *manifest_opt = NULL;   /* M2S14: 显式清单路径 */
    int no_manifest = 0, show_manifest = 0;

    char *input_files[64];
    int n_inputs = 0;

    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '-') {
            if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
                output = argv[++i];
            } else if (strcmp(argv[i], "-c") == 0) {
                compile_only = 1;
            } else if (strcmp(argv[i], "-S") == 0) {
                emit_ir = 1;
            } else if (strcmp(argv[i], "-C") == 0) {
                emit_c = 1;
            } else if (strcmp(argv[i], "-g") == 0) {
                debug = 1;
            } else if (strcmp(argv[i], "-Ofast") == 0) {
                opt_level = 3; /* 激进档: 严格等价, 不放宽浮点以保三路径一致 */
            } else if (strncmp(argv[i], "-O", 2) == 0) {
                opt_level = argv[i][2] - '0';
                if (opt_level < 0 || opt_level > 3) opt_level = 1;
            } else if (strcmp(argv[i], "--target") == 0 && i + 1 < argc) {
                target_str = argv[++i];
                target_raw = target_str;
                if (strcmp(target_str, "wasm") == 0 || strcmp(target_str, "wasm32") == 0 ||
                    strcmp(target_str, "wasm32-wasi") == 0 || strcmp(target_str, "wasi") == 0) {
                    g_target_wasm = 1;
                    target_str = NULL; /* WASM 不是 C 工具链宿主平台, 不向下传 --target */
                }
            } else if (strcmp(argv[i], "--manifest") == 0 && i + 1 < argc) {
                manifest_opt = argv[++i];
            } else if (strcmp(argv[i], "--no-manifest") == 0) {
                no_manifest = 1;
            } else if (strcmp(argv[i], "--show-manifest") == 0) {
                show_manifest = 1;
            } else if (strcmp(argv[i], "--emit-c-only") == 0) {
                emit_c_only = 1;
            } else if (strcmp(argv[i], "--force-c") == 0) {
                g_maz_force_c_backend = 1;
            } else if (strcmp(argv[i], "--trust-me") == 0 || strcmp(argv[i], "--unchecked") == 0) {
                g_maz_trust_programmer = 1;
            } else if (strcmp(argv[i], "--allow-runtime") == 0) {
                g_allow_runtime = 1;
            } else if (strcmp(argv[i], "--freestanding") == 0 || strcmp(argv[i], "-ffreestanding") == 0) {
                g_freestanding = 1;
            } else if (strcmp(argv[i], "-e") == 0 && i + 1 < argc) {
                strncpy(g_entry_name, argv[++i], sizeof(g_entry_name) - 1);
                if (!g_freestanding) g_freestanding = 1;
            } else if (strcmp(argv[i], "-T") == 0 && i + 1 < argc) {
                strncpy(g_linker_script, argv[++i], sizeof(g_linker_script) - 1);
            } else if (strcmp(argv[i], "--multiboot") == 0) {
                g_multiboot = 1;
            } else if (strcmp(argv[i], "--uefi") == 0) {
                g_uefi = 1;
            } else if (strcmp(argv[i], "--with-kmalloc") == 0) {
                g_with_kmalloc = 1;
            } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
                print_usage(argv[0]);
                return 0;
            } else if (strcmp(argv[i], "--version") == 0 || strcmp(argv[i], "-V") == 0) {
                printf("mazc %s\n", MAZC_VERSION);
                return 0;
            } else if (strcmp(argv[i], "--list-error-codes") == 0) {
                diag_list_ecodes();
                return 0;
            } else if (strcmp(argv[i], "--list-stdlib") == 0) {
                diag_list_stdlib();
                return 0;
            } else if (strncmp(argv[i], "--error-format=", 15) == 0) {
                const char *v = argv[i] + 15;
                if (strcmp(v, "text") == 0) g_diag_json = 0;
                else if (strcmp(v, "json") == 0) g_diag_json = 1;
                else {
                    diag_summary(3007, "未知 --error-format 取值 '%s' (可选 text/json)", v);
                    return 1;
                }
            } else if (strcmp(argv[i], "--error-format") == 0 && i + 1 < argc) {
                const char *v = argv[++i];
                if (strcmp(v, "text") == 0) g_diag_json = 0;
                else if (strcmp(v, "json") == 0) g_diag_json = 1;
                else {
                    diag_summary(3007, "未知 --error-format 取值 '%s' (可选 text/json)", v);
                    return 1;
                }
            } else {
                diag_summary(3007, "没见过这个选项: %s (手滑打错了? 用 -h 查户口)", argv[i]);
                print_usage(argv[0]);
                return 1;
            }
        } else {
            if (n_inputs < 64) {
                input_files[n_inputs++] = argv[i];
            }
        }
    }

    /* M2S14: 清单发现/解析在任何编译路径之前, CLI 与 GUI 走同一入口。
     * 找不到清单时保持默认搜索路径, 与旧行为逐字兼容。 */
    if (manifest_load_cli(manifest_opt, no_manifest,
                          n_inputs ? input_files[0] : NULL)) return 1;
    if (show_manifest) { manifest_show(); return 0; }

    Platform target = parse_target(target_str);

    /* M1S3: 所有 CLI 模式 (直译 / C / LLVM IR / OBJ / 链接) 的唯一目标校验点。
     * 不支持的架构、宿主架构不符、显式 target 与输出后缀冲突, 一律 E1094 早退,
     * 绝不落到「编译成功 [Linux ELF 直译后端]」却给一个 e_machine=62 的产物。 */
    {
        MazTargetKind tk;
        const char *canon = NULL;
        if (!maz_target_resolve(target_raw, output, &tk, &canon)) return 1;
        (void)tk;
        g_target_wasi = (canon && strcmp(canon, "wasm32-wasi") == 0);
        g_nw_wasi_mode = g_target_wasi;
    }

    /* WASM 是沙箱字节码, 没有端口 I/O / 控制寄存器 / cli·hlt 等特权指令;
     * freestanding 内核走宿主 x86-64 ELF 路径, 不能把 ELF 改名成 .wasm 糊弄人 */
    const char *odot = output ? strrchr(output, '.') : NULL;
    if (g_freestanding && (g_target_wasm || (odot && strcmp(odot, ".wasm") == 0))) {
        diag_summary(3010, "WASM 沙箱装不下 freestanding 内核 (端口 I/O / CR0 / cli·hlt 无对应指令), "
                        "不会把 x86-64 ELF 伪装成 .wasm");
        return 1;
    }

    if (n_inputs == 0) {
        print_usage(argv[0]);
        return 1;
    }

    /* 确定文件类型: 只看内容, 不限后缀与魔数。
     * 只有内容确实是目标文件/归档的才走链接路径, 其余一律视为 maz 源码。 */
    int has_src = 0, has_obj = 0;
    for (int i = 0; i < n_inputs; i++) {
        if (input_is_object(input_files[i])) has_obj = 1;
        else has_src = 1;
    }

    if (emit_c_only) {
        /* M2S12: 与 GUI 的 "C 代码(.c)" 模式共用同一导出函数 */
        if (n_inputs != 1) {
            diag_summary(3006, "--emit-c-only 模式一次只能吃一个文件");
            return 1;
        }
        char *out = (char*)output;
        if (!out) {
            size_t len = strlen(input_files[0]);
            out = (char*)malloc(len + 4);
            strcpy(out, input_files[0]);
            char *base = out;
            for (char *q = out; *q; q++)
                if (*q == '/' || *q == MAZ_PATH_SEP) base = q + 1;
            char *dot = strrchr(base, '.');
            if (dot) strcpy(dot, ".c"); else strcat(out, ".c");
        }
        return maz_emit_c_source(input_files[0], out, opt_level);
    }

    if (emit_ir) {
        /* -S: 生成 LLVM IR */
        if (n_inputs != 1) {
            diag_summary(3006, "-S 模式一次只能吃一个文件");
            return 1;
        }
        char *out = (char*)output;
        if (!out) {
            size_t len = strlen(input_files[0]);
            out = (char*)malloc(len + 4); /* 无后缀时追加 ".ll" 需要额外空间 */
            strcpy(out, input_files[0]);
            char *base = out;
            for (char *p = out; *p; p++)
                if (*p == '/' || *p == MAZ_PATH_SEP) base = p + 1;
            char *dot = strrchr(base, '.');
            if (dot) strcpy(dot, ".ll");
            else strcat(out, ".ll");
        }
        return compile_file(input_files[0], out, 1, debug, opt_level, target);
    }

    if (emit_c) {
        /* -C: 生成 C 代码并编译 */
        if (n_inputs != 1) {
            diag_summary(3006, "-C 模式一次只能吃一个文件");
            return 1;
        }
        const char *out = output ? output : "a.out";
        return compile_c_mode(input_files[0], out, debug, opt_level, target);
    }

    if (compile_only) {
        /* -c: 编译为目标文件 */
        if (n_inputs != 1) {
            diag_summary(3006, "-c 模式一次只能吃一个文件");
            return 1;
        }
        return compile_file(input_files[0], output, 0, debug, opt_level, target);
    }

    if (has_src) {
        /* 单源码文件且非 freestanding: 优先走主力直译后端 (ELF/PE/WASM, 零 clang 依赖)。
         * freestanding 内核按设计走 LLVM IR 路径 (依赖 clang); 多文件混合源码 + .o
         * 链接也走 IR → .o, 但缺 clang 时自动降级为 C → .o。 */
        if (n_inputs == 1 && !g_freestanding && !has_obj) {
            const char *out = output ? output : "a.out";
            return compile_c_mode(input_files[0], out, debug, opt_level, target);
        }
        /* 有源码文件: 编译源码并链接 (支持混合源码 + .o) */
        char *obj_files[64];
        int n_objs = 0;
        for (int i = 0; i < n_inputs; i++) {
            int is_obj = input_is_object(input_files[i]);
            if (is_obj) {
                /* 已有目标文件直接加入链接列表 */
                obj_files[n_objs++] = input_files[i];
            } else {
                /* 编译源码为 .o */
                char obj_path[512];
                maz_temp_path(obj_path, sizeof(obj_path), "mazc", (int)maz_getpid(), "_obj.o");
                int rc = compile_file(input_files[i], obj_path, 0, debug, opt_level, target);
                if (rc != 0) {
                    for (int j = 0; j < n_objs; j++)
                        if (maz_is_own_temp(obj_files[j])) { remove(obj_files[j]); free(obj_files[j]); }
                    return rc;
                }
                obj_files[n_objs++] = strdup(obj_path);
            }
        }
        const char *out = output ? output : "a.out";
        int rc = link_files(obj_files, n_objs, out, debug, target);
        for (int i = 0; i < n_objs; i++)
            if (maz_is_own_temp(obj_files[i])) { remove(obj_files[i]); free(obj_files[i]); }
        return rc;
    }

    if (has_obj) {
        /* 仅链接 .o 文件 */
        const char *out = output ? output : "a.out";
        return link_files(input_files, n_inputs, out, debug, target);
    }

    diag_summary(3005, "这个输入文件类型编译器小姐没见过");
    return 1;
}
#ifndef MAZC_AS_LIBRARY
int main(int argc, char **argv) { return maz_cli_main(argc, argv); }
#endif /* MAZC_AS_LIBRARY */

/* ========== GUI 公开接口 ========== */
static void gui_capture_start(void);
static char* gui_capture_stop(void);
/* 以下函数为非 static，供 mazc_gui 调用 */

static char *g_gui_output = NULL;
static size_t g_gui_output_len = 0;
static FILE *g_gui_out_file = NULL;
static FILE *g_gui_err_file = NULL;
static int g_gui_out_pipe[2] = {-1, -1};
static int g_gui_err_pipe[2] = {-1, -1};
static int g_gui_saved_stdout = -1;
static int g_gui_saved_stderr = -1;

/* M2S12: 每次 GUI 编译前把跨调用残留的全局状态清干净。
 * CLI 每次都是新进程, 天然干净; GUI 是长驻进程, 不重置就会出现
 * "上次勾了 --allow-runtime, 这次没勾却仍生效" 这类隐性差异。 */
static void maz_cli_reset_state(void) {
    g_error_count = 0;
    g_last_tok_col = 1;
    g_diag_json = 0; g_diag_warnings = 0;
    g_maz_trust_programmer = 0;
    g_freestanding = 0;
    g_entry_name[0] = '\0';
    g_linker_script[0] = '\0';
    g_target_arch = 0;
    g_multiboot = 0; g_uefi = 0; g_with_kmalloc = 0;
    g_last_module_size = 0;
    g_export_count = 0; g_module_count = 0; g_alias_count = 0;
    g_allow_runtime = 0; g_runtime_alias_count = 0;
    g_parse_cur_func = NULL; g_c_cur_func = NULL;
    g_import_chain_depth = 0;
    g_borrow_count = 0;
    g_sem_ndecls = 0;
    g_atomic_sem_checked = 0;
    g_maz_force_c_backend = 0;
    g_target_wasm = 0; g_target_wasi = 0;
    g_nw_wasi_mode = 0;
    manifest_reset();  /* M2S14: 清单/搜索路径状态不跨 GUI 调用残留 */
    g_nw_hbase = NW_IMPORTS;
    g_structs = NULL;
    arena_init(&g_arena);
    runtime_alias_reset();
}

/* M2S12 统一入口: GUI 构造与 CLI 完全同形的 argv, 走同一个 maz_cli_main。
 * 返回 CLI 的退出码; 捕获的 stdout+stderr 由 mazc_gui_get_output 取。 */
int mazc_gui_run_cli(int argc, const char *const *argv) {
    gui_capture_start();
    maz_cli_reset_state();
    int rc = maz_cli_main(argc, (char **)argv);
    gui_capture_stop();
    return rc;
}

/* 开始捕获编译输出 */
static void gui_capture_start(void) {
    free(g_gui_output);
    g_gui_output = NULL;
    g_gui_output_len = 0;

    if (pipe(g_gui_out_pipe) != 0 || pipe(g_gui_err_pipe) != 0) return;

    g_gui_saved_stdout = dup(STDOUT_FILENO);
    g_gui_saved_stderr = dup(STDERR_FILENO);

    dup2(g_gui_out_pipe[1], STDOUT_FILENO);
    dup2(g_gui_err_pipe[1], STDERR_FILENO);
    close(g_gui_out_pipe[1]);
    close(g_gui_err_pipe[1]);
}

/* 停止捕获，返回捕获的输出字符串 */
static char* gui_capture_stop(void) {
    fflush(stdout);
    fflush(stderr);

    if (g_gui_saved_stdout >= 0) {
        dup2(g_gui_saved_stdout, STDOUT_FILENO);
        close(g_gui_saved_stdout);
        g_gui_saved_stdout = -1;
    }
    if (g_gui_saved_stderr >= 0) {
        dup2(g_gui_saved_stderr, STDERR_FILENO);
        close(g_gui_saved_stderr);
        g_gui_saved_stderr = -1;
    }

    /* 读取捕获的输出 */
    size_t cap = 4096;
    char *buf = (char*)malloc(cap);
    size_t total = 0;

    if (g_gui_out_pipe[0] >= 0) {
        char tmp[1024];
        ssize_t n;
        while ((n = read(g_gui_out_pipe[0], tmp, sizeof(tmp))) > 0) {
            if (total + n >= cap) {
                cap = (total + n) * 2;
                buf = (char*)realloc(buf, cap);
            }
            memcpy(buf + total, tmp, n);
            total += n;
        }
        close(g_gui_out_pipe[0]);
        g_gui_out_pipe[0] = -1;
    }

    if (g_gui_err_pipe[0] >= 0) {
        char tmp[1024];
        ssize_t n;
        while ((n = read(g_gui_err_pipe[0], tmp, sizeof(tmp))) > 0) {
            if (total + n >= cap) {
                cap = (total + n) * 2;
                buf = (char*)realloc(buf, cap);
            }
            memcpy(buf + total, tmp, n);
            total += n;
        }
        close(g_gui_err_pipe[0]);
        g_gui_err_pipe[0] = -1;
    }

    buf[total] = '\0';
    g_gui_output = buf;
    g_gui_output_len = total;
    return buf;
}

/* 获取上次编译的输出 */
const char* mazc_gui_get_output(void) {
    return g_gui_output ? g_gui_output : "";
}

/* 释放输出缓冲区 */
void mazc_gui_free_output(void) {
    free(g_gui_output);
    g_gui_output = NULL;
    g_gui_output_len = 0;
}

/* 以下四个旧接口保留作兼容, 但一律委托到 mazc_gui_run_cli,
 * 不再各自调 compile_file / compile_c_mode 绕过 CLI 的选项与目标校验。 */
static int gui_run_argv(const char *flag, const char *input_path,
                        const char *output_path, int debug, int opt_level,
                        const char *target_str) {
    char obuf[32];
    snprintf(obuf, sizeof(obuf), "-O%d", opt_level);
    const char *av[16]; int n = 0;
    av[n++] = "mazc";
    if (flag) av[n++] = flag;
    if (debug) av[n++] = "-g";
    av[n++] = obuf;
    if (target_str && *target_str && strcmp(target_str, "c") != 0) {
        av[n++] = "--target"; av[n++] = target_str;
    }
    if (target_str && strcmp(target_str, "c") == 0) av[n++] = "--force-c";
    av[n++] = input_path;
    av[n++] = "-o"; av[n++] = output_path;
    return mazc_gui_run_cli(n, av);
}

int mazc_gui_compile_to_ir(const char *input_path, const char *output_path,
                           int debug, int opt_level, const char *target_str) {
    return gui_run_argv("-S", input_path, output_path, debug, opt_level, target_str);
}

int mazc_gui_compile_to_obj(const char *input_path, const char *output_path,
                             int debug, int opt_level, const char *target_str) {
    return gui_run_argv("-c", input_path, output_path, debug, opt_level, target_str);
}

int mazc_gui_compile_to_exe(const char *input_path, const char *output_path,
                             int debug, int opt_level, const char *target_str) {
    return gui_run_argv(NULL, input_path, output_path, debug, opt_level, target_str);
}

/* M2S12: 仅生成 C 源码 (不编译)。CLI --emit-c-only 与 GUI 兼容接口共用,
 * 语义检查 / 诊断 / struct 重置全部走与 CLI 同一份代码。 */
int maz_emit_c_source(const char *input_path, const char *output_path, int opt_level) {
    long size;
    char *src = read_file(input_path, &size);
    if (!src) {
        diag_summary(3001, "源文件 %s 打不开 (翻遍了抽屉也没有)", input_path);
        return 1;
    }

    arena_init(&g_arena); runtime_alias_reset();  /* P1: 每次编译重置外部运行时注册表 */
    g_atomic_sem_checked = 0;
    memset(&g_lex, 0, sizeof(g_lex));
    g_lex.src = src;
    g_lex.size = size;
    g_lex.line = 1; g_lex.col = 0;
    g_structs = NULL;              /* 每次编译重置 struct 表, 避免 GUI 多次调用残留 */
    precollect_struct_names(src);  /* 解析前识别自定义 struct 类型名 */

    Stmt *prog = parse_program();
    struct_collect(prog);

    if (semantic_check_program(prog) != 0) {
        diag_summary(1045, "语义检查翻车 (%d 个错误), 详见上面的案发现场", g_error_count);
        free(src);
        return 1;
    }
    FILE *c_file = fopen(output_path, "w");
    if (!c_file) {
        diag_summary(3003, "输出文件 %s 创建失败 (磁盘: 你礼貌吗)", output_path);
        free(src);
        return 1;
    }

    c_gen_program(c_file, prog, input_path, opt_level);
    fclose(c_file);
    free(src);
    if (g_error_count > 0) {
        diag_summary(1045, "代码生成阶段翻车 (%d 个错误), 详见上面的案发现场", g_error_count);
        remove(output_path);
        return 1;
    }
    return 0;
}

/* 兼容接口: 委托到统一驱动, 不再自己解析一遍 */
int mazc_gui_emit_c(const char *input_path, const char *output_path,
                     int debug, int opt_level, const char *target_str) {
    char obuf[32]; snprintf(obuf, sizeof(obuf), "-O%d", opt_level);
    const char *av[16]; int n = 0;
    av[n++] = "mazc"; av[n++] = "--emit-c-only";
    if (debug) av[n++] = "-g";
    av[n++] = obuf;
    if (target_str && *target_str) { av[n++] = "--target"; av[n++] = target_str; }
    av[n++] = input_path; av[n++] = "-o"; av[n++] = output_path;
    return mazc_gui_run_cli(n, av);
}

/* 读取源文件内容 */
char* mazc_gui_read_file(const char *path, long *size_out) {
    return read_file(path, size_out);
}

/* 获取编译器版本信息 */
const char* mazc_gui_version(void) {
    return "mazc 编译器 v2.0 (Dear ImGui 图形界面版)";
}
