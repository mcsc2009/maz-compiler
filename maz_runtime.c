/*
 * maz_runtime.c - maz 语言类型化运行时库实现 (增强版)
 *
 * 编译: clang -c maz_runtime.c -O2 -o maz_runtime.o
 * 调试模式: clang -c maz_runtime.c -DMAZ_DEBUG -g -O0 -o maz_runtime_debug.o
 *
 * 新增功能:
 *   - 字节序转换: htons/htonl/ntohs/ntohl
 *   - 增强字符串: sprintf, find, replace, split, trim, starts_with, ends_with
 *   - 正则表达式: regex_match, regex_replace
 *   - 多线程: thread_create, thread_join, thread_detach, mutex 系列
 *   - HTTP 解析: http_parse_request, url_encode, url_decode
 *   - 调试安全检查: MAZ_DEBUG 模式下的边界检查和空指针检查
 */
#define _GNU_SOURCE
#include "maz_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdarg.h>
#include <errno.h>   /* P2: strtoll/strtod 的 ERANGE 跨平台可用 */

/* ------------------------------------------------------------------
 * 网络库可用性开关
 * Windows / MinGW-w64 通常不附带 libcurl 与 OpenSSL 开发库，
 * 因此默认关闭 HTTPS(curl) 与 TLS(openssl) 功能，改用桩函数保证
 * 所有 maz_* 符号存在（链接不失败）。Linux/macOS 保持完整实现。
 * 如需在 Windows 启用，可 -DMAZ_ENABLE_CURL=1 -DMAZ_ENABLE_OPENSSL=1
 * 并确保已安装对应开发库与链接参数。
 * ------------------------------------------------------------------ */
#ifndef MAZ_ENABLE_CURL
#  if defined(_WIN32) || defined(__MINGW32__)
#    define MAZ_ENABLE_CURL 0
#  else
#    define MAZ_ENABLE_CURL 1
#  endif
#endif
#ifndef MAZ_ENABLE_OPENSSL
#  if defined(_WIN32) || defined(__MINGW32__)
#    define MAZ_ENABLE_OPENSSL 0
#  else
#    define MAZ_ENABLE_OPENSSL 1
#  endif
#endif

#if MAZ_ENABLE_CURL
#  include <curl/curl.h>
#endif
#if MAZ_ENABLE_OPENSSL
#  include <openssl/ssl.h>
#  include <openssl/err.h>
#endif

#if defined(_WIN32)
  #include <winsock2.h>   /* 必须早于 windows.h，否则 MinGW 警告 */
  #include <ws2tcpip.h>
  #include <windows.h>
  #if defined(_MSC_VER)
    #pragma comment(lib, "ws2_32.lib")
  #endif
#else
  #include <sys/types.h>
  #include <sys/socket.h>
  #include <netinet/in.h>
  #include <netinet/tcp.h>
  #include <netdb.h>
  #include <errno.h>
  #include <signal.h>
  #include <unistd.h>
  #include <arpa/inet.h>
  #include <regex.h>
  #include <pthread.h>
  /* P2 外部运行时编排: 进程/管道/超时 */
  #include <sys/wait.h>
  #include <poll.h>
  #include <fcntl.h>
  #include <time.h>
#endif

/* ========== 全局分配追踪器 ========== */
/* 简单的分配链表，用于程序结束时统一释放 */
typedef struct MazAllocNode {
    void *ptr;
    struct MazAllocNode *next;
} MazAllocNode;

static MazAllocNode *g_alloc_head = NULL;

static void *maz_track(void *ptr) {
    if (!ptr) return NULL;
    MazAllocNode *node = (MazAllocNode*)malloc(sizeof(MazAllocNode));
    if (node) {
        node->ptr = ptr;
        node->next = g_alloc_head;
        g_alloc_head = node;
    }
    return ptr;
}

/* ========== 字符串操作 ========== */

char* maz_str_concat(const char *a, const char *b) {
    if (!a) a = "";
    if (!b) b = "";
    size_t la = strlen(a), lb = strlen(b);
    char *r = (char*)malloc(la + lb + 1);
    memcpy(r, a, la);
    memcpy(r + la, b, lb);
    r[la + lb] = 0;
    return maz_track(r);
}

int maz_str_cmp(const char *a, const char *b) {
    if (!a) a = "";
    if (!b) b = "";
    return strcmp(a, b);
}

int maz_str_len(const char *s) {
    return s ? (int)strlen(s) : 0;
}

int maz_str_at(const char *s, int idx) {
    MAZ_ASSERT(s != NULL, "maz_str_at: 字符串指针为空");
    if (!s) return 0;
    int len = (int)strlen(s);
    MAZ_ASSERT(idx >= 0 && idx < len, "maz_str_at: 字符串索引越界");
    if (idx < 0 || idx >= len) return 0;
    return (unsigned char)s[idx];
}

char* maz_str_set_at(char *s, int idx, int ch) {
    MAZ_ASSERT(s != NULL, "maz_str_set_at: 字符串指针为空");
    MAZ_ASSERT(idx >= 0, "maz_str_set_at: 索引不能为负数");
    if (!s || idx < 0) return s;
    /* 上界保护: 拒绝超过 1MB 的索引，防止内存耗尽 */
    if (idx > 1048576) {
        fprintf(stderr, "maz_str_set_at: 索引 %d 过大 (>1MB), 拒绝操作\n", idx);
        return s;
    }
    int len = (int)strlen(s);
    if (idx < len) {
        /* 在已有缓冲区内修改 */
        s[idx] = (char)ch;
        return s;
    }
    /* 需要扩展字符串：分配新缓冲区，用空格填充间隙 */
    char *ns = (char*)malloc(idx + 2);
    if (!ns) {
        fprintf(stderr, "maz_str_set_at: malloc 失败, 内存不足\n");
        return s;
    }
    memcpy(ns, s, len);
    memset(ns + len, ' ', idx - len);
    ns[idx] = (char)ch;
    ns[idx + 1] = 0;
    /* 旧字符串由调用者通过 maz_str_assign 释放 */
    return maz_track(ns);
}

char* maz_substr(const char *s, int start, int len) {
    if (!s) s = "";
    int slen = (int)strlen(s);
    if (start < 0) start = 0;
    if (start > slen) start = slen;
    int end = start + len;
    if (end > slen) end = slen;
    if (end < start) end = start;
    int cnt = end - start;
    char *r = (char*)malloc(cnt + 1);
    memcpy(r, s + start, cnt);
    r[cnt] = 0;
    return maz_track(r);
}

char* maz_itos(int n) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%d", n);
    return maz_track(strdup(buf));
}

char* maz_ltos(long long n) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%lld", n);
    return maz_track(strdup(buf));
}

char* maz_dtos(double d) {
    char buf[64];
    snprintf(buf, sizeof(buf), "%g", d);
    return maz_track(strdup(buf));
}

int maz_atoi(const char *s) {
    return s ? atoi(s) : 0;
}

double maz_atod(const char *s) {
    return s ? atof(s) : 0;
}

char* maz_str_dup(const char *s) {
    return maz_track(strdup(s ? s : ""));
}

char* maz_str_new(int len) {
    if (len < 0) len = 0;
    char *r = (char*)calloc(len + 1, 1);
    return maz_track(r);
}

int maz_isdigit(int c) { return isdigit(c) ? 1 : 0; }
int maz_isalpha(int c) { return isalpha(c) ? 1 : 0; }

/* ========== 字节序转换 ========== */

int maz_htons(int v) {
#if defined(_WIN32)
    return (int)htons((u_short)(v & 0xFFFF));
#else
    return (int)htons((uint16_t)(v & 0xFFFF));
#endif
}

long long maz_htonl(long long v) {
#if defined(_WIN32)
    return (long long)htonl((u_long)(v & 0xFFFFFFFF));
#else
    return (long long)htonl((uint32_t)(v & 0xFFFFFFFF));
#endif
}

long long maz_ntohs(long long v) {
#if defined(_WIN32)
    return (long long)ntohs((u_short)(v & 0xFFFF));
#else
    return (long long)ntohs((uint16_t)(v & 0xFFFF));
#endif
}

long long maz_ntohl(long long v) {
#if defined(_WIN32)
    return (long long)ntohl((u_long)(v & 0xFFFFFFFF));
#else
    return (long long)ntohl((uint32_t)(v & 0xFFFFFFFF));
#endif
}

/* ========== 增强字符串操作 ========== */

char* maz_sprintf(const char *fmt, ...) {
    if (!fmt) return maz_track(strdup(""));
    va_list ap;
    va_start(ap, fmt);
    char *result = NULL;
    int len = vasprintf(&result, fmt, ap);
    va_end(ap);
    if (len < 0 || !result) return maz_track(strdup(""));
    return maz_track(result);
}

