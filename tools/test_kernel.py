#!/usr/bin/env python3
"""内核能力自包含回归测试:
1. freestanding 编译 examples/kernel.txt -> x86-64 ELF
2. Unicorn 模拟执行, 拦截 COM1 端口, 验证输出 "MAZ-KERNEL-OK\\n"
3. 内核计算逻辑子集 examples/kernel_logic.txt 编译为真 WASM 并与 ELF 输出一致
4. freestanding + WASM 明确拒绝 (不把 ELF 伪装成 .wasm)

用法: python3 tools/test_kernel.py
可选: pip install unicorn 以启用第 2 项真实模拟执行
"""
import os
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# 自包含: 编 mazc 本体用哪个 C 编译器都行, 不必硬依赖 clang
HOST_CC = ('clang' if shutil.which('clang') else 'gcc') if sys.platform != 'win32' else 'gcc'


def run(cmd, **kw):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          text=True, **kw)


def check(name, ok, detail=''):
    print('%-36s %-6s %s' % (name, 'OK' if ok else 'FAIL', detail))
    return bool(ok)


def main():
    tmp = tempfile.mkdtemp(prefix='maz_kernel_')
    ok = True
    try:
        mazc = os.path.join(tmp, 'mazc')
        build = [HOST_CC, '-O2', '-std=c99', '-DMAZ_NET_LIBS=',
                 '-D_GNU_SOURCE' if sys.platform != 'win32' else '-D_WIN32',
                 os.path.join(ROOT, 'mazc.c'), '-o', mazc, '-lm']
        r = run(build)
        if r.returncode != 0:
            print('编译 mazc 失败:\n' + r.stderr[-2000:])
            return 1

        def mrun(args, **kw):
            return run([mazc] + args, **kw)

        kernel = os.path.join(ROOT, 'examples', 'kernel.txt')
        logic = os.path.join(ROOT, 'examples', 'kernel_logic.txt')

        # 1) freestanding 编译 (该路径走 LLVM IR -> .o, README 已声明依赖 clang)
        elf = os.path.join(tmp, 'kernel.elf')
        is_elf = False
        if shutil.which('clang') is None:
            print('%-36s SKIP   (freestanding 按设计走 LLVM IR, 需 clang)' % 'freestanding 内核编译为 ELF')
        else:
            r = mrun(['--freestanding', '-e', '_start', kernel, '-o', elf])
            is_elf = (r.returncode == 0 and os.path.exists(elf) and
                      open(elf, 'rb').read(4) == b'\x7fELF')
            ok &= check('freestanding 内核编译为 ELF', is_elf,
                        r.stderr.strip()[:80] if not is_elf else '')

        # 2) Unicorn 模拟执行 COM1
        try:
            sys.path.insert(0, os.path.join(ROOT, 'tools'))
            from run_kernel import emulate
            if is_elf:
                text, insn = emulate(elf)
                ok &= check('COM1 输出 MAZ-KERNEL-OK',
                            text == 'MAZ-KERNEL-OK\n',
                            f'{insn} 条指令, 输出 {text!r}')
        except ImportError:
            print('%-36s SKIP   (pip install unicorn 启用)' % 'Unicorn 模拟执行')
        except Exception as e:
            ok &= check('Unicorn 模拟执行', False, str(e))

        # 3) 内核计算逻辑子集 -> 真 WASM 且与 ELF 一致
        wasm = os.path.join(tmp, 'logic.wasm')
        logic_elf = os.path.join(tmp, 'logic.elf')
        r_w = mrun([logic, '-o', wasm])
        r_e = mrun([logic, '-o', logic_elf])
        wasm_ok = (r_w.returncode == 0 and os.path.exists(wasm) and
                   open(wasm, 'rb').read(4) == b'\0asm')
        ok &= check('计算逻辑子集编译为真 WASM', wasm_ok,
                    r_w.stderr.strip()[:160] if not wasm_ok else '')
        if wasm_ok and r_e.returncode == 0:
            node = shutil.which('node')
            run_js = os.path.join(ROOT, 'tools', 'run_wasm.js')
            if not (node and os.path.exists(run_js)):
                run_js = None
            e_out = run([logic_elf]).stdout.strip()
            w_out = '' if not run_js else run([node, run_js, wasm]).stdout.strip()
            if run_js:
                ok &= check('WASM 与 ELF 输出一致', e_out == w_out,
                            f'ELF={e_out} WASM={w_out}')
            else:
                ok &= check('ELF 计算逻辑正确', e_out == '8,156,16', e_out)

        # 4) freestanding + WASM 明确拒绝
        r = mrun(['--freestanding', '--target', 'wasm', '-e', '_start',
                  kernel, '-o', os.path.join(tmp, 'fake.wasm')])
        rejected = (r.returncode != 0 and 'E3010' in r.stderr and
                    not os.path.exists(os.path.join(tmp, 'fake.wasm')))
        ok &= check('拒绝伪装 freestanding WASM', rejected)

        print('-' * 60)
        print('结果: ' + ('全部通过 —— 内核能力正常, WASM 沙箱边界清晰'
                          if ok else '存在失败项'))
        return 0 if ok else 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
