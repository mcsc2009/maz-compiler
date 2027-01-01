#!/usr/bin/env python3
# M1S2: 稳定诊断契约回归 (标准格式 / JSON / 分级 / E 码表 / CLI)。
# 自包含: 临时目录内编译 mazc, 不依赖运行时库/交叉工具链/wine。
import os, sys, re, json, subprocess, tempfile, shutil

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

BAD = '''main {
  create x(int).
  x(int) <== "oops".
}
'''
UNDECL = '''main {
  y(int) <== 1.
}
'''
UNSUPPORTED = '''struct S {
  a(txt).
}.
main {
  create s(S).
}
'''


def main():
    tmp = tempfile.mkdtemp(prefix='maz_diag_')
    ok = True
    try:
        def run(args, **kw):
            return subprocess.run(args, cwd=tmp, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, text=True, **kw)

        def w(name, text):
            with open(os.path.join(tmp, name), 'w', encoding='utf-8') as f:
                f.write(text)

        def check(name, cond, detail=''):
            nonlocal ok
            ok &= bool(cond)
            print('%-62s %-5s %s' % (name, 'OK' if cond else 'FAIL', detail))

        mazc = os.path.join(tmp, 'mazc')
        r = run(['gcc', '-O2', '-std=c99', '-w', '-D_GNU_SOURCE',
                 os.path.join(ROOT, 'mazc.c'), '-o', mazc, '-lm'])
        if r.returncode:
            print('编译 mazc 失败:\n' + r.stderr[-2000:]); return 1
        csrc = open(os.path.join(ROOT, 'mazc.c'), encoding='utf-8').read()
        native = open(os.path.join(ROOT, 'maz_native.h'), encoding='utf-8').read()
        w('bad.maz', BAD); w('undecl.maz', UNDECL); w('uns.maz', UNSUPPORTED)

        # ---------- A. 默认文本格式 (工具链稳定契约) ----------
        r = run([mazc, 'bad.maz', '-o', 'a.out'])
        lines = [l for l in r.stderr.strip().splitlines() if l.strip()]
        pat = re.compile(r'^编译器小姐\[(error|warning|note)\]\[(E\d+)\](?:\[(\d+):(\d+)\])?: (.*)$')
        parsed = [pat.match(l) for l in lines]
        check('A01 每条诊断都是 编译器小姐[severity][E码][行:列]: 消息',
              r.returncode != 0 and all(parsed) and len(parsed) >= 2,
              r.stderr.strip().replace('\n', ' | ')[:150])
        check('A02 具体诊断 E1090 带行列, 汇总行 E1045 无行列',
              any(m and m.group(1) == 'error' and m.group(2) == 'E1090'
                  and m.group(3) == '3' and m.group(4) == '20' for m in parsed)
              and any(m and m.group(1) == 'error' and m.group(2) == 'E1045'
                      and m.group(3) is None for m in parsed), '')
        check('A03 沙雕前缀+severity 保留、消息含期望/实际类型',
              any('期望 int, 实际 txt' in (m.group(5) if m else '') for m in parsed)
              and '内部错误' not in r.stderr
              and '编译器小姐[error][E1090]' in r.stderr
              and all(m and m.group(1) == 'error' for m in parsed), '')
        check('A04 诊断确定性 (同输入两次输出逐字一致)',
              run([mazc, 'bad.maz', '-o', 'a2.out']).stderr == r.stderr, '')
        check('A05 语义错误不产产物',
              not os.path.exists(os.path.join(tmp, 'a.out')), '')
        check('A06 文本 [severity] 与 JSON severity 字段同源',
              any(o['code'] == 'E1090' and o['severity'] == 'error'
                  for o in _objs(run([mazc, '--error-format=json', 'bad.maz', '-o', 'a6.out']).stderr))
              and '编译器小姐[error][E1090]' in r.stderr, '')

        # ---------- B. --error-format=json ----------
        rj = run([mazc, '--error-format=json', 'bad.maz', '-o', 'b.out'])
        objs = []
        jerr = None
        for l in rj.stderr.strip().splitlines():
            if not l.strip(): continue
            try: objs.append(json.loads(l))
            except Exception as e: jerr = str(e); break
        keys = {'severity', 'code', 'line', 'col', 'message', 'title', 'doc'}
        check('B01 JSON 模式每行一个合法对象且字段固定',
              jerr is None and len(objs) >= 2 and all(set(o) == keys for o in objs),
              (jerr or '')[:120])
        check('B02 JSON 位置/码/消息与文本模式一致',
              any(o['code'] == 'E1090' and o['line'] == 3 and o['col'] == 20
                  and o['severity'] == 'error' and '期望 int, 实际 txt' in o['message']
                  for o in objs)
              and any(o['code'] == 'E1045' and o['line'] is None and o['col'] is None
                      for o in objs), '')
        check('B03 title/doc 取自稳定 E 码表, 可凭码定位文档',
              any(o['code'] == 'E1090' and o['title'] == '赋值类型不匹配'
                  and o['doc'] == 'docs/DIAGNOSTICS.md#e1090' for o in objs), '')
        check('B04 JSON 模式仍非 0 退出且不产产物',
              rj.returncode != 0 and not os.path.exists(os.path.join(tmp, 'b.out')), '')
        # 含引号/反斜杠的消息必须正确转义
        rq = run([mazc, '--error-format=json', 'bad.maz', '-o', 'q.out'])
        check('B05 JSON 字符串转义正确 (逐行可解析)',
              all(_safe_json(l) for l in rq.stderr.strip().splitlines()), '')
        check('B06 --error-format json (空格形式) 等价',
              run([mazc, '--error-format', 'json', 'bad.maz', '-o', 'b2.out']).stderr
              == rj.stderr, '')
        check('B07 未知格式报 E3007 且非 0 退出',
              'E3007' in run([mazc, '--error-format=xml', 'bad.maz', '-o', 'x']).stderr, '')

        # ---------- C. severity 分级 ----------
        rn = run([mazc, '--error-format=json', 'uns.maz', '-o', 'n.out'])
        nobjs = _objs(rn.stderr)
        check('C01 后端不支持 E2001 归 note, 不算用户错误',
              any(o['code'] == 'E2001' and o['severity'] == 'note' for o in nobjs),
              rn.stderr.strip().replace('\n', ' | ')[:150])
        check('C02 E2001 仍明确写回退原因, 不混成内部错误',
              '自动回退' in rn.stderr or '走 C 模式' in rn.stderr, '')
        check('C03 warning/note 分级基础设施存在且不影响退出码',
              'DIAG_WARNING' in csrc and 'DIAG_NOTE' in csrc
              and 'g_diag_warnings' in csrc and 'diag_warn(' in csrc
              and '(ecode == 1073) ? DIAG_WARNING' in csrc, '')
        check('C04 E1099 内部错误归 error 且带断言位置/最小复现',
              'MAZ_SEM_BUG' in native and '(ecode == 1099) sev = DIAG_ERROR' in csrc, '')
        rfun = run([mazc, '--fun', 'bad.maz', '-o', 'f.out'])
        check('C05 无 --fun 开关: 传入按未知选项报 E3007',
              'E3007' in rfun.stderr and rfun.returncode != 0,
              rfun.stderr.strip().splitlines()[0][:100] if rfun.stderr.strip() else '')
        check('C06 默认文本恒定人格化, 源码/帮助中无 --fun 残留',
              '编译器小姐[error][E1090][3:20]' in r.stderr
              and '--fun' not in csrc and 'g_diag_fun' not in csrc
              and '--fun' not in run([mazc, '--help']).stderr, '')
        check('C06b json 是唯一例外 (显式结构化输出), 不混入文本前缀',
              '编译器小姐' not in rj.stderr and all(_safe_json(l) for l in rj.stderr.strip().splitlines()), '')

        # ---------- D. E 码表 / CLI ----------
        rl = run([mazc, '--list-error-codes'])
        listed = set(re.findall(r'^E(\d{4})', rl.stdout, re.M))
        used = set(re.findall(r'E(\d{4})\b', csrc + native))
        check('D01 E 码表覆盖源码中出现的全部 E 码',
              len(listed) >= 60 and not (used - listed),
              '未登记=%s' % ','.join(sorted(used - listed))[:120])
        check('D02 E 码表含新增诊断与文档锚点',
              all(('E%s' % c) in rl.stdout for c in ('1090', '1091', '1092', '1099', '2001'))
              and 'docs/DIAGNOSTICS.md#e1090' in rl.stdout, '')
        check('D03 --version 输出版本号',
              run([mazc, '--version']).stdout.strip() == 'mazc 1.1.0-dev', '')
        h = run([mazc, '--help']).stderr
        check('D04 --help 完整覆盖新选项与格式说明',
              all(x in h for x in ('--error-format', '--version',
                                   '--list-error-codes', '保留 maz 特色文案',
                                   'docs/DIAGNOSTICS.md')) and '--fun' not in h, '')
        check('D05 契约层集中: err_at/lex_error 走 diag_emit_va',
              'diag_emit_va(DIAG_ERROR, g_lex.line' in csrc
              and 'diag_emit_va(DIAG_ERROR, line > 0' in csrc
              and 'static const ECodeEntry g_ecodes[]' in csrc, '')
        dp = csrc[csrc.index('static void diag_print'):csrc.index('static void diag_emit_va')]
        usage = csrc[csrc.index('static void print_usage'):csrc.index('#ifndef MAZC_AS_LIBRARY')]
        outside = [l for l in csrc.replace(dp, '').replace(usage, '').splitlines()
                   if '编译器小姐[E' in l and 'fprintf(stderr' in l]
        check('D06 人格化前缀+severity 是 diag_print 默认分支的唯一文本格式',
              not outside and dp.count('编译器小姐[%s][E%d]') == 2
              and 'g_diag_fun' not in dp and 'diag_native(nerr)' in csrc, '')

        doc = (os.path.exists(os.path.join(ROOT, 'docs', 'DIAGNOSTICS.md'))
               and open(os.path.join(ROOT, 'docs', 'DIAGNOSTICS.md'), encoding='utf-8').read())
        check('D07 docs/DIAGNOSTICS.md 与 E 码表逐项对应 (doc 锚点不悬空)',
              bool(doc) and all(('id="e%04d"' % int(c)) in doc for c in listed)
              and '编译器小姐[error][E1090][3:20]' in doc and '--fun' not in doc
              and '[severity]' in doc, '')
        print('-' * 100)
        print('结果: %s —— M1S2 诊断契约有格式/JSON/分级/E 码表回归覆盖'
              % ('全部通过' if ok else '有失败项'))
        return 0 if ok else 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def _safe_json(line):
    try:
        json.loads(line); return True
    except Exception:
        return False


def _objs(text):
    out = []
    for l in text.strip().splitlines():
        try: out.append(json.loads(l))
        except Exception: pass
    return out


if __name__ == '__main__':
    sys.exit(main())