int maz_str_find(const char *haystack, const char *needle) {
    if (!haystack || !needle) return -1;
    const char *p = strstr(haystack, needle);
    if (!p) return -1;
    return (int)(p - haystack);
}

char* maz_str_replace(const char *str, const char *from, const char *to) {
    if (!str) str = "";
    if (!from || !to || !*from) return maz_str_dup(str);

    /* 先计算出现次数 */
    int count = 0;
    const char *tmp = str;
    size_t flen = strlen(from);
    while ((tmp = strstr(tmp, from)) != NULL) {
        count++;
        tmp += flen;
    }

    size_t slen = strlen(str);
    size_t tlen = strlen(to);
    size_t newlen = slen + count * ((int)tlen - (int)flen);
    char *result = (char*)malloc(newlen + 1);
    if (!result) return maz_track(strdup(""));

    char *dst = result;
    const char *src = str;
    while (*src) {
        const char *found = strstr(src, from);
        if (found == src) {
            memcpy(dst, to, tlen);
            dst += tlen;
            src += flen;
        } else if (found) {
            size_t prefix_len = found - src;
            memcpy(dst, src, prefix_len);
            dst += prefix_len;
            memcpy(dst, to, tlen);
            dst += tlen;
            src = found + flen;
        } else {
            size_t rest = strlen(src);
            memcpy(dst, src, rest);
            dst += rest;
            break;
        }
    }
    *dst = '\0';
    return maz_track(result);
}

MazBox* maz_str_split(const char *str, const char *delim) {
    MazBox *box = maz_box_create();
    if (!str || !delim || !*delim) {
        /* 无分隔符或空字符串，整体作为一个元素 */
        if (str && *str) {
            maz_box_push(box, (int64_t)(uintptr_t)maz_str_dup(str));
        }
        return box;
    }

    size_t dlen = strlen(delim);
    char *dup = strdup(str ? str : "");
    if (!dup) return box;

    char *token = dup;
    char *next;

    while (token && *token) {
        next = strstr(token, delim);
        if (next) {
            *next = '\0';
            maz_box_push(box, (int64_t)(uintptr_t)maz_str_dup(token));
            token = next + dlen;
        } else {
            maz_box_push(box, (int64_t)(uintptr_t)maz_str_dup(token));
            break;
        }
    }

    free(dup);
    return box;
}

char* maz_str_trim(const char *str) {
    if (!str) return maz_track(strdup(""));
    while (isspace((unsigned char)*str)) str++;
    if (*str == '\0') return maz_track(strdup(""));
    const char *end = str + strlen(str) - 1;
    while (end > str && isspace((unsigned char)*end)) end--;
    size_t len = end - str + 1;
    char *r = (char*)malloc(len + 1);
    memcpy(r, str, len);
    r[len] = '\0';
    return maz_track(r);
}

int maz_str_starts_with(const char *str, const char *prefix) {
    if (!str || !prefix) return 0;
    size_t slen = strlen(str), plen = strlen(prefix);
    if (plen > slen) return 0;
    return memcmp(str, prefix, plen) == 0 ? 1 : 0;
}

int maz_str_ends_with(const char *str, const char *suffix) {
    if (!str || !suffix) return 0;
    size_t slen = strlen(str), sulen = strlen(suffix);
    if (sulen > slen) return 0;
    return memcmp(str + slen - sulen, suffix, sulen) == 0 ? 1 : 0;
}

/* ========== 正则表达式 ========== */

int maz_regex_match(const char *pattern, const char *text) {
    if (!pattern || !text) return 0;
#if defined(_WIN32)
    /* Windows 没有 POSIX regex，使用简单通配符匹配 */
    /* 仅在 Windows 上回退：检查文本是否包含 pattern（简单子串匹配） */
    return strstr(text, pattern) != NULL ? 1 : 0;
#else
    regex_t regex;
    int reti = regcomp(&regex, pattern, REG_EXTENDED | REG_NOSUB);
    if (reti != 0) {
        return 0; /* 正则编译失败，不匹配 */
    }
    reti = regexec(&regex, text, 0, NULL, 0);
    regfree(&regex);
    return (reti == 0) ? 1 : 0;
#endif
}

char* maz_regex_replace(const char *pattern, const char *replacement, const char *text) {
    if (!pattern || !replacement || !text) return maz_str_dup(text ? text : "");
#if defined(_WIN32)
    /* Windows 回退：简单子串替换 */
    return maz_str_replace(text, pattern, replacement);
#else
    regex_t regex;
    int reti = regcomp(&regex, pattern, REG_EXTENDED);
    if (reti != 0) {
        return maz_str_dup(text);
    }

    /* 预估结果大小 */
    size_t tlen = strlen(text);
    size_t rlen = strlen(replacement);
    size_t bufsize = tlen * 2 + rlen * 10 + 1;
    char *result = (char*)malloc(bufsize);
    if (!result) {
        regfree(&regex);
        return maz_track(strdup(""));
    }

    const char *src = text;
    char *dst = result;
    regmatch_t match[1];

    while (regexec(&regex, src, 1, match, 0) == 0) {
        /* 复制匹配前的部分 */
        size_t prefix_len = match[0].rm_so;
        memcpy(dst, src, prefix_len);
        dst += prefix_len;

        /* 复制替换文本 */
        memcpy(dst, replacement, rlen);
        dst += rlen;

        src += match[0].rm_eo;

        /* 防止无限循环（空匹配） */
        if (match[0].rm_so == match[0].rm_eo) {
            if (*src) {
                *dst++ = *src++;
            } else {
                break;
            }
        }
    }

    /* 复制剩余部分 */
    size_t rest = strlen(src);
    memcpy(dst, src, rest);
    dst[rest] = '\0';

    regfree(&regex);
    return maz_track(result);
#endif
}

/* ========== HTTP 解析 ========== */

MazBox* maz_http_parse_request(const char *raw) {
    MazBox *box = maz_box_create();
    if (!raw || !*raw) return box;

    char *dup = strdup(raw);
    if (!dup) return box;

    char *line_save = NULL;
    char *line = strtok_r(dup, "\r\n", &line_save);

    /* 解析请求行: METHOD PATH VERSION */
    if (line) {
        char *save = NULL;
        char *method = strtok_r(line, " ", &save);
        char *path   = strtok_r(NULL, " ", &save);
        char *version = strtok_r(NULL, " ", &save);

        maz_box_push(box, (int64_t)(uintptr_t)maz_str_dup(method ? method : ""));
        maz_box_push(box, (int64_t)(uintptr_t)maz_str_dup(path ? path : ""));
        maz_box_push(box, (int64_t)(uintptr_t)maz_str_dup(version ? version : ""));
    }

    /* 解析头部: Key: Value */
    int header_count = 0;
    while ((line = strtok_r(NULL, "\r\n", &line_save)) != NULL) {
        if (*line == '\0') break; /* 空行表示头部结束 */
        char *colon = strchr(line, ':');
        if (colon) {
            *colon = '\0';
            char *key = line;
            char *val = colon + 1;
            while (*val == ' ') val++; /* 跳过冒号后的空格 */
            /* 先存 key, val 对，header_count 存到 box[3] 后面统一更新 */
            maz_box_push(box, (int64_t)(uintptr_t)maz_str_dup(key));
            maz_box_push(box, (int64_t)(uintptr_t)maz_str_dup(val));
            header_count++;
        }
    }

    free(dup);

    /* 在 box[3] 位置插入 header_count */
    /* 由于 box 是追加模式，我们使用 box_set 在索引 3 处设置 header_count */
    maz_box_set(box, 3, header_count);

    return box;
}

char* maz_url_encode(const char *str) {
    if (!str) return maz_track(strdup(""));
    static const char hex[] = "0123456789ABCDEF";
    size_t len = strlen(str);
    char *result = (char*)malloc(len * 3 + 1);
    if (!result) return maz_track(strdup(""));
    char *dst = result;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)str[i];
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            *dst++ = (char)c;
        } else {
            *dst++ = '%';
            *dst++ = hex[c >> 4];
            *dst++ = hex[c & 0x0F];
        }
    }
    *dst = '\0';
    return maz_track(result);
}

