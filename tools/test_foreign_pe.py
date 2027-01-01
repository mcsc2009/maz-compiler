#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""P3 原生 PE 外部运行时编排回归: R3 重布局 / IAT 扩项 / helper 机器码实跑。

自包含: 临时目录内编译 mazc, 生成直译 PE, 然后
  (1) 静态核对 PE 头、导入表 17 项、ILT/IAT 分离且不重叠、代码段 0x1400;
  (2) 把 PE 里嵌入的 Win32 helper 机器码原样 mmap 到固定地址, 在 Linux 上
      **真实执行** mh_foreign_next_line / atoi / atod / char (换值解析路径),
      这些 helper 不调 Win32 API, 只走 mh_alloc 的固定数据段;
  (3) 核对 ELF/WASM 目标仍按 P4/沙箱边界明确拒绝, 不假装能跑;
  (4) 全 IAT 桩 (17 项 Win32 API 用 Linux 原语实现) 在 Linux 上**全程动态执行**
      PE 生成代码 + mh_foreign_exec: 正常值往返 / E1071 / E1072 / E1073 /
      E1074 / §9 运行期路径变量, 不再记 SKIP。无 wine 也能覆盖 spawn 全链路。
      S7 扩展档 (代码搬到堆之后 RVA 0x2014000) 同样由本桩动态加载 3 个节并
      真跑 spawn 全链路 —— 这是对 helper blob 内 31 项 IAT REL32 patch 的
      动态验证, 不只是静态核对。S8+ 的 VirtualAlloc/VirtualFree 桩让 PE
      helper 的堆增长路径也能在 Linux 上真跑。
