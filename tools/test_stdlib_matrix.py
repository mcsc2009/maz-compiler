#!/usr/bin/env python3
# M2S9: 标准库三态标注的跨后端一致性测试。
# 静态: g_stdlib_caps[] (经 --list-stdlib) ↔ docs/STDLIB.md(.en.md) ↔ CI 清单
#       ↔ E 码表/诊断文档, 逐项核对三态、替代方案、绑定回归。
# 动态: unsupported 项编译期 E1096 + 替代方案, 非 0 退出、不产产物、不回退 C;
#       --force-c 替代方案可用; WASM run 块专属 E1096; core 层四路径等价;
#       --error-format=json 下 E1096 结构化输出。
import os, re, sys, json, shutil, subprocess, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WORK = '/data/workspace'
NODE = shutil.which('node')
WASM_HOST = os.path.join(ROOT, 'tools', 'run_wasm.js')

CALL_BAD = '''main {
  create r(int).
  r(int) <== maz_regex_match("abc", "b").
  out ==> r(int) ==> next.
}
'''
RUN_BAD = '''set Python <== ("/usr/bin/python3").
main {
  create a(int).
  a(int) <== 7.
  let Python run ("s.py") {
    out ==> a(int) ==> next.
  }
}
'''
CORE = '''main {
  create a(int), b(int), c(int), s(txt), t(txt), arr(box).
  a(int) <== 7.
  b(int) <== 2.
  c(int) <== a(int) + b(int).
  s(txt) <== "ab".
  t(txt) <== s(txt) + "cd".
  out ==> a(int) ==> "+" ==> b(int) ==> "=" ==> c(int) ==> next.
  out ==> t(txt) ==> next.
  arr[3] <== 42.
  out ==> arr[3] ==> next.
}
'''
CORE_WANT = '7+2=9\nabcd\n42\n'