char* maz_url_decode(const char *str) {
    if (!str) return maz_track(strdup(""));
    size_t len = strlen(str);
    char *result = (char*)malloc(len + 1);
    if (!result) return maz_track(strdup(""));
    char *dst = result;
    for (size_t i = 0; i < len; i++) {
        if (str[i] == '%' && i + 2 < len) {
            char hex_str[3] = {str[i+1], str[i+2], '\0'};
            char *endptr = NULL;
            long val = strtol(hex_str, &endptr, 16);
            if (endptr == hex_str + 2) {
                *dst++ = (char)val;
                i += 2;
                continue;
            }
        }
        if (str[i] == '+') {
            *dst++ = ' ';
        } else {
            *dst++ = str[i];
        }
    }
    *dst = '\0';
    return maz_track(result);
}

/* ========== HTTPS 客户端 (基于 libcurl) ========== */

/* 线程局部存储: 最后一次 HTTPS 请求的错误信息 */
#ifdef _WIN32
static __declspec(thread) char g_https_error[512] = {0};
#else
static __thread char g_https_error[512] = {0};
#endif

char* maz_https_last_error(void) {
    return g_https_error;
}

#if MAZ_ENABLE_CURL
/* libcurl 写回调：将响应数据追加到动态缓冲区 */
typedef struct {
    char *data;
    size_t size;
} MazCurlChunk;

static size_t maz_curl_write_cb(void *contents, size_t size, size_t nmemb, void *userp) {
    size_t realsize = size * nmemb;
    MazCurlChunk *chunk = (MazCurlChunk*)userp;
    char *ptr = (char*)realloc(chunk->data, chunk->size + realsize + 1);
    if (!ptr) return 0;
    chunk->data = ptr;
    memcpy(chunk->data + chunk->size, contents, realsize);
    chunk->size += realsize;
    chunk->data[chunk->size] = '\0';
    return realsize;
}

char* maz_https_get(const char *url) {
    if (!url || !*url) return maz_track(strdup(""));
    CURL *curl = curl_easy_init();
    if (!curl) return maz_track(strdup(""));

    MazCurlChunk chunk = {0};
    chunk.data = (char*)malloc(1);
    chunk.data[0] = '\0';

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, maz_curl_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &chunk);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "MAZ-HTTPS-Client/1.0");

    CURLcode res = curl_easy_perform(curl);
    if (res != CURLE_OK) {
        snprintf(g_https_error, sizeof(g_https_error), "curl error: %s", curl_easy_strerror(res));
        curl_easy_cleanup(curl);
        free(chunk.data);
        return maz_track(strdup(""));
    }
    g_https_error[0] = '\0';
    curl_easy_cleanup(curl);

    return maz_track(chunk.data);
}

char* maz_https_post(const char *url, const char *body) {
    if (!url || !*url) return maz_track(strdup(""));
    CURL *curl = curl_easy_init();
    if (!curl) return maz_track(strdup(""));

    MazCurlChunk chunk = {0};
    chunk.data = (char*)malloc(1);
    chunk.data[0] = '\0';

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body ? body : "");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, maz_curl_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &chunk);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "MAZ-HTTPS-Client/1.0");

    CURLcode res = curl_easy_perform(curl);
    if (res != CURLE_OK) {
        snprintf(g_https_error, sizeof(g_https_error), "curl error: %s", curl_easy_strerror(res));
        curl_easy_cleanup(curl);
        free(chunk.data);
        return maz_track(strdup(""));
    }
    g_https_error[0] = '\0';
    curl_easy_cleanup(curl);

    return maz_track(chunk.data);
}

#else /* !MAZ_ENABLE_CURL: 无 libcurl 环境（Windows/MinGW）的桩实现 */

char* maz_https_get(const char *url) {
    (void)url;
    snprintf(g_https_error, sizeof(g_https_error),
             "HTTPS 不可用: 当前构建未启用 libcurl 支持");
    return maz_track(strdup(""));
}

char* maz_https_post(const char *url, const char *body) {
    (void)url; (void)body;
    snprintf(g_https_error, sizeof(g_https_error),
             "HTTPS 不可用: 当前构建未启用 libcurl 支持");
    return maz_track(strdup(""));
}

#endif /* MAZ_ENABLE_CURL */

/* ========== 输出 ========== */

void maz_print_int(int v)      { printf("%d", v); }
void maz_print_long(long long v) { printf("%lld", v); }
/* 与直译后端 mh_ftoa 保持逐字一致: 定点最多 6 位小数、去尾零;
 * |v|>1e18 输出 inf, NaN 输出 nan。不用 %g (6 位有效数字会丢大数精度)。 */
void maz_print_double(double v) {
    if (v != v) { fputs("nan", stdout); return; }
    if (v < 0.0) { putchar('-'); v = -v; }
    if (v > 1e18) { fputs("inf", stdout); return; }
    unsigned long long ip = (unsigned long long)v;
    double frac = v - (double)ip;
    char tmp[24]; int t = 0;
    if (ip == 0) tmp[t++] = '0';
    while (ip > 0) { tmp[t++] = (char)('0' + (int)(ip % 10)); ip /= 10; }
    while (t > 0) putchar(tmp[--t]);
    unsigned long long fp = (unsigned long long)(frac * 1000000.0 + 0.5);
    if (fp >= 1000000ull) fp -= 1000000ull;
    if (fp > 0) {
        putchar('.');
        char fbuf[6];
        for (int i = 0; i < 6; i++) { fbuf[5 - i] = (char)('0' + (int)(fp % 10)); fp /= 10; }
        int k = 6;
        while (k > 0 && fbuf[k - 1] == '0') k--;
        for (int i = 0; i < k; i++) putchar(fbuf[i]);
    }
}
void maz_print_char(int c)     { putchar(c); }
void maz_print_str(const char *s) { printf("%s", s ? s : ""); }
void maz_println(void)         { putchar('\n'); }

/* ========== 输入 ========== */

int maz_scan_int(void) {
    char buf[256];
    if (!fgets(buf, sizeof(buf), stdin)) return 0;
    return atoi(buf);
}

char* maz_scan_str(void) {
    char buf[1024];
    if (!fgets(buf, sizeof(buf), stdin)) return maz_track(strdup(""));
    buf[strcspn(buf, "\n")] = 0;
    return maz_track(strdup(buf));
}

/* ========== 文件 I/O ========== */

char* maz_readfile(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return maz_track(strdup(""));
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = (char*)malloc(sz + 1);
    if (buf) {
        long r = (long)fread(buf, 1, sz, f);
        buf[r] = 0;
    }
    fclose(f);
    return buf ? maz_track(buf) : maz_track(strdup(""));
}

/* P0.5 长链 writefile: val==NULL 表示截断文件 (链首调用),
 * 其余调用以 "ab" 追加, 使 "==> a ==> b." 依次写入各项且与 out 一致。
 * 生成层在链首先发一次 NULL 截断, 对外仍是覆盖写语义。 */
void maz_writefile(const char *path, const char *val) {
    FILE *f = fopen(path, val ? "ab" : "wb");
    if (!f) return;
    if (val) fwrite(val, 1, strlen(val), f);
    fclose(f);
}

/* ========== 进程控制 ========== */

/* 杀掉指定 PID 的进程。
 * 拥有足够权限时返回 0; PID 非法或权限不足时返回 -1 (不退出程序)。
 */
int maz_kill_process(long long pid) {
    if (pid <= 0) return -1;
#if defined(_WIN32)
    HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, (DWORD)(unsigned long)pid);
    if (!h) return -1;
    int ok = TerminateProcess(h, 1) ? 0 : -1;
    CloseHandle(h);
    return ok;
#else
    /* kill() 在权限不足时返回 -1 并置 errno=EACCES/EPERM, 由调用方知悉 */
    return kill((pid_t)pid, SIGKILL);
#endif
}

/* 杀掉当前 maz 程序自身 (对应 kill -maz)。本函数不会返回。 */
int maz_kill_self(void) {
#if defined(_WIN32)
    ExitProcess(1);
#else
    kill(getpid(), SIGKILL);
#endif
    return 0; /* 不可达, 仅供编译器小姐开心 */
}

/* ==================================================================
 * P2: 外部运行时编排 (set / let ... run)
 * ------------------------------------------------------------------
 * 协议: 一行一值, \n 唯一分隔符; 先全写再全读; 子进程契约
 *       「读完 stdin 后才输出」; 输入 > 64 KiB 走临时文件中转 (R2(b));
 *       超时 30s (R8); 退出码按 WEXITSTATUS 语义归一化。
 * 诊断: 统一走 maz_foreign_fail/warn → E码 + [行:列]。
 * ================================================================== */
#define MAZ_FOREIGN_TIMEOUT_MS 30000
#define MAZ_FOREIGN_FILE_THRESHOLD (64 * 1024)

