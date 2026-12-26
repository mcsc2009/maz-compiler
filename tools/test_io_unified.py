#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""P0.5 全局 I/O 统一化回归: 6 类语句类型后置/方向严格/长链/long long 双词后缀。
自包含: 临时目录内编译 mazc 与 libmaz.a, 不依赖外部安装。"""
import os, sys, subprocess, tempfile, shutil

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HOST_CC = 'gcc'

def main():
    tmp = tempfile.mkdtemp(prefix='maz_io_unified_')
    ok = True
    try:
        mazc = os.path.join(tmp, 'mazc')
        def run(args, stdin=None, **kw):
            return subprocess.run(args, cwd=tmp, input=stdin,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                  text=True, **kw)
        def w(name, text):
            with open(os.path.join(tmp, name), 'w', encoding='utf-8') as f:
                f.write(text)
        r = run([HOST_CC, '-O2', '-std=c99', '-DMAZ_NET_LIBS=', '-D_GNU_SOURCE',
                 os.path.join(ROOT, 'mazc.c'), '-o', mazc, '-lm'])
        if r.returncode != 0:
            print('编译 mazc 失败:\n' + r.stderr[-2000:]); return 1
        rt_o = os.path.join(tmp, 'maz_runtime.o')
        r = run([HOST_CC, '-c', '-O2', '-std=c99', '-DMAZ_ENABLE_CURL=0',
                 '-DMAZ_ENABLE_OPENSSL=0', os.path.join(ROOT, 'maz_runtime.c'), '-o', rt_o])
        if r.returncode != 0:
            print('编译运行时失败:\n' + r.stderr[-2000:]); return 1
        r = run(['ar', 'rcs', os.path.join(tmp, 'libmaz.a'), rt_o])
        if r.returncode != 0:
            print('打包运行时失败:\n' + r.stderr[-2000:]); return 1
        shutil.copy(os.path.join(ROOT, 'maz_runtime.h'), os.path.join(tmp, 'maz_runtime.h'))

        def check(name, cond, detail=''):
            nonlocal ok
            ok &= bool(cond)
            print('%-46s %-5s %s' % (name, 'OK' if cond else 'FAIL', detail))
        def compile_(src, out='a.out', extra=()):
            w('t.txt', src)
            return run([mazc, 't.txt', '-o', out, *extra])
        def exec_(out='a.out', stdin=None):
            r = run(['./' + out], stdin=stdin)
            return r.returncode, r.stdout, r.stderr
        def fbytes(name):
            p = os.path.join(tmp, name)
            return open(p, 'rb').read() if os.path.exists(p) else b''

        # A02 out 长链 + 类型后置 + next (块外)
        r = compile_('''main {
  create a(int), b(txt).
  a(int) <== 10.
  b(txt) <== "hello world".
  out ==> a(int) ==> b(txt) ==> next.
}
''', 'a.out')
        c = r.returncode == 0
        rc, so, se = exec_('a.out') if c else (1, '', r.stderr)
        check('A02 out 长链 + 类型后置 + next', c and rc == 0 and so == '10hello world\n',
              repr(so) + ' ' + (r.stderr[-200:] if not c else ''))

        # A01 in 长链 (含 long long 双词元类型后缀)
        r = compile_('''main {
  create a(int), b(long), c(long long).
  in <== a(int) <== b(long) <== c(long long).
  out ==> a(int) ==> "," ==> b(long) ==> "," ==> c(long long) ==> next.
}
''', 'b.out')
        c = r.returncode == 0
        rc, so, se = exec_('b.out', '1\n2\n3\n') if c else (1, '', r.stderr)
        check('A01 in 长链 + long long 后缀', c and rc == 0 and so == '1,2,3\n',
              repr(so) + ' ' + (r.stderr[-200:] if not c else ''))

        # A05 writefile 长链依次写入
        w('seed.txt', '42')
        r = compile_('''main {
  create a(int), b(txt).
  a(int) <== 10.
  b(txt) <== "hello world".
  writefile "wf.txt" ==> a(int) ==> b(txt).
  out ==> "ok" ==> next.
}
''', 'c.out')
        c = r.returncode == 0
        rc, so, se = exec_('c.out') if c else (1, '', r.stderr)
        check('A05 writefile 长链依次写入', c and rc == 0 and fbytes('wf.txt') == b'10hello world'
              and 'E2001' not in r.stderr,
              repr(fbytes('wf.txt')) + (' [回退:' + r.stderr[-160:] if 'E2001' in r.stderr else ''))

        # A06 writefile 链内 next
        r = compile_('''main {
  create a(int), b(txt).
  a(int) <== 10.
  b(txt) <== "hello world".
  writefile "wf2.txt" ==> a(int) ==> next ==> b(txt).
  out ==> "ok" ==> next.
}
''', 'd.out')
        c = r.returncode == 0
        rc, so, se = exec_('d.out') if c else (1, '', r.stderr)
        check('A06 writefile 链内 next', c and rc == 0 and fbytes('wf2.txt') == b'10\nhello world'
              and 'E2001' not in r.stderr,
              repr(fbytes('wf2.txt')) + (' [回退:' + r.stderr[-160:] if 'E2001' in r.stderr else ''))

        # A04 readfile 长链: 同一份内容依次赋给每个变量
        r = compile_('''main {
  create a(txt), b(txt).
  readfile "seed.txt" <== a(txt) <== b(txt).
  out ==> a(txt) ==> "/" ==> b(txt) ==> next.
}
''', 'e.out')
        c = r.returncode == 0
        rc, so, se = exec_('e.out') if c else (1, '', r.stderr)
        check('A04 readfile 长链语义', c and rc == 0 and so == '42/42\n',
              repr(so) + ' ' + (r.stderr[-200:] if not c else ''))

        # A03 https_* 类型后置
        r = compile_('''main {
  create body(txt).
  https_get "https://example.com" <== body(txt).
  out ==> "ok" ==> next.
}
''', 'f.out')
        c = r.returncode == 0
        rc, so, se = exec_('f.out') if c else (1, '', r.stderr)
        check('A03 https_get 类型后置', c and rc == 0 and so == 'ok\n',
              repr(so) + ' ' + (r.stderr[-200:] if not c else ''))

        # A07/A08 错误箭头
        r = compile_('main { create a(int), b(int). out ==> a(int) <== b(int). }', 'g.out')
        check('A07 out 用错箭头 E1078', r.returncode != 0 and 'E1078' in r.stderr, '')
        r = compile_('main { create a(int). in ==> a(int). }', 'h.out')
        check('A08 in 用错箭头 E1078', r.returncode != 0 and 'E1078' in r.stderr, '')

        # A09 缺类型后置
        r = compile_('main { create a(int). a(int) <== 1. out ==> a. }', 'i.out')
        check('A09 out 缺类型后置 E1078', r.returncode != 0 and 'E1078' in r.stderr, '')
        r = compile_('main { create a(int). in <== a. }', 'j.out')
        check('A09 in 缺类型后置 E1078', r.returncode != 0 and 'E1078' in r.stderr, '')

        # A11 next 出现在 <== 链
        r = compile_('main { create a(int). in <== a(int) <== next. }', 'k.out')
        check('A11 next 在 <== 链报错', r.returncode != 0 and 'E1078' in r.stderr, '')

        # A14 长链无上限
        items = ' ==> '.join('a(int)' for _ in range(64))
        r = compile_('main { create a(int). a(int) <== 7. out ==> ' + items + ' ==> next. }\n', 'l.out')
        c = r.returncode == 0
        rc, so, se = exec_('l.out') if c else (1, '', r.stderr)
        check('A14 out 64 项长链', c and rc == 0 and so == '7' * 64 + '\n', '')
        items = ' <== '.join('a(int)' for _ in range(128))
        r = compile_('main { create a(int). in <== ' + items + '. out ==> a(int) ==> next. }\n', 'm.out')
        c = r.returncode == 0
        rc, so, se = exec_('m.out', '127\n' * 128) if c else (1, '', r.stderr)
        check('A14 in 128 项长链', c and rc == 0 and so == '127\n', '')

        # E07 WASM 同等实现
        r = compile_('''main { create a(int), b(txt). a(int) <== 7. b(txt) <== "x".
  out ==> a(int) ==> b(txt) ==> next. }
''', 'n.wasm', ('--target', 'wasm'))
        magic = fbytes('n.wasm')[:4]
        check('E07 WASM 同等实现', r.returncode == 0 and magic == b'\x00asm', str(magic))

        # 边界补齐: WASM 直译 writefile 长链 (链首截断 + 逐项追加), 有 node 时真跑
        r = compile_('''main { create n(int), s(txt).
  n(int) <== 7. s(txt) <== "abc".
  writefile "wasm_chain.txt" ==> n(int) ==> next ==> s(txt) ==> "Z".
  out ==> "wasm ok" ==> next. }
''', 'p.wasm', ('--target', 'wasm'))
        wok = r.returncode == 0 and 'E2001' not in r.stderr
        node = shutil.which('node')
        run_js = os.path.join(ROOT, 'tools', 'run_wasm.js')
        if node and os.path.exists(run_js):
            wr = run([node, run_js, 'p.wasm'])
            wok = wok and wr.returncode == 0 and wr.stdout == 'wasm ok\n' \
                  and fbytes('wasm_chain.txt') == b'7\nabcZ'
        else:
            print('%-46s %-5s %s' % ('WASM 长链动态执行', 'SKIP', '缺 node 或 run_wasm.js，仅验编译'))
        check('WASM 直译 writefile 长链不回退 C', wok, str(fbytes('wasm_chain.txt')))

        # 直译 ELF 单项 writefile
        r = compile_('''main { create a(int). a(int) <== 7. writefile "one.txt" ==> a(int).
  out ==> a(int) ==> next. }
''', 'o.out')
        c = r.returncode == 0
        rc, so, se = exec_('o.out') if c else (1, '', r.stderr)
        check('直译 ELF 单项 writefile', c and rc == 0 and so == '7\n' and fbytes('one.txt') == b'7', '')

        print('-' * 70)
        print('结果:', '全部通过 —— P0.5 全局 I/O 统一化有回归覆盖' if ok else '有失败项')
        return 0 if ok else 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

if __name__ == '__main__':
    sys.exit(main())
