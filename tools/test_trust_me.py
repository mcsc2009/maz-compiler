#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""--trust-me 开关回归测试。

「信任程序员」开关默认关闭（全部检查在位），打开后关闭全部编译期检查
与运行时堆越界保护。本脚本验证两态行为对照，以及默认态与既有语义完全不变。
"""
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HOST_CC = os.environ.get('CC', 'cc')

HELLO = """main {
  create a(int), b(int).
  a(int) <== 3.
  b(int) <== 4.
  out ==> a + b ==> next.
}
"""
UNDECLARED = """main {
  create a(int).
  a(int) <== undefined_var + 1.
  out ==> a(int) ==> next.
}
"""
DUP = """main {
  create a(int), a(int).
  a(int) <== 1.
  out ==> a(int) ==> next.
}
"""
BORROW_CONFLICT = """main {
  create a(int).
  a(int) <== 1.
  borrow_mut(a).
  borrow_mut(a).
  drop(a).
  drop(a).
  out ==> a(int) ==> next.
}
"""
CONCAT = """main {
  create s(txt), i(int), n(int).
  in <== n(int).
  s(txt) <== "a".
  i(int) <== 0.
  while (i < n) {
    s(txt) <== s + "b".
    i(int) <== i + 1.
  }
  out ==> len(s) ==> next.
}
"""


def run(cmd, **kw):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          text=True, **kw)


def main():
    tmp = tempfile.mkdtemp(prefix='maz_trust_')
    ok = True
    try:
        mazc = os.path.join(tmp, 'mazc')
        def mrun(args):
            return run([mazc] + args, cwd=tmp)
        build = [HOST_CC, '-O2', '-std=c99', '-DMAZ_NET_LIBS=', '-D_GNU_SOURCE',
                 os.path.join(ROOT, 'mazc.c'), '-o', mazc, '-lm']
        r = run(build)
        if r.returncode != 0:
            print('编译 mazc 失败:\n' + r.stderr[-2000:])
            return 1
        # 自包含构建一份无网络依赖的 libmaz.a (供回退 C 模式链接)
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
        # 自包含: C 回退生成的 .c 里 #include "maz_runtime.h" 需要在工作目录可找到,
        # 不能依赖调用方预先设置 CPATH。
        shutil.copy(os.path.join(ROOT, 'maz_runtime.h'),
                    os.path.join(tmp, 'maz_runtime.h'))

        def w(name, text):
            p = os.path.join(tmp, name)
            open(p, 'w', encoding='utf-8').write(text)
            return p

        hello = w('hello.txt', HELLO)
        undeclared = w('undeclared.txt', UNDECLARED)
        dup = w('dup.txt', DUP)
        borrow = w('borrow.txt', BORROW_CONFLICT)
        concat = w('concat.txt', CONCAT)
        weird = w('hello|bad.txt', HELLO)

        def check(name, cond, detail=''):
            nonlocal ok
            ok &= bool(cond)
            print('%-38s %-6s %s' % (name, 'OK' if cond else 'FAIL', detail))

        # 1) 默认: 作用域检查在位
        r = mrun([undeclared, '-o', os.path.join(tmp, 'u1')])
        check('默认 未声明变量拦截 (E1042)',
              r.returncode != 0 and 'E1042' in r.stderr)

        # 2) --trust-me: 关闭作用域检查 (能编译出可执行体或不再因 E1042/E1045 拒绝)
        r = mrun(['--trust-me', undeclared, '-o', os.path.join(tmp, 'u2')])
        check('--trust-me 取消作用域检查',
              'E1042' not in r.stderr and 'E1045' not in r.stderr)

        # 3) 默认: 重复变量拦截
        r = mrun([dup, '-o', os.path.join(tmp, 'd1')])
        check('默认 重复变量拦截 (E1043)',
              r.returncode != 0 and 'E1043' in r.stderr)

        # 4) --trust-me: 重复变量放行并正确运行
        d2 = os.path.join(tmp, 'd2')
        r = mrun(['--trust-me', dup, '-o', d2])
        got = run([d2]).stdout.strip() if r.returncode == 0 else ''
        check('--trust-me 重复变量放行', r.returncode == 0 and got == '1', got)

        # 5) 默认: 借用冲突拦截 (E1012)
        r = mrun([borrow, '-o', os.path.join(tmp, 'b1')])
        check('默认 借用冲突拦截 (E1012)',
              r.returncode != 0 and 'E1012' in r.stderr)

        # 6) --trust-me: 借用冲突放行并正确运行
        b2 = os.path.join(tmp, 'b2')
        r = mrun(['--trust-me', borrow, '-o', b2])
        got = run([b2]).stdout.strip() if r.returncode == 0 else ''
        check('--trust-me 借用冲突放行', r.returncode == 0 and got == '1', got)

        # 7) 默认: 危险输入路径拦截 (E3008, -c 走 compile_file 的路径检查)
        r = mrun(['-c', weird, '-o', os.path.join(tmp, 'w1.o')])
        check('默认 危险路径拦截 (E3008)',
              r.returncode != 0 and 'E3008' in r.stderr)

        # 8) --trust-me: 危险路径放行
        # 用 -S (只发 IR, 不调 clang) 验证, 纯源码 clone 不需要额外工具链
        w2 = os.path.join(tmp, 'w2.ll')
        r = mrun(['--trust-me', '-S', weird, '-o', w2])
        check('--trust-me 危险路径放行', r.returncode == 0 and os.path.exists(w2))

        # 9) 默认: 堆越界保护标志 = 1
        f1 = os.path.join(tmp, 'f1')
        r = mrun([concat, '-o', f1])
        with open(f1, 'rb') as fp:
            fp.seek(0x4098)
            flag = fp.read(1)[0]
        check('默认 堆越界保护开启 (标志=1)', r.returncode == 0 and flag == 1,
              'flag=0x%02x' % flag)

        # 10) --trust-me: 堆越界保护标志 = 0
        f2 = os.path.join(tmp, 'f2')
        r = mrun(['--trust-me', concat, '-o', f2])
        with open(f2, 'rb') as fp:
            fp.seek(0x4098)
            flag = fp.read(1)[0]
        check('--trust-me 堆越界保护关闭 (标志=0)', r.returncode == 0 and flag == 0,
              'flag=0x%02x' % flag)

        # 11) 默认: 大 n 拼接安全退化, 不 segfault
        e1 = os.path.join(tmp, 'e1')
        r = mrun([concat, '-o', e1])
        runp = run([e1], input='20000\n') if r.returncode == 0 else None
        check('默认 大 n 拼接不崩溃',
              runp is not None and runp.returncode >= 0,
              'rc=%s' % (runp.returncode if runp else 'n/a'))

        # 12) 默认: 正常程序行为完全不变
        h1 = os.path.join(tmp, 'h1')
        r = mrun([hello, '-o', h1])
        got = run([h1]).stdout.strip() if r.returncode == 0 else ''
        check('默认 正常程序输出不变', r.returncode == 0 and got == '7', got)

        # 13) --unchecked 别名等价于 --trust-me
        h2 = os.path.join(tmp, 'h2')
        r = mrun(['--unchecked', hello, '-o', h2])
        got = run([h2]).stdout.strip() if r.returncode == 0 else ''
        check('--unchecked 别名可用', r.returncode == 0 and got == '7', got)

        # 14) --trust-me 不改变输出格式 (WASM 也可编译)
        wasm = os.path.join(tmp, 'trust.wasm')
        r = mrun(['--trust-me', hello, '--target', 'wasm', '-o', wasm])
        check('--trust-me 兼容 --target wasm',
              r.returncode == 0 and open(wasm, 'rb').read(4) == b'\0asm')

        print('-' * 46)
        print('结果: %s' % ('全部通过 —— 信任开关默认关闭, 打开全关检查'
                           if ok else '有失败项'))
        return 0 if ok else 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