static void maz_foreign_diag(int ecode, int line, int col, const char *fmt, va_list ap) {
    fprintf(stderr, "编译器小姐[E%d][%d:%d]: ", ecode, line > 0 ? line : 1,
            col > 0 ? col : 1);
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    fflush(stderr);
}

void maz_foreign_fail(int ecode, int line, int col, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    maz_foreign_diag(ecode, line, col, fmt, ap);
    va_end(ap);
    exit(1);
}

void maz_foreign_warn(int ecode, int line, int col, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    maz_foreign_diag(ecode, line, col, fmt, ap);
    va_end(ap);
}

void maz_fbuf_init(MazFBuffer *b) { b->p = NULL; b->len = 0; b->cap = 0; }

void maz_fbuf_free(MazFBuffer *b) { free(b->p); maz_fbuf_init(b); }

static int maz_fbuf_reserve(MazFBuffer *b, size_t extra) {
    if (b->len + extra + 1 <= b->cap) return 1;
    size_t cap = b->cap ? b->cap : 256;
    while (cap < b->len + extra + 1) cap *= 2;
    char *p = (char*)realloc(b->p, cap);
    if (!p) return 0;
    b->p = p; b->cap = cap;
    return 1;
}

int maz_fbuf_add_line(MazFBuffer *b, const char *s) {
    if (!s) s = "";
    if (strchr(s, '\n')) return 0;   /* 会破坏一行一值协议 (E1071) */
    size_t n = strlen(s);
    if (!maz_fbuf_reserve(b, n + 1)) return 0;
    memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len++] = '\n';
    b->p[b->len] = 0;
    return 1;
}

void maz_fbuf_add_long(MazFBuffer *b, long long v) {
    char tmp[64];
    snprintf(tmp, sizeof(tmp), "%lld", v);
    maz_fbuf_add_line(b, tmp);
}

void maz_fbuf_add_double(MazFBuffer *b, double v) {
    char tmp[128];
    snprintf(tmp, sizeof(tmp), "%.17g", v);   /* IEEE754 round-trip */
    maz_fbuf_add_line(b, tmp);
}

void maz_foreign_lines_init(MazLineReader *r, char *text) { r->cur = text; }

char* maz_foreign_next_line(MazLineReader *r) {
    if (!r->cur) return NULL;
    for (;;) {
        char *s = r->cur;
        if (!*s) { r->cur = NULL; return NULL; }
        char *e = strchr(s, '\n');
        size_t n;
        if (e) { n = (size_t)(e - s); r->cur = e + 1; }
        else   { n = strlen(s);       r->cur = s + n; }
        if (n && s[n - 1] == '\r') n--;   /* \r\n 兼容 */
        if (n == 0) continue;              /* 空行忽略, 不占一个值 */
        char *out = (char*)malloc(n + 1);
        if (!out) return NULL;
        memcpy(out, s, n);
        out[n] = 0;
        return out;
    }
}

long long maz_foreign_parse_ll(const char *s, int line, int col) {
    if (!s) maz_foreign_fail(1071, line, col, "值解析失败: 空行不能当整数");
    const char *p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    if (!*p) maz_foreign_fail(1071, line, col, "值解析失败: '%s' 不是整数", s);
    errno = 0;
    char *ep = NULL;
    long long v = strtoll(p, &ep, 10);
    if (errno == ERANGE || ep == p)
        maz_foreign_fail(1071, line, col, "值解析失败: '%s' 不是整数 (或溢出)", s);
    while (*ep && isspace((unsigned char)*ep)) ep++;
    if (*ep)
        maz_foreign_fail(1071, line, col, "值解析失败: '%s' 里有杂七杂八的东西", s);
    return v;
}

double maz_foreign_parse_double(const char *s, int line, int col) {
    if (!s) maz_foreign_fail(1071, line, col, "值解析失败: 空行不能当浮点");
    const char *p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    if (!*p) maz_foreign_fail(1071, line, col, "值解析失败: '%s' 不是浮点", s);
    errno = 0;
    char *ep = NULL;
    double v = strtod(p, &ep);
    if (errno == ERANGE || ep == p)
        maz_foreign_fail(1071, line, col, "值解析失败: '%s' 不是浮点 (或溢出)", s);
    while (*ep && isspace((unsigned char)*ep)) ep++;
    if (*ep)
        maz_foreign_fail(1071, line, col, "值解析失败: '%s' 里有杂七杂八的东西", s);
    return v;
}

int maz_foreign_parse_char(const char *s, int line, int col) {
    if (!s) maz_foreign_fail(1071, line, col, "值解析失败: 空行不能当 char");
    const char *p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    const char *e = p + strlen(p);
    while (e > p && isspace((unsigned char)e[-1])) e--;
    if (e - p != 1)
        maz_foreign_fail(1071, line, col, "值解析失败: '%s' 去掉首尾空白后须剩单字符", s);
    return (unsigned char)*p;
}

/* §9 运行期路径审计: 变量形式的路径编译期拿不到值, 前置 E1075 闸够不着,
 * 因此在这里补一道等价闸, 绝不"用户随便输个路径就 exec 任意文件"。
 * 危险字符表与编译器侧 path_is_safe 同源; 再查存在性/可执行性。 */
#define MAZ_FOREIGN_DANGEROUS "|&;`$(){}[]<>!?*~'\"\\\n\r\t"
static int maz_foreign_path_ok(const char *p, int need_exec) {
    if (!p || !*p) return 0;
    for (const char *c = p; *c; c++)
        if (strchr(MAZ_FOREIGN_DANGEROUS, *c)) return 0;
#if defined(_WIN32)
    DWORD a = GetFileAttributesA(p);
    (void)need_exec;
    return a != INVALID_FILE_ATTRIBUTES;
#else
    return access(p, need_exec ? X_OK : R_OK) == 0;
#endif
}

static void maz_foreign_audit(const char *interp, const char *script,
                              int line, int col) {
    if (!maz_foreign_path_ok(interp, 1))
        maz_foreign_fail(1075, line, col,
                         "解释器路径 '%s' 不存在 / 不可执行 / 含危险字符", interp);
    if (!maz_foreign_path_ok(script, 0))
        maz_foreign_fail(1075, line, col,
                         "脚本路径 '%s' 不存在 / 不可读 / 含危险字符", script);
}

/* ---- 动态字节缓冲 (读 stdout / stderr 用) ---- */
typedef struct { char *p; size_t len, cap; } FRawBuf;
static void fraw_init(FRawBuf *b) { b->p = NULL; b->len = 0; b->cap = 0; }
static int fraw_append(FRawBuf *b, const char *d, size_t n) {
    if (!n) return 1;
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 4096;
        while (cap < b->len + n + 1) cap *= 2;
        char *p = (char*)realloc(b->p, cap);
        if (!p) return 0;
        b->p = p; b->cap = cap;
    }
    memcpy(b->p + b->len, d, n);
    b->len += n;
    b->p[b->len] = 0;
    return 1;
}

#if defined(_WIN32)

