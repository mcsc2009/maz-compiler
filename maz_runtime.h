/*
 * maz_runtime.h - maz 语言类型化运行时库 (增强版)
 *
 * 设计原则：
 *   - 标量运算（int/double/char 算术与比较）由 LLVM IR 直接生成，不经运行时
 *   - 字符串、列表(box)、I/O 等需要运行时支持的操作走本库
 *   - 所有函数签名静态类型化，消除运行时类型标签检查
 *
 * 新增功能：
 *   - 字节序转换: htons/htonl/ntohs/ntohl
 *   - 字符串增强: sprintf, find, replace, split, trim, starts_with, ends_with
 *   - 正则表达式: regex_match, regex_replace
 *   - 多线程: thread_create, thread_join, mutex 系列
 *   - HTTP 解析: http_parse_request, url_encode, url_decode
 *   - 调试安全检查: MAZ_DEBUG 模式下的边界检查
 */
#ifndef MAZ_RUNTIME_H
#define MAZ_RUNTIME_H

#include <stdint.h>
#include <stddef.h>   /* size_t: P2 MazFBuffer */

#ifdef __cplusplus
extern "C" {
#endif

/* ========== 调试模式 ========== */
/* 编译时定义 MAZ_DEBUG=1 启用运行时安全检查 */
#ifdef MAZ_DEBUG
  #include <stdio.h>
  #include <stdlib.h>
  #define MAZ_ASSERT(cond, msg) do { \
      if (!(cond)) { \
          fprintf(stderr, "MAZ运行时错误: %s [%s:%d]\n", msg, __FILE__, __LINE__); \
          abort(); \
      } \
  } while(0)
#else
  #define MAZ_ASSERT(cond, msg) ((void)0)
#endif

/* ========== Box / List ========== */
/* 列表元素以 i64 存储，可容纳 int 值或指针（64 位平台） */
typedef struct MazBox {
    int64_t *items;
    int size, cap;
} MazBox;

/* ========== 字符串操作 ========== */
char*       maz_str_concat(const char *a, const char *b);
int         maz_str_cmp(const char *a, const char *b);
int         maz_str_len(const char *s);
int         maz_str_at(const char *s, int idx);          /* 返回字符码 */
char*       maz_str_set_at(char *s, int idx, int ch);    /* 修改/扩展字符串，返回可能新分配的串 */
char*       maz_substr(const char *s, int start, int len);
char*       maz_itos(int n);
char*       maz_ltos(long long n);
char*       maz_dtos(double d);
int         maz_atoi(const char *s);
double      maz_atod(const char *s);
char*       maz_str_dup(const char *s);
char*       maz_str_new(int len);                          /* 分配 len+1 字节，填 0 */
int         maz_isdigit(int c);
int         maz_isalpha(int c);

/* ========== 字节序转换 ========== */
int         maz_htons(int v);          /* host to network short (16-bit) */
long long   maz_htonl(long long v);    /* host to network long (32-bit) */
long long   maz_ntohs(long long v);    /* network to host short (16-bit) */
long long   maz_ntohl(long long v);    /* network to host long (32-bit) */

/* ========== 增强字符串操作 ========== */
char*       maz_sprintf(const char *fmt, ...);            /* 格式化字符串 */
int         maz_str_find(const char *haystack, const char *needle);  /* 查找子串位置，未找到返回 -1 */
char*       maz_str_replace(const char *str, const char *from, const char *to); /* 替换子串 */
MazBox*     maz_str_split(const char *str, const char *delim); /* 按分隔符拆分，返回 box，元素为 txt 指针 */
char*       maz_str_trim(const char *str);                /* 去除首尾空白 */
int         maz_str_starts_with(const char *str, const char *prefix);  /* 前缀匹配 */
int         maz_str_ends_with(const char *str, const char *suffix);    /* 后缀匹配 */

/* ========== 正则表达式 ========== */
int         maz_regex_match(const char *pattern, const char *text);    /* 正则匹配，返回 1 匹配 0 不匹配 */
char*       maz_regex_replace(const char *pattern, const char *replacement, const char *text); /* 正则替换 */

/* ========== HTTP 解析 ========== */
/* 解析 HTTP 请求，返回 box: [method, path, version, header_count, key1, val1, key2, val2, ...] */
MazBox*     maz_http_parse_request(const char *raw);
char*       maz_url_encode(const char *str);              /* URL 编码 */
char*       maz_url_decode(const char *str);              /* URL 解码 */

