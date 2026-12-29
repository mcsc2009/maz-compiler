#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""buf(N) 类型回归: 删 docx / 新增固定长度内联字符缓冲区, 四路径语义一致。

自包含: 临时目录内编译 mazc 与 libmaz.a, 真跑
  C 回退 (--force-c) / ELF 直译 / PE 直译 (IAT 桩) / WASM (node run_wasm.js)。
PE 桩复用 test_same_name_multitype.py 的 HARNESS (ms_abi 桩, 无需 wine)。
"""
import os, sys, shutil, subprocess, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
try:
    import test_same_name_multitype as p5
    HARNESS = p5.HARNESS
except Exception as e:
    print('无法载入 PE IAT 桩:', e); sys.exit(1)

HOST_CC = 'gcc'
PY = sys.executable
NODE = shutil.which('node')
WASM_HOST = os.path.join(ROOT, 'tools', 'run_wasm.js')

BASE = '''main {
  create s(buf(16)).
  s[0] <== 65.
  s[1] <== 66.
  out ==> s(buf(16)) ==> next.
  out ==> s[0] ==> "," ==> s[1] ==> "," ==> len(s) ==> next.
}
'''
WANT = 'AB\n65,66,16\n'


def main():
    tmp = tempfile.mkdtemp(prefix='maz_buf_')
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
            print('%-64s %-5s %s' % (name, 'OK' if cond else 'FAIL', detail))

        mazc = os.path.join(tmp, 'mazc')
        r = run([HOST_CC, '-O2', '-std=c99', '-w', '-DMAZ_NET_LIBS=', '-D_GNU_SOURCE',
                 os.path.join(ROOT, 'mazc.c'), '-o', mazc, '-lm'])
        if r.returncode:
            print('编译 mazc 失败:\n' + r.stderr[-2000:]); return 1
        # C 回退环境: 关掉 curl/openssl 的 libmaz.a + 头文件
        r = run([HOST_CC, '-c', '-O2', '-std=gnu99', '-w', '-DMAZ_ENABLE_CURL=0',
                 '-DMAZ_ENABLE_OPENSSL=0', '-I', ROOT,
                 os.path.join(ROOT, 'maz_runtime.c'), '-o', 'maz_runtime.o'])
        if r.returncode == 0:
            r = run(['ar', 'rcs', 'libmaz.a', 'maz_runtime.o'])
        check('环境: libmaz.a 就绪', r.returncode == 0, r.stderr[-200:])
        shutil.copy(os.path.join(ROOT, 'maz_runtime.h'), tmp)
        # PE IAT 桩
        w('pe_stub.c', HARNESS)
        r = run([HOST_CC, '-O2', '-w', '-o', 'pe_stub', 'pe_stub.c'])
        check('环境: PE IAT 桩编译', r.returncode == 0, r.stderr[-200:])

        def comp(src, out, extra=()):
            w('t.txt', src)
            return run([mazc, *extra, 't.txt', '-o', out])

        def four_paths(src, tag, stdin=None, timeout=30):
            """返回 {path: stdout or None}, 四条路径用同一份源码。"""
            res = {}
            c = comp(src, tag + 'c', ('--force-c',))
            res['C'] = run(['./' + tag + 'c'], stdin=stdin, timeout=timeout).stdout if c.returncode == 0 else None
            c = comp(src, tag + '.elf')
            res['ELF'] = run(['./' + tag + '.elf'], stdin=stdin, timeout=timeout).stdout if c.returncode == 0 else None
            c = comp(src, tag + '.exe', ('--target', 'windows-x86_64'))
            if c.returncode == 0:
                e = run(['./pe_stub', tag + '.exe'], stdin=stdin, timeout=timeout)
                res['PE'] = e.stdout if e.returncode == 0 else None
            else:
                res['PE'] = None
            c = comp(src, tag + '.wasm', ('--target', 'wasm'))
            if c.returncode == 0 and NODE:
                e = run([NODE, WASM_HOST, tag + '.wasm'], stdin=stdin, timeout=timeout)
                res['WASM'] = e.stdout if e.returncode == 0 else None
            else:
                res['WASM'] = None
            return res

        # ---------- A. 四路径基础语义 ----------
        r = four_paths(BASE, 'base')
        check('A01 四路径基础 buf(16) 一致 AB / 65,66,16',
              all(v == WANT for v in r.values()) and len(r) == 4,
              repr(r))

        # 多 buf 共存 + 不同容量
        multi = '''main {
  create a(buf(8)), b(buf(24)).
  a[0] <== 72.
  b[0] <== 88.
  b[1] <== 89.
  out ==> a(buf(8)) ==> b(buf(24)) ==> next.
  out ==> len(a) ==> "," ==> len(b) ==> next.
}
'''
        r = four_paths(multi, 'multi')
        check('A02 多 buf 共存/不同容量一致',
              all(v == 'HXY\n8,24\n' for v in r.values()), repr(r))

        # 动态下标
        dyn = '''main {
  create s(buf(8)), i(int).
  i(int) <== 2.
  s[i(int)] <== 90.
  out ==> s[i(int)] ==> "," ==> len(s) ==> next.
}
'''
        r = four_paths(dyn, 'dyn')
        check('A03 动态下标写入/读取一致 (90,8)',
              all(v == '90,8\n' for v in r.values()), repr(r))

        # 与同名多类型变量混合 (P5 复合键)
        mix = '''main {
  create a(int),a(long),s(buf(8)).
  a(int) <== 7.
  a(long) <== 8.
  s[0] <== 65.
  out ==> a(int) ==> "," ==> a(long) ==> "," ==> s(buf(8)) ==> next.
}
'''
        r = four_paths(mix, 'mix')
        check('A04 buf 与 P5 同名多类型互不干扰',
              all(v == '7,8,A\n' for v in r.values()), repr(r))

        # ---------- B. 诊断 ----------
        def diag(name, src, ecode, extra=()):
            c = comp(src, name + '.elf', extra)
            return ecode in c.stderr

        check('B01 buf 缺容量 → E1083', diag('b1', 'main {\n  create s(buf).\n}\n', 'E1083'))
        check('B02 buf 容量非整数常量 → E1083', diag('b2', 'main {\n  create s(buf(3.5)).\n}\n', 'E1083'))
        check('B03 buf 容量为 0 → E1084', diag('b3', 'main {\n  create s(buf(0)).\n}\n', 'E1084'))
        check('B04 buf 容量超 4096 → E1084', diag('b4', 'main {\n  create s(buf(4097)).\n}\n', 'E1084'))
        c = comp('main {\n  create d(docx).\n}\n', 'b5.elf')
        check('B05 旧 docx 不再是类型关键字 (退化为未知名 → 默认 int, 编译通过)',
              c.returncode == 0 and
              '{"docx", TOK_DOCX}' not in open(os.path.join(ROOT, 'mazc.c'), encoding='utf-8').read(),
              c.stderr.strip()[:160])

        # ---------- C. 结构断言 ----------
        mc = open(os.path.join(ROOT, 'mazc.c'), encoding='utf-8').read()
        nh = open(os.path.join(ROOT, 'maz_native.h'), encoding='utf-8').read()
        lang = open(os.path.join(ROOT, 'docs', 'LANGUAGE.md'), encoding='utf-8').read()
        readme = open(os.path.join(ROOT, 'README.md'), encoding='utf-8').read()
        check('C01 源码与头文件无 TYPE_DOCX / TOK_DOCX',
              'TYPE_DOCX' not in mc and 'TOK_DOCX' not in mc
              and 'TYPE_DOCX' not in nh and 'TOK_DOCX' not in nh, '')
        check('C02 文档类型表/类型列表无 docx 项 (仅保留迁移说明)',
              '| `docx` |' not in lang and '`txt` `docx`' not in readme
              and '| `int` | 32 位有符号整数' in lang
              and all(any(k in l for k in ('已移除', '已废弃', '退役', '移除', '旧版', '未发布'))
                      for l in (lang + readme).splitlines() if 'docx' in l.lower()), '')
        check('C03 TYPE_BUF / TOK_BUF / buf_len 三处齐备',
              'TYPE_BUF' in mc and 'TOK_BUF' in mc and 'buf_len' in mc
              and 'TYPE_BUF' in nh and 'buf_len' in nh, '')
        check('C04 四后端都有 buf 分支',
              nh.count('vt == TYPE_BUF') >= 5 and 'nw_buf_load8' in nh
              and 'nw_buf_store8' in nh and 'nl_add_buf' in nh, '')
        check('C05 I/O 类型关键字含 TOK_BUF, io_peek_var_suffix 可用',
              'case TOK_TXT: case TOK_BOX: case TOK_BUF:' in mc, '')
        check('C06 文档写明 buf 语义与边界',
              '字符缓冲区 buf(N)' in lang and '`buf(N)` 字符缓冲区' in readme
              and 'E1083' in lang and 'E1084' in lang, '')

        # ---------- D. IR 模式边界 (如实标注, 不假装支持) ----------
        check('D01 文档标注 LLVM IR 模式不支持 buf',
              'LLVM IR 模式不支持 `buf`' in lang, '')

        print('-' * 100)
        print('结果:', '全部通过 —— buf(N) 类型四路径语义/诊断/结构有回归覆盖' if ok else '有失败项')
        return 0 if ok else 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