/* Windows: CreateProcessA + CreatePipe + STARTF_USESTDHANDLES */
int maz_foreign_exec(const char *interp, const char *script, const char *input,
                     char **out_text, int line, int col) {
    *out_text = NULL;
    if (!interp || !script)
        maz_foreign_fail(1075, line, col, "解释器或脚本路径为空");
    maz_foreign_audit(interp, script, line, col);
    size_t inlen = input ? strlen(input) : 0;
    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof(sa));
    sa.nLength = sizeof(sa); sa.bInheritHandle = TRUE; sa.lpSecurityDescriptor = NULL;
    HANDLE hin_r = NULL, hin_w = NULL, hout_r = NULL, hout_w = NULL,
           herr_r = NULL, herr_w = NULL, hfile = NULL, hin_child = NULL;
    char tmpdir[MAX_PATH], tmppath[MAX_PATH];

    /* R2(b): 大输入走临时文件中转, 彻底避开管道满死锁 */
    int use_file = (inlen > MAZ_FOREIGN_FILE_THRESHOLD);
    if (use_file) {
        if (!GetTempPathA(MAX_PATH, tmpdir) ||
            !GetTempFileNameA(tmpdir, "mazfr", 0, tmppath))
            maz_foreign_fail(1074, line, col, "大输入临时文件创建失败");
        hfile = CreateFileA(tmppath, GENERIC_READ | GENERIC_WRITE, 0, &sa,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, NULL);
        if (hfile == INVALID_HANDLE_VALUE)
            maz_foreign_fail(1074, line, col, "大输入临时文件打不开");
        size_t off = 0;
        while (off < inlen) {
            DWORD w = 0;
            if (!WriteFile(hfile, input + off, (DWORD)(inlen - off), &w, NULL) || !w) break;
            off += w;
        }
        SetFilePointer(hfile, 0, NULL, FILE_BEGIN);
        hin_child = hfile;
    } else {
        if (!CreatePipe(&hin_r, &hin_w, &sa, 0))
            maz_foreign_fail(1074, line, col, "stdin 管道创建失败");
        SetHandleInformation(hin_w, HANDLE_FLAG_INHERIT, 0);  /* 父端写端不继承 */
        hin_child = hin_r;
    }
    if (!CreatePipe(&hout_r, &hout_w, &sa, 0))
        maz_foreign_fail(1074, line, col, "stdout 管道创建失败");
    if (!CreatePipe(&herr_r, &herr_w, &sa, 0))
        maz_foreign_fail(1074, line, col, "stderr 管道创建失败");
    SetHandleInformation(hout_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(herr_r, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOA si; PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si)); memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si); si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = hin_child; si.hStdOutput = hout_w; si.hStdError = herr_w;
    char cmd[2048];
    snprintf(cmd, sizeof(cmd), "\"%s\" \"%s\"", interp, script);
    BOOL ok = CreateProcessA(NULL, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi);
    /* 父进程立刻关掉子进程端句柄 */
    if (hin_r) CloseHandle(hin_r);
    CloseHandle(hout_w); CloseHandle(herr_w);
    if (!ok) {
        if (hin_w) CloseHandle(hin_w);
        if (hfile) { CloseHandle(hfile); DeleteFileA(tmppath); }
        CloseHandle(hout_r); CloseHandle(herr_r);
        maz_foreign_fail(1074, line, col, "子进程启动失败: %s", cmd);
    }
    /* 先全写 input 再关 stdin (子进程契约: 读完 stdin 后才输出) */
    if (hin_w) {
        size_t off = 0;
        while (off < inlen) {
            DWORD w = 0;
            if (!WriteFile(hin_w, input + off, (DWORD)(inlen - off), &w, NULL) || !w) break;
            off += w;
        }
        CloseHandle(hin_w);
    }

    /* 读 stdout/stderr (PeekNamedPipe + 30s 超时) */
    FRawBuf ob, eb; fraw_init(&ob); fraw_init(&eb);
    DWORD t0 = GetTickCount();
    for (;;) {
        DWORD avail = 0; char buf[4096]; DWORD got = 0;
        if (PeekNamedPipe(hout_r, NULL, 0, NULL, &avail, NULL) && avail) {
            DWORD want = avail > sizeof(buf) ? sizeof(buf) : avail;
            if (ReadFile(hout_r, buf, want, &got, NULL) && got) fraw_append(&ob, buf, got);
        }
        avail = 0; got = 0;
        if (PeekNamedPipe(herr_r, NULL, 0, NULL, &avail, NULL) && avail) {
            DWORD want = avail > sizeof(buf) ? sizeof(buf) : avail;
            if (ReadFile(herr_r, buf, want, &got, NULL) && got) fraw_append(&eb, buf, got);
        }
        DWORD st = WaitForSingleObject(pi.hProcess, 0);
        DWORD peak = 0, epeak = 0;
        PeekNamedPipe(hout_r, NULL, 0, NULL, &peak, NULL);
        PeekNamedPipe(herr_r, NULL, 0, NULL, &epeak, NULL);
        if (st == WAIT_OBJECT_0 && !peak && !epeak) break;
        if (GetTickCount() - t0 > MAZ_FOREIGN_TIMEOUT_MS) {
            TerminateProcess(pi.hProcess, 1);
            CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
            CloseHandle(hout_r); CloseHandle(herr_r);
            if (hfile) { CloseHandle(hfile); DeleteFileA(tmppath); }
            free(ob.p); free(eb.p);
            maz_foreign_fail(1074, line, col, "外部运行时执行超时 (%d ms)",
                             MAZ_FOREIGN_TIMEOUT_MS);
        }
        Sleep(1);
    }
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    CloseHandle(hout_r); CloseHandle(herr_r);
    if (hfile) { CloseHandle(hfile); DeleteFileA(tmppath); }
    if (eb.p && *eb.p) { fprintf(stderr, "%s", eb.p); fflush(stderr); }  /* C14 */
    free(eb.p);
    if (code != 0)
        maz_foreign_fail(1074, line, col, "子进程非零退出 (退出码 %lu)",
                         (unsigned long)code);
    *out_text = ob.p ? ob.p : strdup("");
    return 0;
}

#else  /* POSIX */

int maz_foreign_exec(const char *interp, const char *script, const char *input,
                     char **out_text, int line, int col) {
    *out_text = NULL;
    if (!interp || !script)
        maz_foreign_fail(1075, line, col, "解释器或脚本路径为空");
    maz_foreign_audit(interp, script, line, col);
    size_t inlen = input ? strlen(input) : 0;
    int ip[2] = {-1, -1}, op[2] = {-1, -1}, ep[2] = {-1, -1};
    FILE *tmpf = NULL;
    int use_file = (inlen > MAZ_FOREIGN_FILE_THRESHOLD);
    if (!use_file && pipe(ip) != 0)
        maz_foreign_fail(1074, line, col, "stdin 管道创建失败");
    if (pipe(op) != 0) maz_foreign_fail(1074, line, col, "stdout 管道创建失败");
    if (pipe(ep) != 0) maz_foreign_fail(1074, line, col, "stderr 管道创建失败");
    if (use_file) {
        tmpf = tmpfile();
        if (!tmpf) maz_foreign_fail(1074, line, col, "大输入临时文件创建失败");
        if (inlen) fwrite(input, 1, inlen, tmpf);
        fflush(tmpf);
        lseek(fileno(tmpf), 0, SEEK_SET);
    }

    pid_t pid = fork();
    if (pid < 0) maz_foreign_fail(1074, line, col, "fork 失败, 子进程起不来");
    if (pid == 0) {
        if (use_file) dup2(fileno(tmpf), 0);
        else { dup2(ip[0], 0); close(ip[1]); }
        dup2(op[1], 1);
        dup2(ep[1], 2);
        close(ip[0]); close(op[0]); close(op[1]); close(ep[0]); close(ep[1]);
        char *av[3];
        av[0] = (char*)interp; av[1] = (char*)script; av[2] = NULL;
        execv(interp, av);
        _exit(127);
    }
    /* 父进程 */
    close(op[1]); close(ep[1]);
    if (use_file) { fclose(tmpf); }
    else {
        close(ip[0]);
        /* 先全写 stdin 再关: 子进程契约是"读完 stdin 后才输出", 故不会写管道满死锁 */
        size_t off = 0;
        while (off < inlen) {
            ssize_t w = write(ip[1], input + off, inlen - off);
            if (w <= 0) break;
            off += (size_t)w;
        }
        close(ip[1]);
    }

    FRawBuf ob, eb; fraw_init(&ob); fraw_init(&eb);
    struct pollfd fds[2];
    fds[0].fd = op[0]; fds[0].events = POLLIN;
    fds[1].fd = ep[0]; fds[1].events = POLLIN;
    int nfds = 2;
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        long ms = (now.tv_sec - t0.tv_sec) * 1000L + (now.tv_nsec - t0.tv_nsec) / 1000000L;
        if (ms > MAZ_FOREIGN_TIMEOUT_MS) {
            kill(pid, SIGKILL); waitpid(pid, NULL, 0);
            close(op[0]); close(ep[0]); free(ob.p); free(eb.p);
            maz_foreign_fail(1074, line, col, "外部运行时执行超时 (%d ms)",
                             MAZ_FOREIGN_TIMEOUT_MS);
        }
        int rc = poll(fds, nfds, 100);
        if (rc < 0) { if (errno == EINTR) continue; break; }
        int done = 0;
        for (int i = 0; i < nfds; i++) {
            if (fds[i].fd < 0 || !(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            char buf[4096];
            ssize_t n = read(fds[i].fd, buf, sizeof(buf));
            if (n > 0) fraw_append(i == 0 ? &ob : &eb, buf, (size_t)n);
            else { close(fds[i].fd); fds[i].fd = -1; }
        }
        for (int i = 0; i < nfds; i++) if (fds[i].fd >= 0) done = 1;
        if (!done) break;
    }
    int status = 0;
    /* 管道已 EOF, 子进程应已退出; 仍用带超时的 wait 兜底 */
    for (;;) {
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) break;
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        long ms = (now.tv_sec - t0.tv_sec) * 1000L + (now.tv_nsec - t0.tv_nsec) / 1000000L;
        if (ms > MAZ_FOREIGN_TIMEOUT_MS) {
            kill(pid, SIGKILL); waitpid(pid, NULL, 0);
            free(ob.p); free(eb.p);
            maz_foreign_fail(1074, line, col, "外部运行时执行超时 (%d ms)",
                             MAZ_FOREIGN_TIMEOUT_MS);
        }
        { struct timespec ts = {0, 1000000}; nanosleep(&ts, NULL); }
    }
    if (eb.p && *eb.p) { fprintf(stderr, "%s", eb.p); fflush(stderr); }  /* C14 */
    free(eb.p);
    int code = (WIFEXITED(status)) ? WEXITSTATUS(status) : 1;
    if (code != 0)
        maz_foreign_fail(1074, line, col, "子进程非零退出 (退出码 %d)", code);
    *out_text = ob.p ? ob.p : strdup("");
    return 0;
}

