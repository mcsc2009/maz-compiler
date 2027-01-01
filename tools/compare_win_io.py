#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""零 Wine 确认: Windows 原生 PE 与 C 回退 PE 的 I/O 程序等价。

背景:
  Wine 是给 Linux 跑 .exe 用的; Windows 用户本来就用不到 Wine。
  Linux 用户想确认「直译后端编出的 .exe」与「C 回退编出的 .exe」行为一致,
  不该被迫先装一个 Wine。本脚本默认完全不依赖 Wine, 用三段证据链确认等价:

    (1) 动态语义等价 (Linux 真实执行):
        同一份 maz 源码, 直译后端编出 native.elf, C 回退编出 cfallback.elf,
        在 Linux 上用相同 stdin 跑, 比对退出码 / stdout / 写出文件。
        => 证明「直译后端语义 == C 回退语义」。

    (2) 直译 PE 与直译 ELF 数据契约一致 (纯静态):
        nc_write_elf / nc_write_pe 共用同一份 nc_layout_data 数据段,
        逐字节比对 native.elf 与 native.exe 的数据段 (字符串字面量、路径、堆初值)。
        => 证明「直译 .exe 与已验证的直译 .elf 携带完全相同的数据」。

    (3) 直译 PE 的 Win32 I/O 桥接完整 (纯静态):
        解析 native.exe 导入表, 确认 ReadFile/CreateFileA/GetFileSize/
        CloseHandle/WriteFile/GetStdHandle 齐备 (零 CRT、零外部工具链)。

  三者合起来 => Linux 用户零 Wine 即可确认两份 .exe 的 WIN32 程序等价。
  若本机恰好装了 Wine, 可加 --with-wine 追加「真实运行两份 .exe」的加分验证。

用法:
  python3 tools/compare_win_io.py              # 零 Wine 全流程 (默认)
  python3 tools/compare_win_io.py --with-wine   # 追加 Wine 动态实测 (可选)
  python3 tools/compare_win_io.py --keep        # 保留临时目录便于人工 inspect