/* ========== HTTPS 客户端 (基于 libcurl) ========== */
/* HTTPS GET 请求，返回响应体字符串，失败返回空串 */
char*       maz_https_get(const char *url);
/* HTTPS POST 请求，body 为请求体，返回响应体字符串，失败返回空串 */
char*       maz_https_post(const char *url, const char *body);
/* 获取最后一次 HTTPS 请求的错误信息，成功返回空串 */
char*       maz_https_last_error(void);

/* ========== 输出 ========== */
void        maz_print_int(int v);
void        maz_print_long(long long v);
void        maz_print_double(double v);
void        maz_print_char(int c);
void        maz_print_str(const char *s);
void        maz_println(void);

/* ========== 输入 ========== */
int         maz_scan_int(void);
char*       maz_scan_str(void);

/* ========== 文件 I/O ========== */
char*       maz_readfile(const char *path);
void        maz_writefile(const char *path, const char *val);

/* ========== 进程控制 ========== */
/* 杀掉指定 PID 的进程; 拥有足够权限时返回 0, 否则返回 -1 */
int         maz_kill_process(long long pid);
/* 杀掉当前 maz 程序自身 (kill -maz), 本函数不会返回 */
int         maz_kill_self(void);

/* ========== Box 操作 ========== */
MazBox*     maz_box_create(void);
void        maz_box_push(MazBox *b, int64_t item);
int64_t     maz_box_at(MazBox *b, int idx);
int         maz_box_len(MazBox *b);
void        maz_box_set(MazBox *b, int idx, int64_t val);
void        maz_box_pop(MazBox *b);
void        maz_box_clear(MazBox *b);

/* ========== Box 方法链 (内部使用) ========== */
MazBox*     __maz_method_push(MazBox *b, int64_t item);
MazBox*     __maz_method_pop(MazBox *b);
MazBox*     __maz_method_clear(MazBox *b);
int64_t     __maz_method_sum(MazBox *b);
MazBox*     __maz_method_reverse(MazBox *b);
int64_t     __maz_method_find(const char *a, const char *b);

/* ========== 多线程 ========== */
/* 创建线程：func_ptr 是函数指针(int64_t 传参), arg 是参数
 * 返回线程 ID（pthread_t 转 int64_t），失败返回 -1 */
long long   maz_thread_create(long long func_ptr, long long arg);
/* 等待线程结束，返回线程返回值 */
long long   maz_thread_join(long long tid);
/* 分离线程（不等待） */
int         maz_thread_detach(long long tid);
/* 互斥锁：创建返回锁 ID（指针转 int64_t），失败返回 0 */
long long   maz_mutex_create(void);
int         maz_mutex_lock(long long mutex);
int         maz_mutex_unlock(long long mutex);
int         maz_mutex_destroy(long long mutex);

/* ========== 跨平台网络操作 ========== */
/* 初始化/清理网络子系统（Windows 上调用 WSAStartup/WSACleanup，POSIX 上为空操作） */
int         maz_net_init(void);
void        maz_net_cleanup(void);
/* 获取最后一次网络错误码（Windows: WSAGetLastError, POSIX: errno） */
int         maz_net_errno(void);
/* 创建套接字，返回 fd（>=0 成功，-1 失败） */
int         maz_socket_create(int domain, int type, int protocol);
/* 绑定地址到套接字，addr 为 struct sockaddr* 指针，返回 0 成功 -1 失败 */
int         maz_socket_bind(int fd, void *addr, int addr_len);
/* 监听连接，返回 0 成功 -1 失败 */
int         maz_socket_listen(int fd, int backlog);
/* 接受连接，addr 为输出地址缓冲区，addr_len_ptr 为 socklen_t*（输入输出），返回新 fd 或 -1 */
int         maz_socket_accept(int fd, void *addr, void *addr_len_ptr);
/* 连接到服务器，返回 0 成功 -1 失败 */
int         maz_socket_connect(int fd, void *addr, int addr_len);
/* 发送数据，返回发送字节数或 -1 失败 */
int         maz_socket_send(int fd, const char *data, int len);
/* 接收数据，返回接收字节数（0 表示对端关闭）或 -1 失败 */
int         maz_socket_recv(int fd, char *buf, int buf_size);
/* 关闭套接字，返回 0 成功 -1 失败 */
int         maz_socket_close(int fd);
/* 设置套接字选项（如 SO_REUSEADDR），返回 0 成功 -1 失败 */
int         maz_socket_setopt(int fd, int level, int optname, int optval);
/* DNS 解析，返回 IPv4 地址（网络字节序 int），失败返回 -1 */
int         maz_dns_resolve(const char *hostname);
/* IP 字符串转网络字节序 int，如 "127.0.0.1" -> 0x7F000001，失败返回 -1 */
int         maz_inet_addr(const char *ip_str);
/* 网络字节序 int 转 IP 字符串，如 0x7F000001 -> "127.0.0.1" */
char*       maz_inet_ntoa(int ip_int);

