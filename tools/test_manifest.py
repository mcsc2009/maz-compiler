#!/usr/bin/env python3
# M2S14: 项目清单 maz.toml 解析 + 模块搜索路径回归。
# 自包含: 临时目录内编译 mazc, 真跑直译产物; 覆盖清单发现/解析、
# cwd 无关性、CLI 开关、E1097/E1098 诊断契约、默认路径向后兼容。
import os, sys, re, json, shutil, subprocess, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

MAIN = '''import "util.txt" as u.
main {
  out ==> "hello" ==> next.
}
'''
TOML = '''# 项目清单
[package]
name = "demo"
version = "0.2.0"
entry = "src/main.mz"

[modules]
paths = ["lib/", "vendor"]
'''


def main():
    ok = True

    def check(name, cond, detail=''):
        nonlocal ok
        ok &= bool(cond)
        print('%-72s %-5s %s' % (name, 'OK' if cond else 'FAIL', str(detail)[:180]))

    td = tempfile.mkdtemp(prefix='maz_manifest_')
    try:
        mazc = os.path.join(td, 'mazc')
        cr = subprocess.run(['gcc', '-o', mazc, os.path.join(ROOT, 'mazc.c'),
                             '-std=c99', '-O2', '-D_GNU_SOURCE'],
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        check('A01 编译器本体可编译', cr.returncode == 0, cr.stderr[-200:])

        def run(args, cwd=None):
            return subprocess.run([mazc] + args, cwd=cwd or td,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)

        proj = os.path.join(td, 'proj')
        os.makedirs(os.path.join(proj, 'lib'))
        os.makedirs(os.path.join(proj, 'src'))
        os.makedirs(os.path.join(proj, 'vendor'))
        open(os.path.join(proj, 'maz.toml'), 'w', encoding='utf-8').write(TOML)
        open(os.path.join(proj, 'src', 'main.mz'), 'w', encoding='utf-8').write(MAIN)
        open(os.path.join(proj, 'lib', 'util.txt'), 'w', encoding='utf-8').write('create util_v(int).\n')

        # ---------- B. 发现 / 解析 / 展示 ----------
        r = run(['--show-manifest'], cwd=proj)
        check('B01 从 cwd 发现 maz.toml 并解析 package',
              r.returncode == 0 and 'name=demo version=0.2.0 entry=src/main.mz' in r.stdout,
              r.stdout.strip())
        check('B02 清单路径自动补目录分隔符 (vendor → vendor/)',
              'path[0]=./lib/' in r.stdout and 'path[1]=./vendor/' in r.stdout, '')
        check('B03 搜索路径 = 清单优先 + 默认兜底',
              'search=6 paths (manifest first, then defaults)' in r.stdout, '')
        r2 = run(['--manifest', 'maz.toml', '--show-manifest'], cwd=proj)
        check('B04 --manifest 显式指定与自动发现逐字等价 (路径规范化到 ./)',
              r2.returncode == 0 and r2.stdout == r.stdout
              and 'file=./maz.toml' in r2.stdout, r2.stdout.strip())
        r3 = run(['--no-manifest', '--show-manifest'], cwd=proj)
        check('B05 --no-manifest 关闭清单', r3.returncode == 0 and '(none)' in r3.stdout, r3.stdout.strip())
        r4 = run(['--show-manifest'], cwd=td)
        check('B06 无清单目录显示 (none) 且不报错', r4.returncode == 0 and '(none)' in r4.stdout, '')

        # ---------- C. 模块搜索真跑通 ----------
        r = run(['src/main.mz', '-o', 'out1'], cwd=proj)
        built = os.path.join(proj, 'out1')
        check('C01 清单路径命中 lib/util.txt, 编译成功',
              r.returncode == 0 and os.path.exists(built), r.stdout.strip() + r.stderr[-160:])
        if os.path.exists(built):
            p = subprocess.run([built], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            check('C02 直译产物真跑输出 hello', p.returncode == 0 and p.stdout.strip() == 'hello', p.stdout)
        r = run(['proj/src/main.mz', '-o', 'out2'], cwd=td)
        built2 = os.path.join(td, 'out2')
        check('C03 cwd 在别处时按输入文件目录向上找清单 (cwd 无关)',
              r.returncode == 0 and os.path.exists(built2), r.stdout.strip() + r.stderr[-160:])
        if os.path.exists(built2):
            p = subprocess.run([built2], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            check('C04 跨 cwd 产物同样输出 hello', p.stdout.strip() == 'hello', p.stdout)
        r = run(['--no-manifest', 'src/main.mz', '-o', 'out3'], cwd=proj)
        check('C05 --no-manifest 后模块找不到 → E1052 且非 0',
              r.returncode != 0 and 'E1052' in r.stderr
              and not os.path.exists(os.path.join(proj, 'out3')), r.stderr.strip()[:160])
        # vendor 路径确实被纳入: 把模块挪到 vendor/ 后仍可编译
        shutil.move(os.path.join(proj, 'lib', 'util.txt'), os.path.join(proj, 'vendor', 'util.txt'))
        r = run(['src/main.mz', '-o', 'out4'], cwd=proj)
        check('C06 数组第 2 项 vendor/ 也生效 (模块挪过去仍编译成功)',
              r.returncode == 0 and os.path.exists(os.path.join(proj, 'out4')),
              r.stdout.strip() + r.stderr[-160:])
        # 默认路径向后兼容: 无清单时 std/ 仍可用
        nomani = os.path.join(td, 'nom')
        os.makedirs(os.path.join(nomani, 'std'))
        open(os.path.join(nomani, 'std', 'util.txt'), 'w', encoding='utf-8').write('create util_v(int).\n')
        open(os.path.join(nomani, 'main.mz'), 'w', encoding='utf-8').write(MAIN)
        r = run(['main.mz', '-o', 'out5'], cwd=nomani)
        check('C07 无清单时默认 std/ 搜索路径不回归',
              r.returncode == 0 and os.path.exists(os.path.join(nomani, 'out5')),
              r.stdout.strip() + r.stderr[-160:])

        # ---------- D. 诊断契约 E1097 / E1098 ----------
        cases = [
            ('bad_eq.toml', '[modules]\npaths "lib/"\n', '1097', '缺 ='),
            ('bad_section.toml', '[woot]\nname = "x"\n', '1097', '未知节'),
            ('bad_key.toml', '[package]\nwoot = "x"\n', '1097', '未知键'),
            ('bad_quote.toml', '[package]\nname = demo\n', '1097', '未加引号'),
            ('bad_array.toml', '[modules]\npaths = "lib/"\n', '1097', '数组格式'),
            ('bad_comma.toml', '[modules]\npaths = ["lib/", ]\n', '1097', '尾逗号'),
            ('bad_escape.toml', '[modules]\npaths = ["../escape/"]\n', '1098', '.. 逃逸'),
            ('bad_empty.toml', '[modules]\npaths = [""]\n', '1098', '空路径'),
        ]
        for fn, body, code, label in cases:
            p = os.path.join(proj, fn)
            open(p, 'w', encoding='utf-8').write(body)
            r = run(['--manifest', fn, '--show-manifest'], cwd=proj)
            check('D01 %s → E%s + [行:列] + 非 0' % (label, code),
                  r.returncode != 0 and re.search(r'\[error\]\[E%s\]\[\d+:\d+\]' % code, r.stderr)
                  and '(none)' not in r.stdout, r.stderr.strip()[:160])
        # 未知节不连锁误报
        r = run(['--manifest', 'bad_section.toml', '--show-manifest'], cwd=proj)
        check('D02 未知节只报一次 E1097 (无连锁「先写节名」误报)',
              r.stderr.count('E1097') == 1 and '先写节名' not in r.stderr, r.stderr.strip()[:160])
        # 超上限
        many = '[modules]\npaths = [' + ', '.join('"p%d/"' % i for i in range(20)) + ']\n'
        open(os.path.join(proj, 'bad_many.toml'), 'w', encoding='utf-8').write(many)
        r = run(['--manifest', 'bad_many.toml', '--show-manifest'], cwd=proj)
        check('D03 路径超过 16 项 → E1098', 'E1098' in r.stderr and '超过' in r.stderr,
              r.stderr.strip()[:160])
        r = run(['--manifest', 'nope.toml', '--show-manifest'], cwd=proj)
        check('D04 --manifest 文件不存在 → E1098', r.returncode != 0 and 'E1098' in r.stderr, '')
        r = run(['--manifest', 'bad_escape.toml', '--error-format=json', '--show-manifest'], cwd=proj)
        lines = [l for l in r.stderr.strip().splitlines() if l.startswith('{')]
        d = json.loads(lines[0]) if lines else {}
        check('D05 JSON 诊断字段完整且 title/doc 可定位',
              d.get('severity') == 'error' and d.get('code') == 'E1098'
              and d.get('line') == 2 and d.get('col') == 1
              and d.get('title') == '项目清单路径/语义错误'
              and d.get('doc') == 'docs/DIAGNOSTICS.md#e1098', d)
        # 清单错误不许产生产物
        r = run(['--manifest', 'bad_escape.toml', 'src/main.mz', '-o', 'never'], cwd=proj)
        check('D06 清单错误非 0 退出且不产产物',
              r.returncode != 0 and not os.path.exists(os.path.join(proj, 'never')), '')

        # ---------- E. 不回归既有底线 ----------
        bad = os.path.join(proj, 'badtype.mz')
        open(bad, 'w', encoding='utf-8').write('main {\n  create x(int).\n  x(int) <== "oops".\n}\n')
        r = run([bad, '-o', 'bt'], cwd=proj)
        check('E01 有清单时语义错误仍报 E1090 且 --force-c 绕不过',
              'E1090' in r.stderr and r.returncode != 0, r.stderr.strip()[:160])
        r = run(['--force-c', bad, '-o', 'bt2'], cwd=proj)
        check('E02 --force-c 不能绕过语义错误', r.returncode != 0 and 'E1090' in r.stderr, '')
        r = run(['--target', 'linux-aarch64', 'src/main.mz'], cwd=proj)
        check('E03 有清单时 --target 仍精确拒绝 (E1094)', r.returncode != 0 and 'E1094' in r.stderr, '')
        r = run(['--version'])
        check('E04 --version 不回归', r.stdout.strip() == 'mazc 1.1.0', r.stdout.strip())
        r = run(['--help'])
        check('E05 --help 列出清单三个开关',
              all(x in r.stderr for x in ('--manifest', '--no-manifest', '--show-manifest')), '')
        csrc = open(os.path.join(ROOT, 'mazc.c'), encoding='utf-8').read()
        check('E06 GUI 长驻状态重置里含 manifest_reset',
              'manifest_reset();  /* M2S14' in csrc and 'static void manifest_rebuild_paths' in csrc, '')
        check('E07 清单代码块在 maz_cli_main 之前 (无隐式声明)',
              csrc.index('static int manifest_load_cli') < csrc.index('static int maz_cli_main'), '')
    finally:
        shutil.rmtree(td, ignore_errors=True)

    print('-' * 100)
    print('结果: %s —— M2S14 项目清单 / 模块搜索路径回归' % ('全部通过' if ok else '有失败项'))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
