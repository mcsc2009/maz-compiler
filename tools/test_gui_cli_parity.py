#!/usr/bin/env python3
"""M2S12: GUI/CLI 行为统一回归。

GUI 侧把 mazc.c 以 -DMAZC_AS_LIBRARY 编成库, 挂一个极小的 C harness 调
mazc_gui_run_cli (与 CLI 同一个 maz_cli_main); CLI 侧直接跑 mazc。
逐用例比对: 退出码 / 捕获的诊断与 stdout / 产物字节。

用法: python3 tools/test_gui_cli_parity.py
"""
import hashlib
import re
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CC = 'gcc'


def run(cmd, **kw):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          text=True, errors='replace', **kw)


def norm(text):
    """归一化编译期临时文件名里的 pid (CLI 与 GUI 是不同进程, 必然不同)。
    只抹掉随机数, 不掩盖任何诊断文案/退出码/产物差异。"""
    return re.sub(r'(maz[cz])_\d+', r'\1_PID', text)


def check(name, ok, detail=''):
    print('%-58s %-5s %s' % (name, 'OK' if ok else 'FAIL', detail[:220]))
    return bool(ok)


HARNESS = r'''
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "mazc_gui_api.h"

/* 用法:
 *   gui_harness <argv...>                 单次
 *   gui_harness --groups                 从 stdin 读多组; 每组一行若干 arg,
 *                                        以空格分隔 (本回归的路径不含空格),
 *                                        组间用 "---" 行分隔
 * 输出: __RC__=<n> 后接 mazc_gui_get_output() 原文; 多组时每组带 __GROUP__ 前缀。
 */
static void one(int argc, char **av, int gi) {
    const char **a = (const char **)calloc((size_t)argc + 2, sizeof(char *));
    int n = 0;
    a[n++] = "mazc";
    for (int i = 0; i < argc; i++) a[n++] = av[i];
    int rc = mazc_gui_run_cli(n, a);
    if (gi >= 0) printf("__GROUP__%d__RC__=%d\n", gi, rc);
    else printf("__RC__=%d\n", rc);
    const char *o = mazc_gui_get_output();
    if (o) fputs(o, stdout);
    fflush(stdout);
    free(a);
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--groups") == 0) {
        char line[4096]; int gi = 0;
        while (fgets(line, sizeof(line), stdin)) {
            size_t L = strlen(line);
            while (L && (line[L-1] == '\n' || line[L-1] == '\r')) line[--L] = 0;
            if (strcmp(line, "---") == 0) { gi++; continue; }
            char *av[64]; int n = 0;
            char *p = strtok(line, " ");
            while (p && n < 64) { av[n++] = p; p = strtok(NULL, " "); }
            one(n, av, gi);
        }
        return 0;
    }
    one(argc - 1, argv + 1, -1);
    return 0;
}
'''


