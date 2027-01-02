#!/usr/bin/env python3
# M1S4: CI 统一回归 runner。
# 逐个运行回归脚本, 收集 SKIP 明细并显式汇总 —— SKIP 不许混在「全部通过」里。
# 用法:
#   python3 tools/ci_run.py --full              # 全套 (CI 主 job)
#   python3 tools/ci_run.py --only a,b,c        # 指定子集 (本地等价跑)
#   python3 tools/ci_run.py --list              # 列出清单
#   python3 tools/ci_run.py --full --report ci_report.json
# 退出码: 任一 FAIL → 1; critical 项被 SKIP/缺失 → 1; 其余 SKIP 只显式报告, 不失败。
import os, sys, re, json, time, argparse, subprocess

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# 全套回归清单 (与 README §11 表格 + S1/S2/S3 新增三套对齐)
TESTS = [
    'test_io_unified.py', 'test_runtime_frontend.py', 'test_foreign_runtime.py',
    'test_foreign_pe.py', 'test_foreign_elf.py', 'test_same_name_multitype.py',
    'test_buf_type.py', 'test_let_transform.py', 'test_p6_release.py',
    'test_bugfix_regression.py', 'test_trust_me.py', 'test_no_suffix_magic.py',
    'test_kernel.py', 'compare_win_io.py', 'test_icon_assets.py',
    'test_compile_cmd_https.py',
    # M1 新增: S1 语义 / S2 诊断契约 / S3 target 头字段 —— CI 必须覆盖前三项
    'test_semantic_check.py', 'test_diagnostics.py', 'test_target_dispatch.py',
    'test_doc_matrix.py',
    'test_code_size_limit.py',  # M2S7 代码规模分档
    'test_heap_builder.py',  # M2S8 堆复用与字符串 builder
    'test_stdlib_matrix.py',  # M2S9 标准库三态标注与跨后端一致性
    'test_wasi_target.py',  # M2S11 标准 WASI 目标 / ABI 版本 / 运行器
    'test_gui_cli_parity.py',  # M2S12 GUI/CLI 同一驱动、同选项同结果
    'test_clang_build.py',  # M2S12 bugfix: clang 构建编译器本体 / 无隐式声明护栏
    'test_manifest.py',  # M2S14 项目清单解析 / 模块搜索路径
    'test_project_build.py',  # M2S15 单命令 build / 离线锁 / 多模块示例
]
# 不允许 SKIP 的关键项: M1 的三条可信底线 (S1/S2/S3)
CRITICAL = {'test_semantic_check.py', 'test_diagnostics.py', 'test_target_dispatch.py'}

# 识别各脚本的 SKIP 声明: "SKIP: 原因" / "xxx SKIP   缺 node" 之类
SKIP_LINE = re.compile(r'(?:^SKIP:\s*(.+)$)|(?:^\s*\S.*?\sSKIP\s+(.+)$)', re.M)


def collect_skips(text):
    out = []
    for m in SKIP_LINE.finditer(text):
        s = (m.group(1) or m.group(2) or '').strip()
        if len(s) >= 2 and s[0] == '(' and s[-1] == ')':
            s = s[1:-1].strip()
        if s and s not in out:
            out.append(s)
    return out


