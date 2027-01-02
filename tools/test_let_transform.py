#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""§8 let 变量变换回归: 值转换/默认四舍五入/自定义进位, 四路径语义一致。

C 回退 (--force-c) / ELF 直译 / PE 直译 (IAT 桩) / WASM (node run_wasm.js)。
括号内一律用推荐的紧凑写法 (cmp阈值); 另有一条专门核对 ( <cmp> ) 空白等价。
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
NODE = shutil.which('node')
WASM_HOST = os.path.join(ROOT, 'tools', 'run_wasm.js')

BASE = '''main {
  create x(double), y(int), d(double), a(int), b(int).
  x(double) <== 2.5.
  let x(double) ==> y(int).
  out ==> y(int) ==> next.
  x(double) <== 2.4.
  let x(double) ==> y(int).
  out ==> y(int) ==> next.
  x(double) <== -2.5.
  let x(double) ==> y(int).
  out ==> y(int) ==> next.
  a(int) <== 7.
  let a(int) ==> d(double).
  out ==> d(double) ==> next.
  let a(int) ==> b(int).
  out ==> b(int) ==> next.
}
'''
BASE_WANT = '3\n2\n-3\n7\n7\n'

RULES = '''main {
  create x(double), y(int).
  x(double) <== 2.35.
  let x(double) ==> y(int)(>0.2).
  out ==> y(int) ==> next.
  x(double) <== 2.15.
  let x(double) ==> y(int)(>0.2).
  out ==> y(int) ==> next.
  x(double) <== 2.25.
  let x(double) ==> y(int)(>0.2).
  out ==> y(int) ==> next.
  x(double) <== 2.25.
  let x(double) ==> y(int)(>=0.2).
  out ==> y(int) ==> next.
  x(double) <== 3.47.
  let x(double) ==> y(int)(>0.06).
  out ==> y(int) ==> next.
  x(double) <== 3.46.
  let x(double) ==> y(int)(>0.06).
  out ==> y(int) ==> next.
  x(double) <== 2.15.
  let x(double) ==> y(int)(<0.2).
  out ==> y(int) ==> next.
  x(double) <== 2.35.
  let x(double) ==> y(int)(<0.2).
  out ==> y(int) ==> next.
  x(double) <== 2.25.
  let x(double) ==> y(int)(<=0.2).
  out ==> y(int) ==> next.
}
'''
RULES_WANT = '3\n2\n2\n3\n4\n3\n3\n2\n3\n'