def main():
    tmp = tempfile.mkdtemp(prefix='maz_parity_')
    ok = True
    try:
        cli = os.path.join(tmp, 'mazc_cli')
        lib = os.path.join(tmp, 'mazc_lib.o')
        gui = os.path.join(tmp, 'gui_harness')
        hp = os.path.join(tmp, 'harness.c')
        open(hp, 'w').write(HARNESS)

        r = run([CC, '-O2', '-std=c99', '-D_GNU_SOURCE',
                 os.path.join(ROOT, 'mazc.c'), '-o', cli, '-lm'])
        if r.returncode: print('CLI build:\n' + r.stderr[-1200:]); return 1
        r = run([CC, '-c', '-DMAZC_AS_LIBRARY', '-std=c99', '-O2',
                 '-Wno-unused-function', '-D_GNU_SOURCE',
                 os.path.join(ROOT, 'mazc.c'), '-o', lib])
        if r.returncode: print('LIB build:\n' + r.stderr[-1200:]); return 1
        r = run([CC, '-O2', '-I' + ROOT, hp, lib, '-o', gui, '-lm'])
        if r.returncode: print('harness link:\n' + r.stderr[-1200:]); return 1
        ok &= check('A01 同一份 mazc.c 编出 CLI 与 GUI 库 (-DMAZC_AS_LIBRARY)', True)

        src = os.path.join(tmp, 'hello.txt')
        open(src, 'w', encoding='utf-8').write(
            'main { create a(int), b(double). a(int) <== 7. b(double) <== 2.5.\n'
            '  out ==> a(int) ==> "," ==> b(double) ==> next. }\n')
        bad = os.path.join(tmp, 'bad.txt')
        open(bad, 'w', encoding='utf-8').write(
            'main { create x(int). x(int) <== "oops". }\n')

        # ---------- A. 结构断言 ----------
        mc = open(os.path.join(ROOT, 'mazc.c'), encoding='utf-8').read()
        gc = open(os.path.join(ROOT, 'mazc_gui.cpp'), encoding='utf-8').read()
        api = open(os.path.join(ROOT, 'mazc_gui_api.h'), encoding='utf-8').read()
        ok &= check('A02 GUI 通过 mazc_gui_run_cli 走统一驱动',
                    'mazc_gui_run_cli(n, av)' in gc and 'mazc_gui_run_cli' in api)
        ok &= check('A03 mazc.c 有具名驱动 + 状态重置 + 统一入口',
                    'static int maz_cli_main(' in mc
                    and 'maz_cli_reset_state' in mc and 'int mazc_gui_run_cli(' in mc)
        ok &= check('A04 不再有 "c" 伪 target 强制 C 的 GUI 旁路',
                    '"c");' not in gc and 'mazc_gui_compile_to_exe' not in gc)
        ok &= check('A05 旧 GUI 接口委托到统一入口, 不各自调 compile_*',
                    mc.count('gui_run_argv(') >= 4
                    and 'gui_capture_start();\n    Platform target = parse_target' not in mc)
        ok &= check('A06 构建脚本仍用 -DMAZC_AS_LIBRARY 编 mazc.o',
                    all('-DMAZC_AS_LIBRARY' in open(os.path.join(ROOT, b), encoding='utf-8').read()
                        for b in ('build.sh', 'build_linux.sh', 'build_msys2.sh', 'build_windows.bat')))
        ok &= check('A07 GUI 暴露 --allow-runtime / --trust-me / JSON 诊断',
                    all(x in gc for x in ('--allow-runtime', '--trust-me', '--error-format=json')))

        # ---------- B. 逐用例比对 ----------
        def S(name):
            return os.path.join(tmp, name)

        cases = [
            ('B01 默认主力直译 ELF', ['hello.txt', '-o', 'b01.out'], 'b01.out'),
            ('B02 --target wasm32', ['--target', 'wasm32', 'hello.txt', '-o', 'b02.wasm'], 'b02.wasm'),
            ('B03 --target wasm32-wasi', ['--target', 'wasm32-wasi', 'hello.txt', '-o', 'b03.wasm'], 'b03.wasm'),
            ('B04 -O3 -g', ['-O3', '-g', 'hello.txt', '-o', 'b04.out'], 'b04.out'),
            ('B05 --force-c 备选', ['--force-c', 'hello.txt', '-o', 'b05.out'], 'b05.out'),
            ('B06 --emit-c-only', ['--emit-c-only', 'hello.txt', '-o', 'b06.c'], 'b06.c'),
            ('B07 -S LLVM IR', ['-S', 'hello.txt', '-o', 'b07.ll'], 'b07.ll'),
            ('B08 不支持的目标 E1094',
             ['--target', 'linux-aarch64', 'hello.txt', '-o', 'b08.out'], None),
            ('B09 类型错误 E1090 (沙雕文案+severity)', ['bad.txt', '-o', 'b09.out'], None),
            ('B10 --error-format=json 语义错误',
             ['--error-format=json', 'bad.txt', '-o', 'b10.out'], None),
            ('B11 --list-error-codes', ['--list-error-codes'], None),
            ('B12 --list-stdlib', ['--list-stdlib'], None),
            ('B13 --version', ['--version'], None),
        ]

        for label, args, artifact in cases:
            ap = S(artifact) if artifact else None
            # CLI: argv[0] 固定 "mazc", 与 GUI harness 一致
            rc_cli = run(['mazc'] + args, executable=cli, cwd=tmp)
            if ap and os.path.exists(ap):
                cli_bytes = open(ap, 'rb').read(); os.remove(ap)
            else:
                cli_bytes = None
            g = run([gui] + args, cwd=tmp)
            marker = '__RC__='
            if marker not in g.stdout:
                ok &= check(label, False, 'harness 无 RC 标记: ' + g.stdout[:150]); continue
            head, gout = g.stdout.split(marker, 1)
            grc = int(gout.split('\n', 1)[0])
            gout = gout.split('\n', 1)[1] if '\n' in gout else ''
            if ap and os.path.exists(ap):
                gui_bytes = open(ap, 'rb').read(); os.remove(ap)
            else:
                gui_bytes = None
            cout = norm(rc_cli.stdout + rc_cli.stderr)
            gout = norm(gout)
            same_rc = rc_cli.returncode == grc
            same_out = cout == gout
            same_art = cli_bytes == gui_bytes
            detail = 'rc %d/%d out %s art %s' % (
                rc_cli.returncode, grc, 'same' if same_out else 'DIFF',
                'same' if same_art else ('DIFF' if cli_bytes or gui_bytes else 'none'))
            if not same_out:
                detail += ' | cli=%r gui=%r' % (cout[:160], gout[:160])
            ok &= check(label, same_rc and same_out and same_art, detail)

        # ---------- C. 长驻进程状态不残留 (GUI 特有) ----------
        # 组 0 带 --allow-runtime 编 run 用例, 组 1 不带; 若 reset 失效,
        # 组 1 会继承信任开关而与 CLI 新进程行为不一致。
        runprog = os.path.join(tmp, 'run.txt')
        open(os.path.join(tmp, 's.py'), 'w').write('print(7)\n')
        open(runprog, 'w', encoding='utf-8').write(
            'set PY <== ("/usr/bin/python3").\n'
            'main {\n'
            '  create a(int).\n'
            '  let PY run ("s.py") { in <== a(int). }\n'
            '  out ==> a(int) ==> next.\n'
            '}\n')
        groups = [
            ['--allow-runtime', 'run.txt', '-o', 'g0.out'],
            ['run.txt', '-o', 'g1.out'],
            ['--trust-me', 'bad.txt', '-o', 'g2.out'],
            ['bad.txt', '-o', 'g3.out'],
        ]
        stdin = '\n---\n'.join(' '.join(x) for x in groups)
        gh = run([gui, '--groups'], input=stdin, cwd=tmp)
        blocks = []
        for part in gh.stdout.split('__GROUP__')[1:]:
            idx, rest = part.split('__RC__=', 1)
            rc, out = rest.split('\n', 1)
            blocks.append((int(idx), int(rc), norm(out)))
        cli_blocks = []
        for i, args in enumerate(groups):
            r = run(['mazc'] + args, executable=cli, cwd=tmp)
            cli_blocks.append((i, r.returncode, norm(r.stdout + r.stderr)))
        ok &= check('C01 多组调用: 退出码与诊断与 CLI 新进程逐组一致',
                    len(blocks) == len(groups)
                    and all(b[0] == c[0] and b[1] == c[1] and b[2] == c[2]
                            for b, c in zip(blocks, cli_blocks)),
                    str([(b[0], b[1]) for b in blocks]))
        ok &= check('C02 --allow-runtime 组 0 放行、组 1 不残留而报 E1077',
                    len(blocks) == 4 and blocks[0][1] == 0
                    and blocks[1][1] == 1 and 'E1077' in blocks[1][2]
                    and blocks[1][1] == cli_blocks[1][1])
        ok &= check('C03 --trust-me 不跨 GUI 编译残留 (组 3 仍报 E1090)',
                    len(blocks) == 4 and blocks[3][1] == cli_blocks[3][1]
                    and 'E1090' in blocks[3][2])

        print('-' * 108)
        print('结果: %s' % ('全部通过 —— GUI 与 CLI 同一驱动、同选项同结果' if ok else '存在失败项'))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