def main():
    ok = True

    def check(name, cond, detail=''):
        nonlocal ok
        ok &= bool(cond)
        print('%-76s %-5s %s' % (name, 'OK' if cond else 'FAIL', detail))

    tmp = tempfile.mkdtemp(prefix='s9_', dir=WORK)
    try:
        env = dict(os.environ)
        env['PATH'] = '/data/workspace/mingw-bin:' + env.get('PATH', '')
        env['CPATH'] = '/data/workspace/rel_include/usr/include:/data/workspace/rel_include/usr/include/x86_64-linux-gnu:' + env.get('CPATH', '')
        env['LIBRARY_PATH'] = '/data/workspace/rel_include/usr/lib/x86_64-linux-gnu:' + env.get('LIBRARY_PATH', '')

        def run(args, **kw):
            return subprocess.run(args, cwd=tmp, env=env, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, **kw)

        def w(n, t):
            open(os.path.join(tmp, n), 'w').write(t)

        mazc = os.path.join(tmp, 'mazc')
        r = run(['gcc', '-o', mazc, os.path.join(ROOT, 'mazc.c'),
                 '-std=c99', '-O2', '-D_GNU_SOURCE', '-w'])
        check('A00 从当前源码编译 mazc', r.returncode == 0, r.stderr.decode()[-160:])

        # ---------- 静态: 能力表 ↔ --list-stdlib ↔ 中英双文 ↔ CI 清单 ----------
        ls = run([mazc, '--list-stdlib'])
        rows = [l.split('\t') for l in ls.stdout.decode().strip().splitlines()[1:]]
        check('S01 --list-stdlib 可读且每行 9 列',
              ls.returncode == 0 and len(rows) >= 20
              and all(len(x) == 9 for x in rows),
              'n=%d' % len(rows))
        caps = [x for x in rows if x[1] == 'core']
        stds = [x for x in rows if x[1] == 'std']
        check('S02 core / std 两层都非空且层名只有两种',
              caps and stds and all(x[1] in ('core', 'std') for x in rows),
              'core=%d std=%d' % (len(caps), len(stds)))
        check('S03 三态词只允许 native / fallback-c / unsupported',
              all(x[2] in ('native', 'fallback-c', 'unsupported')
                  and x[3] in ('native', 'fallback-c', 'unsupported')
                  and x[4] in ('native', 'fallback-c', 'unsupported') for x in rows))
        check('S04 unsupported 项必须有替代方案且 E 码 1096',
              all((x[5] == '1096' and x[8]) or
                  ('unsupported' not in (x[2], x[3], x[4])) for x in rows),
              str([x[0] for x in rows if 'unsupported' in (x[2], x[3], x[4]) and not x[8]]))
        check('S05 fallback-c 项必须写明构造且 E 码 2001',
              all((x[5] == '2001' and x[7]) or
                  ('fallback-c' not in (x[2], x[3], x[4])) for x in rows))
        check('S06 全 native 项不占诊断码, 且绑定回归脚本',
              all((x[5] == '0' and x[6]) if 'native' in (x[2], x[3], x[4])
                  and 'unsupported' not in (x[2], x[3], x[4])
                  and 'fallback-c' not in (x[2], x[3], x[4]) else True for x in rows))
        zh = open(os.path.join(ROOT, 'docs/STDLIB.md'), encoding='utf-8').read()
        en = open(os.path.join(ROOT, 'docs/STDLIB.en.md'), encoding='utf-8').read()
        ci = open(os.path.join(ROOT, 'tools/ci_run.py'), encoding='utf-8').read()
        check('S07 中英双文 API 清单逐项覆盖 --list-stdlib',
              all(('`%s`' % x[0]) in zh and ('`%s`' % x[0]) in en for x in rows))
        check('S08 双文都写明三态 / E1096 / E2001 / 替代方案口径',
              all(k in zh for k in ('native', 'fallback-c', 'unsupported', 'E1096', 'E2001', '替代方案'))
              and all(k in en for k in ('native', 'fallback-c', 'unsupported', 'E1096', 'E2001', 'alternative')))
        check('S09 每个绑定回归都在 ci_run 清单中',
              all(("'%s'" % x[6]) in ci for x in rows),
              str(sorted(set(x[6] for x in rows if ("'%s'" % x[6]) not in ci))))
        csrc = open(os.path.join(ROOT, 'mazc.c'), encoding='utf-8').read()
        dia = open(os.path.join(ROOT, 'docs/DIAGNOSTICS.md'), encoding='utf-8').read()
        check('S10 E1096 在 E 码表 / 诊断文档 / help / 能力检查挂点',
              '{1096, "标准库/运行时能力目标不支持"}' in csrc
              and 'E1096' in dia and '--list-stdlib' in csrc
              and 'stdlib_cap_check_program(prog, kind)' in csrc)
        ecode = run([mazc, '--list-error-codes'])
        check('S11 E1096 出现在 --list-error-codes',
              b'1096' in ecode.stdout, ecode.stdout.decode()[-100:])

        # ---------- 动态: unsupported 的编译期拒绝 ----------
        w('bad.txt', CALL_BAD)
        outs = []
        for tgt, out in [('linux-x86_64', 'bad.elf'), ('windows-x86_64', 'bad.exe'),
                         ('wasm32', 'bad.wasm')]:
            r = run([mazc, '--target', tgt, 'bad.txt', '-o', out])
            e = r.stderr.decode()
            outs.append((tgt, r.returncode, e, os.path.exists(os.path.join(tmp, out))))
        check('D01 三目标都报 E1096 + 替代方案且非 0 退出',
              all(rc != 0 and 'E1096' in e and '替代方案' in e for _, rc, e, _ in outs),
              str([(t, rc, 'E1096' in e) for t, rc, e, _ in outs]))
        check('D02 不产产物、不静默回退 C',
              all(not made and '自动回退到 C 工具链模式' not in e
                  for _, _, e, made in outs))
        check('D03 诊断带 [行:列] 与 error 级',
              all(re.search(r'编译器小姐\[error\]\[E1096\]\[\d+:\d+\]', e)
                  for _, _, e, _ in outs))
        rj = run([mazc, '--error-format=json', 'bad.txt', '-o', 'bad_j.elf'])
        js = [json.loads(l) for l in rj.stderr.decode().splitlines() if l.startswith('{')]
        check('D04 --error-format=json 下 E1096 结构化输出',
              any(x.get('code') == 'E1096' and x.get('severity') == 'error'
                  and x.get('doc', '').endswith('#e1096') for x in js),
              str(js[:2]))

        # ---------- 动态: core 项直接调 C 接口名也必须明确拒绝 ----------
        w('native_api.txt', '''main {
  create r(int).
  r(int) <== maz_str_cmp("a", "b").
  out ==> r(int) ==> next.
}
''')
        rn = run([mazc, 'native_api.txt', '-o', 'native_api.elf'])
        check('D09 core 项直接调 C 接口名报 E1096 并指向语言层入口, 不回退 C',
              rn.returncode != 0 and 'E1096' in rn.stderr.decode()
              and '经语言层入口原生支持' in rn.stderr.decode()
              and '替代方案' in rn.stderr.decode()
              and '自动回退到 C 工具链模式' not in rn.stderr.decode()
              and not os.path.exists(os.path.join(tmp, 'native_api.elf')),
              rn.stderr.decode()[-200:])

        # ---------- 动态: 替代方案与 WASM run 块 ----------
        for f in ('maz_runtime.h', 'maz_runtime.c'):
            shutil.copy(os.path.join(ROOT, f), os.path.join(tmp, f))
        rc = run([mazc, '--force-c', 'bad.txt', '-o', 'bad_c'])
        if rc.returncode == 0:
            ec = run(['./bad_c'])
            check('D05 --force-c 替代方案可编译并运行 (std 层 API 未消失)',
                  ec.returncode == 0, 'out=%r' % ec.stdout[:80])
        else:
            check('D05 --force-c 替代方案可编译并运行', False, rc.stderr.decode()[-200:])
        w('run.txt', RUN_BAD)
        w('s.py', 'import sys\nsys.stdin.read()\n')
        rw = run([mazc, '--allow-runtime', '--target', 'wasm32', 'run.txt', '-o', 'run.wasm'])
        check('D06 WASM 外部运行时编排报专属 E1096 + 替代方案',
              rw.returncode != 0 and 'E1096' in rw.stderr.decode()
              and '沙箱无法 spawn 进程' in rw.stderr.decode()
              and not os.path.exists(os.path.join(tmp, 'run.wasm')),
              rw.stderr.decode()[-180:])
        re_ = run([mazc, '--allow-runtime', 'run.txt', '-o', 'run.elf'])
        check('D07 ELF 外部运行时编排不受能力表影响',
              re_.returncode == 0 and 'E1096' not in re_.stderr.decode(),
              re_.stderr.decode()[-120:])

        # ---------- 动态: core 层四路径一致性 ----------
        w('core.txt', CORE)
        got = {}
        c = run([mazc, '--force-c', 'core.txt', '-o', 'core_c'])
        if c.returncode == 0:
            e = run(['./core_c'])
            got['C'] = e.stdout if e.returncode == 0 else None
        c = run([mazc, 'core.txt', '-o', 'core.elf'])
        if c.returncode == 0:
            e = run(['./core.elf'])
            got['ELF'] = e.stdout if e.returncode == 0 else None
        c = run([mazc, '--target', 'windows-x86_64', 'core.txt', '-o', 'core.exe'])
        got['PE'] = b'ok' if c.returncode == 0 else None  # PE 头由 compare_win_io 保证
        c = run([mazc, '--target', 'wasm32', 'core.txt', '-o', 'core.wasm'])
        if c.returncode == 0 and NODE:
            e = run([NODE, WASM_HOST, 'core.wasm'])
            got['WASM'] = e.stdout if e.returncode == 0 else None
        check('D08 core 层四路径能力: C / ELF / WASM 输出逐字一致, PE 编译成功',
              got.get('C') == CORE_WANT.encode() and got.get('ELF') == CORE_WANT.encode()
              and got.get('WASM') == CORE_WANT.encode() and got.get('PE') == b'ok',
              str({k: (v[:60] if isinstance(v, bytes) else v) for k, v in got.items()}))

        print('-' * 112)
        print('结果: %s —— 标准库三态标注有回归覆盖'
              % ('全部通过' if ok else '有失败项'))
        return 0 if ok else 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
