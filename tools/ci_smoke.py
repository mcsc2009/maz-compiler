#!/usr/bin/env python3
# M1S4: 预编译冒烟 —— 用现成的 mazc 二进制验证「不装 gcc/clang 也能用」。
# 不编译编译器本体, 不编译运行时库; 直译产物本身就是可执行 ELF/PE/WASM。
# 用法: python3 tools/ci_smoke.py --mazc <预编译 mazc 路径>
# 覆盖 M1 三条可信底线 (S1 语义 / S2 诊断 / S3 target) + 基本构建运行。
import os, sys, re, json, subprocess, tempfile, shutil, argparse

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HELLO = '''main {
  out ==> "hello" ==> next.
}
'''
BADTYPE = '''main {
  create x(int).
  x(int) <== "oops".
}
'''


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--mazc', default=os.path.join(ROOT, 'mazc'),
                    help='预编译 mazc 路径 (来自 Release 的 maz-cli-linux.zip)')
    ap.add_argument('--summary', help='追加 Markdown 摘要 (GITHUB_STEP_SUMMARY)')
    args = ap.parse_args()

    mazc = os.path.abspath(args.mazc)
    if not os.path.exists(mazc):
        print('冒烟失败: 预编译 mazc 不存在: %s' % mazc); return 1
    tmp = tempfile.mkdtemp(prefix='maz_smoke_')
    ok = True
    try:
        def run(a, **kw):
            return subprocess.run(a, cwd=tmp, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, text=True, **kw)

        def check(name, cond, detail=''):
            nonlocal ok
            ok &= bool(cond)
            print('%-62s %-5s %s' % (name, 'OK' if cond else 'FAIL', detail))

        def w(n, t):
            with open(os.path.join(tmp, n), 'w', encoding='utf-8') as f: f.write(t)
        w('hello.maz', HELLO); w('bad.maz', BADTYPE)

        # ---------- A. 基本构建运行 (零工具链) ----------
        r = run([mazc, 'hello.maz', '-o', 'hello'])
        out = os.path.join(tmp, 'hello')
        prod = None
        if os.path.exists(out):
            prod = open(out, 'rb').read()
            os.chmod(out, 0o755)
        check('A01 预编译 mazc 直接产出可执行 ELF',
              r.returncode == 0 and prod is not None and prod[:4] == b'\x7fELF'
              and prod[18] == 62, r.stderr.strip()[:100])
        rr = run([out]) if prod else None
        check('A02 直译产物真跑出预期输出 (无 gcc/clang/libc 参与)',
              rr is not None and rr.returncode == 0 and rr.stdout.strip() == 'hello',
              (rr.stdout.strip()[:100] if rr else '无产物'))
        check('A03 --version 可用',
              run([mazc, '--version']).returncode == 0, '')

        # ---------- B. S1 语义检查底线 ----------
        if os.path.exists(os.path.join(tmp, 'b.out')):
            os.remove(os.path.join(tmp, 'b.out'))
        rb = run([mazc, 'bad.maz', '-o', 'b.out'])
        check('B01 类型不匹配报 E1090/非 0/不产产物',
              rb.returncode != 0 and '[E1090]' in rb.stderr
              and not os.path.exists(os.path.join(tmp, 'b.out')),
              rb.stderr.strip().splitlines()[0][:110] if rb.stderr.strip() else '')
        rbf = run([mazc, '--force-c', 'bad.maz', '-o', 'bf.out'])
        check('B02 --force-c 也绕不过语义错误',
              rbf.returncode != 0 and '[E1090]' in rbf.stderr
              and not os.path.exists(os.path.join(tmp, 'bf.out')), '')

        # ---------- C. S2 诊断契约 ----------
        check('C01 文本含 编译器小姐[error][E码][行:列]',
              re.search(r'编译器小姐\[error\]\[E\d+\]\[\d+:\d+\]', rb.stderr) is not None,
              rb.stderr.strip().splitlines()[0][:110] if rb.stderr.strip() else '')
        rj = run([mazc, '--error-format=json', 'bad.maz', '-o', 'j.out'])
        objs = []
        for l in rj.stderr.strip().splitlines():
            try: objs.append(json.loads(l))
            except Exception: pass
        check('C02 JSON 逐行可解析且字段固定/位置准确',
              len(objs) >= 2
              and all(set(o) == {'severity', 'code', 'line', 'col', 'message', 'title', 'doc'}
                      for o in objs)
              and any(o['code'] == 'E1090' and o['severity'] == 'error'
                      and o['line'] == 3 and o['col'] == 20 for o in objs), '')
        check('C03 无 --fun 开关 (沙雕文案恒定, 非开关切换)',
              run([mazc, '--fun', 'bad.maz', '-o', 'f.out']).returncode != 0
              and '--fun' not in run([mazc, '--help']).stderr, '')

        # ---------- D. S3 target 分派 ----------
        for t in ('linux-aarch64', 'riscv64', 'macos'):
            p = os.path.join(tmp, 't.out')
            if os.path.exists(p): os.remove(p)
            rt = run([mazc, '--target', t, 'hello.maz', '-o', 't.out'])
            check('D01 %s 报 E1094/无产物, 不假成功' % t,
                  rt.returncode != 0 and '[E1094]' in rt.stderr
                  and not os.path.exists(p), '')
        rw = run([mazc, '--target', 'wasm', 'hello.maz', '-o', 'h.wasm'])
        wd = (open(os.path.join(tmp, 'h.wasm'), 'rb').read()
              if os.path.exists(os.path.join(tmp, 'h.wasm')) else b'')
        check('D02 --target wasm 产出真 WASM 头',
              rw.returncode == 0 and wd[:8] == b'\0asm\x01\0\0\0', '')
        rp = run([mazc, '--target', 'windows-x86_64', 'hello.maz', '-o', 'h.exe'])
        pd = (open(os.path.join(tmp, 'h.exe'), 'rb').read()
              if os.path.exists(os.path.join(tmp, 'h.exe')) else b'')
        pe_ok = False
        if len(pd) >= 64 and pd[:2] == b'MZ':
            off = int.from_bytes(pd[0x3c:0x40], 'little')
            pe_ok = (off + 8 <= len(pd) and pd[off:off+4] == b'PE\0\0'
                     and int.from_bytes(pd[off+4:off+6], 'little') == 0x8664)
        check('D03 --target windows-x86_64 产出 PE32+ (Machine=0x8664)',
              rp.returncode == 0 and pe_ok, '')
        rc = run([mazc, '--target', 'wasm', 'hello.maz', '-o', 'c.exe'])
        check('D04 target 与后缀冲突报 E1094',
              rc.returncode != 0 and '[E1094]' in rc.stderr
              and not os.path.exists(os.path.join(tmp, 'c.exe')), '')

        # ---------- E. 环境 SKIP 显式声明 (不混在全部通过里) ----------
        node = shutil.which('node')
        if not node:
            print('SKIP: WASM 宿主动态运行 (环境无 node, 头字段断言 D02 已覆盖)')
        else:
            runner = os.path.join(ROOT, 'tools', 'run_wasm.js')
            rnw = run([node, runner, os.path.join(tmp, 'h.wasm')]) if os.path.exists(runner) else None
            if rnw is None:
                print('SKIP: WASM 宿主动态运行 (缺 tools/run_wasm.js)')
            else:
                check('E01 WASM 宿主真跑输出一致',
                      rnw.returncode == 0 and rnw.stdout.strip() == 'hello',
                      rnw.stdout.strip()[:100])

        if args.summary:
            with open(args.summary, 'a', encoding='utf-8') as f:
                f.write('\n## maz 预编译冒烟\n\n')
                f.write('结果: **%s** (mazc=%s, 零 gcc/clang 参与构建)\n'
                        % ('通过' if ok else '失败', os.path.basename(mazc)))
                f.write('覆盖 S1 语义 / S2 诊断契约 / S3 target 头字段 + 基本构建运行。\n')
        print('-' * 100)
        print('结果: %s —— 预编译冒烟 (S1/S2/S3 三项底线 + 零工具链构建运行)'
              % ('全部通过' if ok else '有失败项'))
        return 0 if ok else 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
