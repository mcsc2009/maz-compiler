#!/usr/bin/env python3
# M2S12 后续 bugfix 护栏: 编译器本体必须能被 clang 直接编译。
#
# 触发背景: --emit-c-only 在 maz_cli_main 内调 maz_emit_c_source, 定义却在其后
# 且无前置声明。gcc 只给 implicit-function-declaration warning (默认仍生成),
# clang 16+ 把它当 error; test_kernel.py 的 HOST_CC 优先选 clang, ubuntu-latest
# 又预装 clang, 于是 CI 第一步编译 mazc 就挂。
#
# 护栏: (1) 静态核对前置声明在调用点之前; (2) 有 clang 就用 clang 真编一遍;
# (3) 无论有无 clang, 都用 gcc -Werror=implicit-function-declaration 做等价兜底,
# 这条覆盖所有隐式声明而不只是 maz_emit_c_source, 本地无 clang 也不空转。
import os, sys, re, shutil, subprocess, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, 'mazc.c')
COMMON = ['-std=c99', '-O2', '-D_GNU_SOURCE']


def main():
    ok = True

    def check(name, cond, detail=''):
        nonlocal ok
        ok &= bool(cond)
        print('%-70s %-5s %s' % (name, 'OK' if cond else 'FAIL', detail))

    s = open(SRC, encoding='utf-8').read()
    lines = s.splitlines()
    proto = 'int maz_emit_c_source(const char *input_path, const char *output_path, int opt_level);'
    p_lines = [i + 1 for i, l in enumerate(lines) if l.strip() == proto]
    def_lines = [i + 1 for i, l in enumerate(lines)
                 if l.startswith('int maz_emit_c_source(') and l.rstrip().endswith('{')]
    call_lines = [i + 1 for i, l in enumerate(lines)
                  if 'return maz_emit_c_source(' in l]
    check('C01 maz_emit_c_source 前置声明存在且早于调用点',
          len(p_lines) == 1 and len(call_lines) >= 1 and p_lines[0] < min(call_lines),
          'proto=%s def=%s call=%s' % (p_lines, def_lines, call_lines))
    check('C02 定义仍在调用点之后 (原型不是靠挪定义糊过去的)',
          bool(def_lines) and min(def_lines) > min(call_lines),
          'def=%s call=%s' % (def_lines, call_lines))

    def build(cc, extra, label):
        with tempfile.TemporaryDirectory() as td:
            out = os.path.join(td, 'mazc_probe')
            libs = [] if '-c' in extra else ['-lm']
            cmd = [cc] + COMMON + extra + [SRC, '-o', out] + libs
            r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                               text=True, timeout=300)
            err = r.stderr or ''
            imp = [l for l in err.splitlines() if 'implicit-function-declaration' in l
                   or 'implicit declaration of function' in l]
            check(label, r.returncode == 0 and not imp,
                  ('rc=%d; ' % r.returncode) + (err.strip().splitlines()[-1][:160] if err.strip() else ''))
            return r.returncode == 0

    clang = shutil.which('clang')
    if clang:
        check('C03 检测到 clang', True, clang)
        build(clang, [], 'C04 clang 直接编译 mazc.c (无 -w 掩盖)')
        build(clang, ['-DMAZC_AS_LIBRARY', '-c'], 'C05 clang 编 -DMAZC_AS_LIBRARY (GUI 路径)')
    else:
        print('SKIP: 本机未安装 clang, clang 真编译项跳过; 由 C06/C07 的 gcc 严格模式等价兜底')

    gcc = shutil.which('gcc')
    if gcc:
        build(gcc, ['-Werror=implicit-function-declaration'],
              'C06 gcc -Werror=implicit-function-declaration 等价兜底 (全量隐式声明)')
        build(gcc, ['-Werror=implicit-function-declaration', '-DMAZC_AS_LIBRARY', '-c'],
              'C07 gcc 严格模式编 -DMAZC_AS_LIBRARY (GUI 路径)')
    else:
        check('C06 gcc 可用', False, '未找到 gcc')

    print('-' * 100)
    print('结果: %s —— clang 构建护栏 (maz_emit_c_source 前置声明 / 无隐式声明)'
          % ('全部通过' if ok else '有失败项'))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
