#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""验证「输入不规定后缀与魔数」: 只看内容合不合乎 maz 语法。

Maz 的哲学: 内容优于后缀和魔数 —— 后缀是给人类看的, 魔数是给电脑看的。
编译器读取源码时既不要求 .txt 后缀, 也不要求文件头魔数;
输入是否为「已编译好的目标文件」按内容嗅探 (ELF/PE/COFF/Mach-O/ar/WASM),
绝不按 .o/.obj 后缀猜测; UTF-8 BOM 等文本编码标记也被容忍。

输出产物 (ELF/PE/WASM) 的格式约定属于输出侧, 由 -o 后缀或 --target wasm
显式指定, 与输入文件的后缀/魔数完全无关。

用法:
  python3 tools/test_no_suffix_magic.py
"""
import os, sys, shutil, subprocess, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HOST_CC = 'gcc'
SRC = '''main {
  create a(int), b(int).
  a(int) <== 3.
  b(int) <== 4.
  out ==> a + b ==> next.
}
'''
EXPECTED = '7'

def run(cmd, **kw):
    kw.setdefault('stdout', subprocess.PIPE)
    kw.setdefault('stderr', subprocess.PIPE)
    return subprocess.run(cmd, text=True, **kw)

def main():
    tmp = tempfile.mkdtemp(prefix='maz_no_suffix_')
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
        # 自包含构建一份无网络依赖的 libmaz.a (放到临时目录, 避免 cwd 里带 curl/openssl 的库)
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
        # 自包含: 缺 clang 时多文件链接会降级为生成 C -> .o, 该 .c 里
        # #include "maz_runtime.h" 需要在工作目录可找到
        shutil.copy(os.path.join(ROOT, 'maz_runtime.h'),
                    os.path.join(tmp, 'maz_runtime.h'))

        # 1) 同一份源码, 任意后缀 / 无后缀 / 带 BOM / 中文与空格文件名
        names = ['hello.txt', 'hello.maz', 'hello.mz', 'hello.png', 'hello.o',
                 'hello.obj', 'hello.exe', 'hello.wasm', 'hello.bin', 'noext',
                 '源码 带空格.txt', 'bom.txt', 'bom.noext', 'bom.o']
        print('用例                       结果   输出')
        print('-' * 46)
        for idx, name in enumerate(names):
            path = os.path.join(tmp, name)
            data = SRC
            if name.startswith('bom'):
                data = '\ufeff' + data  # UTF-8 BOM
            with open(path, 'w', encoding='utf-8') as f:
                f.write(data)
            out = os.path.join(tmp, 'bin_%d' % idx)  # 中性输出名, 不带后缀
            c = mrun([path, '-o', out])
            got = ''
            if c.returncode == 0 and os.path.exists(out):
                e = run([out])
                got = e.stdout.strip()
            good = (c.returncode == 0 and got == EXPECTED)
            ok &= good
            print('%-26s %-6s %s' % (name, 'OK' if good else 'FAIL', got or c.stderr.strip()[:60]))

        # 2) 真实 ELF 目标文件 + 任意后缀: 内容嗅探应识别为目标文件而非源码
        obj_c = os.path.join(tmp, 'obj.c')
        with open(obj_c, 'w') as f:
            f.write('int maz_helper(void){return 1;}\n')
        for name in ['real.bin', 'real.txt']:
            obj = os.path.join(tmp, name)
            r = run([HOST_CC, '-c', '-O2', obj_c, '-o', obj])
            if r.returncode != 0:
                print('构造目标文件失败:', r.stderr)
                return 1
            # 单独链接会缺 main (说明走了链接路径, 没有被当成 maz 源码解析)
            out = os.path.join(tmp, 'link_' + name.replace('.', '_'))
            r = mrun([obj, '-o', out])
            good = ('E4003' in r.stderr and not os.path.exists(out))
            ok &= good
            print('%-26s %-6s %s' % (name + ' (对象嗅探)', 'OK' if good else 'FAIL',
                                     '按内容识别为目标文件' if good else r.stderr.strip()[:60]))
            # 与 maz 源码混合链接应成功 (缺 clang 时 mazc 自动降级 C -> .o)
            src = os.path.join(tmp, 'hello.txt')
            out2 = os.path.join(tmp, 'mix_' + name.replace('.', '_'))
            r = mrun([src, obj, '-o', out2])
            got = run([out2]).stdout.strip() if (r.returncode == 0 and os.path.exists(out2)) else ''
            good = (r.returncode == 0 and got == EXPECTED)
            ok &= good
            print('%-26s %-6s %s' % (name + ' (混合链接)', 'OK' if good else 'FAIL', got))

        # 3) --target wasm 输出到无后缀文件: 输出目标不靠后缀
        wasm = os.path.join(tmp, 'wasm_no_ext')
        r = mrun([os.path.join(tmp, 'hello.txt'), '--target', 'wasm', '-o', wasm])
        wasm_ok = (r.returncode == 0 and os.path.exists(wasm) and
                   open(wasm, 'rb').read(4) == b'\0asm')
        ok &= wasm_ok
        print('%-26s %-6s %s' % ('--target wasm (无后缀)', 'OK' if wasm_ok else 'FAIL',
                                 '魔数 00 61 73 6d' if wasm_ok else r.stderr.strip()[:60]))

        # 4) -S 无后缀输入: 默认输出名不越界
        r = mrun(['-S', os.path.join(tmp, 'noext')])
        ll_ok = (r.returncode == 0 and os.path.exists(os.path.join(tmp, 'noext.ll')))
        ok &= ll_ok
        print('%-26s %-6s %s' % ('-S 无后缀输入', 'OK' if ll_ok else 'FAIL',
                                 'noext.ll' if ll_ok else r.stderr.strip()[:60]))

        print('-' * 46)
        print('结果: %s' % ('全部通过 —— 输入只看内容, 不规定后缀与魔数' if ok else '存在失败用例'))
        return 0 if ok else 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

if __name__ == '__main__':
    sys.exit(main())