def main():
    tmp = tempfile.mkdtemp(prefix='maz_let_')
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
            print('%-68s %-5s %s' % (name, 'OK' if cond else 'FAIL', detail))

        mazc = os.path.join(tmp, 'mazc')
        r = run([HOST_CC, '-O2', '-std=c99', '-w', '-DMAZ_NET_LIBS=', '-D_GNU_SOURCE',
                 os.path.join(ROOT, 'mazc.c'), '-o', mazc, '-lm'])
        if r.returncode:
            print('编译 mazc 失败:\n' + r.stderr[-2000:]); return 1
        r = run([HOST_CC, '-c', '-O2', '-std=gnu99', '-w', '-DMAZ_ENABLE_CURL=0',
                 '-DMAZ_ENABLE_OPENSSL=0', '-I', ROOT,
                 os.path.join(ROOT, 'maz_runtime.c'), '-o', 'maz_runtime.o'])
        if r.returncode == 0:
            r = run(['ar', 'rcs', 'libmaz.a', 'maz_runtime.o'])
        check('环境: libmaz.a 就绪', r.returncode == 0, r.stderr[-160:])
        shutil.copy(os.path.join(ROOT, 'maz_runtime.h'), tmp)
        w('pe_stub.c', HARNESS)
        r = run([HOST_CC, '-O2', '-w', '-o', 'pe_stub', 'pe_stub.c'])
        check('环境: PE IAT 桩编译', r.returncode == 0, r.stderr[-160:])

        def comp(src, out, extra=()):
            w('t.txt', src)
            return run([mazc, *extra, 't.txt', '-o', out])

        def four_paths(src, tag, timeout=30):
            res = {}
            c = comp(src, tag + 'c', ('--force-c',))
            res['C'] = run(['./' + tag + 'c'], timeout=timeout).stdout if c.returncode == 0 else None
            c = comp(src, tag + '.elf')
            res['ELF'] = run(['./' + tag + '.elf'], timeout=timeout).stdout if c.returncode == 0 else None
            c = comp(src, tag + '.exe', ('--target', 'windows-x86_64'))
            if c.returncode == 0:
                e = run(['./pe_stub', tag + '.exe'], timeout=timeout)
                res['PE'] = e.stdout if e.returncode == 0 else None
            else:
                res['PE'] = None
            c = comp(src, tag + '.wasm', ('--target', 'wasm'))
            if c.returncode == 0 and NODE:
                e = run([NODE, WASM_HOST, tag + '.wasm'], timeout=timeout)
                res['WASM'] = e.stdout if e.returncode == 0 else None
            else:
                res['WASM'] = None
            return res

        # ---------- A. 四路径语义 ----------
        r = four_paths(BASE, 'base')
        check('A01 四路径默认四舍五入/整→浮/值拷贝一致',
              all(v == BASE_WANT for v in r.values()) and len(r) == 4, repr(r))
        r = four_paths(RULES, 'rules')
        check('A02 四路径自定义进位四种 cmp + 逐位数字比较一致',
              all(v == RULES_WANT for v in r.values()), repr(r))

        # 空白等价: 括号内留白只是排版, 不是语法要求
        spaced = RULES.replace('(>0.2)', '( >0.2)').replace('(>=0.2)', '( >=0.2)') \
                      .replace('(>0.06)', '( >0.06)').replace('(<0.2)', '( <0.2)') \
                      .replace('(<=0.2)', '( <=0.2)')
        r = four_paths(spaced, 'spaced')
        check('A03 ( <cmp> ) 留白写法与 (cmp) 紧凑写法等价',
              all(v == RULES_WANT for v in r.values()), repr(r))

        # 同名不同类型槽互不干扰
        mix = '''main {
  create a(int), a(double), b(int).
  a(int) <== 7.
  a(double) <== 2.5.
  let a(double) ==> b(int).
  out ==> a(int) ==> "," ==> b(int) ==> next.
}
'''
        r = four_paths(mix, 'mix')
        check('A04 与 P5 同名多类型槽互不干扰',
              all(v == '7,3\n' for v in r.values()), repr(r))

        # 浮点→浮点拷贝 (无规则, 位模式直拷)
        cp = '''main {
  create x(double), y(double).
  x(double) <== 2.5.
  let x(double) ==> y(double).
  out ==> y(double) ==> next.
}
'''
        r = four_paths(cp, 'cp')
        check('A05 浮点→浮点拷贝 (加宽/无舍入)',
              all(v == '2.5\n' for v in r.values()), repr(r))

        # ---------- B. 编译期诊断 ----------
        def diag(name, src, ecode, extra=()):
            c = comp(src, name + '.elf', extra)
            return ecode in c.stderr

        head = 'main { create x(double), y(int), a(int), d(double). '
        check('B01 N > 15 超限 → E1081',
              diag('n15', head + 'let x(double) ==> y(int)(>0.0000000000000001). }', 'E1081'))
        check('B02 目标槽未 create → E1082',
              diag('nodst', 'main { create x(double). let x(double) ==> z(int). }', 'E1082'))
        check('B03 源槽未 create → E1082',
              diag('nosrc', 'main { create y(int). let q(double) ==> y(int). }', 'E1082'))
        check('B04 阈值非 0.d/0.0d → E1085',
              diag('badthr', head + 'let x(double) ==> y(int)(>1.2). }', 'E1085'))
        check('B05 规则用在整→浮方向 → E1086',
              diag('wrongdir', head + 'let a(int) ==> d(double)(>0.2). }', 'E1086'))
        check('B06 IR 模式明确拒绝 → E1079',
              diag('ir', head + 'let x(double) ==> y(int). }', 'E1079', ('-S',)))

        # ---------- C. 运行期 E1080 (负数) ----------
        neg = '''main {
  create x(double), y(int).
  x(double) <== -1.3.
  let x(double) ==> y(int)(>0.2).
  out ==> y(int) ==> next.
}
'''
        c = comp(neg, 'negc', ('--force-c',))
        rc = run(['./negc'], timeout=30) if c.returncode == 0 else None
        check('C01 C 回退自定义进位遇负数 → E1080 诊断',
              rc is not None and 'E1080' in rc.stderr and rc.returncode != 0,
              (rc.stderr.strip()[:100] if rc else ''))
        c = comp(neg, 'neg.elf')
        rc = run(['./neg.elf'], timeout=30) if c.returncode == 0 else None
        check('C02 ELF 直译自定义进位遇负数 → E1080 诊断',
              rc is not None and 'E1080' in rc.stderr and rc.returncode != 0,
              (rc.stderr.strip()[:100] if rc else ''))
        c = comp(neg, 'neg.exe', ('--target', 'windows-x86_64'))
        rc = run(['./pe_stub', 'neg.exe'], timeout=30) if c.returncode == 0 else None
        check('C03 PE 直译自定义进位遇负数 → E1080 诊断',
              rc is not None and 'E1080' in rc.stderr,
              (rc.stderr.strip()[:100] if rc else ''))
        c = comp(neg, 'neg.wasm', ('--target', 'wasm'))
        if c.returncode == 0 and NODE:
            rc = run([NODE, WASM_HOST, 'neg.wasm'], timeout=30)
            check('C04 WASM 自定义进位遇负数 → unreachable trap',
                  rc.returncode != 0 and 'unreachable' in (rc.stderr + rc.stdout).lower(),
                  (rc.stderr.strip()[:100]))
        else:
            check('C04 WASM 自定义进位遇负数 → unreachable trap', False, '未生成/无 node')
        check('C05 默认四舍五入不受负数限制',
              all(v == BASE_WANT for v in four_paths(BASE, 'base2').values()))

        # ---------- D. 结构断言 ----------
        mc = open(os.path.join(ROOT, 'mazc.c'), encoding='utf-8').read()
        nh = open(os.path.join(ROOT, 'maz_native.h'), encoding='utf-8').read()
        hs = open(os.path.join(ROOT, 'maz_native_helpers.c'), encoding='utf-8').read()
        hh = open(os.path.join(ROOT, 'maz_native_helpers.h'), encoding='utf-8').read()
        wh = open(os.path.join(ROOT, 'maz_native_helpers_win.h'), encoding='utf-8').read()
        lang = open(os.path.join(ROOT, 'docs/LANGUAGE.md'), encoding='utf-8').read()
        check('D01 STMT_LET_TRANSFORM / parse_let_transform / union 齐备',
              'STMT_LET_TRANSFORM' in mc and 'parse_let_transform' in mc
              and 'let_transform' in mc, '')
        check('D02 四后端都有 let 变换生成分支',
              nh.count('case STMT_LET_TRANSFORM') >= 7
              and 'case STMT_LET_TRANSFORM' in mc
              and 'MH_IDX_ROUND' in nh and 'g_nw_hbase + WH_ROUND' in nh  # M2S11: helper 基址改为可变全局 (WASI 平移)
              and 'mh_round' in hs and 'LET8_NEG_DIAG' in nh, '')
        check('D03 直译 helper mh_round 两侧 blob 都登记',
              'MH_IDX_ROUND' in hh and 'MAZ_HELPER_WIN_COUNT 37' in wh
              and 'WH_ROUND' in nh, '')
        check('D04 文档写明紧凑写法与逐位数字比较',
              '(>0.2)' in lang and '(<0.2)' in lang
              and '逐位数字比较' in lang and '回落默认四舍五入' in lang, '')

        print('-' * 100)
        print('结果: ' + ('全部通过 —— let 变换/舍入策略四路径有回归覆盖' if ok else '有失败项'))
        return 0 if ok else 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
