#!/usr/bin/env python3
# M2S15: 单命令 build + 离线可复现锁 + 多模块示例项目回归。
# 自包含: 临时目录内编译 mazc 与 GUI 库 harness, 真跑直译产物;
# 覆盖 build 子命令、maz.lock 生成/校验/刷新、跨目录复现、GUI/CLI 同源。
import os, sys, re, shutil, subprocess, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXPECTED = 'demo\n6\n6\n'
HARNESS = r'''
#include <stdio.h>
#include <string.h>
extern int mazc_gui_run_cli(int argc, const char *const *argv);
extern const char *mazc_gui_get_output(void);
int main(int argc, char **argv) {
    const char *a[16]; int n = 0;
    a[n++] = "mazc";
    for (int i = 1; i < argc && n < 15; i++) a[n++] = argv[i];
    a[n] = NULL;
    int rc = mazc_gui_run_cli(n, a);
    const char *o = mazc_gui_get_output();
    if (o) fputs(o, stdout);
    printf("GUI_RC=%d\n", rc);
    return 0;
}
'''


def main():
    ok = True

    def check(name, cond, detail=''):
        nonlocal ok
        ok &= bool(cond)
        print('%-74s %-5s %s' % (name, 'OK' if cond else 'FAIL', str(detail)[:200]))

    td = tempfile.mkdtemp(prefix='maz_build_')
    try:
        mazc = os.path.join(td, 'mazc')
        cr = subprocess.run(['gcc', '-o', mazc, os.path.join(ROOT, 'mazc.c'),
                             '-std=c99', '-O2', '-D_GNU_SOURCE'],
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        check('A01 编译器本体可编译', cr.returncode == 0, cr.stderr[-200:])

        def run(args, cwd=None):
            return subprocess.run([mazc] + args, cwd=cwd or td,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)

        # 复制示例项目到临时目录 (不污染仓库)
        proj = os.path.join(td, 'proj')
        shutil.copytree(os.path.join(ROOT, 'examples', 'demo-project'), proj)
        for stale in ('maz.lock', os.path.join('bin', 'demo')):
            p = os.path.join(proj, stale)
            if os.path.exists(p): os.remove(p)

        # ---------- A. 示例项目结构 ----------
        mods = [n for n in ('lib/math.txt', 'lib/format.txt', 'lib/strings.txt',
                            'vendor/thirdparty/greeting.txt')
                if os.path.exists(os.path.join(proj, n))]
        check('A02 示例项目含 4 个模块 (3–5 个的要求)', len(mods) == 4, mods)
        toml = open(os.path.join(proj, 'maz.toml'), encoding='utf-8').read()
        check('A03 清单含 [package]/[modules]/[build] 三节',
              all(x in toml for x in ('[package]', '[modules]', '[build]')), '')
        r = run(['--show-manifest'], cwd=proj)
        check('A04 show-manifest 打印 build 口径',
              'build: out=bin/demo target=linux-x86_64 opt=2' in r.stdout, r.stdout.strip())

        # ---------- B. 单命令 build ----------
        r = run(['build'], cwd=proj)
        out = os.path.join(proj, 'bin', 'demo')
        check('B01 mazc build 编译成功', r.returncode == 0 and os.path.exists(out),
              r.stdout.strip() + r.stderr[-160:])
        if os.path.exists(out):
            p = subprocess.run([out], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            check('B02 直译产物真跑输出 demo/6/6', p.returncode == 0 and p.stdout == EXPECTED,
                  repr(p.stdout))
        check('B03 build 不依赖外部 C 工具链 (默认直译后端)',
              'Linux ELF 直译后端' in r.stdout and 'gcc' not in r.stderr.lower(), '')
        r2 = run(['build'], cwd=proj)
        check('B04 二次 build 幂等', r2.returncode == 0 and os.path.exists(out), '')

        # ---------- C. 锁文件 ----------
        lockp = os.path.join(proj, 'maz.lock')
        lock = open(lockp, encoding='utf-8').read() if os.path.exists(lockp) else ''
        check('C01 锁文件生成且头信息完整',
              all(x in lock for x in ('maz-lock 1', 'compiler 1.1.0', 'manifest maz.toml',
                                     'entry src/main.mz', 'target linux-x86_64', 'opt 2')),
              lock.splitlines()[:6])
        rows = re.findall(r'^file (\S+) (\d+) ([0-9a-f]{16})$', lock, re.M)
        check('C02 锁登记 6 个文件 (清单 + 入口 + 4 模块)', len(rows) == 6, rows)
        check('C03 锁路径相对清单目录、与 cwd 无关',
              all(not p.startswith('./') and not p.startswith('/') for p, _, _ in rows)
              and set(p for p, _, _ in rows) == {
                  'maz.toml', 'src/main.mz', 'lib/math.txt', 'lib/format.txt',
                  'lib/strings.txt', 'vendor/thirdparty/greeting.txt'}, '')
        import hashlib
        def fnv(data):
            h = 1469598103934665603
            for b in data:
                h ^= b; h = (h * 1099511628211) & 0xFFFFFFFFFFFFFFFF
            return '%016x' % h
        good = True
        for p, sz, hh in rows:
            d = open(os.path.join(proj, p), 'rb').read()
            good &= (len(d) == int(sz) and fnv(d) == hh)
        check('C04 锁的 size 与 FNV-1a 64 哈希逐项与实际文件一致', good, '')
        csrc = open(os.path.join(ROOT, 'mazc.c'), encoding='utf-8').read()
        build_part = csrc[csrc.index('M2S15: 单命令 build'):]
        check('C05 锁实现只读本地文件, 不联网/不下载依赖',
              not any(x in build_part for x in ('curl', 'socket(', 'https://', 'urllib', 'WSAStartup')), '')
        check('C06 build 走同一个 maz_cli_main (S12 同源驱动)',
              'int rc = maz_cli_main(n, nargv);' in build_part
              and 'maz_cli_reset_state();' in build_part, '')

        # ---------- D. 锁校验有牙齿 ----------
        r = run(['build', '--locked'], cwd=proj)
        check('D01 --locked 在一致状态下通过', r.returncode == 0, r.stderr[-160:])
        mathp = os.path.join(proj, 'lib', 'math.txt')
        orig = open(mathp, 'rb').read()
        open(mathp, 'ab').write(b'\n')
        r = run(['build', '--locked'], cwd=proj)
        check('D02 模块内容改了 → E1098 + 非 0',
              r.returncode != 0 and 'E1098' in r.stderr and 'lib/math.txt' in r.stderr,
              r.stderr.strip()[:160])
        r = run(['build'], cwd=proj)
        check('D03 默认 build 同样拒绝脏锁 (不许静默换源)',
              r.returncode != 0 and 'E1098' in r.stderr, r.stderr.strip()[:160])
        r = run(['build', '--update-lock'], cwd=proj)
        check('D04 --update-lock 刷新后恢复',
              r.returncode == 0 and run(['build', '--locked'], cwd=proj).returncode == 0, '')
        newlock = open(lockp, encoding='utf-8').read()
        check('D05 刷新后锁哈希确实变了', newlock != lock, '')
        # 锁条目数变化 (模拟新增模块被删登记)
        tampered = '\n'.join(l for l in newlock.splitlines()
                             if not l.startswith('file vendor/thirdparty/greeting.txt')) + '\n'
        open(lockp, 'w', encoding='utf-8').write(tampered)
        r = run(['build', '--locked'], cwd=proj)
        check('D06 锁条目数不符 → E1098',
              r.returncode != 0 and 'E1098' in r.stderr and ('实际需要' in r.stderr),
              r.stderr.strip()[:160])
        os.remove(lockp)
        r = run(['build', '--locked'], cwd=proj)
        check('D07 锁缺失 + --locked → E1098', r.returncode != 0 and 'E1098' in r.stderr, '')
        r = run(['build'], cwd=proj)
        check('D08 锁缺失时默认 build 自动重建锁', r.returncode == 0 and os.path.exists(lockp), '')
        r = run(['build', '--wat'], cwd=proj)
        check('D09 build 未知开关 → E1097', r.returncode != 0 and 'E1097' in r.stderr, '')
        open(mathp, 'wb').write(orig)
        run(['build', '--update-lock'], cwd=proj)

        # ---------- E. 跨目录 / 离线复现 ----------
        r = run(['build', '--manifest', 'proj/maz.toml', '--locked'], cwd=td)
        check('E01 从别处 --manifest 指定清单, --locked 仍复现',
              r.returncode == 0, r.stdout.strip() + r.stderr[-160:])
        r = run(['build', '--no-manifest'], cwd=proj)
        check('E02 --no-manifest → E1098 (build 必须要有清单)',
              r.returncode != 0 and 'E1098' in r.stderr, r.stderr.strip()[:160])
        r = run(['build', '--manifest', 'nope.toml'], cwd=proj)
        check('E03 build 指定不存在的清单 → E1098',
              r.returncode != 0 and 'E1098' in r.stderr, '')
        # 与 CLI 同形 argv 的逐字节等价
        r = run(['--manifest', 'maz.toml', '--target', 'linux-x86_64', '-O2',
                 '-o', 'bin/manual', 'src/main.mz'], cwd=proj)
        manual = os.path.join(proj, 'bin', 'manual')
        check('E04 同形 CLI argv 也能编出产物', r.returncode == 0 and os.path.exists(manual), '')
        if os.path.exists(manual) and os.path.exists(out):
            check('E05 build 与 CLI 同形 argv 产物逐字节一致',
                  open(manual, 'rb').read() == open(out, 'rb').read(), '')

        # ---------- F. GUI 同源 ----------
        lib = os.path.join(td, 'mazc_lib.o')
        cr = subprocess.run(['gcc', '-c', os.path.join(ROOT, 'mazc.c'), '-o', lib,
                             '-DMAZC_AS_LIBRARY', '-std=c99', '-O2', '-D_GNU_SOURCE'],
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        hsrc = os.path.join(td, 'h.c')
        open(hsrc, 'w').write(HARNESS)
        hbin = os.path.join(td, 'h')
        cr2 = subprocess.run(['gcc', '-o', hbin, hsrc, lib, '-std=c99'],
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        check('F01 GUI 库 harness 可构建', cr.returncode == 0 and cr2.returncode == 0,
              (cr.stderr + cr2.stderr)[-200:])
        if cr2.returncode == 0:
            g = subprocess.run([hbin, 'build', '--locked'], cwd=proj,
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            check('F02 GUI 同形 argv 的 build --locked 与 CLI 同源 (rc=0)',
                  'GUI_RC=0' in g.stdout, g.stdout.strip()[-200:])
            g2 = subprocess.run([hbin, 'build', '--locked'], cwd=proj,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            check('F03 GUI 长驻调用两次状态不残留', 'GUI_RC=0' in g2.stdout, g2.stdout.strip()[-160:])

        # ---------- G. 不回归 ----------
        bad = os.path.join(proj, 'bad.mz')
        open(bad, 'w', encoding='utf-8').write('main {\n  create x(int).\n  x(int) <== "oops".\n}\n')
        r = run([bad, '-o', 'bt'], cwd=proj)
        check('G01 有清单时语义错误仍报 E1090', r.returncode != 0 and 'E1090' in r.stderr, '')
        r = run(['--target', 'linux-aarch64', 'src/main.mz'], cwd=proj)
        check('G02 --target 仍精确拒绝 (E1094)', r.returncode != 0 and 'E1094' in r.stderr, '')
        r = run(['--version'])
        check('G03 --version 不回归', r.stdout.strip() == 'mazc 1.1.0', r.stdout.strip())
        r = run(['--help'])
        check('G04 --help 列出 build 子命令', 'build [--locked]' in r.stderr, '')
        bad_toml = os.path.join(proj, 'bad.toml')
        open(bad_toml, 'w', encoding='utf-8').write('[build]\nopt = 9\n')
        r = run(['--manifest', 'bad.toml', '--show-manifest'], cwd=proj)
        check('G05 build.opt 越界 → E1097', r.returncode != 0 and 'E1097' in r.stderr, '')
        r = run(['build', '--manifest', 'bad.toml'], cwd=proj)
        check('G06 build 指定的清单语法错 → E1097',
              r.returncode != 0 and 'E1097' in r.stderr, r.stderr.strip()[:160])
    finally:
        shutil.rmtree(td, ignore_errors=True)

    print('-' * 100)
    print('结果: %s —— M2S15 单命令 build / 离线锁 / 多模块示例项目回归'
          % ('全部通过' if ok else '有失败项'))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