#endif

/* ========== Box 操作 ========== */

MazBox* maz_box_create(void) {
    return (MazBox*)maz_track(calloc(1, sizeof(MazBox)));
}

void maz_box_push(MazBox *b, int64_t item) {
    MAZ_ASSERT(b != NULL, "maz_box_push: box 指针为空");
    if (!b) return;
    if (b->size >= b->cap) {
        b->cap = b->cap ? b->cap * 2 : 4;
        b->items = (int64_t*)realloc(b->items, b->cap * sizeof(int64_t));
    }
    b->items[b->size++] = item;
}

int64_t maz_box_at(MazBox *b, int idx) {
    MAZ_ASSERT(b != NULL, "maz_box_at: box 指针为空");
    MAZ_ASSERT(idx >= 0, "maz_box_at: 索引不能为负数");
    if (!b || idx < 0 || idx >= b->size) {
        MAZ_ASSERT(idx < b->size, "maz_box_at: 索引越界");
        return 0;
    }
    return b->items[idx];
}

int maz_box_len(MazBox *b) {
    return b ? b->size : 0;
}

void maz_box_set(MazBox *b, int idx, int64_t val) {
    MAZ_ASSERT(b != NULL, "maz_box_set: box 指针为空");
    MAZ_ASSERT(idx >= 0, "maz_box_set: 索引不能为负数");
    if (!b || idx < 0) return;
    if (idx >= b->cap) {
        int newcap = b->cap ? b->cap : 4;
        while (newcap <= idx) newcap *= 2;
        int64_t *new_items = (int64_t*)realloc(b->items, newcap * sizeof(int64_t));
        if (!new_items) {
            fprintf(stderr, "maz_box_set: realloc 失败, 内存不足\n");
            return;
        }
        b->items = new_items;
        b->cap = newcap;
    }
    if (idx >= b->size) {
        for (int i = b->size; i < idx; i++) b->items[i] = 0;
        b->size = idx + 1;
    }
    b->items[idx] = val;
}

void maz_box_pop(MazBox *b) {
    MAZ_ASSERT(b != NULL, "maz_box_pop: box 指针为空");
    if (b && b->size > 0) b->size--;
}

void maz_box_clear(MazBox *b) {
    if (b) b->size = 0;
}

/* ========== 多线程 ========== */

long long maz_thread_create(long long func_ptr, long long arg) {
#if defined(_WIN32)
    /* Windows 线程实现 */
    HANDLE h = CreateThread(NULL, 0,
        (LPTHREAD_START_ROUTINE)(uintptr_t)func_ptr,
        (LPVOID)(uintptr_t)arg, 0, NULL);
    if (!h) return -1;
    return (long long)(uintptr_t)h;
#else
    pthread_t tid;
    int rc = pthread_create(&tid, NULL,
        (void*(*)(void*))(uintptr_t)func_ptr,
        (void*)(uintptr_t)arg);
    if (rc != 0) return -1;
    /* 安全转换 pthread_t -> int64_t:
     * Linux (glibc): pthread_t 是 unsigned long, 与指针大小一致
     * 通过 uintptr_t 中转确保大小端兼容 */
    return (long long)(uintptr_t)(unsigned long)tid;
#endif
}

long long maz_thread_join(long long tid) {
#if defined(_WIN32)
    HANDLE h = (HANDLE)(uintptr_t)tid;
    if (!h || h == INVALID_HANDLE_VALUE) return -1;
    WaitForSingleObject(h, INFINITE);
    DWORD exit_code = 0;
    GetExitCodeThread(h, &exit_code);
    CloseHandle(h);
    return (long long)exit_code;
#else
    pthread_t pt = (pthread_t)(unsigned long)(uintptr_t)tid;
    void *retval = NULL;
    int rc = pthread_join(pt, &retval);
    if (rc != 0) return -1;
    return (long long)(uintptr_t)retval;
#endif
}

int maz_thread_detach(long long tid) {
#if defined(_WIN32)
    HANDLE h = (HANDLE)(uintptr_t)tid;
    if (!h || h == INVALID_HANDLE_VALUE) return -1;
    CloseHandle(h);
    return 0;
#else
    pthread_t pt = (pthread_t)(unsigned long)(uintptr_t)tid;
    return pthread_detach(pt);
#endif
}

long long maz_mutex_create(void) {
#if defined(_WIN32)
    HANDLE h = CreateMutex(NULL, FALSE, NULL);
    return (long long)(uintptr_t)h;
#else
    pthread_mutex_t *mutex = (pthread_mutex_t*)maz_track(malloc(sizeof(pthread_mutex_t)));
    if (!mutex) return 0;
    pthread_mutex_init(mutex, NULL);
    return (long long)(uintptr_t)mutex;
#endif
}

int maz_mutex_lock(long long mutex) {
    if (!mutex) return -1;
#if defined(_WIN32)
    return WaitForSingleObject((HANDLE)(uintptr_t)mutex, INFINITE) == WAIT_OBJECT_0 ? 0 : -1;
#else
    return pthread_mutex_lock((pthread_mutex_t*)(uintptr_t)mutex);
#endif
}

int maz_mutex_unlock(long long mutex) {
    if (!mutex) return -1;
#if defined(_WIN32)
    return ReleaseMutex((HANDLE)(uintptr_t)mutex) ? 0 : -1;
#else
    return pthread_mutex_unlock((pthread_mutex_t*)(uintptr_t)mutex);
#endif
}

int maz_mutex_destroy(long long mutex) {
    if (!mutex) return -1;
#if defined(_WIN32)
    CloseHandle((HANDLE)(uintptr_t)mutex);
    return 0;
#else
    pthread_mutex_t *m = (pthread_mutex_t*)(uintptr_t)mutex;
    int rc = pthread_mutex_destroy(m);
    free(m);
    return rc;
#endif
}

/* ========== 跨平台网络操作 ========== */

/* 全局网络初始化标志，确保 WSAStartup 只调用一次 */
static int g_net_initialized = 0;

int maz_net_init(void) {
    if (g_net_initialized) return 0;
#if defined(_WIN32)
    WSADATA wsa_data;
    if (WSAStartup(MAKEWORD(2, 2), &wsa_data) != 0) {
        return -1;
    }
#endif
    g_net_initialized = 1;
    return 0;
}

void maz_net_cleanup(void) {
    if (!g_net_initialized) return;
#if defined(_WIN32)
    WSACleanup();
#endif
    g_net_initialized = 0;
}

int maz_net_errno(void) {
#if defined(_WIN32)
    return (int)WSAGetLastError();
#else
    return errno;
#endif
}

int maz_socket_create(int domain, int type, int protocol) {
    maz_net_init(); /* 确保网络子系统已初始化 */
#if defined(_WIN32)
    SOCKET s = socket(domain, type, protocol);
    if (s == INVALID_SOCKET) return -1;
    return (int)s;
#else
    return socket(domain, type, protocol);
#endif
}

int maz_socket_bind(int fd, void *addr, int addr_len) {
    MAZ_ASSERT(addr != NULL, "maz_socket_bind: addr 指针为空");
    if (!addr) return -1;
#if defined(_WIN32)
    return bind((SOCKET)fd, (const struct sockaddr*)addr, addr_len) == 0 ? 0 : -1;
#else
    return bind(fd, (const struct sockaddr*)addr, (socklen_t)addr_len) == 0 ? 0 : -1;
#endif
}

int maz_socket_listen(int fd, int backlog) {
#if defined(_WIN32)
    return listen((SOCKET)fd, backlog) == 0 ? 0 : -1;
#else
    return listen(fd, backlog) == 0 ? 0 : -1;
#endif
}