"""
import os, re, sys, shutil, struct, subprocess, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HOST_CC = 'gcc'
CODE_RVA = 0x1400
IMP_SIZE = 0x400
ILT_RVA = 0x1200
IAT_RVA = 0x1300
IMP_NAMES = [
    'GetStdHandle', 'WriteFile', 'ExitProcess', 'ReadFile', 'CreateFileA',
    'GetFileSize', 'CloseHandle', 'CreatePipe', 'SetHandleInformation',
    'CreateProcessA', 'PeekNamedPipe', 'WaitForSingleObject',
    'GetExitCodeProcess', 'TerminateProcess', 'GetTickCount',
    'VirtualAlloc', 'VirtualFree',
]

# 全 IAT 桩: 按 PE 节头把每个节原样 mmap 到 0x400000 + RVA (S7 扩展档会多
# 一个 .text2 节, span 由节头动态算出), 17 个 IAT 槽填成 ms_abi 桩
# (用 pipe/fork/execv/ioctl/waitpid 等 Linux 原语模拟 Win32 API),
# 然后从 PE 入口跳进去真跑。这样 PE 生成代码 + 内嵌 helper blob +
# mh_foreign_exec 的 spawn 全链路都在 Linux 上动态验证, 无需 wine。
SPAWN_HARNESS = r'''#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <signal.h>
#include <setjmp.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>

#define BASE 0x400000ull
#define HPROC_TAG 0x100000000ull   /* 进程 handle 与 fd handle 区分 */

typedef struct { uint64_t a, b; } R;
static jmp_buf jb;
static int exit_code = -1;
static pid_t g_pid = -1;
static int g_exited = 0, g_code = 1;

/* Win64 STARTUPINFOA (104B) / PROCESS_INFORMATION (24B) */
typedef struct {
    uint32_t cb;
    char *lpReserved, *lpDesktop, *lpTitle;
    uint32_t dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars,
             dwFillAttribute, dwFlags;
    uint16_t wShowWindow, cbReserved2;
    unsigned char *lpReserved2;
    uint64_t hStdInput, hStdOutput, hStdError;
} SI;
typedef struct { uint64_t hProcess, hThread; uint32_t dwProcessId, dwThreadId; } PI;

static uint64_t g_stdin_fd = 0;
static uint64_t __attribute__((ms_abi)) stub_GetStdHandle(int32_t n) {
    if (n == (int32_t)-10) return g_stdin_fd;   /* STD_INPUT_HANDLE */
    return (n == (int32_t)-12) ? 2 : 1;
}
static int __attribute__((ms_abi)) stub_WriteFile(uint64_t h, const void *b,
                                                  uint32_t l, uint32_t *w, void *o) {
    ssize_t n = write((int)h, b, l);
    if (n < 0) n = 0;
    if (w) *w = (uint32_t)n;
    return 1;
}
static int __attribute__((ms_abi)) stub_ReadFile(uint64_t h, void *b,
                                                 uint32_t l, uint32_t *g, void *o) {
    ssize_t n = read((int)h, b, l);
    if (n < 0) n = 0;
    if (g) *g = (uint32_t)n;
    return 1;
}
static void __attribute__((ms_abi)) stub_ExitProcess(uint32_t c) {
    exit_code = (int)c; longjmp(jb, 1);
}
static uint64_t __attribute__((ms_abi)) stub_CreateFileA(const char *path,
        uint32_t acc, uint32_t share, void *sec, uint32_t disp, uint32_t flg, void *tpl) {
    int fd = open(path, O_RDONLY);
    return fd < 0 ? (uint64_t)-1 : (uint64_t)fd;
}
static uint32_t __attribute__((ms_abi)) stub_GetFileSize(uint64_t h, uint32_t *hi) {
    (void)h; if (hi) *hi = 0; return 0;
}
static int __attribute__((ms_abi)) stub_CloseHandle(uint64_t h) {
    if ((h & HPROC_TAG) == HPROC_TAG) return 1;   /* 进程/线程 handle 不是 fd */
    close((int)h);
    return 1;
}
static int __attribute__((ms_abi)) stub_CreatePipe(uint64_t *r, uint64_t *w,
                                                   void *sa, uint32_t sz) {
    int fds[2];
    if (pipe(fds) < 0) return 0;
    *r = (uint64_t)fds[0]; *w = (uint64_t)fds[1];
    return 1;
}
static int __attribute__((ms_abi)) stub_SetHandleInformation(uint64_t h,
                                                            uint32_t mask, uint32_t flags) {
    if (flags == 0) fcntl((int)h, F_SETFD, FD_CLOEXEC);
    return 1;
}
static int __attribute__((ms_abi)) stub_CreateProcessA(const char *app, char *cmd,
        void *pa, void *ta, int inherit, uint32_t flags, void *env,
        const char *dir, SI *si, PI *pi) {
    (void)app; (void)pa; (void)ta; (void)inherit; (void)flags; (void)env; (void)dir;
    if (!cmd || !si || !pi) return 0;
    if (si->cb != sizeof(SI)) {
        fprintf(stderr, "[spawn-stub] STARTUPINFOA cb=%u expect=%zu\n", si->cb, sizeof(SI));
        return 0;
    }
    char ip[512], sp[512];
    const char *p = cmd; int i = 0;
    if (*p == '"') p++;
    while (*p && *p != '"' && i < 511) ip[i++] = *p++;
    ip[i] = 0;
    if (*p == '"') p++;               /* 越过第一个结束引号 */
    while (*p && *p != '"') p++;      /* 跳过中间的空白 */
    if (*p == '"') p++;               /* 越过第二个起始引号 */
    i = 0;
    while (*p && *p != '"' && i < 511) sp[i++] = *p++;
    sp[i] = 0;
    g_pid = fork();
    if (g_pid < 0) return 0;
    if (g_pid == 0) {
        dup2((int)si->hStdInput, 0);
        dup2((int)si->hStdOutput, 1);
        dup2((int)si->hStdError, 2);
        char *av[3]; av[0] = ip; av[1] = sp; av[2] = 0;
        execv(ip, av);
        _exit(127);
    }
    g_exited = 0; g_code = 1;
    pi->hProcess = HPROC_TAG | (uint64_t)g_pid;
    pi->hThread  = HPROC_TAG | (uint64_t)g_pid;
    pi->dwProcessId = (uint32_t)g_pid; pi->dwThreadId = (uint32_t)g_pid;
    return 1;
}
static int __attribute__((ms_abi)) stub_PeekNamedPipe(uint64_t h, void *buf,
        uint32_t n, uint32_t *rd, uint32_t *av, uint32_t *left) {
    (void)buf; (void)n; (void)rd; (void)left;
    int a = 0;
    ioctl((int)h, FIONREAD, &a);
    if (av) *av = (uint32_t)a;
    return 1;
}
static uint32_t __attribute__((ms_abi)) stub_WaitForSingleObject(uint64_t h, uint32_t ms) {
    (void)h;
    if (g_exited) return 0;
    int st = 0;
    pid_t r = waitpid(g_pid, &st, WNOHANG);
    if (r == g_pid) {
        g_exited = 1;
        g_code = WIFEXITED(st) ? WEXITSTATUS(st) : 1;
        return 0;   /* WAIT_OBJECT_0 */
    }
    if (ms) { struct timespec ts = {0, (long)ms * 1000000L}; nanosleep(&ts, 0); }
    return 0x102;  /* WAIT_TIMEOUT */
}
static int __attribute__((ms_abi)) stub_GetExitCodeProcess(uint64_t h, uint32_t *code) {
    (void)h; if (code) *code = (uint32_t)g_code; return 1;
}
static int __attribute__((ms_abi)) stub_TerminateProcess(uint64_t h, uint32_t c) {
    (void)h; (void)c; if (g_pid > 0) kill(g_pid, SIGKILL); return 1;
}
static uint32_t __attribute__((ms_abi)) stub_GetTickCount(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000ull + ts.tv_nsec / 1000000ull);
}
/* S8+: VirtualAlloc/VirtualFree 用 Linux 匿名映射模拟。helper 在映射基址
 * (mbase) 写了 total 供归还, 桩读同一个字段拿长度 (真实 Windows 的
 * MEM_RELEASE 要求 dwSize=0, 故 helper 侧不传长度)。 */
static uint64_t __attribute__((ms_abi)) stub_VirtualAlloc(uint64_t addr,
        uint64_t size, uint32_t type, uint32_t prot) {
    (void)addr; (void)type; (void)prot;
    void *p = mmap(NULL, (size_t)size, PROT_READ|PROT_WRITE|PROT_EXEC,
                   MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
    return (p == MAP_FAILED) ? 0 : (uint64_t)(uintptr_t)p;
}
static int __attribute__((ms_abi)) stub_VirtualFree(uint64_t addr,
        uint64_t size, uint32_t type) {
    (void)size; (void)type;
    uint64_t total = *(volatile uint64_t *)addr;
    if (total < 4096 || total > (1ull << 40)) return 0;
    return munmap((void *)(uintptr_t)addr, (size_t)total) == 0;
}
static uint64_t __attribute__((ms_abi)) stub_zero(void) { return 0; }

#include <ucontext.h>
static void segv(int s, siginfo_t *si, void *v) {
    (void)s; (void)si;
    ucontext_t *uc = (ucontext_t *)v;
    fprintf(stderr, "[spawn-stub] SEGV rip=0x%llx rsp=0x%llx\n",
            (unsigned long long)uc->uc_mcontext.gregs[REG_RIP],
            (unsigned long long)uc->uc_mcontext.gregs[REG_RSP]);
    _exit(99);
}
int main(int argc, char **argv) {
    struct sigaction sa = {0};
    sa.sa_sigaction = segv; sa.sa_flags = SA_SIGINFO; sigaction(SIGSEGV, &sa, 0);
    FILE *f = fopen(argv[1], "rb");
    if (!f) { fprintf(stderr, "[spawn-stub] open pe fail\n"); return 2; }
    uint32_t peh, ep_rva;
    fseek(f, 0x3c, SEEK_SET); fread(&peh, 4, 1, f);
    uint32_t coff = peh + 4;
    uint16_t nsec, optsz;
    fseek(f, coff + 2, SEEK_SET);  fread(&nsec, 2, 1, f);
    fseek(f, coff + 16, SEEK_SET); fread(&optsz, 2, 1, f);
    uint32_t opt = coff + 20, sh = opt + optsz;
    fseek(f, opt + 16, SEEK_SET);  fread(&ep_rva, 4, 1, f);
    /* S7: 节数可为 2 (紧凑档) 或 3 (扩展档 .text2); 逐节读头, span 由
     * 最大 (RVA + max(VirtualSize, SizeOfRawData)) 动态算出, 覆盖堆之后的
     * 代码段。扩展档入口 RVA >= 0x2014000, 也必须落在这个 mmap 区间内。 */
    typedef struct { char nm[8]; uint32_t vsize, vaddr, rsize, roff; } SEC;
    SEC secs[8];
    if (nsec > 8) { fprintf(stderr, "[spawn-stub] too many sections\n"); return 2; }
    uint64_t maxend = 0;
    for (int i = 0; i < nsec; i++) {
        unsigned char h[40];
        fseek(f, sh + i * 40, SEEK_SET); fread(h, 1, 40, f);
        memcpy(secs[i].nm, h, 8);
        secs[i].vsize = *(uint32_t*)(h + 8);
        secs[i].vaddr = *(uint32_t*)(h + 12);
        secs[i].rsize = *(uint32_t*)(h + 16);
        secs[i].roff  = *(uint32_t*)(h + 20);
        uint64_t end = (uint64_t)secs[i].vaddr +
                       (secs[i].vsize > secs[i].rsize ? secs[i].vsize : secs[i].rsize);
        if (end > maxend) maxend = end;
        fprintf(stderr, "[spawn-stub] sec %d %-8.8s va=0x%x vs=0x%x rs=0x%x off=0x%x\n",
                i, secs[i].nm, secs[i].vaddr, secs[i].vsize, secs[i].rsize, secs[i].roff);
    }
    size_t span = (size_t)((maxend + 0xFFFull) & ~(uint64_t)0xFFF);
    if (span < 0x2014000ull) span = 0x2014000ull; /* 至少覆盖 32MB 堆 BSS */
    fprintf(stderr, "[spawn-stub] nsec=%d ep=0x%x span=0x%zx\n", nsec, ep_rva, span);
    void *m = mmap((void*)BASE, span, PROT_READ|PROT_WRITE|PROT_EXEC,
                   MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED, -1, 0);
    if (m != (void*)BASE) { fprintf(stderr, "[spawn-stub] mmap fail\n"); return 2; }
    g_stdin_fd = (argc > 2) ? (uint64_t)open(argv[2], O_RDONLY) : 0;
    for (int i = 0; i < nsec; i++) {
        size_t nread = secs[i].rsize;
        /* .data 的 VirtualSize 是 32MB BSS (零填充), 文件内只有 64KB 有效数据 */
        if (secs[i].vaddr == 0x4000 && nread > 0x10000) nread = 0x10000;
        fseek(f, secs[i].roff, SEEK_SET);
        fread((void*)(BASE + secs[i].vaddr), 1, nread, f);
    }
    fclose(f);
    volatile uint64_t *iat = (volatile uint64_t *)0x401300ull;
    for (int i = 0; i < 17; i++) iat[i] = (uint64_t)(uintptr_t)&stub_zero;
    iat[0]  = (uint64_t)(uintptr_t)&stub_GetStdHandle;
    iat[1]  = (uint64_t)(uintptr_t)&stub_WriteFile;
    iat[2]  = (uint64_t)(uintptr_t)&stub_ExitProcess;
    iat[3]  = (uint64_t)(uintptr_t)&stub_ReadFile;
    iat[4]  = (uint64_t)(uintptr_t)&stub_CreateFileA;
    iat[5]  = (uint64_t)(uintptr_t)&stub_GetFileSize;
    iat[6]  = (uint64_t)(uintptr_t)&stub_CloseHandle;
    iat[7]  = (uint64_t)(uintptr_t)&stub_CreatePipe;
    iat[8]  = (uint64_t)(uintptr_t)&stub_SetHandleInformation;
    iat[9]  = (uint64_t)(uintptr_t)&stub_CreateProcessA;
    iat[10] = (uint64_t)(uintptr_t)&stub_PeekNamedPipe;
    iat[11] = (uint64_t)(uintptr_t)&stub_WaitForSingleObject;
    iat[12] = (uint64_t)(uintptr_t)&stub_GetExitCodeProcess;
    iat[13] = (uint64_t)(uintptr_t)&stub_TerminateProcess;
    iat[14] = (uint64_t)(uintptr_t)&stub_GetTickCount;
    iat[15] = (uint64_t)(uintptr_t)&stub_VirtualAlloc;
    iat[16] = (uint64_t)(uintptr_t)&stub_VirtualFree;
    void (*entry)(void) = (void (*)(void))(BASE + ep_rva);
    if (setjmp(jb) == 0) entry();
    fprintf(stderr, "[spawn-stub] exit=%d\n", exit_code);
    return 0;
}
'''

def main():
    tmp = tempfile.mkdtemp(prefix='maz_foreign_pe_')
    ok = True
    skipped = []
    try:
        def run(args, stdin=None, **kw):
            return subprocess.run(args, cwd=tmp, input=stdin,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                  text=True, **kw)

        def w(name, text):
            with open(os.path.join(tmp, name), 'w', encoding='utf-8') as f:
                f.write(text)

        def check(name, cond, detail=''):
            nonlocal ok
            ok &= bool(cond)
            print('%-58s %-5s %s' % (name, 'OK' if cond else 'FAIL', detail))

        mazc = os.path.join(tmp, 'mazc')
        r = run([HOST_CC, '-O2', '-std=c99', '-w', '-DMAZ_NET_LIBS=', '-D_GNU_SOURCE',
                 os.path.join(ROOT, 'mazc.c'), '-o', mazc, '-lm'])
        if r.returncode:
            print('编译 mazc 失败:\n' + r.stderr[-2000:]); return 1

        # 目标样例 (P5 未完, 原生后端用不同名字避免同名多类型槽冲突)
        SRC = '''set Python <== ("/usr/bin/python3").
main {
  create a(int),b(long),c(double),user_in(long long).
  user_in(long long) <== 42.
  let Python run ("std.py") {
    out ==> user_in(long long).
    in <== a(int) <== b(long) <== c(double).
  }
  out ==> a(int) ==> "," ==> b(long) ==> "," ==> c(double) ==> next.
}
'''
        w('t.txt', SRC)
        w('std.py', 'import sys\nsys.stdin.read()\nprint(7)\nprint(8)\nprint(3.5)\n')
        r = run([mazc, '--allow-runtime', '--target', 'windows-x86_64',
                 't.txt', '-o', 'native.exe'])
        check('P3 直译 PE 生成且无 E2001 回退',
              r.returncode == 0 and 'E2001' not in r.stderr
              and os.path.exists(os.path.join(tmp, 'native.exe')),
              r.stderr.strip()[:200])
        if r.returncode:
            print(r.stderr); return 1
        d = open(os.path.join(tmp, 'native.exe'), 'rb').read()

        # ---- PE 头 ----
        peh = struct.unpack_from('<I', d, 0x3c)[0]
        ep_rva, base_code = struct.unpack_from('<II', d, peh + 24 + 16)
        imp_rva, imp_sz = struct.unpack_from('<II', d, peh + 24 + 112 + 8)
        iat_rva, iat_sz = struct.unpack_from('<II', d, peh + 24 + 112 + 12 * 8)
        check('R3 BaseOfCode = 0x1400', base_code == CODE_RVA, hex(base_code))
        check('R3 入口 RVA >= 代码段起点', ep_rva >= CODE_RVA, hex(ep_rva))
        check('R3 IAT 目录 RVA/尺寸同步',
              iat_rva == IAT_RVA and iat_sz == (len(IMP_NAMES) + 1) * 8,
              '0x%x/0x%x' % (iat_rva, iat_sz))
        check('R3 导入目录仍在 0x1000', imp_rva == 0x1000, hex(imp_rva))
        # .text 段: raw offset 0x200, vaddr 0x1000
        sh = peh + 24 + 240
        vsize, vaddr, rsize, roff = struct.unpack_from('<IIII', d, sh + 8)
        check('R3 .text 覆盖扩后的导入区+代码',
              vaddr == 0x1000 and rsize >= IMP_SIZE and roff == 0x200,
              'vsize=0x%x rsize=0x%x roff=0x%x' % (vsize, rsize, roff))
        # 代码字节起点 = 0x200 + 0x400 = 0x600 (RVA 0x1400)
        code_off = roff + IMP_SIZE
        check('R3 代码字节与 RVA 0x1400 对齐', code_off == 0x600, hex(code_off))

        # ---- 导入描述符 / ILT / IAT ----
        imp_off = roff + (imp_rva - vaddr)
        oft, _, _, n_rva, ft = struct.unpack_from('<IIIII', d, imp_off)
        dll = d[roff + (n_rva - vaddr):].split(b'\0')[0].decode()
        check('R3 ILT/IAT 分离 (0x1200 / 0x1300)',
              oft == ILT_RVA and ft == IAT_RVA and dll == 'kernel32.dll',
              'ILT=0x%x IAT=0x%x dll=%s' % (oft, ft, dll))
        ilt_off = roff + (oft - vaddr)
        iat_off = roff + (ft - vaddr)
        ilt = [struct.unpack_from('<I', d, ilt_off + i * 8)[0] for i in range(64)]
        iat = [struct.unpack_from('<I', d, iat_off + i * 8)[0] for i in range(64)]
        ilt = ilt[:ilt.index(0)] if 0 in ilt else ilt
        iat = iat[:iat.index(0)] if 0 in iat else iat
        check('P3 导入项数 17 且 ILT/IAT 逐项相同',
              len(ilt) == len(IMP_NAMES) and len(iat) == len(IMP_NAMES) and ilt == iat,
              'ILT=%d IAT=%d' % (len(ilt), len(iat)))
        names, hn_end = [], 0
        for th in ilt:
            hoff = roff + (th - vaddr)
            nm = d[hoff + 2:d.index(b'\0', hoff + 2)].decode('latin1')
            names.append(nm)
            hn_end = max(hn_end, th + 2 + len(nm) + 1)
        check('P3 导入名与枚举顺序一致', names == IMP_NAMES, ','.join(names))
        check('R3 hint/name 表不侵入 ILT',
              hn_end < ILT_RVA, 'hint_end=0x%x ILT=0x%x' % (hn_end, ILT_RVA))
        check('R3 IAT 不越过导入区',
              IAT_RVA + (len(iat) + 1) * 8 <= 0x1000 + IMP_SIZE,
              'end=0x%x' % (IAT_RVA + (len(iat) + 1) * 8))
        # 只导入 kernel32.dll, 无 CRT
        check('P3 零 CRT: 只有 kernel32.dll 一个描述符',
              struct.unpack_from('<IIIII', d, imp_off + 20) == (0, 0, 0, 0, 0), '')

        # ---- helper blob 的 IAT 调用静态核对 ----
        win_h = open(os.path.join(ROOT, 'maz_native_helpers_win.h'),
                     encoding='utf-8').read()
        blob_size = int(re.search(r'#define MAZ_HELPER_WIN_CODE_SIZE (\d+)', win_h).group(1))
        arr = re.search(r'maz_helper_win_offs\[MAZ_HELPER_WIN_COUNT\] = \{(.*?)\};',
                        win_h, re.S).group(1)
        offs = [int(x) for x in re.findall(r'\d+', arr)]
        check('P3 helper blob 37 个入口且尺寸可信 (S8+ 7 项 + S10 3 项)',
              len(offs) == 37 and blob_size >= offs[-1], 'size=%d n=%d' % (blob_size, len(offs)))
        blob = d[code_off:code_off + blob_size]
        # ff 15 <rel32> → call qword [rip+rel32]; 目标必须落在 IAT 槽位
        iat_targets = []
        for i in range(len(blob) - 6):
            if blob[i] == 0xff and blob[i + 1] == 0x15:
                rel = struct.unpack_from('<i', blob, i + 2)[0]
                # blob 起点 VMA = 镜像基址 + CODE_RVA; 指令末 = blob 起点 + i + 6
                tgt = 0x400000 + CODE_RVA + i + 6 + rel
                iat_targets.append(tgt)
        check('P3 blob 的 __imp_* 重定位全部落在 IAT 槽',
              len(iat_targets) >= 17
              and all((IAT_RVA + 0x400000) <= t < (IAT_RVA + 0x400000) + len(IMP_NAMES) * 8
                      for t in iat_targets),
              'n=%d uniq=%d' % (len(iat_targets), len(set(iat_targets))))

        # ---- 在 Linux 上真实执行 PE 里的 helper 机器码 (不调 Win32 的解析路径) ----
        harness = r'''
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/mman.h>
typedef struct { uint64_t a, b; } R;
typedef R (*Fn0)(void);
typedef R (*Fn2)(uint64_t, uint64_t);
#define BASE 0x400000ull
#define CODE 0x401400ull
#define DATA 0x404000ull
#define FR_CURSOR (*(volatile uint64_t *)0x4040A0ull)
#define FR_END    (*(volatile uint64_t *)0x4040A8ull)
#define FR_PERR   (*(volatile uint64_t *)0x4040B8ull)
int main(int argc, char **argv) {
    size_t span = 0x2414000ull - BASE;
    void *m = mmap((void*)BASE, span, PROT_READ|PROT_WRITE|PROT_EXEC,
                   MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED, -1, 0);
    if (m != (void*)BASE) { fprintf(stderr,"mmap fail\n"); return 2; }
    FILE *f = fopen(argv[1], "rb");
    fseek(f, 0x600, SEEK_SET);
    fread((void*)CODE, 1, @BLOB@, f);
    fseek(f, (long)strtoul(argv[2], 0, 0), SEEK_SET); /* .data 原始内容 */
    fread((void*)DATA, 1, 0x10000, f);
    fclose(f);
    *(volatile uint64_t*)0x404000ull = 0x414100ull;   /* heap_ptr (S8 块起点) */
    *(volatile unsigned char*)0x404098ull = 1;        /* HEAP_CHECK */
    Fn0 next = (Fn0)(CODE + @NEXT@);
    Fn2 atoi_ = (Fn2)(CODE + @ATOI@);
    Fn2 atod_ = (Fn2)(CODE + @ATOD@);
    Fn2 char_ = (Fn2)(CODE + @CHAR@);
    const char *txt = "1\r\n\n  42  \n3.5\nx\nhello world\n";
    uint64_t p = 0x405000ull;
    memcpy((void*)p, txt, strlen(txt));
    FR_CURSOR = p; FR_END = p + strlen(txt);
    const char *exp[] = {"1","  42  ","3.5","x","hello world"};
    char got[5][64]; int n = 0;
    for (;;) { R r = next(); if (!r.a) break; if (n<5) { memcpy(got[n],(void*)r.a,r.b); got[n][r.b]=0; } n++; }
    if (n != 5) { printf("LINES %d\n", n); return 1; }
    for (int i=0;i<5;i++) if (strcmp(got[i],exp[i])) { printf("LINE%d %s\n",i,got[i]); return 1; }
    printf("LINES OK\n");
    R a = atoi_(p+strlen("1\r\n\n"), 6);            /* "  42  " */
    if (a.b != 1 || a.a != 42) { printf("ATOI %llu %llu\n",(unsigned long long)a.a,(unsigned long long)a.b); return 1; }
    R bad = atoi_(p+strlen("1\r\n\n  42  \n3.5\nx\n"), 11); /* "hello world" */
    if (bad.b != 0 || FR_PERR != 1) { printf("ATOI_BAD %llu %llu perr=%llu\n",(unsigned long long)bad.a,(unsigned long long)bad.b,(unsigned long long)FR_PERR); return 1; }
    printf("ATOI OK\n");
    R dd = atod_(p+strlen("1\r\n\n  42  \n"), 3);   /* "3.5" */
    double dv; uint64_t u = dd.a; memcpy(&dv,&u,8);
    if (dd.b != 1 || dv != 3.5) { printf("ATOD %.17g %llu\n",dv,(unsigned long long)dd.b); return 1; }
    printf("ATOD OK\n");
    R ch = char_(p+strlen("1\r\n\n  42  \n3.5\n"), 1);  /* "x" */
    if (ch.b != 1 || ch.a != 'x') { printf("CHAR %llu %llu\n",(unsigned long long)ch.a,(unsigned long long)ch.b); return 1; }
    printf("CHAR OK\n");
    printf("HELPER EXEC OK\n");
    return 0;
}
'''
        # 索引: MH_COUNT=19; 20=exec, 21=next_line, 22=atoi, 23=atod, 24=char
        for tok, val in (('@BLOB@', blob_size), ('@NEXT@', offs[21]),
                         ('@ATOI@', offs[22]), ('@ATOD@', offs[23]), ('@CHAR@', offs[24])):
            harness = harness.replace(tok, str(val))
        w('harness.c', harness)
        rc = run([HOST_CC, '-O2', '-w', '-o', 'harness', 'harness.c'])
        if rc.returncode:
            check('P3 helper 机器码在 Linux 实跑', False, rc.stderr[-400:])
        else:
            # 第二个节头 (.data) 的 PointerToRawData
            dsh = sh + 40
            data_off = struct.unpack_from('<I', d, dsh + 20)[0]
            hr = run(['./harness', 'native.exe', str(data_off)])
            check('P3 helper 机器码实跑 (切行/atoi/atod/char)',
                  hr.returncode == 0 and 'HELPER EXEC OK' in hr.stdout,
                  (hr.stdout + hr.stderr).strip()[:300])

        # ---- 其他目标仍按边界拒绝 ----
        r2 = run([mazc, '--allow-runtime', '--target', 'wasm', 't.txt', '-o', 'z.wasm'])
        check('WASM 仍专属拒绝 spawn (M2S9 统一到 E1096 + 替代方案)',
              r2.returncode != 0 and 'E1096' in r2.stderr
              and '沙箱无法 spawn 进程' in r2.stderr,
              r2.stderr.strip()[:160])
        r3 = run([mazc, '--allow-runtime', 't.txt', '-o', 'z.elf'])
        check('P4 ELF 直译 syscall 路径已接入 (不再回退 C)',
              r3.returncode == 0 and 'E2001' not in r3.stderr
              and os.path.exists(os.path.join(tmp, 'z.elf')),
              r3.stderr.strip()[:200])

        # ---- PE spawn 全程动态执行 (全 IAT 桩, 不再记 SKIP) ----
        w('spawn_stub.c', SPAWN_HARNESS)
        hs = run([HOST_CC, '-O2', '-w', '-o', 'spawn_stub', 'spawn_stub.c'])
        check('P3 全 IAT spawn 桩编译', hs.returncode == 0, hs.stderr.strip()[:300])

        def spawn(exe, stdin_file=None, timeout=30):
            args = ['./spawn_stub', exe] + ([stdin_file] if stdin_file else [])
            return run(args, timeout=timeout)

        def pe_case(name, src, tag, want_out, want_diag=None, want_exit=0,
                    want_stderr_contains=None, stdin_file=None):
            w(name + '.txt', src)
            c = run([mazc, '--allow-runtime', '--target', 'windows-x86_64',
                     name + '.txt', '-o', tag + '.exe'])
            if c.returncode or 'E2001' in c.stderr:
                check(name + ' PE 生成', False, c.stderr.strip()[:200]); return
            e = spawn(tag + '.exe', stdin_file)
            diag_ok = (want_diag is None) or (want_diag in e.stderr)
            err_ok = (want_stderr_contains is None) or (want_stderr_contains in e.stderr)
            exit_ok = ('[spawn-stub] exit=%d' % want_exit) in e.stderr
            check(name + ' PE spawn 全程动态执行',
                  e.returncode == 0 and e.stdout == want_out and diag_ok
                  and err_ok and exit_ok and 'SEGV' not in e.stderr,
                  'out=%r err=%r' % (e.stdout.strip()[:120], e.stderr.strip()[:160]))

        w('short.py', 'import sys\nsys.stdin.read()\nprint(7)\n')
        w('four.py', 'import sys\nsys.stdin.read()\nprint(7)\nprint(8)\nprint(3.5)\nprint("abc")\n')
        w('bad.py', 'import sys\nsys.stdin.read()\nsys.stderr.write("oops\\n")\nsys.exit(3)\n')
        w('path.txt', '/usr/bin/python3\n')

        if hs.returncode == 0:
            # ---- S7 扩展档: 代码超过紧凑档间距 (PE 0x2C00), 自动搬到堆之后,
            #      用同一副全 IAT 桩动态加载 3 节并真跑 spawn 全链路。
            #      成功往返即证明 helper blob 内 31 项 IAT REL32 patch 生效。 ----
            big_lines = ['set Python <== ("/usr/bin/python3").',
                         'main {', '  create a(int),b(long),c(double).']
            big_lines += ['  a(int) <== %d.' % (i % 100) for i in range(1600)]
            big_lines += ['''  let Python run ("std.py") {
    in <== a(int) <== b(long) <== c(double).
  }
  out ==> a(int) ==> "," ==> b(long) ==> "," ==> c(double) ==> next.
}''']
            w('ext.txt', '\n'.join(big_lines) + '\n')
            ce = run([mazc, '--allow-runtime', '--target', 'windows-x86_64',
                      'ext.txt', '-o', 'ext.exe'])
            ext_ok = False
            if ce.returncode == 0 and os.path.exists(os.path.join(tmp, 'ext.exe')):
                d = open(os.path.join(tmp, 'ext.exe'), 'rb').read()
                lf, = struct.unpack_from('<I', d, 60)
                coff = lf + 4
                nsec, = struct.unpack_from('<H', d, coff + 2)
                optsz, = struct.unpack_from('<H', d, coff + 16)
                opt = coff + 20
                ep, = struct.unpack_from('<I', d, opt + 16)
                ext_ok = (nsec == 3 and ep >= 0x2014000)
                check('S7 扩展档 PE 大程序: nsec=3 且入口在堆之后',
                      ext_ok, 'nsec=%d ep=%s' % (nsec, hex(ep)))
            else:
                check('S7 扩展档 PE 大程序生成', False, ce.stderr.strip()[:200])
            if ext_ok:
                ee = spawn('ext.exe')
                check('S7 扩展档 PE spawn 全程动态执行 (31 项 IAT REL32 patch 生效)',
                      ee.returncode == 0 and ee.stdout == '7,8,3.5\n'
                      and '[spawn-stub] exit=0' in ee.stderr
                      and 'SEGV' not in ee.stderr
                      and '[spawn-stub] nsec=3' in ee.stderr,
                      'out=%r err=%r' % (ee.stdout.strip()[:120], ee.stderr.strip()[-260:]))

                # 负向夹具: 把 .text2 内 31 个 IAT REL32 改回紧凑档按 0x1400
                # 静态算好的值 (即"忘 patch"), 桩必须崩/错。证明上面的成功
                # 不是空转: 它真的在动态验证 S7 的重定位修正。
                win_h = open(os.path.join(ROOT, 'maz_native_helpers_win.h'),
                             encoding='utf-8').read()
                poffs = [int(x) for x in re.findall(r'\d+', re.search(
                    r'maz_helper_win_iat_patch_offs\[MAZ_HELPER_WIN_IAT_PATCH_COUNT\] = \{(.*?)\};',
                    win_h, re.S).group(1))]
                pidx = [int(x) for x in re.findall(r'\d+', re.search(
                    r'maz_helper_win_iat_patch_idx\[MAZ_HELPER_WIN_IAT_PATCH_COUNT\] = \{(.*?)\};',
                    win_h, re.S).group(1))]
                t2_off, = struct.unpack_from('<I', d, opt + optsz + 2 * 40 + 20)
                bad = bytearray(d)
                for p, idx in zip(poffs, pidx):
                    tgt = 0x400000 + 0x1300 + idx * 8
                    rel_bad = tgt - (0x401400 + p + 4)
                    struct.pack_into('<i', bad, t2_off + p, rel_bad)
                w('ext_bad.exe', '')  # 占位, 用二进制写覆盖
                open(os.path.join(tmp, 'ext_bad.exe'), 'wb').write(bad)
                eb = spawn('ext_bad.exe')
                check('S7 负向夹具: 撤销 31 项 IAT patch 后动态执行必崩/错',
                      'SEGV' in eb.stderr or eb.returncode != 0
                      or eb.stdout != '7,8,3.5\n',
                      'rc=%d out=%r err=%r' % (eb.returncode, eb.stdout.strip()[:80],
                                               eb.stderr.strip()[-160:]))

            # ---- S8+: 大下标 box 扩容触发 VirtualAlloc 映射段, 全 IAT 桩真跑 ----
            w('bigbox.txt', '''main {
  create arr(box).
  arr[4194304] <== 7.
  out ==> arr[4194304] ==> next.
}
''')
            cb = run([mazc, '--allow-runtime', '--target', 'windows-x86_64',
                      'bigbox.txt', '-o', 'bigbox.exe'])
            if cb.returncode == 0:
                eb = spawn('bigbox.exe')
                check('S8+ PE 大 box (32MB+ 映射段) 全 IAT 桩真跑输出 7',
                      eb.returncode == 0 and eb.stdout == '7\n'
                      and 'SEGV' not in eb.stderr
                      and '[spawn-stub] exit=0' in eb.stderr,
                      'out=%r err=%r' % (eb.stdout.strip()[:80], eb.stderr.strip()[-180:]))
            else:
                check('S8+ PE 大 box 编译', False, cb.stderr.strip()[:200])

            # 正常值往返 (目标样例, 已有 native.exe)
            e = spawn('native.exe')
            check('P3a PE spawn 值往返 7,8,3.5 (入口到 ExitProcess 全程)',
                  e.returncode == 0 and e.stdout == '7,8,3.5\n'
                  and '[spawn-stub] exit=0' in e.stderr and 'SEGV' not in e.stderr,
                  'out=%r err=%r' % (e.stdout.strip()[:120], e.stderr.strip()[:160]))

            pe_case('spawn_warn', '''set Python <== ("/usr/bin/python3").
main {
  create a(int),b(long).
  let Python run ("std.py") {
    in <== a(int) <== b(long).
  }
  out ==> a(int) ==> "," ==> b(long) ==> next.
}
''', 'warn', '7,8\n', want_diag='E1073', want_exit=0)

            pe_case('spawn_eof', '''set Python <== ("/usr/bin/python3").
main {
  create a(int),b(long),c(double).
  let Python run ("short.py") {
    in <== a(int) <== b(long) <== c(double).
  }
}
''', 'eof', '', want_diag='E1072', want_exit=1)

            pe_case('spawn_parse', '''set Python <== ("/usr/bin/python3").
main {
  create a(int),b(long),c(double).
  let Python run ("four.py") {
    in <== a(int) <== b(long) <== c(double) <== a(int).
  }
}
''', 'parse', '', want_diag='E1071', want_exit=1)

            pe_case('spawn_exit', '''set Python <== ("/usr/bin/python3").
main {
  create a(int).
  let Python run ("bad.py") {
    in <== a(int).
  }
}
''', 'badexit', '', want_diag='E1074', want_exit=1,
                  want_stderr_contains='oops')

            # §9: 运行期路径变量, 解释器路径由 stdin 输入
            # (桩把 STD_INPUT_HANDLE 映射到文件 fd)
            pe_case('spawn_s9', '''main {
  create address(txt), a(int),b(long),c(double),user_in(long long).
  out ==> "path?" ==> next.
  in <== address(txt).
  set Python <== (address(txt)).
  user_in(long long) <== 42.
  let Python run ("std.py") {
    out ==> user_in(long long).
    in <== a(int) <== b(long) <== c(double).
  }
  out ==> a(int) ==> "," ==> b(long) ==> "," ==> c(double) ==> next.
}
''', 's9', 'path?\n7,8,3.5\n', want_exit=0, stdin_file='path.txt')

        print('-' * 92)
        if skipped:
            print('SKIP:', '; '.join(skipped))
        print('结果:', '全部通过 —— P3 原生 PE 编排(含 spawn 全程动态执行)有回归覆盖' if ok else '有失败项')
        return 0 if ok else 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