/* ========== TLS 加密传输 (基于 OpenSSL) ========== */
/* 初始化 OpenSSL 库（sock/tls 函数内部自动调用，也可手动调用） */
int         maz_tls_init(void);
/* 清理 OpenSSL 库 */
void        maz_tls_cleanup(void);
/* TLS 客户端：连接 hostname:port，自动完成 TCP 连接 + TLS 握手，返回 tls_fd (>=0 成功，-1 失败) */
int         maz_tls_connect(const char *hostname, int port);
/* TLS 服务端：加载证书和私钥，返回 ctx_handle (>=0 成功，-1 失败) */
int         maz_tls_server_init(const char *cert_path, const char *key_path);
/* TLS 服务端：在已 accept 的原始 TCP socket_fd 上完成 TLS 握手，返回 tls_fd (>=0 成功，-1 失败) */
int         maz_tls_server_accept(int ctx_handle, int socket_fd);
/* 发送数据，返回已发送字节数或 -1 */
int         maz_tls_send(int tls_fd, const char *data, int len);
/* 接收数据，返回已接收字节数（0 = 对端关闭）或 -1 */
int         maz_tls_recv(int tls_fd, char *buf, int buf_size);
/* 关闭 TLS 连接并释放资源，返回 0 成功 -1 失败 */
int         maz_tls_close(int tls_fd);

/* ========== 内存管理 ========== */
void        maz_free(void *p);                          /* 释放单个堆分配 */
void        maz_box_free(MazBox *b);                    /* 释放 box 及其内部数组 */
char*       maz_str_assign(char **dst, char *newval);   /* 释放旧值，赋新值 */

/* ========== P2: 外部运行时编排 (子进程 stdin/stdout 通道) ==========
 * 运行期核心: spawn 外部解释器/编译器、双向管道、一行一值协议。
 * 生成层按类型把 out 链格式化进 MazFBuffer, 调用 maz_foreign_exec,
 * 再用 MazLineReader 按 in 链顺序解析回填。诊断统一 E码 + [行:列]。 */
typedef struct MazFBuffer {
    char *p;
    size_t len, cap;
} MazFBuffer;

typedef struct MazLineReader {
    char *cur;
} MazLineReader;

void        maz_fbuf_init(MazFBuffer *b);
void        maz_fbuf_free(MazFBuffer *b);
/* 追加一行 (自动补 \n)。返回 0 表示 s 内含 \n 会破坏一行一值协议, 不追加。 */
int         maz_fbuf_add_line(MazFBuffer *b, const char *s);
void        maz_fbuf_add_long(MazFBuffer *b, long long v);
void        maz_fbuf_add_double(MazFBuffer *b, double v);

/* 统一诊断出口: fail 打印后 exit(1), warn 只打印不退出。 */
void        maz_foreign_fail(int ecode, int line, int col, const char *fmt, ...);
void        maz_foreign_warn(int ecode, int line, int col, const char *fmt, ...);

/* spawn interp + script, 先全写 input 再全读 stdout, 等子进程退出。
 * 成功返回 0, *out_text 为 malloc 的 stdout (NUL 结尾); 失败内部打 E1074 并 exit(1)。
 * 输入超 64 KiB 自动走临时文件中转 (R2(b)); 超时 30s 杀进程并报 E1074。 */
int         maz_foreign_exec(const char *interp, const char *script,
                             const char *input, char **out_text, int line, int col);
/* 行读取: 忽略空行、剥行尾 \r, 返回 malloc 的一行; 无更多行返回 NULL。 */
void        maz_foreign_lines_init(MazLineReader *r, char *text);
char*       maz_foreign_next_line(MazLineReader *r);
/* 按类型解析一行 (失败 maz_foreign_fail E1071)。 */
long long   maz_foreign_parse_ll(const char *s, int line, int col);
double      maz_foreign_parse_double(const char *s, int line, int col);
int         maz_foreign_parse_char(const char *s, int line, int col);

/* ========== 生命周期 ========== */
void        maz_init(void);
void        maz_cleanup(void);

#ifdef __cplusplus
}
#endif

#endif /* MAZ_RUNTIME_H */