int maz_socket_accept(int fd, void *addr, void *addr_len_ptr) {
#if defined(_WIN32)
    SOCKET client = accept((SOCKET)fd, (struct sockaddr*)addr, (int*)addr_len_ptr);
    if (client == INVALID_SOCKET) return -1;
    return (int)client;
#else
    return accept(fd, (struct sockaddr*)addr, (socklen_t*)addr_len_ptr);
#endif
}

int maz_socket_connect(int fd, void *addr, int addr_len) {
    MAZ_ASSERT(addr != NULL, "maz_socket_connect: addr 指针为空");
    if (!addr) return -1;
#if defined(_WIN32)
    return connect((SOCKET)fd, (const struct sockaddr*)addr, addr_len) == 0 ? 0 : -1;
#else
    return connect(fd, (const struct sockaddr*)addr, (socklen_t)addr_len) == 0 ? 0 : -1;
#endif
}

int maz_socket_send(int fd, const char *data, int len) {
    MAZ_ASSERT(data != NULL, "maz_socket_send: data 指针为空");
    if (!data || len <= 0) return -1;
#if defined(_WIN32)
    int sent = send((SOCKET)fd, data, len, 0);
    return (sent == SOCKET_ERROR) ? -1 : sent;
#else
    ssize_t sent = send(fd, data, (size_t)len, 0);
    return (sent < 0) ? -1 : (int)sent;
#endif
}

int maz_socket_recv(int fd, char *buf, int buf_size) {
    MAZ_ASSERT(buf != NULL, "maz_socket_recv: buf 指针为空");
    if (!buf || buf_size <= 0) return -1;
#if defined(_WIN32)
    int recvd = recv((SOCKET)fd, buf, buf_size, 0);
    return (recvd == SOCKET_ERROR) ? -1 : recvd;
#else
    ssize_t recvd = recv(fd, buf, (size_t)buf_size, 0);
    return (recvd < 0) ? -1 : (int)recvd;
#endif
}

int maz_socket_close(int fd) {
#if defined(_WIN32)
    return closesocket((SOCKET)fd) == 0 ? 0 : -1;
#else
    return close(fd) == 0 ? 0 : -1;
#endif
}

int maz_socket_setopt(int fd, int level, int optname, int optval) {
#if defined(_WIN32)
    return setsockopt((SOCKET)fd, level, optname,
        (const char*)&optval, sizeof(optval)) == 0 ? 0 : -1;
#else
    return setsockopt(fd, level, optname, &optval, sizeof(optval)) == 0 ? 0 : -1;
#endif
}

int maz_dns_resolve(const char *hostname) {
    if (!hostname || !*hostname) return -1;
    maz_net_init(); /* 确保网络子系统已初始化 */

    /* 先尝试 inet_addr 判断是否为纯 IP 地址 */
    struct in_addr addr_check;
#if defined(_WIN32)
    addr_check.s_addr = inet_addr(hostname);
    if (addr_check.s_addr != INADDR_NONE) return (int)addr_check.s_addr;
#else
    if (inet_aton(hostname, &addr_check) != 0) return (int)addr_check.s_addr;
#endif

    /* DNS 查询 */
    struct hostent *he = gethostbyname(hostname);
    if (!he || !he->h_addr_list || !he->h_addr_list[0]) return -1;

    struct in_addr addr;
    memcpy(&addr, he->h_addr_list[0], sizeof(addr));
    return (int)addr.s_addr;
}

int maz_inet_addr(const char *ip_str) {
    if (!ip_str || !*ip_str) return -1;
#if defined(_WIN32)
    unsigned long addr = inet_addr(ip_str);
    return (addr == INADDR_NONE) ? -1 : (int)addr;
#else
    struct in_addr addr;
    if (inet_aton(ip_str, &addr) == 0) return -1;
    return (int)addr.s_addr;
#endif
}

char* maz_inet_ntoa(int ip_int) {
    struct in_addr addr;
    addr.s_addr = (unsigned int)ip_int;
    const char *s = inet_ntoa(addr);
    return maz_track(strdup(s ? s : "0.0.0.0"));
}

/* ========== TLS 加密传输 (基于 OpenSSL) ========== */

#if MAZ_ENABLE_OPENSSL

/* 单个 TLS 连接 */
typedef struct {
    SSL    *ssl;
    int     sock_fd;
    int     active;      /* 1 = 活跃, 0 = 已关闭/空闲 */
} MazTlsConn;

/* TLS 服务端上下文 */
typedef struct {
    SSL_CTX *ctx;
    int      active;
} MazTlsSrvCtx;

/* 连接池（动态扩容） */
static MazTlsConn  *g_tls_conns   = NULL;
static int          g_tls_conn_cap = 0;
static int          g_tls_conn_cnt = 0;

/* 服务端上下文池 */
static MazTlsSrvCtx *g_tls_srv_ctxs   = NULL;
static int           g_tls_srv_cap    = 0;
static int           g_tls_srv_cnt    = 0;

/* OpenSSL 一次性初始化 */
static int g_ssl_initialized = 0;

static void maz_tls_ensure_init(void) {
    if (g_ssl_initialized) return;
    SSL_library_init();
    SSL_load_error_strings();
    OpenSSL_add_all_algorithms();
    maz_net_init(); /* 确保网络子系统也初始化 */
    g_ssl_initialized = 1;
}

int maz_tls_init(void) {
    maz_tls_ensure_init();
    return 0;
}

void maz_tls_cleanup(void) {
    /* 关闭所有活跃 TLS 连接 */
    for (int i = 0; i < g_tls_conn_cnt; i++) {
        if (g_tls_conns[i].active) {
            SSL_shutdown(g_tls_conns[i].ssl);
            SSL_free(g_tls_conns[i].ssl);
            maz_socket_close(g_tls_conns[i].sock_fd);
            g_tls_conns[i].active = 0;
        }
    }
    /* 释放所有服务端上下文 */
    for (int i = 0; i < g_tls_srv_cnt; i++) {
        if (g_tls_srv_ctxs[i].active) {
            SSL_CTX_free(g_tls_srv_ctxs[i].ctx);
            g_tls_srv_ctxs[i].active = 0;
        }
    }
    g_tls_conn_cnt = 0;
    g_tls_srv_cnt = 0;
    if (g_ssl_initialized) {
        ERR_free_strings();
        EVP_cleanup();
#if OPENSSL_VERSION_NUMBER >= 0x10100000L
        OPENSSL_cleanup();
#endif
        /* 清理线程局部错误状态 (OpenSSL < 3.0) */
#if OPENSSL_VERSION_NUMBER < 0x30000000L
        ERR_remove_thread_state(NULL);
#endif
        g_ssl_initialized = 0;
    }
}

/* 分配一个新的 tls_fd 槽位 */
static int maz_tls_alloc_slot(void) {
    /* 先扫描已释放的槽位 */
    for (int i = 0; i < g_tls_conn_cnt; i++) {
        if (!g_tls_conns[i].active) return i;
    }
    /* 扩容 */
    if (g_tls_conn_cnt >= g_tls_conn_cap) {
        int new_cap = g_tls_conn_cap ? g_tls_conn_cap * 2 : 16;
        MazTlsConn *new_arr = (MazTlsConn*)realloc(g_tls_conns, new_cap * sizeof(MazTlsConn));
        if (!new_arr) return -1;
        g_tls_conns = new_arr;
        g_tls_conn_cap = new_cap;
    }
    return g_tls_conn_cnt++;
}

int maz_tls_connect(const char *hostname, int port) {
    maz_tls_ensure_init();
    if (!hostname || !*hostname || port <= 0 || port > 65535) return -1;

    /* DNS 解析 */
    int ip = maz_dns_resolve(hostname);
    if (ip == -1) return -1;

    /* 创建 TCP socket */
    int sock = maz_socket_create(2 /* AF_INET */, 1 /* SOCK_STREAM */, 0);
    if (sock < 0) return -1;

    /* 构造 sockaddr_in */
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = 2; /* AF_INET */
    addr.sin_port = (unsigned short)maz_htons(port);
    addr.sin_addr.s_addr = (unsigned int)ip;

    /* TCP 连接 */
    if (maz_socket_connect(sock, &addr, sizeof(addr)) != 0) {
        maz_socket_close(sock);
        return -1;
    }

    /* 创建 SSL 上下文（TLS 客户端方法） */
    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx) {
        maz_socket_close(sock);
        return -1;
    }

    /* 不验证证书（对应 --insecure，生产环境应设置证书） */
    SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, NULL);

    SSL *ssl = SSL_new(ctx);
    SSL_CTX_free(ctx); /* SSL_new 会增加 ctx 引用计数，可以释放 */
    if (!ssl) {
        maz_socket_close(sock);
        return -1;
    }

    SSL_set_fd(ssl, sock);

    /* TLS 握手 */
    if (SSL_connect(ssl) != 1) {
        SSL_free(ssl);
        maz_socket_close(sock);
        return -1;
    }

    /* 分配槽位 */
    int slot = maz_tls_alloc_slot();
    if (slot < 0) {
        SSL_free(ssl);
        maz_socket_close(sock);
        return -1;
    }

    g_tls_conns[slot].ssl     = ssl;
    g_tls_conns[slot].sock_fd = sock;
    g_tls_conns[slot].active  = 1;
    return slot;
}

