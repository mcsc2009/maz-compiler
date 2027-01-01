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
CORE10 = '''main {
  create arr(box), s(txt), t(txt), total(int), idx(int), miss(int).
  arr.push(3).
  arr.push(5).
  arr.push(7).
  s(txt) <== "hello maz world".
  t(txt) <== "maz".
  total(int) <== arr.sum().
  out ==> total(int) ==> next.
  arr.reverse().
  out ==> arr[0] ==> "," ==> arr[1] ==> "," ==> arr[2] ==> next.
  idx(int) <== s.find(t).
  out ==> idx(int) ==> next.
  miss(int) <== s.find("zz").
  out ==> miss(int) ==> next.
}
'''
CORE10_WANT = '15\n7,5,3\n6\n-1\n'
# S11 护栏: 第一个登记的字符串常量同时做 haystack 与 needle。
# 哨兵缺失时它的 WASM 指针为 0, helper 判空会误判 → -1; 有哨兵则应为 0。
SENTINEL = '''main {
  create s(txt), i(int).
  s(txt) <== "abc".
  i(int) <== s.find("abc").
  out ==> i(int) ==> next.
}
'''
SENTINEL_WANT = '0\n'


def wasm_sections(blob):
    """极简 WASM section 解析: 返回 {id: bytes} (跳过 LEB128 长度)。"""
    p = 8
    out = {}
    def uleb(q):
        v, sh = 0, 0
        while True:
            b = blob[q]; q += 1
            v |= (b & 127) << sh
            if not b & 128:
                return v, q
            sh += 7
    while p < len(blob):
        sid = blob[p]; p += 1
        sz, p = uleb(p)
        out[sid] = blob[p:p + sz]
        p += sz
    return out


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

        # ---------- 动态: S10 三个 core 扩展方法的四路径一致性 ----------
        w('core10.txt', CORE10)
        g10 = {}
        c = run([mazc, '--force-c', 'core10.txt', '-o', 'c10'])
        if c.returncode == 0:
            e = run(['./c10'])
            g10['C'] = e.stdout if e.returncode == 0 else None
        c = run([mazc, 'core10.txt', '-o', 'c10.elf'])
        if c.returncode == 0:
            e = run(['./c10.elf'])
            g10['ELF'] = e.stdout if e.returncode == 0 else None
        c = run([mazc, '--target', 'windows-x86_64', 'core10.txt', '-o', 'c10.exe'])
        g10['PE'] = b'ok' if c.returncode == 0 else None
        c = run([mazc, '--target', 'wasm32', 'core10.txt', '-o', 'c10.wasm'])
        if c.returncode == 0 and NODE:
            e = run([NODE, WASM_HOST, 'c10.wasm'])
            g10['WASM'] = e.stdout if e.returncode == 0 else None
        check('D10 S10 方法 sum/reverse/find: C/ELF/WASM 输出逐字一致, PE 编译成功',
              all(g10.get(k) == CORE10_WANT.encode() for k in ('C', 'ELF', 'WASM'))
              and g10.get('PE') == b'ok',
              str({k: (v[:60] if isinstance(v, bytes) else v) for k, v in g10.items()}))
        # 静态: 新 helper 索引契约 (前 34 项不动, 末尾追加 3 项)
        hh = open(os.path.join(ROOT, 'maz_native_helpers.h'), encoding='utf-8').read()
        wh = open(os.path.join(ROOT, 'maz_native_helpers_win.h'), encoding='utf-8').read()
        check('S12 两份 blob 扩到 37 项且新 helper 索引 34/35/36',
              'MH_COUNT = 37' in hh and 'MAZ_HELPER_WIN_COUNT 37' in wh
              and 'MH_IDX_BOX_SUM = 34' in hh and 'MH_IDX_BOX_REVERSE = 35' in hh
              and 'MH_IDX_STR_FIND = 36' in hh)
        check('S13 能力表三项 S10 能力均为三目标 native 且绑定本套件',
              all(any(x[0] == n and x[1] == 'core'
                      and x[2] == x[3] == x[4] == 'native'
                      and x[6] == 'test_stdlib_matrix.py' for x in rows)
                  for n in ('maz_box_sum', 'maz_box_reverse', 'maz_str_find')))

        # ---------- S11: 统一空指针契约 (哨兵字节) ----------
        nh = open(os.path.join(ROOT, 'maz_native.h'), encoding='utf-8').read()
        hc = open(os.path.join(ROOT, 'maz_native_helpers.c'), encoding='utf-8').read()
        check('S14 源码契约: WASM 数据区从 1 起且写哨兵, helper 编写约束成文',
              'w.data_len = 1;' in nh
              and 'ncb_put8(&sec,0); /* 地址 0 的哨兵字节' in nh
              and 'ptr==0 在三目标一律表示' in hc
              and 'ptr==0 是合法常量指针' not in nh,
              '旧 WASM 特例文案已清除')
        check('S15 WH_STR_FIND 恢复与 mh_str_find 同构的 ptr==0 判空 (无后端特例)',
              '/* 与 mh_str_find 同构' in nh
              and 'wi_get(&b, 0); REP(0x50); REP(0x72);' in nh
              and 'wi_get(&b, 2); REP(0x50); REP(0x72);' in nh)
        # S11 附: WASM 比较 opcode 的注释口径 (s/u 别写含糊缩写)
        cmpseg = nh[nh.index('case WH_STR_CMP:'):nh.index('case WH_STR_AT:')] \
            if 'case WH_STR_CMP:' in nh and 'case WH_STR_AT:' in nh else ''
        check('S17 WH_STR_CMP 比较 opcode 注释与实际符号性一致, 无含糊 "(u)" 缩写',
              all(x in cmpseg for x in (
                  '0x53 i64.lt_s', '0x55 i64.gt_s',
                  '0x54 i64.lt_u', '0x56 i64.gt_u',
                  '/* i64.lt_s: alen < blen */', '/* i64.gt_s: alen > blen */',
                  '/* i64.lt_u: ca < cb */', '/* i64.gt_u: ca > cb */'))
              and 'ca < cb (u)' not in cmpseg and 'ca > cb (u)' not in cmpseg,
              's 版用于长度/计数, u 版用于 load8_u 字节值')
        w('sent.txt', SENTINEL)
        c = run([mazc, '--target', 'wasm32', 'sent.txt', '-o', 'sent.wasm'])
        secs = wasm_sections(open(os.path.join(tmp, 'sent.wasm'), 'rb').read()) \
            if c.returncode == 0 else {}
        ds = secs.get(11, b'')
        # data section: count(1), flag(0), i32.const 0, end, len, body
        dlen = ds[5] if len(ds) > 6 else 0
        body = ds[6:6 + dlen] if len(ds) >= 6 + dlen else b''
        gs = secs.get(6, b'')
        heap0 = None
        if gs and gs[0] == 4:
            # 首个 global: 0x7F 0x01 0x41 <sleb> 0x0B
            q = 1 + 3
            if gs[1] == 0x7f and gs[2] == 1 and gs[3] == 0x41:
                heap0 = gs[4]  # 本用例初值 < 64, 单字节有符号 LEB
        check('S16 产物结构: data 段首字节为 0 哨兵, 常量从 1 起, 堆起点在常量区之后',
              body.startswith(b'\x00') and dlen >= 4 and body[1:] == b'abc'
              and heap0 is not None and heap0 > dlen,
              'data=%r heap0=%s' % (body, heap0))
        gs10 = {}
        c = run([mazc, '--force-c', 'sent.txt', '-o', 'sent_c'])
        if c.returncode == 0:
            e = run(['./sent_c'])
            gs10['C'] = e.stdout if e.returncode == 0 else None
        c = run([mazc, 'sent.txt', '-o', 'sent.elf'])
        if c.returncode == 0:
            e = run(['./sent.elf'])
            gs10['ELF'] = e.stdout if e.returncode == 0 else None
        c = run([mazc, '--target', 'wasm32', 'sent.txt', '-o', 'sent2.wasm'])
        if c.returncode == 0 and NODE:
            e = run([NODE, WASM_HOST, 'sent2.wasm'])
            gs10['WASM'] = e.stdout if e.returncode == 0 else None
        check('D11 首个字符串常量的 find: C/ELF/WASM 一致返回 0 (哨兵回归护栏)',
              all(gs10.get(k) == SENTINEL_WANT.encode() for k in ('C', 'ELF', 'WASM')),
              str({k: (v[:40] if isinstance(v, bytes) else v) for k, v in gs10.items()}))

        print('-' * 112)
        print('结果: %s —— 标准库三态标注有回归覆盖'
              % ('全部通过' if ok else '有失败项'))
        return 0 if ok else 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
