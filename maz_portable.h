/*
 * maz_portable.h - 跨平台兼容层 (Windows / Linux / macOS)
 *
 * 统一封装以下平台差异，供 mazc.c 与 mazc_gui.cpp 共同使用：
 *   - 临时目录与临时文件路径
 *   - system() 调用的编译器 / 归档器 / 删除命令 / 空设备重定向
 *   - getpid / 路径分隔符
 *
 * 设计目标：Windows 上只需 g++（MinGW-w64），Linux 上也保持原有行为。
 */

#ifndef MAZ_PORTABLE_H
#define MAZ_PORTABLE_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32) || defined(__MINGW32__) || defined(__CYGWIN__)
#  define MAZ_WINDOWS 1
#else
#  define MAZ_WINDOWS 0
#endif

/* ---------- getpid / POSIX I/O ----------
 * MinGW-w64 提供 <unistd.h> 与 <io.h>，含 pipe/dup/dup2/read/close 声明。 */
#if MAZ_WINDOWS
#  include <process.h>
#  include <io.h>
#  include <fcntl.h>
#  include <unistd.h>
   typedef unsigned long maz_dword_t;  /* 供 GetModuleFileNameA 精简声明使用 */
#  define maz_getpid() _getpid()
   /* MinGW-w64 使用下划线前缀的 POSIX I/O 函数 */
#  define pipe(fds)     _pipe(fds, 4096, _O_BINARY)
#  define dup(fd)       _dup(fd)
#  define dup2(a, b)    _dup2(a, b)
#  define close(fd)     _close(fd)
#  define read(fd,b,n)  _read(fd, b, n)
#else
#  include <unistd.h>
#  define maz_getpid() getpid()
#endif

/* ---------- 路径分隔符 ---------- */
#if MAZ_WINDOWS
#  define MAZ_PATH_SEP '\\'
#  define MAZ_PATH_SEP_STR "\\"
#else
#  define MAZ_PATH_SEP '/'
#  define MAZ_PATH_SEP_STR "/"
#endif

/* ---------- 外部工具（可用编译器 -D 覆盖） ---------- */
#ifndef MAZ_CC
#  if MAZ_WINDOWS
#    define MAZ_CC "gcc"
#  else
#    define MAZ_CC "cc"
#  endif
#endif
#ifndef MAZ_CLANG
#  define MAZ_CLANG "clang"
#endif
#ifndef MAZ_AR
#  define MAZ_AR "ar"
#endif
#ifndef MAZ_RM
#  if MAZ_WINDOWS
#    define MAZ_RM "del /q"
#  else
#    define MAZ_RM "rm -f"
#  endif
#endif
#ifndef MAZ_NULLDEV
#  if MAZ_WINDOWS
#    define MAZ_NULLDEV "NUL"
#  else
#    define MAZ_NULLDEV "/dev/null"
#  endif
#endif
/*  EXE 模式链接所需的网络/加密库。
 *  Windows/MinGW: HTTPS/TLS 用桩实现（无需 libcurl/OpenSSL），但 socket 代码
 *    需要 ws2_32；Linux: 保留完整 HTTPS/TLS 支持。可用 -D 覆盖。 */
#ifndef MAZ_NET_LIBS
#  if MAZ_WINDOWS
#    define MAZ_NET_LIBS "-lws2_32"
#  else
#    define MAZ_NET_LIBS "-lcurl -lssl -lcrypto"
#  endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

#if MAZ_WINDOWS
/* 精简声明 GetModuleFileNameA：避免引入 windows.h 污染命名空间
 * （windows.h 定义了 TokenType，与 mazc.c 的 typedef 冲突）。
 * 放在 extern "C" 内，确保 C++ 编译时按 C 符号链接 kernel32。 */
extern maz_dword_t GetModuleFileNameA(void *hModule, char *lpFilename, maz_dword_t nSize);
#endif

/* 返回临时目录（不带尾部分隔符）。
 * Windows: 依次尝试 TMP / TEMP，回退 "."；其它平台回退 "/tmp"。 */
static const char *maz_temp_dir(void) {
#if MAZ_WINDOWS
    static char dir[512];
    static int initialized = 0;
    if (!initialized) {
        const char *e = getenv("TMP");
        if (!e || !*e) e = getenv("TEMP");
        if (e && *e) {
            strncpy(dir, e, sizeof(dir) - 1);
            dir[sizeof(dir) - 1] = '\0';
            /* 去掉尾部分隔符 */
            size_t n = strlen(dir);
            while (n > 0 && (dir[n-1] == '\\' || dir[n-1] == '/')) dir[--n] = '\0';
        } else {
            strcpy(dir, ".");
        }
        initialized = 1;
    }
    return dir;
#else
    const char *e = getenv("TMPDIR");
    return (e && *e) ? e : "/tmp";
#endif
}

/* 生成临时文件路径：{tempdir}/{prefix}_{tag}{ext} */
static void maz_temp_path(char *buf, size_t n, const char *prefix, int tag, const char *ext) {
    snprintf(buf, n, "%s%c%s_%d%s", maz_temp_dir(), MAZ_PATH_SEP, prefix, tag, ext);
}

/* 返回当前可执行文件所在目录（不带尾部分隔符），写入 buf。
 * 双击 GUI exe 时工作目录可能不是 exe 目录，用它定位同目录的运行时库/源码。 */
static void maz_exe_dir(char *buf, size_t n) {
    buf[0] = '\0';
#if MAZ_WINDOWS
    {
        maz_dword_t len = GetModuleFileNameA(NULL, buf, (maz_dword_t)n - 1);
        if (len > 0) buf[len] = '\0';
    }
#else
    {
        ssize_t len = readlink("/proc/self/exe", buf, n - 1);
        if (len > 0) buf[len] = '\0';
    }
#endif
    if (buf[0]) {
        char *slash = NULL;
        for (char *p = buf; *p; ++p) {
            if (*p == MAZ_PATH_SEP || *p == '/') slash = p;
        }
        if (slash && slash != buf) *slash = '\0';
        else if (slash == buf) buf[1] = '\0';
    }
    if (!buf[0]) strcpy(buf, ".");
}

/* 判断路径是否为本编译器生成的临时文件（按文件名前缀 mazc_ 判断） */
static int maz_is_own_temp(const char *path) {
    if (!path) return 0;
    const char *name = path;
    for (const char *p = path; *p; ++p) {
        if (*p == MAZ_PATH_SEP || *p == '/') name = p + 1;
    }
    return strncmp(name, "mazc_", 5) == 0;
}

/* 返回路径的目录部分，写入 buf */
static void maz_dirname(char *buf, size_t n, const char *path) {
    const char *end = NULL;
    for (const char *p = path; *p; ++p) {
        if (*p == MAZ_PATH_SEP || *p == '/') end = p;
    }
    if (!end || end == path) {
        snprintf(buf, n, ".");
    } else {
        size_t len = (size_t)(end - path);
        if (len >= n) len = n - 1;
        memcpy(buf, path, len);
        buf[len] = '\0';
    }
}

#ifdef __cplusplus
}
#endif

#endif /* MAZ_PORTABLE_H */