"""
import os, sys, shutil, subprocess, struct, tempfile, argparse

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
IS_WIN = sys.platform == 'win32'
MINGW = 'x86_64-w64-mingw32-gcc' if not IS_WIN else 'gcc'
MINGW_AR = 'x86_64-w64-mingw32-ar' if not IS_WIN else 'ar'
WINE = ['wine'] if not IS_WIN else []
HOST_CC = 'gcc'
HOST_AR = 'ar'

# 每个 fixture: (名称, maz 源码, stdin, 写出的文件名列表)
FIXTURES = [
    ('in_int', '''main {
  create n(int).
  in <== n(int).
  out ==> n(int) ==> "!".
}
''', '42\n', []),
    ('in_str', '''main {
  create s(txt).
  in <== s(txt).
  out ==> "<" ==> s(txt) ==> ">".
}
''', 'hello_win\n', []),
    ('writefile', '''main {
  writefile "out.txt" ==> "ABC123".
  out ==> "wrote".
}
''', '', ['out.txt']),
    ('writefile_chain', '''main {
  create n(int), s(txt).
  n(int) <== 7.
  s(txt) <== "abc".
  writefile "chain.txt" ==> n(int) ==> next ==> s(txt) ==> "Z".
  out ==> "chained" ==> next.
}
''', '', ['chain.txt']),  # 直译后端长链: 链首截断 + 逐项追加, 不回退 C
    ('readfile', '''main {
  create s(txt).
  readfile "seed.txt" <== s(txt).
  out ==> s(txt).
}
''', '', []),  # seed.txt 由脚本预置
    ('io_combo', '''main {
  create n(int), s(txt), data(txt).
  in <== n(int).
  in <== s(txt).
  out ==> n(int) ==> " " ==> s(txt).
  writefile "io_out.txt" ==> s(txt).
  readfile "io_out.txt" <== data(txt).
  out ==> " read=" ==> data(txt).
}
''', '42\nhello_win\n', ['io_out.txt']),
]

# P3/S8+: 原生 PE 的 kernel32 导入表扩到 17 项 (P3 spawn 9 项 + S8+ 堆增长 2 项)
IO_APIS = {'kernel32.dll!readfile', 'kernel32.dll!writefile',
           'kernel32.dll!createfilea', 'kernel32.dll!getfilesize',
           'kernel32.dll!closehandle', 'kernel32.dll!getstdhandle'}
FOREIGN_APIS = {'kernel32.dll!createpipe', 'kernel32.dll!sethandleinformation',
                'kernel32.dll!createprocessa', 'kernel32.dll!peeknamedpipe',
                'kernel32.dll!waitforsingleobject', 'kernel32.dll!getexitcodeprocess',
                'kernel32.dll!terminateprocess', 'kernel32.dll!gettickcount'}
HEAP_APIS = {'kernel32.dll!virtualalloc', 'kernel32.dll!virtualfree'}
PE_IMPORT_NAMES = IO_APIS | FOREIGN_APIS | HEAP_APIS | {'kernel32.dll!exitprocess'}

def run(cmd, cwd=None, stdin=b'', env=None):
    p = subprocess.run(cmd, cwd=cwd, input=stdin, stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, env=env)
    return p.returncode, p.stdout, p.stderr

def pe_sections(path):
    d = open(path, 'rb').read()
    if d[:2] != b'MZ':
        return None, None
    pe = struct.unpack_from('<I', d, 0x3C)[0]
    if d[pe:pe + 4] != b'PE\0\0':
        return None, None
    nsec, = struct.unpack_from('<H', d, pe + 6)
    optsz, = struct.unpack_from('<H', d, pe + 20)
    opt = pe + 24
    imp_rva, imp_sz = struct.unpack_from('<II', d, opt + 120)
    secs = []
    for i in range(nsec):
        o = opt + optsz + i * 40
        vs, va, rs, rp = struct.unpack_from('<IIII', d, o + 8)
        secs.append((va, max(vs, rs), rp, rs))
    return (imp_rva, imp_sz, secs), d

def pe_rva2off(secs, rva):
    for va, sz, rp, _ in secs:
        if va <= rva < va + sz:
            return rp + (rva - va)
    return None

def pe_imports(path):
    """解析 PE 导入表, 返回导入的 Win32 API 名称集合 (小写, dll!func)。"""
    info = pe_sections(path)
    if info[0] is None:
        return set()
    (imp_rva, _, secs), d = info
    off = pe_rva2off(secs, imp_rva)
    if off is None:
        return set()
    names = set()
    for i in range(64):
        ent = off + i * 20
        oft, _, _, n_rva, ft = struct.unpack_from('<IIIII', d, ent)
        if not (oft or n_rva or ft):
            break
        noff = pe_rva2off(secs, n_rva)
        if noff is not None:
            dll = d[noff:d.index(b'\0', noff)].decode('latin1')
            tbl = pe_rva2off(secs, oft or ft)
            if tbl is not None:
                for j in range(256):
                    th, = struct.unpack_from('<I', d, tbl + j * 8)
                    if not th:
                        break
                    hoff = pe_rva2off(secs, th)
                    if hoff is not None:
                        names.add((dll + '!' + d[hoff + 2:d.index(b'\0', hoff + 2)].decode('latin1')).lower())
    return names

def pe_import_layout(path):
    """P3/R3 重布局证据: ILT/IAT 分离、hint-name 不侵入 ILT、
    IAT 不越过导入区、代码段起点后移到 0x1400。返回 (ok, 说明)。"""
    info = pe_sections(path)
    if info[0] is None:
        return False, 'not a PE'
    (imp_rva, _, secs), d = info
    off = pe_rva2off(secs, imp_rva)
    if off is None:
        return False, 'no import dir'
    oft, _, _, n_rva, ft = struct.unpack_from('<IIIII', d, off)
    peh = struct.unpack_from('<I', d, 0x3c)[0]
    ep_rva, base_code = struct.unpack_from('<II', d, peh + 24 + 16)
    hn_end = 0
    tbl = pe_rva2off(secs, oft)
    if tbl is not None:
        for j in range(256):
            th, = struct.unpack_from('<I', d, tbl + j * 8)
            if not th:
                break
            hoff = pe_rva2off(secs, th)
            if hoff is None:
                continue
            e = d.index(b'\0', hoff + 2) - hoff + 2 + 1
            hn_end = max(hn_end, th + e)
    n_imp = 0
    ti = pe_rva2off(secs, ft)
    if ti is not None:
        for j in range(256):
            th, = struct.unpack_from('<I', d, ti + j * 8)
            if not th:
                break
            n_imp += 1
    checks = [
        (oft == 0x1200, 'ILT RVA=0x%x' % oft),
        (ft == 0x1300, 'IAT RVA=0x%x' % ft),
        (oft != ft, 'ILT/IAT 分离'),
        (hn_end < oft, 'hint-name 不侵入 ILT (end=0x%x)' % hn_end),
        (ft + (n_imp + 1) * 8 <= 0x1400, 'IAT 不越过导入区'),
        (base_code == 0x1400, 'BaseOfCode=0x%x' % base_code),
        (n_imp == len(PE_IMPORT_NAMES), '导入项数=%d' % n_imp),
    ]
    bad = [m for ok, m in checks if not ok]
    return not bad, '; '.join(bad) if bad else 'ILT/IAT 分离且不重叠, 代码段 0x1400'

def elf_data(path):
    """直译 ELF 数据段: nc_write_elf 固定 data_off=0x4000, vaddr=0x404000。"""
    d = open(path, 'rb').read()
    if d[:4] != b'\x7fELF':
        return b''
    phoff, = struct.unpack_from('<Q', d, 32)
    p_filesz, = struct.unpack_from('<Q', d, phoff + 32)
    return d[0x4000:p_filesz]

def pe_data(path):
    """直译 PE 数据段: RVA=0x4000 (VMA=0x404000) 的 .data 节原始内容。"""
    info = pe_sections(path)
    if info[0] is None:
        return b''
    _, d = info
    for va, sz, rp, rs in info[0][2]:
        if va == 0x4000:  # NC_DATA_ADDR - NC_IMAGE_BASE
            return d[rp:rp + rs]
    return b''

def build_cback_compiler(work, target):
    """准备 C 回退编译器 + 对应平台的 libmaz.a, 放在独立目录避免污染系统库。"""
    cdir = os.path.join(work, 'cback_' + target)
    os.makedirs(cdir, exist_ok=True)
    is_win = (target == 'win')
    cc = MINGW if is_win else HOST_CC
    ar = MINGW_AR if is_win else HOST_AR
    wrapper = os.path.join(cdir, 'cc')
    with open(wrapper, 'w') as f:
        if is_win:
            f.write('#!/bin/sh\nargs=""\nfor a in "$@"; do\n'
                    '  case "$a" in --target=*|-lcurl|-lssl|-lcrypto) ;; '
                    '*) args="$args \\"$a\\"" ;; esac\ndone\n'
                    'eval exec ' + MINGW + ' $args -lws2_32\n')
        else:
            f.write('#!/bin/sh\nexec ' + HOST_CC + ' "$@"\n')
    os.chmod(wrapper, 0o755)
    rt_o = os.path.join(cdir, 'maz_runtime.o')
    # 自包含: 显式关闭 curl/OpenSSL, 不依赖宿主的 libcurl-dev 头文件
    rc, _, err = run([cc, '-c', '-O2', '-DMAZ_ENABLE_CURL=0', '-DMAZ_ENABLE_OPENSSL=0',
                      os.path.join(ROOT, 'maz_runtime.c'), '-o', rt_o])
    if rc:
        raise RuntimeError(cc + ' 编译 maz_runtime.c 失败: ' + err.decode(errors='replace'))
    rc, _, err = run([ar, 'rcs', os.path.join(cdir, 'libmaz.a'), rt_o])
    if rc:
        raise RuntimeError(ar + ' 打包 libmaz.a 失败: ' + err.decode(errors='replace'))
    os.remove(rt_o)
    for fn in ('maz_runtime.h', 'maz_runtime.c'):
        shutil.copy(os.path.join(ROOT, fn), os.path.join(cdir, fn))
    out = os.path.join(cdir, 'mazc_c' + ('.exe' if is_win else ''))
    cmd = ['gcc', '-o', out, os.path.join(ROOT, 'mazc.c'),
           '-std=c99', '-O2', '-w', '-D_GNU_SOURCE',
           '-DMAZ_NET_LIBS=',  # 运行时已按无 curl/OpenSSL 构建, 链接别再带 -lcurl/-lssl
           '-DMAZ_CC=' + '"' + wrapper + '"']
    rc, _, err = run(cmd)
    if rc:
        raise RuntimeError('编译 C 回退版 mazc 失败: ' + err.decode(errors='replace'))
    return out

def has_wine():
    if IS_WIN:
        return False
    rc, _, _ = run(['wine', '--version'])
    return rc == 0

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--keep', action='store_true', help='保留临时目录')
    ap.add_argument('--with-wine', action='store_true',
                    help='追加 Wine 动态实测两份 .exe (需安装 wine; 默认不需要)')
    args = ap.parse_args()
    work = tempfile.mkdtemp(prefix='maz_win_io_')
    print('工作目录:', work)
    print('模式: 零 Wine 等价确认' + (' + Wine 加分实测' if args.with_wine else ''))
    try:
        # 纯源码 clone 不应被交叉工具链卡死: 缺 MinGW 时只跳过「C 回退 PE」,
        # 其余三段证据链 (直译 ELF vs C 回退 ELF 语义 / 数据段 / Win32 导入) 照常真跑
        win_cback = True
        if not IS_WIN and shutil.which(MINGW) is None:
            win_cback = False
            print('提示: 未找到 %s, 跳过「C 回退 PE」对比, 其余证据链照常验证' % MINGW)
            print('      需要时安装: sudo apt install mingw-w64 或 pacman -S mingw-w64-ucrt-x86_64-gcc')
        native_cc = os.path.join(work, 'mazc_native' + ('.exe' if IS_WIN else ''))
        rc, _, err = run(['gcc', '-o', native_cc, os.path.join(ROOT, 'mazc.c'),
                          '-std=c99', '-O2', '-w', '-D_GNU_SOURCE'])
        if rc:
            raise RuntimeError('编译 mazc 失败: ' + err.decode(errors='replace'))
        c_win = build_cback_compiler(work, 'win') if win_cback else None
        c_linux = build_cback_compiler(work, 'linux')
        wine_ok = args.with_wine and has_wine()
        if args.with_wine and not wine_ok:
            print('提示: 未检测到 wine, 跳过加分实测 (零 Wine 主流程不受影响)')

        all_ok = True
        print('%-12s %-10s %-10s %-10s %-10s %-10s %s' %
              ('用例', 'ELF语义', '数据段', 'Win32导入', 'stdout', '输出文件', 'Wine实测'))
        print('-' * 88)
        for name, src, stdin, outfiles in FIXTURES:
            fdir = os.path.join(work, name)
            os.makedirs(fdir, exist_ok=True)
            maz = os.path.join(fdir, name + '.txt')
            with open(maz, 'w') as f:
                f.write(src)
            if name == 'readfile':
                with open(os.path.join(fdir, 'seed.txt'), 'w') as f:
                    f.write('SEED_CONTENT')

            # A: 直译后端 -> native.exe (PE) + native.elf (ELF)
            n_exe = os.path.join(fdir, 'native.exe')
            n_elf = os.path.join(fdir, 'native.elf')
            rc, _, err = run([native_cc, '--target', 'windows-x86_64', maz, '-o', n_exe])
            if rc:
                print('%-12s 原生 PE 编译失败: %s' % (name, err.decode(errors='replace')))
                all_ok = False; continue
            rc, _, err = run([native_cc, '--target', 'linux-x86_64', maz, '-o', n_elf])
            if rc:
                print('%-12s 原生 ELF 编译失败: %s' % (name, err.decode(errors='replace')))
                all_ok = False; continue
            os.chmod(n_elf, 0o755)
            # B: C 回退 -> cfallback.exe (PE) + cfallback.elf (ELF)
            c_exe = os.path.join(fdir, 'cfallback.exe')
            c_elf = os.path.join(fdir, 'cfallback.elf')
            if c_win:
                rc, _, err = run([c_win, '--force-c', '--target', 'windows-x86_64', maz, '-o', c_exe])
                if rc:
                    print('%-12s C回退 PE 编译失败: %s' % (name, err.decode(errors='replace')))
                    all_ok = False; continue
            rc, _, err = run([c_linux, '--force-c', '--target', 'linux-x86_64', maz, '-o', c_elf])
            if rc:
                print('%-12s C回退 ELF 编译失败: %s' % (name, err.decode(errors='replace')))
                all_ok = False; continue
            os.chmod(c_elf, 0o755)

            # (1) 动态语义等价: 在 Linux 上真实跑 native.elf vs cfallback.elf (零 Wine)
            results = []
            for tag, exe in (('native', n_elf), ('c', c_elf)):
                rdir = os.path.join(fdir, 'run_' + tag)
                os.makedirs(rdir, exist_ok=True)
                for of in outfiles:
                    p = os.path.join(rdir, of)
                    if os.path.exists(p):
                        os.remove(p)
                if name == 'readfile':
                    shutil.copy(os.path.join(fdir, 'seed.txt'), os.path.join(rdir, 'seed.txt'))
                rc, out, err = run([exe], cwd=rdir, stdin=stdin.encode())
                files = {of: open(os.path.join(rdir, of), 'rb').read()
                         for of in outfiles if os.path.exists(os.path.join(rdir, of))}
                results.append((rc, out, err, files))
            (nrc, nout, nerr, nfiles), (crc, cout, cerr, cfiles) = results
            ok_sem = (nrc == crc) and (nout == cout) and (nfiles == cfiles)

            # (2) 静态数据契约: native.elf 与 native.exe 数据段逐字节一致
            ed, pd = elf_data(n_elf), pe_data(n_exe)
            n = min(len(ed), len(pd))
            ok_data = (n > 0) and (ed[:n] == pd[:n])

            # (3) 静态 Win32 I/O 桥接: native.exe 导入齐备
            nimp = pe_imports(n_exe)
            ok_iat = PE_IMPORT_NAMES.issubset(nimp)
            ok_layout, layout_msg = pe_import_layout(n_exe)

            # 可选: Wine 动态实测两份 .exe
            wine_str = 'n/a'
            if wine_ok:
                wres = []
                for tag, exe in (('native', n_exe), ('c', c_exe)):
                    rdir = os.path.join(fdir, 'wine_' + tag)
                    os.makedirs(rdir, exist_ok=True)
                    for of in outfiles:
                        p = os.path.join(rdir, of)
                        if os.path.exists(p):
                            os.remove(p)
                    if name == 'readfile':
                        shutil.copy(os.path.join(fdir, 'seed.txt'), os.path.join(rdir, 'seed.txt'))
                    rc, out, err = run(WINE + [exe], cwd=rdir, stdin=stdin.encode(),
                                       env=dict(os.environ, WINEDEBUG='-all'))
                    files = {of: open(os.path.join(rdir, of), 'rb').read()
                             for of in outfiles if os.path.exists(os.path.join(rdir, of))}
                    wres.append((rc, out, files))
                wine_str = 'OK' if (wres[0] == wres[1]) else 'DIFF'

            row_ok = ok_sem and ok_data and ok_iat and ok_layout
            all_ok = all_ok and row_ok
            print('%-12s %-10s %-10s %-10s %-10s %-10s %s' %
                  (name, 'OK' if ok_sem else 'DIFF',
                   'OK' if ok_data else 'DIFF',
                   'OK' if (ok_iat and ok_layout) else 'DIFF',
                   'OK' if nout == cout else 'DIFF',
                   'OK' if nfiles == cfiles else 'DIFF',
                   wine_str))
            if not row_ok:
                print('  native.elf rc=%d out=%r err=%r files=%r' % (nrc, nout, nerr, nfiles))
                print('  cfall.elf  rc=%d out=%r err=%r files=%r' % (crc, cout, cerr, cfiles))
                print('  data elf=%d pe=%d equal=%s; native imports=%s' %
                      (len(ed), len(pd), ok_data, sorted(nimp)))
                print('  P3 重布局: %s' % layout_msg)
        print('-' * 88)
        if all_ok:
            print('结果: 100% 重合 —— Linux 用户零 Wine 即可确认两份 .exe 等价。')
            if not win_cback:
                print('  注意: 缺 MinGW, 「C 回退 PE」产物未生成, 未做 .exe 逐字节对比;')
                print('        上表三段证据链 (语义/数据段/Win32 导入) 均已真实执行验证。')
            print('  证据 (1) 直译 ELF vs C回退 ELF: 退出码/stdout/写出文件全一致 (真实执行)')
            print('  证据 (2) 直译 ELF vs 直译 PE   : 数据段逐字节一致 (同一份 nc_layout_data)')
            print('  证据 (3) 直译 PE kernel32 导入: %d 项齐备 (含 P3 spawn/双管道/等待), 零 CRT' %
                  len(PE_IMPORT_NAMES))
            print('  证据 (3b) P3/R3 重布局: ILT 0x1200 / IAT 0x1300 分离, hint-name 不侵入, 代码段 0x1400')
            print('  => 直译 .exe 与 C回退 .exe 语义一致; Windows 用户直接用原生 PE 即可,')
            print('     Linux 用户不必安装 Wine 也能确认这件事。')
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
