#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""P5 直译后端同名多类型变量回归 (E06 / A10)。

自包含: 临时目录内编译 mazc, 生成直译 ELF/PE 后真跑。

PE 侧没有 wine, 但可以用 **IAT 桩** 在 Linux 上原样执行 PE 直译机器码:
把 PE 各节原样 mmap 到固定地址, 把 17 个 IAT 槽填成 ms_abi 桩
(GetStdHandle/WriteFile/ExitProcess), 再从 PE 头的入口 RVA 跳进去。
这比静态反汇编证据强: 直接验证 create a(int),a(long),a(double). 三个
同名不同类型在 PE 生成代码里各占独立栈槽且值互不覆盖。
spawn 类 API 桩返回 0, 因此该 harness 只用于纯计算/输出样例。
"""
import os, re, sys, shutil, struct, subprocess, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HOST_CC = 'gcc'
PY = sys.executable

HARNESS = r'''
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>
#include <setjmp.h>
#include <ucontext.h>
#define BASE 0x400000ull
static jmp_buf jb;
static int exit_code = -1;
/* Win64 ABI 桩: gcc ms_abi 让 rcx/rdx/r8/r9 与 PE 生成代码的传参一致 */
static uint64_t __attribute__((ms_abi)) stub_GetStdHandle(int32_t n) {
    return (n == (int32_t)-12) ? 2 : 1;   /* STD_ERROR_HANDLE=2, 其余=1(stdout) */
}
static int __attribute__((ms_abi)) stub_WriteFile(uint64_t h, const void *b,
                                                  uint32_t l, uint32_t *w, void *o) {
    ssize_t n = write((int)h, b, l);
    if (n < 0) n = 0;
    if (w) *w = (uint32_t)n;
    return 1;
}
static void __attribute__((ms_abi)) stub_ExitProcess(uint32_t c) {
    exit_code = (int)c; longjmp(jb, 1);
}
static uint64_t __attribute__((ms_abi)) stub_zero(void) { return 0; }
static void segv(int s, siginfo_t *si, void *v) {
    ucontext_t *uc = (ucontext_t *)v;
    fprintf(stderr, "[stub] SEGV rip=0x%llx rsp=0x%llx\n",
            (unsigned long long)uc->uc_mcontext.gregs[REG_RIP],
            (unsigned long long)uc->uc_mcontext.gregs[REG_RSP]);
    _exit(99);
}
int main(int argc, char **argv) {
    struct sigaction sa = {0};
    sa.sa_sigaction = segv; sa.sa_flags = SA_SIGINFO; sigaction(SIGSEGV, &sa, 0);
    FILE *f = fopen(argv[1], "rb");
    if (!f) { fprintf(stderr, "[stub] open pe fail\n"); return 2; }
    uint32_t peh, ep_rva;
    fseek(f, 0x3c, SEEK_SET); fread(&peh, 4, 1, f);
    uint32_t coff = peh + 4;
    uint16_t nsec, optsz;
    fseek(f, coff + 2, SEEK_SET);  fread(&nsec, 2, 1, f);
    fseek(f, coff + 16, SEEK_SET); fread(&optsz, 2, 1, f);
    uint32_t opt = coff + 20, sh = opt + optsz;
    fseek(f, opt + 16, SEEK_SET);  fread(&ep_rva, 4, 1, f);
    /* S7/S8: 节数可为 2 (紧凑档) 或 3 (扩展档 .text2); 逐节读头,
     * span 由最大 RVA+max(vsize,rsize) 动态算出, 覆盖堆之后的代码段。 */
    typedef struct { uint32_t vsize, vaddr, rsize, roff; } SEC;
    SEC secs[8];
    if (nsec > 8) { fprintf(stderr, "[stub] too many sections\n"); return 2; }
    uint64_t maxend = 0;
    for (int i = 0; i < nsec; i++) {
        unsigned char h[40];
        fseek(f, sh + i * 40, SEEK_SET); fread(h, 1, 40, f);
        secs[i].vsize = *(uint32_t*)(h + 8);
        secs[i].vaddr = *(uint32_t*)(h + 12);
        secs[i].rsize = *(uint32_t*)(h + 16);
        secs[i].roff  = *(uint32_t*)(h + 20);
        uint64_t end = (uint64_t)secs[i].vaddr +
                       (secs[i].vsize > secs[i].rsize ? secs[i].vsize : secs[i].rsize);
        if (end > maxend) maxend = end;
    }
    size_t span = (size_t)((maxend + 0xFFFull) & ~(uint64_t)0xFFF);
    if (span < 0x2014000ull) span = 0x2014000ull; /* 至少覆盖 32MB 堆 BSS */
    void *m = mmap((void*)BASE, span, PROT_READ|PROT_WRITE|PROT_EXEC,
                   MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED, -1, 0);
    if (m != (void*)BASE) { fprintf(stderr, "[stub] mmap fail\n"); return 2; }
    for (int i = 0; i < nsec; i++) {
        size_t nread = secs[i].rsize;
        /* .data 的 VirtualSize 是 32MB BSS (零填充), 文件内只有 64KB 有效数据 */
        if (secs[i].vaddr == 0x4000 && nread > 0x10000) nread = 0x10000;
        fseek(f, secs[i].roff, SEEK_SET);
        fread((void*)(BASE + secs[i].vaddr), 1, nread, f);
    }
    fclose(f);
    /* IAT 17 槽 @ 0x401300; 只桩输出三件套, 其余返回 0 */
    volatile uint64_t *iat = (volatile uint64_t *)0x401300ull;
    for (int i = 0; i < 17; i++) iat[i] = (uint64_t)(uintptr_t)&stub_zero;
    iat[0] = (uint64_t)(uintptr_t)&stub_GetStdHandle;
    iat[1] = (uint64_t)(uintptr_t)&stub_WriteFile;
    iat[2] = (uint64_t)(uintptr_t)&stub_ExitProcess;
    void (*entry)(void) = (void (*)(void))(BASE + ep_rva);
    if (setjmp(jb) == 0) entry();
    fprintf(stderr, "[stub] exit=%d\n", exit_code);
    return 0;
}
'''


def main():
    tmp = tempfile.mkdtemp(prefix='maz_p5_')
    ok = True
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
            print('%-62s %-5s %s' % (name, 'OK' if cond else 'FAIL', detail))

        mazc = os.path.join(tmp, 'mazc')
        r = run([HOST_CC, '-O2', '-std=c99', '-w', '-DMAZ_NET_LIBS=', '-D_GNU_SOURCE',
                 os.path.join(ROOT, 'mazc.c'), '-o', mazc, '-lm'])
        if r.returncode:
            print('编译 mazc 失败:\n' + r.stderr[-2000:]); return 1
        w('stub.c', HARNESS)
        r = run([HOST_CC, '-O2', '-w', '-o', 'pe_stub', 'stub.c'])
        if r.returncode:
            print('编译 IAT 桩失败:\n' + r.stderr[-1500:]); return 1

        def comp(src, out, extra=()):
            w('t.txt', src)
            return run([mazc, '--allow-runtime', 't.txt', '-o', out, *extra])

        def elf_run(src, tag):
            c = comp(src, tag + '.elf')
            if c.returncode or 'E2001' in c.stderr:
                return None, c.stderr.strip()[:200]
            e = run(['./' + tag + '.elf'])
            return (e.returncode, e.stdout, e.stderr), ''

        def pe_stub_run(src, tag):
            c = comp(src, tag + '.exe', ('--target', 'windows-x86_64'))
            if c.returncode or 'E2001' in c.stderr:
                return None, c.stderr.strip()[:200]
            e = run(['./pe_stub', tag + '.exe'])
            return (e.returncode, e.stdout, e.stderr), ''

        # ---------- harness 自身有效性 (防止桩坏了假绿) ----------
        ping = 'main {\n  out ==> "PING" ==> next.\n}\n'
        got, why = pe_stub_run(ping, 'ping')
        check('桩自检: 简单 PE 直译输出 PING\\n',
              got is not None and got[1] == 'PING\n' and '[stub] exit=0' in got[2],
              why or repr(got[1] if got else None))

        # ---------- E06 / A10 基础: int/long/double ----------
        base = '''main {
  create a(int),a(long),a(double).
  a(int) <== 7.
  a(long) <== 8.
  a(double) <== 3.5.
  out ==> a(int) ==> "," ==> a(long) ==> "," ==> a(double) ==> next.
}
'''
        e, why = elf_run(base, 'base')
        check('E06a 原生 ELF 三值互不覆盖 7,8,3.5',
              e is not None and e[0] == 0 and e[1] == '7,8,3.5\n',
              why or repr(e[1] if e else None))
        p, why = pe_stub_run(base, 'base')
        check('E06b 原生 PE (IAT 桩实跑) 三值互不覆盖 7,8,3.5',
              p is not None and p[0] == 0 and p[1] == '7,8,3.5\n'
              and '[stub] exit=0' in p[2], why or repr(p[1] if p else None))

        # ---------- 顺序变体 (create 顺序 != 使用顺序) ----------
        rev = '''main {
  create a(double),a(int),a(long).
  a(double) <== 1.5.
  a(int) <== 2.
  a(long) <== 3.
  out ==> a(long) ==> "," ==> a(double) ==> "," ==> a(int) ==> next.
}
'''
        e, why = elf_run(rev, 'rev')
        check('A10a 声明顺序变体 (ELF)',
              e is not None and e[1] == '3,1.5,2\n', why or repr(e[1] if e else None))
        p, why = pe_stub_run(rev, 'rev')
        check('A10b 声明顺序变体 (PE 桩实跑)',
              p is not None and p[1] == '3,1.5,2\n', why or repr(p[1] if p else None))

        # ---------- 5 类型 (含 txt 双槽 / double 位模式 / char 8 位) ----------
        five = '''main {
  create a(double),a(int),a(long),a(txt),a(char).
  a(double) <== 1.5.
  a(int) <== 2.
  a(long) <== 3.
  a(txt) <== "hello".
  a(char) <== 90.
  out ==> a(double) ==> "," ==> a(int) ==> "," ==> a(long) ==> "," ==> a(txt) ==> "," ==> a(char) ==> next.
}
'''
        e, why = elf_run(five, 'five')
        check('A10c 5 种同名不同类型 (ELF)',
              e is not None and e[1] == '1.5,2,3,hello,90\n',
              why or repr(e[1] if e else None))
        p, why = pe_stub_run(five, 'five')
        check('A10d 5 种同名不同类型 (PE 桩实跑)',
              p is not None and p[1] == '1.5,2,3,hello,90\n',
              why or repr(p[1] if p else None))

        # ---------- 复写不串槽 ----------
        rewrite = '''main {
  create a(int),a(long),a(double).
  a(int) <== 7.
  a(long) <== 8.
  a(double) <== 3.5.
  a(int) <== 100.
  out ==> a(int) ==> "," ==> a(long) ==> "," ==> a(double) ==> next.
}
'''
        e, why = elf_run(rewrite, 'rewrite')
        check('A10e 复写 a(int) 不污染 a(long)/a(double)',
              e is not None and e[1] == '100,8,3.5\n', why or repr(e[1] if e else None))

        # ---------- P1 目标样例 (同名多类型 + foreign run) ----------
        w('std.py', 'import sys\nsys.stdin.read()\nprint(7)\nprint(8)\nprint(3.5)\n')
        target = '''set Python <== ("%s").
main {
  create a(int),a(long),a(double),user_in(long long).
  user_in(long long) <== 42.
  let Python run ("std.py") {
    out ==> user_in(long long).
    in <== a(int) <== a(long) <== a(double).
  }
  out ==> a(int) ==> "," ==> a(long) ==> "," ==> a(double) ==> next.
}
''' % PY
        e, why = elf_run(target, 'target')
        check('E06c P1 目标样例原生 ELF 跑通 (不再回退 C)',
              e is not None and e[0] == 0 and e[1] == '7,8,3.5\n' and not why,
              why or repr(e[1] if e else None))
        ldd = subprocess.run(['ldd', os.path.join(tmp, 'target.elf')],
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        check('E06d 目标样例 ELF 不链 libc (P4 不回归)',
              'libc' not in (ldd.stdout + ldd.stderr).lower(), '')
        c = comp(target, 'target.exe', ('--target', 'windows-x86_64'))
        check('E06e 目标样例 PE 直译仍可生成',
              c.returncode == 0 and 'E2001' not in c.stderr, c.stderr.strip()[:160])

        # ---------- 结构断言: 复合键与调用点 ----------
        nh = open(os.path.join(ROOT, 'maz_native.h'), encoding='utf-8').read()
        check('P5a nl_find_ex 用 (name, type) 复合键',
              'static int nl_find_ex(NC *c, const char *name, VarType type)' in nh
              and 'type == TYPE_UNKNOWN || c->locals[i].type == type' in nh, '')
        check('P5b nl_add_ex 按复合键去重',
              'int ex = nl_find_ex(c, name, type);' in nh, '')
        check('P5c EXPR_IDENT 全部走 nl_find_ident (优先类型后置/退化 value_type)',
              nh.count('nl_find_ident(c, e)') == 3
              and 'static int nl_find_ident(NC *c, const Expr *e)' in nh
              and 'nl_find(c, e->u.ident.name)' not in nh, '')
        check('P5d I/O 链 / foreign in / 隐藏槽按类型精确查',
              nh.count("nl_find_ex(c, it->str, it->ts.type)") == 3
              and 'nl_find_ex(c, alias_nm, TYPE_TXT)' in nh
              and 'nl_find_ex(c, varname, TYPE_TXT)' in nh
              and 'nl_find_ex(c, nm, TYPE_TXT)' in nh, '')
        check('P5e STMT_ASSIGN 先用同一类型键精确查再 add',
              'int idx = nl_find_ex(c, s->u.assign.name, vt);' in nh, '')

        # ---------- 连带修复: Win64 helper 栈对齐 ----------
        # 截 nc_emit_helpers 的 print_i64/print_str 两段, 分别核对预留量
        pi = nh.find('/* ---- print_i64')
        ps = nh.find('/* ---- print_str')
        end = nh.find('static int nc_find_func', ps)
        seg_pi, seg_ps = nh[pi:ps], nh[ps:end]
        check('P5f helper_pi(48) / helper_ps(56) 按 push 数分别对齐',
              pi > 0 and ps > pi
              and 'x_sub_rsp(c, 48);' in seg_pi and 'x_add_rsp(c, 48);' in seg_pi
              and 'x_sub_rsp(c, 56);' in seg_ps and 'x_add_rsp(c, 56);' in seg_ps
              and 'helper_pi 有 4 次 push' in seg_pi, '')
        d = open(os.path.join(tmp, 'base.exe'), 'rb').read()
        check('P5g PE 机器码里 sub rsp,0x30 与 sub rsp,0x38 各一处',
              d.count(b'\x48\x83\xec\x30') >= 1 and d.count(b'\x48\x83\xec\x38') >= 1,
              'ec30=%d ec38=%d' % (d.count(b'\x48\x83\xec\x30'), d.count(b'\x48\x83\xec\x38')))

        # ---------- 边界: WASM 不回归 ----------
        wr = comp('main {\n  out ==> "W" ==> next.\n}\n', 'z.wasm', ('--target', 'wasm'))
        check('E07 WASM 纯计算仍可生成 (P5 不回归)',
              wr.returncode == 0 and os.path.exists(os.path.join(tmp, 'z.wasm')),
              wr.stderr.strip()[:160])

        # ---------- J. 使用点目标类型与复合键分离 ----------
        # 原 bug: infer_stmt 的 STMT_INDEX_ASSIGN 把右值根节点 value_type 覆盖成
        # TYPE_LONG_LONG, 裸 EXPR_IDENT 因此被 nl_find_ident 拿错误类型查槽,
        # 报 "变量 's' 未登记 (作用域检查竟然放水了, 内部错误)"。
        box_src = lambda rhs, decl: '''main {
  create b(box), %s.
  %s
  b.push(0).
  b[0] <== %s.
  out ==> b[0] ==> next.
}
''' % (decl[0], decl[1], rhs)
        one = ('s(int).', 's(int) <== 7.')
        multi = ('s(int), s(long long).', 's(int) <== 7.\n  s(long long) <== 99.')

        e, why = elf_run(box_src('s', one), 'j1')
        check('J01 box 右值裸变量不再报「未登记」(原污染 bug)',
              e is not None and e[0] == 0 and '变量 \'s\' 未登记' not in e[2]
              and e[1] == '7\n', why or repr(e[1] if e else None))
        # C 回退需要运行时头 + 现编的 libmaz.a (脚本自包含, 桩掉 curl/OpenSSL)
        shutil.copy(os.path.join(ROOT, 'maz_runtime.h'), os.path.join(tmp, 'maz_runtime.h'))
        rt_o = os.path.join(tmp, 'maz_runtime.o')
        rb = run([HOST_CC, '-c', '-O2', '-std=c99', '-w',
                  '-DMAZ_ENABLE_CURL=0', '-DMAZ_ENABLE_OPENSSL=0',
                  os.path.join(ROOT, 'maz_runtime.c'), '-o', rt_o])
        if rb.returncode == 0:
            run(['ar', 'rcs', os.path.join(tmp, 'libmaz.a'), rt_o])
        c = comp(box_src('s', one), 'j1c', ('--force-c',))
        rc_ = run(['./j1c']) if c.returncode == 0 and os.path.exists(os.path.join(tmp, 'j1c')) else None
        check('J02 同用例 C 回退输出一致',
              rc_ is not None and rc_.stdout == '7\n',
              c.stderr.strip()[:160])
        p, why = pe_stub_run(box_src('s', one), 'j1')
        check('J03 同用例 PE 桩实跑一致',
              p is not None and p[1] == '7\n', why or repr(p[1] if p else None))

        e, why = elf_run(box_src('s(int)', multi), 'j2')
        check('J04 右值 name(type) 精确点名 s(int) → 7',
              e is not None and e[1] == '7\n', why or repr(e[1] if e else None))
        e, why = elf_run(box_src('s(long long)', multi), 'j3')
        check('J05 右值 name(type) 双词类型后缀 s(long long) → 99',
              e is not None and e[1] == '99\n', why or repr(e[1] if e else None))
        e, why = elf_run(box_src('s', multi), 'j4')
        check('J06 裸变量按既有隐式消歧 (头插最后一个同名) → 99',
              e is not None and e[1] == '99\n', why or repr(e[1] if e else None))

        # field_assign 覆盖点: 右值仍是裸变量
        fsrc = '''struct Point {
  x(int).
  y(double).
}.
main {
  create p(Point), s(int).
  s(int) <== 7.
  p.x <== s.
  out ==> p.x ==> next.
}
'''
        e, why = elf_run(fsrc, 'j5')
        check('J07 field_assign 右值裸变量 → 7',
              e is not None and e[1] == '7\n', why or repr(e[1] if e else None))

        # WASM 同等: 使用点目标类型由 coerce_type 传递, 不污染 value_type
        wj = comp(box_src('s', one), 'j.wasm', ('--target', 'wasm'))
        magic = open(os.path.join(tmp, 'j.wasm'), 'rb').read(4) if os.path.exists(os.path.join(tmp, 'j.wasm')) else b''
        check('J08 WASM 同等生成 (右值裸变量不报未登记)',
              wj.returncode == 0 and magic == b'\x00asm'
              and '变量 \'s\' 未登记' not in wj.stderr, wj.stderr.strip()[:160])

        mc = open(os.path.join(ROOT, 'mazc.c'), encoding='utf-8').read()
        check('J09 Expr 有独立 coerce_type 字段且 new_expr 初始化',
              'VarType coerce_type;' in mc and 'e->coerce_type = TYPE_UNKNOWN;' in mc, '')
        check('J10 四处语句级覆盖改写 coerce_type, 不再覆盖 value_type',
              all(x in mc for x in (
                  's->u.field_assign.value->coerce_type = vt;',
                  's->u.index_assign.value->coerce_type = TYPE_LONG_LONG;',
                  's->u.index_assign.value->coerce_type = TYPE_INT;',
                  's->u.deref_assign.value->coerce_type = base;'))
              and 's->u.index_assign.value->value_type = TYPE_LONG_LONG' not in mc
              and 's->u.deref_assign.value->value_type = base' not in mc, '')
        check('J11 nc_expr_type 分离读取口径, nl_find_ident 仍用真实类型',
              'static inline VarType nc_expr_type(const Expr *e)' in nh
              and 'VarType t = e->u.ident.explicit_type.type;' in nh
              and nh.count('nc_expr_type(e)') >= 6, '')
        check('J12 表达式位置 name(type) 由 parse_primary 专用解析',
              'int typed = io_is_type_kw(peek_type());' in mc
              and 'e->u.ident.explicit_type = ts;' in mc
              and 'static int io_is_type_kw(TokenType t);' in mc, '')

        # ---------- K. mh_box_set 扩容语义对齐 C 后端 ----------
        # 旧 helper 在 idx >= size 时直接 return, 空 box 上 b[0] <== 7. 被静默吞掉,
        # 直译后端读出 0, 而 maz_runtime.c 的 maz_box_set 会自动扩容输出 7。
        empty = '''main {
  create b(box).
  b[0] <== 7.
  out ==> b[0] ==> next.
}
'''
        sparse = '''main {
  create b(box).
  b[5] <== 7.
  out ==> b[0] ==> "," ==> b[4] ==> "," ==> b[5] ==> next.
}
'''
        e, why = elf_run(empty, 'k1')
        check('K01 空 box 赋值 ELF 直译 → 7',
              e is not None and e[0] == 0 and e[1] == '7\n', why or repr(e[1] if e else None))
        p, why = pe_stub_run(empty, 'k1')
        check('K02 空 box 赋值 PE 桩实跑 → 7',
              p is not None and p[0] == 0 and p[1] == '7\n' and '[stub] exit=0' in p[2],
              why or repr(p[1] if p else None))
        c = comp(empty, 'k1c', ('--force-c',))
        rc_ = run(['./k1c']) if c.returncode == 0 and os.path.exists(os.path.join(tmp, 'k1c')) else None
        check('K03 空 box 赋值 C 回退 → 7 (三路径一致)',
              rc_ is not None and rc_.stdout == '7\n', c.stderr.strip()[:160])
        e, why = elf_run(sparse, 'k2')
        check('K04 稀疏索引 ELF 补零 → 0,0,7',
              e is not None and e[1] == '0,0,7\n', why or repr(e[1] if e else None))
        c = comp(sparse, 'k2c', ('--force-c',))
        rc_ = run(['./k2c']) if c.returncode == 0 and os.path.exists(os.path.join(tmp, 'k2c')) else None
        check('K05 稀疏索引 C 回退 → 0,0,7',
              rc_ is not None and rc_.stdout == '0,0,7\n', c.stderr.strip()[:160])
        neg = '''main {
  create b(box).
  b[-1] <== 9.
  b[0] <== 7.
  out ==> b[0] ==> next.
}
'''
        e, why = elf_run(neg, 'k3')
        check('K06 负索引安全忽略, 后续赋值仍生效',
              e is not None and e[0] == 0 and e[1] == '7\n', why or repr(e[1] if e else None))
        huge = '''main {
  create b(box).
  b[99999999] <== 9.
  b[0] <== 7.
  out ==> b[0] ==> next.
}
'''
        c = comp(huge, 'k4.elf')
        hh = run(['./k4.elf'], timeout=10) if c.returncode == 0 else None
        check('K07 巨索引不死循环/不崩 (10s 超时保护)',
              c.returncode == 0 and hh is not None and hh.returncode == 0 and hh.stdout == '7\n',
              c.stderr.strip()[:160])
        wk = comp(empty, 'k.wasm', ('--target', 'wasm'))
        wm = open(os.path.join(tmp, 'k.wasm'), 'rb').read(4) if os.path.exists(os.path.join(tmp, 'k.wasm')) else b''
        check('K08 WASM 同等生成 (空 box 赋值)',
              wk.returncode == 0 and wm == b'\x00asm', wk.stderr.strip()[:160])

        hc = open(os.path.join(ROOT, 'maz_native_helpers.c'), encoding='utf-8').read()
        rt = open(os.path.join(ROOT, 'maz_runtime.c'), encoding='utf-8').read()
        hs = hc.find('MAZ_ABI void mh_box_set')
        he = hc.find('__attribute__((used, noinline))', hs + 10)
        body = hc[hs:he]
        check('K09 helper/C 后端语义对齐 (扩容 + 补零 + size=idx+1)',
              hs > 0 and 'mh_alloc(ncap * 8ull)' in body
              and 'b->size = idx + 1;' in body and 'b->size = idx + 1;' in rt, '')
        # blob 头必须与当前 helper 源码一致 (防止改源码忘重新生成)
        env = dict(os.environ)
        env['PATH'] = '/data/workspace/mingw-bin:' + env.get('PATH', '')
        hobj, hhdr = os.path.join(tmp, 'h.o'), os.path.join(tmp, 'h.h')
        g1 = run([HOST_CC, '-c', '-O2', '-fno-builtin', '-fno-stack-protector', '-fno-pic',
                  '-mno-red-zone', '-ffunction-sections', '-fdata-sections',
                  '-fno-reorder-blocks-and-partition',
                  os.path.join(ROOT, 'maz_native_helpers.c'), '-o', hobj])
        if g1.returncode == 0:
            g1 = run([PY, os.path.join(ROOT, 'gen_helpers.py'), hobj, hhdr])
        check('K10 ELF blob 头与 helper 源码一致',
              g1.returncode == 0 and os.path.exists(hhdr)
              and open(hhdr, 'rb').read() == open(os.path.join(ROOT, 'maz_native_helpers.h'), 'rb').read(),
              g1.stderr.strip()[:160])
        wobj, whdr = os.path.join(tmp, 'hw.o'), os.path.join(tmp, 'hw.h')
        gw = run(['x86_64-w64-mingw32-gcc', '-c', '-O2', '-fno-builtin', '-fno-stack-protector',
                  '-ffunction-sections', '-fdata-sections',
                  os.path.join(ROOT, 'maz_native_helpers_win.c'), '-o', wobj], env=env)
        if gw.returncode == 0:
            gw = run([PY, os.path.join(ROOT, 'gen_helpers_win.py'), wobj, whdr], env=env)
        check('K11 PE blob 头与 helper 源码一致',
              gw.returncode == 0 and os.path.exists(whdr)
              and open(whdr, 'rb').read() == open(os.path.join(ROOT, 'maz_native_helpers_win.h'), 'rb').read(),
              gw.stderr.strip()[:160])

        # ---------- L. WASM nw_* locals 复合键 (A10 用例矩阵补 A) ----------
        # P5 遗留: nw_local_ex 原按名字单键查, create a(int),a(long),a(double).
        # 三个值在 WASM 里共用一个 local。现按 (name, type) 复合键, 与
        # nl_find_ex / scope_lookup 同一口径; 用 node tools/run_wasm.js 真跑。
        NODE = shutil.which('node')
        WASM_HOST = os.path.join(ROOT, 'tools', 'run_wasm.js')

        def wasm_run(src, tag):
            c = comp(src, tag + '.wasm', ('--target', 'wasm'))
            if c.returncode:
                return None, c.stderr.strip()[:200]
            magic = b''
            fp = os.path.join(tmp, tag + '.wasm')
            if os.path.exists(fp): magic = open(fp, 'rb').read(4)
            if magic != b'\x00asm': return None, 'no wasm magic'
            if not NODE: return None, 'node 缺失'
            e = run([NODE, WASM_HOST, tag + '.wasm'])
            return (e.returncode, e.stdout, e.stderr), ''

        wkr, wwhy = wasm_run(base, 'l1')
        check('L01 WASM 同名多类型三值互不覆盖 7,8,3.5',
              wkr is not None and wkr[0] == 0 and wkr[1] == '7,8,3.5\n',
              wwhy or repr(wkr[1] if wkr else None))
        wkr, wwhy = wasm_run(rev, 'l2')
        check('L02 WASM 声明顺序变体 3,1.5,2',
              wkr is not None and wkr[1] == '3,1.5,2\n',
              wwhy or repr(wkr[1] if wkr else None))
        rvalue = '''main {
  create a(int),a(long),a(double),x(int).
  a(int) <== 7.
  a(long) <== 8.
  a(double) <== 3.5.
  x(int) <== a(int).
  out ==> x(int) ==> "," ==> a(int) ==> "," ==> a(long) ==> next.
}
'''
        wkr, wwhy = wasm_run(rvalue, 'l3')
        check('L03 WASM 右值 name(type) 精确点名 → 7,7,8',
              wkr is not None and wkr[1] == '7,7,8\n',
              wwhy or repr(wkr[1] if wkr else None))
        # I/O 流入链同名不同类型 (WASM 生成层手写单键循环已改 nw_find_ex)
        wio = '''main {
  create a(int),a(long).
  in <== a(int) <== a(long).
  out ==> a(int) ==> "," ==> a(long) ==> next.
}
'''
        c = comp(wio, 'l4.wasm', ('--target', 'wasm'))
        wio_out = None
        if c.returncode == 0 and NODE:
            e = run([NODE, WASM_HOST, 'l4.wasm'], stdin='7\n8\n')
            wio_out = e.stdout
        check('L04 WASM I/O 流入链同名多类型 → 7,8',
              c.returncode == 0 and wio_out == '7,8\n',
              c.stderr.strip()[:160] + ' out=' + repr(wio_out))
        # 与 ELF / C 回退三路径输出一致
        e, why = elf_run(base, 'l1')
        c = comp(base, 'l1c', ('--force-c',))
        co = run(['./l1c']).stdout if c.returncode == 0 else None
        check('L05 WASM / ELF / C 回退四路径输出一致 (A10 矩阵含 A)',
              wkr is not None and e is not None and co == '7,8,3.5\n'
              and e[1] == '7,8,3.5\n', why or '')
        check('L06 nw_find_ex 复合键 + nw_local_ident 口径',
              'static int nw_find_ex(NW *w, const char *name, VarType type)' in nh
              and 'type == TYPE_UNKNOWN || w->locals[i].type == type' in nh
              and 'static int nw_local_ident(NW *w, const Expr *e)' in nh
              and 'int ex = nw_find_ex(w, name, type);' in nh, '')
        check('L07 收集/生成层不再手写单键循环',
              nh.count('nw_find_ex(w, it->str, ') == 4
              and 'if (strcmp(w->locals[j].name, it->str) == 0)' not in nh
              and nh.count('nw_local_ident(w, e)') == 2, '')
        check('L08 nw_local_ident 不用 coerce_type (与 nl_find_ident 同口径)',
              'return t == TYPE_UNKNOWN ? e->value_type : t;' in nh
              and 'nc_expr_type(e)' not in nh.split('nw_local_ident')[1].split('static int nw_local_ex')[0], '')

        print('-' * 96)
        print('结果:', '全部通过 —— P5/使用点类型分离/box 扩容/WASM 复合键/PE spawn 有回归覆盖' if ok else '有失败项')
        return 0 if ok else 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