def run_one(name, timeout=900):
    path = os.path.join(ROOT, 'tools', name)
    if not os.path.exists(path):
        return dict(name=name, status='MISSING', rc=-1, seconds=0.0,
                    skips=['脚本不存在'], tail='')
    t0 = time.time()
    try:
        r = subprocess.run([sys.executable, path], cwd=ROOT,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           text=True, timeout=timeout, errors='replace')
        out, rc = r.stdout, r.returncode
        status = 'PASS' if rc == 0 else 'FAIL'
    except subprocess.TimeoutExpired as e:
        out, rc = (e.stdout or b'').decode('utf-8', 'replace') if isinstance(e.stdout, bytes) else (e.stdout or ''), -1
        status = 'FAIL'
    seconds = time.time() - t0
    skips = collect_skips(out)
    if skips and status == 'PASS':
        status = 'PASS_WITH_SKIP'
    tail = '\n'.join(out.strip().splitlines()[-12:])
    return dict(name=name, status=status, rc=rc, seconds=round(seconds, 1),
                skips=skips, tail=tail)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--full', action='store_true', help='跑全套清单 (默认行为)')
    ap.add_argument('--only', help='逗号分隔的脚本名子集')
    ap.add_argument('--list', action='store_true')
    ap.add_argument('--self-check', action='store_true',
                    help='CI 配置元断言 (纯 Python, Windows 矩阵用)')
    ap.add_argument('--report', help='写 JSON 报告路径')
    ap.add_argument('--summary', help='追加 Markdown 摘要到该文件 (GITHUB_STEP_SUMMARY)')
    ap.add_argument('--timeout', type=int, default=900)
    args = ap.parse_args()

    if args.list:
        for n in TESTS:
            print(('* ' if n in CRITICAL else '  ') + n)
        return 0

    if args.self_check:
        checks = []
        def ck(name, cond, detail=''):
            checks.append((name, bool(cond), detail))
            print('%-58s %-5s %s' % (name, 'OK' if cond else 'FAIL', detail))
        wf = os.path.join(ROOT, '.github', 'workflows', 'ci.yml')
        wfs = open(wf, encoding='utf-8').read() if os.path.exists(wf) else ''
        missing = [n for n in TESTS if not os.path.exists(os.path.join(ROOT, 'tools', n))]
        ck('CI 清单内每个脚本都存在', not missing, ', '.join(missing))
        ck('S1/S2/S3 三项都在清单且标为 critical',
           CRITICAL <= set(TESTS), ', '.join(sorted(CRITICAL - set(TESTS))))
        ck('workflow 触发 push / PR / 手动',
           all(x in wfs for x in ('push:', 'pull_request:', 'workflow_dispatch:')))
        ck('Linux 必跑全套回归 (--full)', '--full' in wfs and 'ci_run.py' in wfs)
        ck('预编译冒烟 job 引用 ci_smoke.py 且下载 Release 资产',
           'ci_smoke.py' in wfs and 'maz-cli-linux.zip' in wfs
           and 'gh release download' in wfs)
        ck('SKIP 显式汇总: --summary 写 $GITHUB_STEP_SUMMARY',
           '--summary' in wfs and 'GITHUB_STEP_SUMMARY' in wfs)
        ck('WASM / Windows 矩阵 job 存在',
           'wasm:' in wfs and 'windows:' in wfs)
        ck('clang 构建护栏在清单且 workflow 显式装 clang',
           'test_clang_build.py' in TESTS and 'clang' in wfs)
        ck('runner 收集 SKIP 且 critical 不许 SKIP',
           'def collect_skips' in open(os.path.abspath(__file__), encoding='utf-8').read()
           and 'crit_bad' in open(os.path.abspath(__file__), encoding='utf-8').read())
        print('-' * 100)
        print('结果: %s —— CI 配置元断言' % ('全部通过' if all(c[1] for c in checks) else '有失败项'))
        return 0 if all(c[1] for c in checks) else 1

    names = TESTS
    if args.only:
        want = [x.strip() for x in args.only.split(',') if x.strip()]
        bad = [x for x in want if x not in TESTS]
        if bad:
            print('未知脚本:', ', '.join(bad)); return 1
        names = [n for n in TESTS if n in want]

    results = [run_one(n, args.timeout) for n in names]
    npass = sum(r['status'] == 'PASS' for r in results)
    nskip = sum(r['status'] == 'PASS_WITH_SKIP' for r in results)
    nfail = sum(r['status'] in ('FAIL', 'MISSING') for r in results)
    all_skips = [(r['name'], s) for r in results for s in r['skips']]

    print('=' * 100)
    print('CI 回归汇总: %d 项 —— PASS %d / PASS_WITH_SKIP %d / FAIL %d'
          % (len(results), npass, nskip, nfail))
    for r in results:
        print('  %-34s %-15s %6.1fs%s'
              % (r['name'], r['status'], r['seconds'],
                 ('  SKIP: ' + '; '.join(r['skips'])) if r['skips'] else ''))
    if all_skips:
        print('-' * 100)
        print('显式 SKIP 清单 (%d 条, 环境缺工具时允许, 但不算「全部通过」):' % len(all_skips))
        for name, s in all_skips:
            print('  - [%s] %s' % (name, s))
    if nfail:
        print('-' * 100)
        for r in results:
            if r['status'] in ('FAIL', 'MISSING'):
                print('FAIL 明细 [%s] rc=%d:\n%s' % (r['name'], r['rc'], r['tail'][-1500:]))
    # 关键项不许 SKIP/缺失: 否则等于 S1–S3 断言没跑
    crit_bad = [r['name'] for r in results
                if r['name'] in CRITICAL and r['status'] != 'PASS']

    if args.report:
        with open(args.report, 'w', encoding='utf-8') as f:
            json.dump(dict(total=len(results), passed=npass, passed_with_skip=nskip,
                           failed=nfail, skips=all_skips, critical_bad=crit_bad,
                           results=results), f, ensure_ascii=False, indent=2)
    if args.summary:
        with open(args.summary, 'a', encoding='utf-8') as f:
            f.write('\n## maz CI 回归汇总\n\n')
            f.write('| 项 | 值 |\n|---|---|\n')
            f.write('| PASS | %d |\n| PASS_WITH_SKIP | %d |\n| FAIL | %d |\n'
                    % (npass, nskip, nfail))
            if all_skips:
                f.write('\n### 显式 SKIP 清单\n\n')
                for name, s in all_skips:
                    f.write('- `[%s]` %s\n' % (name, s))
            if crit_bad:
                f.write('\n### 关键项未通过 (S1–S3 不允许 SKIP)\n\n')
                for n in crit_bad: f.write('- %s\n' % n)
            f.write('\n')

    bad = nfail > 0 or bool(crit_bad)
    print('=' * 100)
    if bad:
        print('结果: 失败 (关键项未通过: %s)' % (', '.join(crit_bad) or '无'))
    elif nskip:
        print('结果: 通过, 但有 %d 项显式 SKIP (如上, 未混入「全部通过」)' % nskip)
    else:
        print('结果: 全部通过 (0 SKIP)')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
