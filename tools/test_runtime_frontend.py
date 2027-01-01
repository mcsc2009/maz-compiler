#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""P1 外部运行时编排「前端语法与 AST」回归。

只验解析/诊断/结构契约; P2 运行期核心已由 tools/test_foreign_runtime.py 覆盖,
本脚本自包含但不搭 libmaz.a, 故带 --allow-runtime 的目标样例走到 C 生成层
(E2001 回退) 即视为前端验收通过, 后续工具链编译交由 P2 脚本验证。
自包含: 临时目录内编译 mazc, 不依赖外部安装的工具链或仓库外的文件。
"""
import os, sys, re, shutil, subprocess, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def main():
    tmp = tempfile.mkdtemp(prefix='maz_runtime_p1_')
    ok = True
    try:
        mazc = os.path.join(tmp, 'mazc')
        py = sys.executable
        script = os.path.join(tmp, 'dummy.py')
        with open(script, 'w') as f:
            f.write('print(1)\n')
        # 解释器路径 / 脚本路径都以临时目录绝对路径写进 maz 源码
        interp = py

        def run(args, **kw):
            return subprocess.run(args, cwd=tmp, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, text=True, **kw)

        r = run(['gcc', '-o', mazc, os.path.join(ROOT, 'mazc.c'),
                 '-std=c99', '-O2', '-w', '-D_GNU_SOURCE'])
        if r.returncode:
            print('编译 mazc 失败:\n' + r.stderr[-2000:]); return 1

        def w(name, text):
            with open(os.path.join(tmp, name), 'w', encoding='utf-8') as f:
                f.write(text)

        def compile_(src, extra=()):
            w('t.txt', src)
            return run([mazc, *extra, 't.txt', '-o', 'z.out'])

        def check(name, cond, detail=''):
            nonlocal ok
            ok &= bool(cond)
            print('%-52s %-5s %s' % (name, 'OK' if cond else 'FAIL', detail))

        def diag(name, src, ecode, extra=('--allow-runtime',)):
            r = compile_(src, extra)
            err = r.stderr
            hit = re.search(r'\[E' + str(ecode) + r'\]\[\d+:\d+\]', err)
            check(name, r.returncode != 0 and hit is not None,
                  (hit.group(0) if hit else err.strip()[:160]))

        SRC = os.path.join(ROOT, 'mazc.c')
        NAT = os.path.join(ROOT, 'maz_native.h')
        csrc = open(SRC, encoding='utf-8').read()
        natsrc = open(NAT, encoding='utf-8').read()

        # ---- 目标样例: 能解析成 AST, 诊断齐全, 停在 P2 待接入 ----
        target = '''set Python <== ("%s").
main {
  create a(int),a(long),a(double),user_in(long long).
  let Python run ("%s"){
    out ==> user_in(long long).
    in <== a(int) <== a(long) <== a(double).
  }
}
''' % (interp, script)
        r = compile_(target, ('--allow-runtime',))
        check('P1 目标样例解析成 AST (无 E1001/E1002)',
              'E1001' not in r.stderr and 'E1002' not in r.stderr
              and 'E1042' not in r.stderr and 'E1043' not in r.stderr
              and 'E1078' not in r.stderr, r.stderr.strip()[:160])
        check('P1 目标样例前端已接入生成层 (无 E1079)',
              'E1079' not in r.stderr and 'E2001' not in r.stderr, r.stderr.strip()[:160])
        # P3/P4 后默认走原生直译; C 生成层的登记仍须保留 (结构断言,
        # 临时目录不搭 C 工具链环境, 不实跑 --force-c 全链路)
        csrc_p1 = open(os.path.join(ROOT, 'mazc.c'), encoding='utf-8').read()
        check('P1 目标样例 C 生成层登记仍在',
              'c_gen_run_block' in csrc_p1 and 'STMT_RUN_BLOCK' in csrc_p1, '')

        # ---- C07/C08/C09/C10/C11/C12 ----
        diag('C07 别名未注册 E1070', '''main {
  let Ruby run ("%s"){
    out ==> x(int).
  }
}
''' % script, 1070)
        diag('C08 别名重复注册 E1070', '''set Python <== ("%s").
set Python <== ("%s").
main { }
''' % (interp, interp), 1070)
        diag('C09 解释器路径不存在 E1075', '''set Python <== ("/no/such/python3_xyz").
main { }
''', 1075)
        diag('C10 脚本路径不存在 E1075', '''set Python <== ("%s").
main {
  let Python run ("no_such_script.py"){
    in <== a(int).
  }
}
''' % interp, 1075)
        r = compile_('''set Python <== ("%s").
main {
  let Python run ("%s"){
    readfile "x.txt" <== d(txt).
    writefile "y.txt" ==> "a".
    https_get "u" <== d(txt).
  }
}
''' % (interp, script), ('--allow-runtime',))
        n11 = len(re.findall(r'\[E1076\]\[\d+:\d+\]', r.stderr))
        check('C11 块内别处用的语句 E1076 (三条)', r.returncode != 0 and n11 == 3,
              'E1076 x%d' % n11)
        r = compile_('''set Python <== ("%s").
main {
  create a(int).
  let Python run ("%s"){
    in <== z(int).
    in <== a(double).
  }
}
''' % (interp, script), ('--allow-runtime',))
        n12 = len(re.findall(r'\[E1078\]\[\d+:\d+\]', r.stderr))
        check('C12 未 create / 类型后缀不匹配 E1078 (两条)',
              r.returncode != 0 and n12 == 2, 'E1078 x%d' % n12)

        # ---- C13: 诊断体系统一 (每条 E码 + [行:列]) ----
        allerr = []
        for src, extra in [
            (target, ('--allow-runtime',)),
            (target, ('--trust-me',)),
            ('main { let Ruby run ("%s"){ out ==> x(int). } }\n' % script,
             ('--allow-runtime',)),
        ]:
            allerr.append(compile_(src, extra).stderr)
        joined = '\n'.join(allerr)
        codes = re.findall(r'\[(E\d+)\]', joined)
        # E1002/E1045 是阶段汇总行, 按既有诊断体系惯例不带 [行:列]
        summary = ('E1002', 'E1045', 'E4001')  # 阶段/工具链汇总行按惯例不带 [行:列]
        bad = [ln for ln in joined.splitlines()
               if re.match(r'^编译器小姐\[(?:error|warning|note)\]\[E', ln)
               and not any(('[' + c + ']') in ln for c in summary)
               and not re.search(r'\[E\d+\]\[\d+:\d+\]', ln)]
        check('C13 具体诊断都是 E码 + [行:列]', len(codes) > 0 and not bad,
              'codes=%s bad=%d' % (sorted(set(codes)), len(bad)))

        # ---- D01 / D03 ----
        diag('D01 未开 --allow-runtime E1077', target, 1077, ())
        diag('D03 --trust-me 不替代 E1077', target, 1077, ('--trust-me',))
        diag('D03b --trust-me + 无开关不 spawn', target, 1077,
             ('--trust-me',))

        # ---- D04: 默认关闭 (源码断言 + 不带开关实测) ----
        ci_text = ''
        for f in os.listdir(ROOT):
            if f.startswith('build') or f.endswith('.bat') or f.endswith('.yml'):
                fp = os.path.join(ROOT, f)
                if os.path.isfile(fp):
                    ci_text += open(fp, encoding='utf-8', errors='replace').read()
        check('D04 信任开关默认关闭 (CI/构建脚本不带开关)',
              re.search(r'static int g_allow_runtime = 0;', csrc) is not None
              and '--allow-runtime' not in ci_text, '')

        # ---- D05: 编译期编译挂点 (由 §9 之后的 compile_cmd 实现补全) ----
        check('D05 编译期编译挂点 compile_cmd 已实现',
              'compile_cmd' in csrc
              and 'runtime_compile_step' in csrc
              and 'g_runtime_aliases[i].compile_cmd = compile_cmd' in csrc, '')

        # ---- A12: 块内块外同一套 I/O 项解析器 (结构断言) ----
        m = re.search(r'static Stmt \*parse_run_block\([^)]*\)\s*\{(.*?)\n\}',
                      csrc, re.S)
        body = m.group(1) if m else ''
        check('A12 花括号内复用 parse_block, 无第二套项解析',
              'parse_block()' in body and 'parse_io_chain' not in body
              and 'in_foreign_block' in body, '')

        # ---- F03: 漏登记防线有效 (动态验证: 删掉一处登记后 E1059 报出) ----
        broken = csrc.replace(
            '    case STMT_SET_RUNTIME: /* 编译期别名表登记, 不发射字符串 */\n',
            '', 1)
        check('F03 测试夹具确实删掉了一处登记', broken != csrc, '')
        w('broken.c', broken)
        rb = run(['gcc', '-o', 'mazc_broken', 'broken.c', '-I', ROOT,
                  '-std=c99', '-O2', '-w', '-D_GNU_SOURCE'])
        if rb.returncode:
            check('F03 漏登记防线有效', False, '夹具编译失败: ' + rb.stderr[-200:])
        else:
            w('b.txt', target)
            rr = run(['./mazc_broken', '--allow-runtime', '--force-c',
                      'b.txt', '-o', 'b.out'])
            check('F03 漏登记时 E1059 报出', 'E1059' in rr.stderr,
                  rr.stderr.strip()[:160])

        # ---- E08: WASM 排除 spawn 功能 (负向断言) ----
        r = run([mazc, '--allow-runtime', '--target', 'wasm', 't.txt', '-o', 'z.wasm'])
        wasm_exists = os.path.exists(os.path.join(tmp, 'z.wasm'))
        check('E08 WASM 明确拒绝 spawn (M2S9 统一到 E1096 + 替代方案), 不产 .wasm',
              r.returncode != 0 and not wasm_exists
              and 'E1096' in r.stderr and '标准库能力' in r.stderr
              and '替代方案' in r.stderr, r.stderr.strip()[:160])
        nw_m = re.search(r'static int nw_stmt\([^)]*\)\s*\{(.*?)\n\}',
                         natsrc, re.S)
        nw_body = nw_m.group(1) if nw_m else ''
        rb_m = re.search(r'case STMT_RUN_BLOCK:(.*?)break;|case STMT_RUN_BLOCK:(.*?)return 1;',
                         nw_body, re.S)
        rb_txt = (rb_m.group(0) if rb_m else '')
        check('E08 WASM 不新增 import',
              '#define NW_IMPORTS 13' in natsrc
              and 'wi_call' not in rb_txt and 'nw_import' not in rb_txt,
              'NW_IMPORTS 13 (含 https_get/post), run 分支无 wi_call')

        # ---- P1 验收: 各遍历层已登记新 StmtType ----
        reg = {
            'module_prefix_symbols': ('STMT_RUN_BLOCK', csrc),
            'module_prefix_exprs_in_stmt': ('STMT_RUN_BLOCK', csrc),
            'alias_rewrite_stmt': ('STMT_RUN_BLOCK', csrc),
            'scope_check_body': ('STMT_RUN_BLOCK', csrc),
            'infer_stmt': ('STMT_RUN_BLOCK', csrc),
            'fold_stmt': ('STMT_RUN_BLOCK', csrc),
            'dce_block': ('STMT_RUN_BLOCK', csrc),
            'arena_collect_walk': ('STMT_RUN_BLOCK', csrc),
            'c_collect_strings_stmt': ('case STMT_SET_RUNTIME: /* 编译期别名表登记', csrc),
            'ir_gen_stmt': ('case STMT_SET_RUNTIME:', csrc),
            'c_gen_stmt': ('case STMT_SET_RUNTIME:', csrc),
            'nc_check_stmt_inner': ('case STMT_SET_RUNTIME:', natsrc),
            'ng_stmt': ('case STMT_SET_RUNTIME:', natsrc),
            'nw_stmt': ('case STMT_SET_RUNTIME:', natsrc),
        }
        # 逐函数体检查
        bad = []
        for fn, (needle, src) in reg.items():
            mm = re.search(r'static\s+\w[\w \*]*\b' + fn + r'\s*\([^;{]*\)\s*\{(.*?)\n\}',
                           src, re.S)
            if not mm or needle not in mm.group(1):
                bad.append(fn)
        check('P1 各遍历/生成层均登记新 StmtType', not bad, '漏: ' + ','.join(bad))

        print('-' * 78)
        print('结果:', '全部通过 —— P1 前端语法与 AST 有回归覆盖' if ok else '有失败项')
        return 0 if ok else 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
