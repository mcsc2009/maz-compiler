#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""A/B 类 bug 修复回归: use 别名 / extern FFI / 原子地址语义 / Arena /
import 诊断 / try 字符串收集 / C 工具链返回码 / generic 报错 / 脚本自包含。

只需要 gcc + ar（纯源码 clone 即可一键跑），不依赖 clang / curl / MinGW / Wine。

用法: python3 tools/test_bugfix_regression.py
"""
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HOST_CC = os.environ.get('CC', 'cc')

MOD = '''pub function add(a(int), b(int)) -> int {
  return a + b.
}
'''
A1 = '''import "mod.txt" as m.
use m::add.
main {
  out ==> add(3,4) ==> next.
}
'''
A2 = '''extern "C" function abs(n(int)) -> int.
main {
  out ==> abs(-3) ==> next.
}
'''
A2_TYPED = '''extern "C" function puts(txt) -> int.
main {
  out ==> puts("hi") ==> next.
}
'''
A2_ABI = '''extern "C++" function abs(n(int)) -> int.
main { out ==> abs(-3) ==> next. }
'''
A3_BAD = '''main {
  create a(int).
  a(int) <== 1.
  atomic_add(a, 2).
  mb.
  out ==> a(int) ==> next.
}
'''
A3_GOOD = '''main {
  create a(int), mylock(int).
  a(int) <== 1.
  atomic_add(&a, 2).
  mb.
  spin_lock(&mylock).
  spin_unlock(&mylock).
  out ==> a(int) ==> next.
}
'''
A4 = '''main {
  arena A(1024).
  arena_alloc(A, 8).
  arena_alloc(A, 16).
  out ==> "arena ok" ==> next.
  arena_free(A).
}
'''
A6_MISSING = '''import "nope_missing.txt" as x.
main { out ==> "hi" ==> next. }
'''
A6_CYCLE = '''import "cyc1.txt" as c.
main { out ==> "hi" ==> next. }
'''
CYC1 = '''import "cyc2.txt" as d.
'''
CYC2 = '''import "cyc1.txt" as c.
'''
B1 = '''main {
  try { out ==> "in try" ==> next. } catch (e) { out ==> "in catch" ==> next. }
}
'''
B2 = '''main {
  arena A(1024).
  out ==> "ok" ==> next.
}
'''
B3 = '''extern "C" function no_such_symbol_xyz(n(int)) -> int.
main { out ==> no_such_symbol_xyz(1) ==> next. }
'''
B5 = '''main { generic T. out ==> "x" ==> next. }
'''
A3_TYPED = '''main {
  create a(long), c(u8).
  a(long) <== 1.
  c(u8) <== 5.
  atomic_add(&a, 2).
  atomic_add(&c, 1).
  mb.
  out ==> a(long) ==> next.
}
'''
A3_PTR = '''main {
  create a(int), p(int*).
  a(int) <== 1.
  p(int*) <== &a.
  atomic_add(p, 2).
  mb.
  out ==> a(int) ==> next.
}
'''
A4_EXPR = '''main {
  arena A(1024).
  create p(int*).
  p(int*) <== arena_alloc(A, 8).
  *(int)(p) <== 42.
  out ==> *(int)(p) ==> next.
  arena_free(A).
}
'''
A6_DUP = '''import "mod.txt" as m.
use m::add.
use m::add.
main { out ==> "hi" ==> next. }
'''
B4_MIX = '''main {
  create a(int), b(int).
  a(int) <== 3.
  b(int) <== 4.
  out ==> a + b ==> next.
}
'''


def run(cmd, **kw):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          text=True, **kw)


def main():
    tmp = tempfile.mkdtemp(prefix='maz_bugfix_')
    ok = True
    try:
        mazc = os.path.join(tmp, 'mazc')
        def mrun(args, **kw):
            return run([mazc] + args, cwd=tmp, **kw)
        def w(name, text):
            p = os.path.join(tmp, name)
            with open(p, 'w', encoding='utf-8') as f:
                f.write(text)
            return p

        r = run([HOST_CC, '-O2', '-std=c99', '-DMAZ_NET_LIBS=', '-D_GNU_SOURCE',
                 os.path.join(ROOT, 'mazc.c'), '-o', mazc, '-lm'])
        if r.returncode != 0:
            print('编译 mazc 失败:\n' + r.stderr[-2000:])
            return 1
        rt_o = os.path.join(tmp, 'maz_runtime.o')
        r = run([HOST_CC, '-c', '-O2', '-std=c99', '-DMAZ_ENABLE_CURL=0',
                 '-DMAZ_ENABLE_OPENSSL=0', os.path.join(ROOT, 'maz_runtime.c'), '-o', rt_o])
        if r.returncode != 0:
            print('编译运行时失败:\n' + r.stderr[-2000:])
            return 1
        r = run(['ar', 'rcs', os.path.join(tmp, 'libmaz.a'), rt_o])
        if r.returncode != 0:
            print('打包运行时失败:\n' + r.stderr[-2000:])
            return 1
        shutil.copy(os.path.join(ROOT, 'maz_runtime.h'), os.path.join(tmp, 'maz_runtime.h'))

        def check(name, cond, detail=''):
            nonlocal ok
            ok &= bool(cond)
            print('%-42s %-6s %s' % (name, 'OK' if cond else 'FAIL', detail))

        def compile_out(src, out, extra=()):
            op = os.path.join(tmp, out)
            r = mrun(list(extra) + [src, '-o', op])
            got = ''
            run_rc = None
            if r.returncode == 0 and os.path.exists(op):
                e = run([op], cwd=tmp)
                got, run_rc = e.stdout.strip(), e.returncode
            return r, got, run_rc

        w('mod.txt', MOD)
        a1, a2, a2_typed = w('a1.txt', A1), w('a2.txt', A2), w('a2_typed.txt', A2_TYPED)
        a2_abi = w('a2_abi.txt', A2_ABI)
        a3_bad, a3_good = w('a3_bad.txt', A3_BAD), w('a3_good.txt', A3_GOOD)
        a3_typed, a3_ptr = w('a3_typed.txt', A3_TYPED), w('a3_ptr.txt', A3_PTR)
        a4_expr, a6_dup, b4_mix = (w('a4_expr.txt', A4_EXPR), w('a6_dup.txt', A6_DUP),
                                   w('b4_mix.txt', B4_MIX))
        a4, b1, b2, b3, b5 = (w('a4.txt', A4), w('b1.txt', B1), w('b2.txt', B2),
                              w('b3.txt', B3), w('b5.txt', B5))
        a6_missing, a6_cycle = w('a6_missing.txt', A6_MISSING), w('a6_cycle.txt', A6_CYCLE)
        w('cyc1.txt', CYC1)
        w('cyc2.txt', CYC2)
        print('用例                                       结果   说明')
        print('-' * 66)

        # A1: use 别名直达直译后端
        r, got, _ = compile_out(a1, 'a1_out')
        check('A1 use 别名 (add → m_add, 直译后端)',
              r.returncode == 0 and got == '7' and '直译后端' in r.stdout,
              got or r.stderr.strip()[:60])

        # A2: extern 声明进函数表 + 无名类型参数
        r, got, _ = compile_out(a2, 'a2_out')
        check('A2 extern 调用不再 E1044', r.returncode == 0 and got == '3' and 'E1044' not in r.stderr, got)
        ll = os.path.join(tmp, 'a2_typed.ll')
        r = mrun(['-S', a2_typed, '-o', ll])
        ir = open(ll, encoding='utf-8').read() if os.path.exists(ll) else ''
        check('A2 extern puts(txt) 无名类型参数',
              r.returncode == 0 and 'declare i32 @puts(i8*)' in ir,
              'declare i32 @puts(i8*)' if 'declare i32 @puts(i8*)' in ir else r.stderr.strip()[:60])
        check('A2 FFI declare 不重复', ir.count('declare i32 @puts(') == 1)
        r = mrun([a2_abi, '-o', 'a2_abi_out'])
        check('A2 非 C ABI 明确报 E1060',
              r.returncode != 0 and 'E1060' in r.stderr and '[1:' in r.stderr)

        # A3: 地址语义编译期拦截
        r = mrun([a3_bad, '-o', 'a3_bad_out'])
        check('A3 atomic_add 缺 & 报 E1050', r.returncode != 0 and 'E1050' in r.stderr)
        r, got, _ = compile_out(a3_good, 'a3_good_out')
        check('A3 atomic_add/spin_lock 带 & 正常', r.returncode == 0 and got == '3', got)
        r, got, _ = compile_out(a3_typed, 'a3_typed_out', ('--force-c',))
        check('A3 按实参宽度类型化 (&long / &u8)', r.returncode == 0 and got == '3', got)
        r, got, _ = compile_out(a3_ptr, 'a3_ptr_out', ('--force-c',))
        check('A3 指针表达式首参放行', r.returncode == 0 and got == '3', got)

        # A4: arena_alloc size 生效 (C 与 IR)
        r, got, _ = compile_out(a4, 'a4_out', ('--force-c',))
        check('A4 arena_alloc C 回退可用', r.returncode == 0 and got == 'arena ok', got)
        ll4 = os.path.join(tmp, 'a4.ll')
        r = mrun(['-S', a4, '-o', ll4])
        ir4 = open(ll4, encoding='utf-8').read() if os.path.exists(ll4) else ''
        globals_ok = ('define i32 @main()' in ir4 and
                      ir4.find('@arena_A_base = global') < ir4.find('define i32 @main()'))
        check('A4 IR size 生效 + 全局在程序级',
              r.returncode == 0 and 'i64 8' in ir4 and 'i64 16' in ir4 and globals_ok)
        r, got, _ = compile_out(a4_expr, 'a4_expr_out', ('--force-c',))
        check('A4 arena_alloc 表达式接回 maz 变量', r.returncode == 0 and got == '42', got)
        ll4e = os.path.join(tmp, 'a4_expr.ll')
        r = mrun(['-S', a4_expr, '-o', ll4e])
        ir4e = open(ll4e, encoding='utf-8').read() if os.path.exists(ll4e) else ''
        check('A4 IR 表达式分配 + ptrtoint',
              r.returncode == 0 and 'ptrtoint i8*' in ir4e and 'i64 8' in ir4e)

        # A6: 统一诊断
        r = mrun([a6_missing, '-o', 'a6_missing_out'])
        check('A6 模块缺失走 E1052 + [行:列]',
              r.returncode != 0 and 'E1052' in r.stderr and '[1:1]' in r.stderr)
        r = mrun([a6_cycle, '-o', 'a6_cycle_out'])
        check('A6 循环依赖走 E1051 + [行:列]',
              r.returncode != 0 and 'E1051' in r.stderr and '[1:1]' in r.stderr)
        r = mrun([a6_dup, '-o', 'a6_dup_out'])
        check('A6 别名重复走 E1055 而非裸 exit',
              r.returncode != 0 and 'E1055' in r.stderr and '[3:' in r.stderr)

        # B1/B2: C 回退不再挂
        r, got, _ = compile_out(b1, 'b1_out')
        check('B1 try/catch 字符串收集', r.returncode == 0 and got == 'in try', got)
        r, got, _ = compile_out(b2, 'b2_out')
        check('B2 arena create 头文件/静态声明', r.returncode == 0 and got == 'ok', got)

        # B3: 工具链失败返回非 0
        r = mrun([b3, '-o', 'b3_out'])
        check('B3 C 工具链失败返回非 0', r.returncode != 0 and 'E4001' in r.stderr,
              'rc=%s' % r.returncode)

        # B5: generic 一次明确报错
        r = mrun([b5, '-o', 'b5_out'])
        check('B5 generic 只报一次 E1016',
              r.returncode != 0 and r.stderr.count('E1016') == 1 and 'E0001' not in r.stderr)

        # B4: 缺 clang 时多文件链接降级为 C -> .o -> 链接, 并真实执行
        obj_c = os.path.join(tmp, 'helper.c')
        with open(obj_c, 'w') as f:
            f.write('int maz_helper(void){return 1;}\n')
        helper_o = os.path.join(tmp, 'helper.o')
        r = run([HOST_CC, '-c', '-O2', obj_c, '-o', helper_o])
        if r.returncode != 0:
            check('B4 混合链接降级', False, 'helper.o 构造失败')
        else:
            mix = os.path.join(tmp, 'mixout')
            r = mrun([b4_mix, helper_o, '-o', mix])
            got = run([mix]).stdout.strip() if (r.returncode == 0 and os.path.exists(mix)) else ''
            check('B4 缺 clang 多文件链接降级', r.returncode == 0 and got == '7', got)

        # 文档与实现一致
        lang = open(os.path.join(ROOT, 'docs', 'LANGUAGE.md'), encoding='utf-8').read()
        check('B5 文档把 generic 标为规划中', '泛型还在规划中' in lang and 'E1016' in lang)
        readme = open(os.path.join(ROOT, 'README.md'), encoding='utf-8').read()
        check('A5 README 逐项标注回退边界 + https 桩',
              '直译后端边界' in readme and 'E2001' in readme and '桩实现' in readme)

        print('-' * 66)
        print('结果: %s' % ('全部通过 —— A/B 修复均有回归覆盖' if ok else '有失败项'))
        return 0 if ok else 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
