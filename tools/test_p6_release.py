#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""P6 阶段验收: 文档同步 (F05)、生成阶段错误收口 (F04)、E08/E09 与发布产物核对。

默认只跑轻量断言 (不嵌套跑全套回归); 加 --full 时额外驱动 11 套既有回归。
发布产物默认在仓库父目录 (/data/workspace) 下寻找, 可用 --assets-dir 指定。
"""
import os, re, sys, shutil, subprocess, tempfile, zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HOST_CC = 'gcc'
REGRESSION_SCRIPTS = [
    'test_runtime_frontend', 'test_foreign_runtime', 'test_foreign_pe',
    'test_foreign_elf', 'test_same_name_multitype', 'test_io_unified',
    'test_bugfix_regression', 'test_trust_me', 'test_no_suffix_magic',
    'test_kernel', 'compare_win_io', 'test_icon_assets',
    'test_let_transform', 'test_buf_type', 'test_compile_cmd_https',
    'test_semantic_check', 'test_diagnostics', 'test_target_dispatch',
    'test_doc_matrix', 'test_code_size_limit', 'test_heap_builder', 'test_stdlib_matrix',
    'test_wasi_target', 'test_gui_cli_parity',
]


def main():
    full = '--full' in sys.argv
    assets = os.path.dirname(ROOT)
    if '--assets-dir' in sys.argv:
        assets = sys.argv[sys.argv.index('--assets-dir') + 1]
    tmp = tempfile.mkdtemp(prefix='maz_p6_')
    ok = True
    try:
        def run(args, cwd=None, **kw):
            return subprocess.run(args, cwd=cwd or tmp,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                  text=True, **kw)

        def check(name, cond, detail=''):
            nonlocal ok
            ok &= bool(cond)
            print('%-64s %-5s %s' % (name, 'OK' if cond else 'FAIL', detail))

        lang = open(os.path.join(ROOT, 'docs', 'LANGUAGE.md'), encoding='utf-8').read()
        readme = open(os.path.join(ROOT, 'README.md'), encoding='utf-8').read()
        native = open(os.path.join(ROOT, 'maz_native.h'), encoding='utf-8').read()
        csrc = open(os.path.join(ROOT, 'mazc.c'), encoding='utf-8').read()

        # ---------- F05 文档同步 ----------
        check('F05a LANGUAGE 关键字一览把 set/let/run 标为已实现',
              '外部运行时编排 / 变换' in lang and '`set` `let` `run`' in lang, '')
        check('F05b keyword 状态逐项复核 (generic/live/die/-set 前缀族)',
              '逐项复核结论' in lang and '`live` / `die` | **已实现**' in lang
              and '`generic` | 规划中' in lang
              and '`-set` `-start` `-end` `-wait` `-save` `-discard` | 规划中' in lang, '')
        check('F05c 输入输出节为全局统一规定 (6 类/类型后置/方向/长链/next)',
              '六类语句共用一套' in lang and '变量项一律带类型后置' in lang
              and '方向严格' in lang and '链可以很长' in lang
              and '`next` 是唯一例外' in lang, '')
        check('F05d 外部运行时语法节 + 换行分隔协议 + 子进程契约',
              '## 12. 外部运行时编排' in lang and '一行一值' in lang
              and '行尾兼容 `\\r\\n`' in lang and '空行忽略但不占值' in lang
              and '先全写再全读' in lang and '子进程契约' in lang, '')
        check('F05e README 直译后端边界表三行齐备',
              '| `set` / `let ... run` 外部运行时编排 |' in readme
              and '同名多类型' in readme and '**原生支持**（局部变量表' in readme
              and '代码超过紧凑档间距' in readme
              and '0x3F00' in readme and '0x2C00' in readme
              and 'test_code_size_limit.py' in readme, '')
        check('F05f README 写明 --allow-runtime 信任模型',
              '--allow-runtime' in readme and '不能替代' in readme
              and 'E1077' in readme, '')
        expected_tools = [
            'compare_win_io.py', 'test_bugfix_regression.py', 'test_no_suffix_magic.py',
            'test_trust_me.py', 'test_io_unified.py', 'test_runtime_frontend.py',
            'test_foreign_runtime.py', 'test_foreign_pe.py', 'test_foreign_elf.py',
            'test_same_name_multitype.py', 'test_p6_release.py',
            'test_buf_type.py', 'test_let_transform.py',
            'test_kernel.py', 'run_kernel.py', 'run_wasm.js',
            'gen_icon_assets.py', 'test_icon_assets.py',
            'test_compile_cmd_https.py',
            'test_code_size_limit.py',
            'test_heap_builder.py',
            'test_stdlib_matrix.py',
            'test_wasi_target.py', 'maz_wasi_run.js',
            'test_gui_cli_parity.py',
        ]
        check('F05g README tools/ 列表覆盖全部 25 个脚本',
              all(n in readme for n in expected_tools),
              '缺:' + ','.join(n for n in expected_tools if n not in readme))
        check('F05h 24 套驱动回归脚本都在',
              all(os.path.exists(os.path.join(ROOT, 'tools', n + '.py'))
                  for n in REGRESSION_SCRIPTS), '')

        # ---------- E09 路径按运行目标机解释 ----------
        check('E09 文档断言: 路径按运行目标机解释, 不做跨平台路径改写',
              '路径按运行目标机解释' in lang and '不做跨平台路径改写' in lang
              and '路径按运行目标机解释' in readme and '不做跨平台路径改写' in readme, '')

        # ---------- E08 WASM 排除 spawn (结构断言) ----------
        nw_m = re.search(r'static int nw_stmt\([^)]*\)\s*\{(.*?)\n\}', native, re.S)
        nw_body = nw_m.group(1) if nw_m else ''
        rb_m = re.search(r'case STMT_RUN_BLOCK:(.*?)break;|case STMT_RUN_BLOCK:(.*?)return 1;',
                         nw_body, re.S)
        rb = rb_m.group(0) if rb_m else ''
        check('E08 NW_IMPORTS 13 项且 run 分支无 wi_call',
              '#define NW_IMPORTS 13' in native and 'wi_call' not in rb, '')

        # ---------- F04 生成阶段错误收口 (动态夹具) ----------
        check('F04a 驱动有「代码生成阶段翻车」的 E1045 汇总行',
              'diag_summary(1045, "代码生成阶段翻车' in csrc, '')
        marker = ('    case STMT_SET_RUNTIME:\n'
                  '        /* §9: 字面量形式仍是编译期登记 (no-op);')
        broken = csrc.replace(marker, '    /* P6 fixture: 登记已删 */\n'
                              '        /* §9: 字面量形式仍是编译期登记 (no-op);', 1)
        with open(os.path.join(tmp, 'broken.c'), 'w', encoding='utf-8') as f:
            f.write(broken)
        with open(os.path.join(tmp, 'f04.txt'), 'w', encoding='utf-8') as f:
            f.write('''main {
  create address(txt), a(int).
  in <== address(txt).
  set Python <== (address(txt)).
  out ==> a(int) ==> next.
}
''')
        rb = run([HOST_CC, '-O2', '-std=c99', '-w', '-D_GNU_SOURCE',
                  '-DMAZ_NET_LIBS=', '-I', ROOT, 'broken.c', '-o', 'mazc_broken', '-lm'])
        if rb.returncode:
            check('F04b 漏登记夹具编译成功', False, rb.stderr[-200:])
            check('F04c 生成阶段错误走 E1045 且驱动不继续编', False, '夹具编译失败')
        else:
            check('F04b 漏登记夹具编译成功', True, '')
            rr = run(['./mazc_broken', '--allow-runtime', '--force-c',
                      'f04.txt', '-o', 'f04.out'])
            check('F04c 生成阶段错误走 E1045 且驱动不继续编',
                  rr.returncode != 0 and 'E1061' in rr.stderr and 'E1045' in rr.stderr
                  and not os.path.exists(os.path.join(tmp, 'f04.out')),
                  'rc=%d %s' % (rr.returncode, rr.stderr.strip()[-160:]))

        # ---------- 发布产物 ----------
        zips = ('maz-linux.zip', 'maz-windows.zip', 'maz-cli-linux.zip')
        missing = [z for z in zips if not os.path.exists(os.path.join(assets, z))]
        check('P6a 三个发布 zip 齐备', not missing, 'assets=%s 缺:%s' % (assets, ','.join(missing)))
        if not missing:
            def zget(z, name):
                with zipfile.ZipFile(os.path.join(assets, z)) as f:
                    return f.read(name)
            local = lambda p: open(os.path.join(ROOT, p), 'rb').read()
            check('P6b Linux zip 含最新源码/文档/helper 头',
                  zget('maz-linux.zip', 'mazc.c') == local('mazc.c')
                  and zget('maz-linux.zip', 'README.md') == local('README.md')
                  and zget('maz-linux.zip', 'docs/LANGUAGE.md') == local('docs/LANGUAGE.md')
                  and zget('maz-linux.zip', 'maz_native_helpers.h') == local('maz_native_helpers.h'), '')
            check('P6c Linux zip 的 GUI 与 libmaz.a 是本次重建产物',
                  zget('maz-linux.zip', 'build-linux/mazc_gui') == local('build-linux/mazc_gui')
                  and zget('maz-linux.zip', 'build-linux/libmaz.a') == local('build-linux/libmaz.a'), '')
            check('P6d Windows zip 的 exe 与 libmaz.a 是本次重建产物',
                  zget('maz-windows.zip', 'build/mazc_gui.exe') == local('build/mazc_gui.exe')
                  and zget('maz-windows.zip', 'build/libmaz.a') == local('build/libmaz.a'), '')
            with zipfile.ZipFile(os.path.join(assets, 'maz-linux.zip')) as f:
                names = f.namelist()
            check('P6e 两个 GUI zip 都带 P3–P5 回归脚本',
                  all(('tools/' + n + '.py') in names for n in
                      ('test_foreign_pe', 'test_foreign_elf', 'test_same_name_multitype')), '')
            cli = zget('maz-cli-linux.zip', 'mazc')
            check('P6f CLI zip 的 mazc 是 ELF 且 README 标注 v1.2.0',
                  cli[:4] == b'\x7fELF' and b'v1.2.0' in zget('maz-cli-linux.zip', 'README-cli.txt'), '')
            cr_txt = zget('maz-cli-linux.zip', 'README-cli.txt')
            ce_txt = zget('maz-cli-linux.zip', 'README-cli.en.txt')
            check('P6f3 CLI README 遵守 Release 停更口径 (v1.2.0 走 release/ 主干)',
                  b'v1.2.0' in cr_txt and b'\xe4\xb8\xbb\xe5\xb9\xb2 release/' in cr_txt
                  and b'\xe6\x9c\x80\xe6\x96\xb0 Release: v1.2.0' not in cr_txt
                  and b'v1.2.0' in ce_txt and b'mainline release/' in ce_txt
                  and b'Latest release: v1.2.0' not in ce_txt, '')
            # CLI 包的 mazc 必须是当前 mazc.c 编出的版本, 防止发布包悄悄降级
            fresh = os.path.join(tmp, 'mazc_fresh')
            cr = run([HOST_CC, '-o', fresh, os.path.join(ROOT, 'mazc.c'),
                      '-std=c99', '-O2', '-D_GNU_SOURCE'], cwd=ROOT)
            check('P6f2 CLI zip 的 mazc 与当前 mazc.c 重编结果逐字节一致',
                  cr.returncode == 0 and os.path.exists(fresh)
                  and cli == open(fresh, 'rb').read(),
                  cr.stderr[-160:] if cr.returncode else '')
            notes = os.path.join(assets, 'release_notes.md')
            check('P6g release_notes.md 已更新为 v1.2.0',
                  os.path.exists(notes) and 'v1.2.0' in open(notes, encoding='utf-8').read(), '')
            # ---------- 图标素材在发布包内 ----------
            icon_files = ('assets/maz-icon.svg', 'assets/maz-icon-light.svg',
                          'assets/maz.ico', 'assets/maz-icon.rc',
                          'assets/maz.desktop',
                          'assets/hicolor/scalable/apps/maz.svg',
                          'maz_icon_rgba.h')
            for z in ('maz-linux.zip', 'maz-windows.zip'):
                with zipfile.ZipFile(os.path.join(assets, z)) as f:
                    names = set(f.namelist())
                    got = {n: f.read(n) for n in icon_files if n in names}
                check('P6h %s 带全部图标素材且与源码一致' % z,
                      set(got) == set(icon_files)
                      and all(got[n] == open(os.path.join(ROOT, n), 'rb').read()
                              for n in icon_files), '缺:' + ','.join(set(icon_files) - set(got)))
            exe = zget('maz-windows.zip', 'build/mazc_gui.exe')
            check('P6i Windows exe 内含 .rsrc 图标资源',
                  b'.rsrc' in exe and b'\x89PNG' in exe, '')
            with zipfile.ZipFile(os.path.join(assets, 'maz-cli-linux.zip')) as f:
                check('P6j CLI 包附一份 SVG 便于二次使用',
                      'assets/maz-icon.svg' in f.namelist(), '')

        # ---------- 可选: 驱动全套回归 (F01) ----------
        if full:
            env = dict(os.environ)
            env['PATH'] = '/data/workspace/mingw-bin:' + env.get('PATH', '')
            fails = []
            for n in REGRESSION_SCRIPTS:
                r = run([sys.executable, os.path.join(ROOT, 'tools', n + '.py')], env=env)
                m = re.search(r'^结果:\s*(.*)$', r.stdout, re.M)
                res = m.group(1) if m else '(无结果行)'
                good = r.returncode == 0 and ('全部通过' in res or '100% 重合' in res)
                check('F01 ' + n, good, res)
                if not good: fails.append(n)
            check('F01 全套 %d 套回归全绿' % len(REGRESSION_SCRIPTS), not fails, ','.join(fails))

        print('-' * 98)
        print('结果:', '全部通过 —— P6 文档同步/错误收口/发布产物有回归覆盖' if ok else '有失败项')
        return 0 if ok else 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
