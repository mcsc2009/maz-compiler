#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""P3 原生 PE 外部运行时编排回归: R3 重布局 / IAT 扩项 / helper 机器码实跑。

自包含: 临时目录内编译 mazc, 生成直译 PE, 然后
  (1) 静态核对 PE 头、导入表 15 项、ILT/IAT 分离且不重叠、代码段 0x1400;
  (2) 把 PE 里嵌入的 Win32 helper 机器码原样 mmap 到固定地址, 在 Linux 上
      **真实执行** mh_foreign_next_line / atoi / atod / char (换值解析路径),
      这些 helper 不调 Win32 API, 只走 mh_alloc 的固定数据段;
  (3) 核对 ELF/WASM 目标仍按 P4/沙箱边界明确拒绝, 不假装能跑。
无 wine, PE 的 spawn 动态执行记 SKIP (静态证据链 + helper 实跑覆盖其余部分)。
"""
import os, re, sys, shutil, struct, subprocess, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HOST_CC = 'gcc'
CODE_RVA = 0x1400
IMP_SIZE = 0x400
ILT_RVA = 0x1200
IAT_RVA = 0x1280
IMP_NAMES = [
    'GetStdHandle', 'WriteFile', 'ExitProcess', 'ReadFile', 'CreateFileA',
    'GetFileSize', 'CloseHandle', 'CreatePipe', 'SetHandleInformation',
    'CreateProcessA', 'PeekNamedPipe', 'WaitForSingleObject',
    'GetExitCodeProcess', 'TerminateProcess', 'GetTickCount',
]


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
        check('R3 ILT/IAT 分离 (0x1200 / 0x1280)',
              oft == ILT_RVA and ft == IAT_RVA and dll == 'kernel32.dll',
              'ILT=0x%x IAT=0x%x dll=%s' % (oft, ft, dll))
        ilt_off = roff + (oft - vaddr)
        iat_off = roff + (ft - vaddr)
        ilt = [struct.unpack_from('<I', d, ilt_off + i * 8)[0] for i in range(64)]
        iat = [struct.unpack_from('<I', d, iat_off + i * 8)[0] for i in range(64)]
        ilt = ilt[:ilt.index(0)] if 0 in ilt else ilt
        iat = iat[:iat.index(0)] if 0 in iat else iat
        check('P3 导入项数 15 且 ILT/IAT 逐项相同',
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
        check('P3 helper blob 25 个入口且尺寸可信',
              len(offs) == 25 and blob_size >= offs[-1], 'size=%d n=%d' % (blob_size, len(offs)))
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
              len(iat_targets) >= 15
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
    *(volatile uint64_t*)0x404000ull = 0x414000ull;   /* heap_ptr */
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
        check('WASM 仍专属拒绝 spawn',
              r2.returncode != 0 and 'WASM 沙箱装不下' in r2.stderr,
              r2.stderr.strip()[:160])
        r3 = run([mazc, '--allow-runtime', 't.txt', '-o', 'z.elf'])
        check('P4 ELF 直译 syscall 路径已接入 (不再回退 C)',
              r3.returncode == 0 and 'E2001' not in r3.stderr
              and os.path.exists(os.path.join(tmp, 'z.elf')),
              r3.stderr.strip()[:200])

        skipped.append('PE spawn 动态执行 (无 wine, 静态证据链 + helper 实跑已覆盖)')
        print('-' * 92)
        if skipped:
            print('SKIP:', '; '.join(skipped))
        print('结果:', '全部通过 —— P3 原生 PE 外部运行时编排有回归覆盖' if ok else '有失败项')
        return 0 if ok else 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
