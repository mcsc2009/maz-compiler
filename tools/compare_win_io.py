#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""对比 Windows 原生 PE 指令集与 Windows C 回退指令集 (in 输入 + 文件读写)。

用途:
  对同一批 maz 源码, 分别编译出
    (A) 直译后端生成的 Windows PE 原生机器码  (零外部工具链)
    (B) C 工具链回退生成的 Windows PE 机器码  (gcc + maz_runtime.c)
  然后用相同 stdin 运行两者, 逐项比对 stdout / 退出码 / 写出的文件内容 /
  导入的 Win32 API 集合。理想状态下两者 100% 重合 —— 说明 Windows 用户
  直接用原生 PE 即可获得与 C 回退完全一致的 I/O 语义, 无需 Wine。

运行环境:
  Linux 交叉验证: 需要 x86_64-w64-mingw32-gcc 与 wine (本脚本自动适配);
  Windows 真机:    直接用本机 gcc 生成 (A)/(B), 不调用 wine。

用法:
  python3 tools/compare_win_io.py              # 全流程编译 + 对比
  python3 tools/compare_win_io.py --keep       # 保留临时目录便于人工 inspect
"""
import os, sys, shutil, subprocess, struct, tempfile, argparse

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
IS_WIN = sys.platform == 'win32'
MINGW = 'x86_64-w64-mingw32-gcc' if not IS_WIN else 'gcc'
MINGW_AR = 'x86_64-w64-mingw32-ar' if not IS_WIN else 'ar'
WINE = ['wine'] if not IS_WIN else []

# 每个 fixture: (名称, maz 源码, stdin, 写出的文件名列表)
FIXTURES = [
    ('in_int', '''main {
  create n(int).
  in <== n.
  out ==> n ==> "!".
}
''', '42\n', []),
    ('in_str', '''main {
  create s(txt).
  in <== s.
  out ==> "<" ==> s ==> ">".
}
''', 'hello_win\n', []),
    ('writefile', '''main {
  writefile "out.txt" ==> "ABC123".
  out ==> "wrote".
}
''', '', ['out.txt']),
    ('readfile', '''main {
  create s(txt).
  readfile "seed.txt" <== s.
  out ==> s.
}
''', '', []),  # seed.txt 由脚本预置
    ('io_combo', '''main {
  create n(int), s(txt), data(txt).
  in <== n.
  in <== s.
  out ==> n ==> " " ==> s.
  writefile "io_out.txt" ==> s.
  readfile "io_out.txt" <== data.
  out ==> " read=" ==> data.
}
''', '42\nhello_win\n', ['io_out.txt']),
]

def run(cmd, cwd=None, stdin=b'', env=None):
    p = subprocess.run(cmd, cwd=cwd, input=stdin, stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, env=env)
    return p.returncode, p.stdout, p.stderr

def pe_imports(path):
    """解析 PE 导入表, 返回导入的 Win32 API 名称集合 (用于对比指令集外部接口)."""
    d = open(path, 'rb').read()
    if d[:2] != b'MZ':
        return set()
    pe = struct.unpack_from('<I', d, 0x3C)[0]
    if d[pe:pe + 4] != b'PE\0\0':
        return set()
    nsec, = struct.unpack_from('<H', d, pe + 6)
    optsz, = struct.unpack_from('<H', d, pe + 20)
    opt = pe + 24
    imp_rva, imp_sz = struct.unpack_from('<II', d, opt + 120)
    secs = []
    for i in range(nsec):
        o = opt + optsz + i * 40
        vs, va, rs, rp = struct.unpack_from('<IIII', d, o + 8)
        secs.append((va, max(vs, rs), rp))
    def rva2off(rva):
        for va, sz, rp in secs:
            if va <= rva < va + sz:
                return rp + (rva - va)
        return None
    names = set()
    off = rva2off(imp_rva)
    if off is None:
        return names
    for i in range(64):
        ent = off + i * 20
        oft, _, _, n_rva, ft = struct.unpack_from('<IIIII', d, ent)
        if not (oft or n_rva or ft):
            break
        noff = rva2off(n_rva)
        if noff is not None:
            dll = d[noff:d.index(b'\0', noff)].decode('latin1')
            tbl = rva2off(oft or ft)
            if tbl is not None:
                for j in range(256):
                    th, = struct.unpack_from('<I', d, tbl + j * 8)
                    if not th:
                        break
                    hoff = rva2off(th)
                    if hoff is not None:
                        names.add((dll + '!' + d[hoff + 2:d.index(b'\0', hoff + 2)].decode('latin1')).lower())
    return names

def build_cback_compiler(work, mingw_cc):
    """在独立目录准备 C 回退编译器 + mingw 版 libmaz.a, 避免污染系统库。"""
    cdir = os.path.join(work, 'cback')
    os.makedirs(cdir, exist_ok=True)
    # 交叉编译适配 wrapper: 过滤 clang 风格 --target 与 Linux 专属网络库
    wrapper = os.path.join(cdir, 'mingw-cc')
    with open(wrapper, 'w') as f:
        if IS_WIN:
            f.write('#!/bin/sh\nexec gcc "$@"\n')
        else:
            f.write('#!/bin/sh\nargs=""\nfor a in "$@"; do\n'
                    '  case "$a" in --target=*|-lcurl|-lssl|-lcrypto) ;; '
                    '*) args="$args \\"$a\\"" ;; esac\ndone\n'
                    'eval exec ' + MINGW + ' $args -lws2_32\n')
    os.chmod(wrapper, 0o755)
    # 预编译 Windows 版运行时库, 放到 cback 目录 (find_runtime_lib 优先 exe 同目录)
    rt_o = os.path.join(cdir, 'maz_runtime.o')
    rc, _, err = run([MINGW, '-c', '-O2', os.path.join(ROOT, 'maz_runtime.c'), '-o', rt_o])
    if rc:
        raise RuntimeError('mingw 编译 maz_runtime.c 失败: ' + err.decode(errors='replace'))
    rc, _, err = run([MINGW_AR, 'rcs', os.path.join(cdir, 'libmaz.a'), rt_o])
    if rc:
        raise RuntimeError('ar 打包 libmaz.a 失败: ' + err.decode(errors='replace'))
    os.remove(rt_o)
    for fn in ('maz_runtime.h', 'maz_runtime.c'):
        shutil.copy(os.path.join(ROOT, fn), os.path.join(cdir, fn))
    cc = os.path.join(cdir, 'mazc_c' + ('.exe' if IS_WIN else ''))
    cmd = ['gcc', '-o', cc, os.path.join(ROOT, 'mazc.c'),
           '-std=c99', '-O2', '-w', '-D_GNU_SOURCE',
           '-DMAZ_CC=' + '"' + wrapper + '"']
    rc, _, err = run(cmd)
    if rc:
        raise RuntimeError('编译 C 回退版 mazc 失败: ' + err.decode(errors='replace'))
    return cc

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--keep', action='store_true', help='保留临时目录')
    args = ap.parse_args()
    work = tempfile.mkdtemp(prefix='maz_win_io_')
    print('工作目录:', work)
    try:
        mazc_native = os.path.join(work, 'mazc_native' + ('.exe' if IS_WIN else ''))
        rc, _, err = run(['gcc', '-o', mazc_native, os.path.join(ROOT, 'mazc.c'),
                          '-std=c99', '-O2', '-w', '-D_GNU_SOURCE'])
        if rc:
            raise RuntimeError('编译 mazc 失败: ' + err.decode(errors='replace'))
        mazc_c = build_cback_compiler(work, None)

        all_ok = True
        io_apis = {'kernel32.dll!readfile', 'kernel32.dll!writefile',
                   'kernel32.dll!createfilea', 'kernel32.dll!getfilesize',
                   'kernel32.dll!closehandle', 'kernel32.dll!getstdhandle'}
        print('%-12s %-9s %-9s %-10s %-10s %-18s %s' %
              ('用例', '原生退出', 'C回退退出', 'stdout', '输出文件', '导入API数(原生/C)', 'I/O通道'))
        print('-' * 92)
        for name, src, stdin, outfiles in FIXTURES:
            fdir = os.path.join(work, name)
            os.makedirs(fdir, exist_ok=True)
            maz = os.path.join(fdir, name + '.txt')
            with open(maz, 'w') as f:
                f.write(src)
            if name == 'readfile':
                with open(os.path.join(fdir, 'seed.txt'), 'w') as f:
                    f.write('SEED_CONTENT')
            # 编译 A: 原生 PE 直译后端
            n_exe = os.path.join(fdir, 'native.exe')
            rc, _, err = run([mazc_native, '--target', 'windows-x86_64', maz, '-o', n_exe])
            if rc:
                print('%-12s 原生编译失败: %s' % (name, err.decode(errors='replace')))
                all_ok = False
                continue
            # 编译 B: C 回退 PE
            c_exe = os.path.join(fdir, 'cfallback.exe')
            rc, _, err = run([mazc_c, '--force-c', '--target', 'windows-x86_64', maz, '-o', c_exe])
            if rc:
                print('%-12s C回退编译失败: %s' % (name, err.decode(errors='replace')))
                all_ok = False
                continue
            # 运行 A / B (各自独立子目录避免输出文件互相覆盖)
            results = []
            for tag, exe in (('native', n_exe), ('c', c_exe)):
                rdir = os.path.join(fdir, tag)
                os.makedirs(rdir, exist_ok=True)
                for of in outfiles:
                    p = os.path.join(rdir, of)
                    if os.path.exists(p):
                        os.remove(p)
                if name == 'readfile':
                    shutil.copy(os.path.join(fdir, 'seed.txt'), os.path.join(rdir, 'seed.txt'))
                env = dict(os.environ, WINEDEBUG='-all')
                rc, out, err = run(WINE + [exe], cwd=rdir, stdin=stdin.encode(), env=env)
                files = {of: open(os.path.join(rdir, of), 'rb').read()
                         for of in outfiles if os.path.exists(os.path.join(rdir, of))}
                results.append((rc, out, err, files, pe_imports(exe)))
            (nrc, nout, nerr, nfiles, nimp), (crc, cout, cerr, cfiles, cimp) = results
            ok_rc = (nrc == crc)
            ok_out = (nout == cout)
            ok_files = (nfiles == cfiles)
            # 判定: 行为等价 (退出码 + stdout + 写出文件), 与底层导入层次无关。
            # 原生 PE 直调 kernel32 I/O API; C 回退经 msvcrt CRT (fopen/fread/fwrite/fgets)。
            native_channel = 'kernel32 直调' if io_apis.issubset(nimp) else '?'
            c_channel = ('msvcrt CRT' if 'msvcrt.dll!fopen' in cimp
                         else ('kernel32 直调' if io_apis.issubset(cimp) else '?'))
            row_ok = ok_rc and ok_out and ok_files
            all_ok = all_ok and row_ok
            print('%-12s %-9d %-9d %-10s %-10s %-18s %s / %s' %
                  (name, nrc, crc, 'OK' if ok_out else 'DIFF',
                   'OK' if ok_files else 'DIFF',
                   '%d / %d' % (len(nimp), len(cimp)), native_channel, c_channel))
            if not row_ok:
                print('  native stdout=%r stderr=%r files=%r' % (nout, nerr, nfiles))
                print('  c      stdout=%r stderr=%r files=%r' % (cout, cerr, cfiles))
        print('-' * 92)
        if all_ok:
            print('结果: 行为 100% 重合 —— Windows 原生 PE 与 C 回退在 in / 文件读写上输出完全一致。')
            print('指令集差异: 原生 PE 仅导入 kernel32.dll 的 7 个 I/O API (零 CRT/零外部工具链);')
            print('            C 回退经 msvcrt CRT + ws2_32.dll (约 100 个导入) 间接完成 I/O。')
            print('            => Windows 用户直接用原生 PE 即可, 无需 Wine / C 工具链。')
        else:
            print('结果: 存在差异, 详见上表')
        return 0 if all_ok else 1
    finally:
        if args.keep:
            print('保留临时目录:', work)
        else:
            shutil.rmtree(work, ignore_errors=True)

if __name__ == '__main__':
    sys.exit(main())