int maz_tls_server_init(const char *cert_path, const char *key_path) {
    maz_tls_ensure_init();
    if (!cert_path || !*cert_path || !key_path || !*key_path) return -1;

    SSL_CTX *ctx = SSL_CTX_new(TLS_server_method());
    if (!ctx) return -1;

    /* 加载证书 */
    if (SSL_CTX_use_certificate_file(ctx, cert_path, SSL_FILETYPE_PEM) != 1) {
        SSL_CTX_free(ctx);
        return -1;
    }

    /* 加载私钥 */
    if (SSL_CTX_use_PrivateKey_file(ctx, key_path, SSL_FILETYPE_PEM) != 1) {
        SSL_CTX_free(ctx);
        return -1;
    }

    /* 验证私钥与证书匹配 */
    if (SSL_CTX_check_private_key(ctx) != 1) {
        SSL_CTX_free(ctx);
        return -1;
    }

    /* 扩容服务端上下文池 */
    if (g_tls_srv_cnt >= g_tls_srv_cap) {
        int new_cap = g_tls_srv_cap ? g_tls_srv_cap * 2 : 8;
        MazTlsSrvCtx *new_arr = (MazTlsSrvCtx*)realloc(g_tls_srv_ctxs, new_cap * sizeof(MazTlsSrvCtx));
        if (!new_arr) {
            SSL_CTX_free(ctx);
            return -1;
        }
        g_tls_srv_ctxs = new_arr;
        g_tls_srv_cap = new_cap;
    }

    int idx = g_tls_srv_cnt++;
    g_tls_srv_ctxs[idx].ctx    = ctx;
    g_tls_srv_ctxs[idx].active = 1;
    return idx;
}

int maz_tls_server_accept(int ctx_handle, int socket_fd) {
    maz_tls_ensure_init();
    if (ctx_handle < 0 || ctx_handle >= g_tls_srv_cnt) return -1;
    if (!g_tls_srv_ctxs[ctx_handle].active) return -1;
    if (socket_fd < 0) return -1;

    SSL_CTX *ctx = g_tls_srv_ctxs[ctx_handle].ctx;
    SSL *ssl = SSL_new(ctx);
    if (!ssl) return -1;

    SSL_set_fd(ssl, socket_fd);

    /* TLS 握手（服务端） */
    if (SSL_accept(ssl) != 1) {
        int err = SSL_get_error(ssl, -1);
        (void)err;
        SSL_free(ssl);
        close(socket_fd);
        return -1;
    }

    int slot = maz_tls_alloc_slot();
    if (slot < 0) {
        SSL_free(ssl);
        close(socket_fd);
        return -1;
    }

    g_tls_conns[slot].ssl     = ssl;
    g_tls_conns[slot].sock_fd = socket_fd;
    g_tls_conns[slot].active  = 1;
    return slot;
}

int maz_tls_send(int tls_fd, const char *data, int len) {
    MAZ_ASSERT(data != NULL, "maz_tls_send: data 指针为空");
    if (!data || len <= 0) return -1;
    if (tls_fd < 0 || tls_fd >= g_tls_conn_cnt) return -1;
    if (!g_tls_conns[tls_fd].active) return -1;

    int sent = SSL_write(g_tls_conns[tls_fd].ssl, data, len);
    return (sent <= 0) ? -1 : sent;
}

int maz_tls_recv(int tls_fd, char *buf, int buf_size) {
    MAZ_ASSERT(buf != NULL, "maz_tls_recv: buf 指针为空");
    if (!buf || buf_size <= 0) return -1;
    if (tls_fd < 0 || tls_fd >= g_tls_conn_cnt) return -1;
    if (!g_tls_conns[tls_fd].active) return -1;

    int recvd = SSL_read(g_tls_conns[tls_fd].ssl, buf, buf_size);
    return (recvd <= 0) ? -1 : recvd;
}

int maz_tls_close(int tls_fd) {
    if (tls_fd < 0 || tls_fd >= g_tls_conn_cnt) return -1;
    if (!g_tls_conns[tls_fd].active) return -1;

    SSL_shutdown(g_tls_conns[tls_fd].ssl);
    SSL_free(g_tls_conns[tls_fd].ssl);
    maz_socket_close(g_tls_conns[tls_fd].sock_fd);
    g_tls_conns[tls_fd].active = 0;
    return 0;
}

#else /* !MAZ_ENABLE_OPENSSL: 无 OpenSSL 环境（Windows/MinGW）的桩实现 */

int  maz_tls_init(void) { return -1; }
void maz_tls_cleanup(void) {}
int  maz_tls_connect(const char *hostname, int port) {
    (void)hostname; (void)port; return -1;
}
int  maz_tls_server_init(const char *cert_path, const char *key_path) {
    (void)cert_path; (void)key_path; return -1;
}
int  maz_tls_server_accept(int ctx_handle, int socket_fd) {
    (void)ctx_handle; (void)socket_fd; return -1;
}
int  maz_tls_send(int tls_fd, const char *data, int len) {
    (void)tls_fd; (void)data; (void)len; return -1;
}
int  maz_tls_recv(int tls_fd, char *buf, int buf_size) {
    (void)tls_fd; (void)buf; (void)buf_size; return -1;
}
int  maz_tls_close(int tls_fd) { (void)tls_fd; return -1; }

#endif /* MAZ_ENABLE_OPENSSL */

/* ========== 内存管理 ========== */

void maz_free(void *p) {
    /* 从追踪链表中移除并释放 */
    MazAllocNode **pp = &g_alloc_head;
    while (*pp) {
        if ((*pp)->ptr == p) {
            MazAllocNode *node = *pp;
            *pp = node->next;
            free(node);
            break;
        }
        pp = &(*pp)->next;
    }
    free(p);
}

void maz_box_free(MazBox *b) {
    if (!b) return;
    if (b->items) free(b->items);
    maz_free(b);
}

char* maz_str_assign(char **dst, char *newval) {
    /* 释放旧值（如果在追踪列表中），赋新值 */
    if (dst && *dst) maz_free(*dst);
    if (dst) *dst = newval;
    return newval;
}

/* ========== 生命周期 ========== */

void maz_init(void) {
    g_alloc_head = NULL;
}

void maz_cleanup(void) {
    /* 释放所有追踪的堆分配 */
    MazAllocNode *node = g_alloc_head;
    while (node) {
        MazAllocNode *next = node->next;
        /* 注意：box 的 items 数组未被追踪，需要单独处理 */
        free(node->ptr);
        free(node);
        node = next;
    }
    g_alloc_head = NULL;
}

/* ========== 方法调用包装 (返回 box 自身以支持链式调用) ========== */
MazBox* __maz_method_push(MazBox *b, int64_t item) {
    if (b) maz_box_push(b, item);
    return b;
}
MazBox* __maz_method_pop(MazBox *b) {
    if (b) maz_box_pop(b);
    return b;
}
MazBox* __maz_method_clear(MazBox *b) {
    if (b) maz_box_clear(b);
    return b;
}

/* M2S10: core 层扩展方法 — C 回退路径与直译三目标同语义 */
int64_t __maz_method_sum(MazBox *b) {
    if (!b || !b->items || b->size <= 0) return 0;
    int64_t s = 0;
    for (int64_t i = 0; i < b->size; i++) s += b->items[i];
    return s;
}
MazBox* __maz_method_reverse(MazBox *b) {
    if (!b || !b->items || b->size <= 1) return b;
    int64_t i = 0, j = b->size - 1;
    while (i < j) {
        int64_t t = b->items[i];
        b->items[i] = b->items[j];
        b->items[j] = t;
        i++; j--;
    }
    return b;
}
int64_t __maz_method_find(const char *a, const char *b) {
    if (!b) return -1;
    if (!*b) return 0;
    if (!a) return -1;
    const char *p = strstr(a, b);
    return p ? (int64_t)(p - a) : -1;
}

/* ========== live/die (兼容函数) ========== */
int __maz_live(const char *s) {
    return s ? 1 : 0;
}
int __maz_die(const char *s) {
    (void)s;
    return 0;
}