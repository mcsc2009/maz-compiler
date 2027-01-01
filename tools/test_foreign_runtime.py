#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""P2 外部运行时编排「运行时核心」回归: 换行分隔协议 / 值往返 / 诊断 / 平台矩阵。

自包含: 临时目录内编译 mazc 与 libmaz.a, 生成 Python fixture, 真跑 C 回退产物。
Windows 侧用 MinGW 交叉编译验证生成的 C 能产出 .exe (无 wine 时动态执行记 SKIP)。
"""
import os, sys, re, shutil, subprocess, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HOST_CC = 'gcc'
MINGW = shutil.which('x86_64-w64-mingw32-gcc')


def main():
    tmp = tempfile.mkdtemp(prefix='maz_foreign_core_')
    ok = True
    skipped = []
    try:
        def run(args, stdin=None, **kw):
            return subprocess.run(args, cwd=tmp, input=stdin,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                  text=True, **kw)

        def w(name, text):
            with open(os.path.join(tmp, name), 'w', encoding='utf-8') as f:
                f.write(text)

        def check(name, cond, detail=''):
            nonlocal ok
            ok &= bool(cond)
            print('%-54s %-5s %s' % (name, 'OK' if cond else 'FAIL', detail))

        mazc = os.path.join(tmp, 'mazc')
        py = sys.executable
        r = run([HOST_CC, '-O2', '-std=c99', '-w', '-DMAZ_NET_LIBS=', '-D_GNU_SOURCE',
                 os.path.join(ROOT, 'mazc.c'), '-o', mazc, '-lm'])
        if r.returncode:
            print('编译 mazc 失败:\n' + r.stderr[-2000:]); return 1
        rt_o = os.path.join(tmp, 'maz_runtime.o')
        r = run([HOST_CC, '-c', '-O2', '-std=gnu99', '-w', '-DMAZ_ENABLE_CURL=0',
                 '-DMAZ_ENABLE_OPENSSL=0', os.path.join(ROOT, 'maz_runtime.c'), '-o', rt_o])
        if r.returncode:
            print('编译运行时失败:\n' + r.stderr[-2000:]); return 1
        r = run(['ar', 'rcs', os.path.join(tmp, 'libmaz.a'), rt_o])
        if r.returncode:
            print('打包运行时失败:\n' + r.stderr[-2000:]); return 1
        os.remove(rt_o)
        shutil.copy(os.path.join(ROOT, 'maz_runtime.h'), os.path.join(tmp, 'maz_runtime.h'))

        def fixture(name, body):
            w(name, body)
            return name

        # 标准 fixture: 先读完 stdin 才输出 (R2(a) 子进程契约)
        STD = fixture('std.py', '''import sys
sys.stdin.read()
print(7)
print(8)
print(3.5)
''')

        def maz(ins, outs, extra_creates='', script=None, pre='', post=''):
            """组装 run block 源码; outs 是 out 链项文本, ins 是 in 链变量文本。"""
            blk = ''
            if outs:
                blk += '    out ==> ' + ' ==> '.join(outs) + '.\n'
            if ins:
                blk += '    in <== ' + ' <== '.join(ins) + '.\n'
            return '''set Python <== ("%s").
main {
  create a(int),a(long),a(double),user_in(long long),s(txt),c(char)%s.
%s  let Python run ("%s"){
%s  }
%s}
''' % (py, (',' + extra_creates) if extra_creates else '', pre,
       script or STD, blk, post)

        def comp(src, out='z.out', extra=(), force_c=True):
            w('t.txt', src)
            # P4 起默认目标已是原生 ELF 直译; 本脚本是 P2 的 C 回退路径回归,
            # 显式锁 --force-c 以免被新默认路径改写语义。
            fc = ('--force-c',) if force_c else ()
            return run([mazc, '--allow-runtime', *fc, 't.txt', '-o', out, *extra])

        def comp_run(src, out='z.out', extra=(), stdin=None):
            r = comp(src, out, extra)
            if r.returncode:
                return r.returncode, '', r.stderr
            e = run(['./' + out], stdin=stdin)
            return e.returncode, e.stdout, e.stderr + r.stderr

        # ---------- B01 目标样例正常回填 ----------
        src = maz(['a(int)', 'a(long)', 'a(double)'], ['user_in(long long)'],
                  pre='  user_in(long long) <== 42.\n',
                  post='  out ==> a(int) ==> "," ==> a(long) ==> "," ==> a(double) ==> next.\n')
        rc, so, se = comp_run(src)
        check('B01 目标样例正常回填', rc == 0 and so == '7,8,3.5\n', repr(so) + se[-160:])

        # ---------- B02 一行一值 / 顺序一一对应 ----------
        f = fixture('order.py', '''import sys
sys.stdin.read()
print(1)
print(2)
print(3)
''')
        src = maz(['a(int)', 'a(long)', 'a(double)'], ['user_in(long long)'], script=f,
                  post='  out ==> a(int) ==> a(long) ==> next.\n')
        rc, so, se = comp_run(src)
        check('B02 一行一值按序一一对应', rc == 0 and so == '12\n', repr(so))

        # ---------- B03 txt 行内空格不再被切 ----------
        f = fixture('space.py', '''import sys
sys.stdin.read()
print("hello world")
''')
        src = maz(['s(txt)'], ['user_in(long long)'], script=f,
                  post='  out ==> s(txt) ==> next.\n')
        rc, so, se = comp_run(src)
        check('B03 txt 取整行保留行内空格', rc == 0 and so == 'hello world\n', repr(so))

        # ---------- B04 \r\n 兼容 ----------
        f = fixture('crlf.py', '''import sys
sys.stdout.buffer.write(b"1\\r\\n2\\r\\n3\\r\\n")
''')
        src = maz(['a(int)', 'a(long)', 'a(double)'], ['user_in(long long)'], script=f,
                  post='  out ==> a(int) ==> "," ==> a(long) ==> "," ==> a(double) ==> next.\n')
        rc, so, se = comp_run(src)
        check('B04 行尾 \\r\\n 剥 \\r', rc == 0 and so == '1,2,3\n', repr(so))

        # ---------- B05 空行忽略 ----------
        f = fixture('blank.py', '''import sys
sys.stdout.buffer.write(b"1\\n\\n2\\n\\n3\\n")
''')
        src = maz(['a(int)', 'a(long)', 'a(double)'], ['user_in(long long)'], script=f,
                  post='  out ==> a(int) ==> "," ==> a(long) ==> "," ==> a(double) ==> next.\n')
        rc, so, se = comp_run(src)
        check('B05 空行忽略不占值', rc == 0 and so == '1,2,3\n', repr(so))

        # ---------- B06 数值行首尾空白 / 行内空格 ----------
        f = fixture('trim.py', '''import sys
sys.stdout.buffer.write(b"  42  \\n")
''')
        src = maz(['a(int)'], ['user_in(long long)'], script=f,
                  post='  out ==> a(int) ==> next.\n')
        rc, so, se = comp_run(src)
        check('B06a 数值行首尾空白', rc == 0 and so == '42\n', repr(so))
        f = fixture('inner.py', '''import sys
sys.stdout.buffer.write(b"4 2\\n")
''')
        src = maz(['a(int)'], ['user_in(long long)'], script=f)
        rc, so, se = comp_run(src)
        check('B06b 行内空格导致 E1071', rc != 0 and 'E1071' in se, se[-160:])

        # ---------- B07 char 单字符 ----------
        f = fixture('char.py', '''import sys
sys.stdout.buffer.write(b"  x  \\n")
''')
        src = maz(['c(char)'], ['user_in(long long)'], script=f,
                  post='  out ==> c(char) ==> next.\n')
        rc, so, se = comp_run(src)
        check('B07 char 单字符', rc == 0 and so == 'x\n', repr(so))

        # ---------- B08 txt 取整行 (行内空格不切分) ----------
        w('doc.txt', 'a b c')
        src = maz(['s(txt)'], ['user_in(long long)'],
                  script=fixture('txt_line.py', '''import sys
sys.stdout.buffer.write(b"a b c\\n")
'''), post='  out ==> s(txt) ==> next.\n')
        rc, so, se = comp_run(src)
        check('B08 txt 取整行仅剥 \\r', rc == 0 and so == 'a b c\n', repr(so))

        # ---------- B09 next 块内 no-op ----------
        f = fixture('next.py', '''import sys
d = sys.stdin.read().splitlines()
print(len(d))
print("ok")
''')
        src = maz(['a(int)', 's(txt)'], ['user_in(long long)', 'next', '"fixed"'], script=f,
                  pre='  user_in(long long) <== 42.\n',
                  post='  out ==> a(int) ==> s(txt) ==> next.\n')
        rc, so, se = comp_run(src)
        check('B09 next 块内 no-op 不占值行', rc == 0 and so == '2ok\n', repr(so) + se[-160:])

        # ---------- B10 字符串字面量项 ----------
        f = fixture('lit.py', '''import sys
d = sys.stdin.read().splitlines()
print(d[0])
print(d[1])
''')
        src = maz(['s(txt)', 'a(int)'], ['"fixed"', 'user_in(long long)'], script=f,
                  pre='  user_in(long long) <== 42.\n',
                  post='  out ==> s(txt) ==> a(int) ==> next.\n')
        rc, so, se = comp_run(src)
        check('B10 字面量项成一行', rc == 0 and so == 'fixed42\n', repr(so) + se[-160:])

        # ---------- B11 长链 128 项 ----------
        f = fixture('long.py', '''import sys
d = sys.stdin.read().splitlines()
sys.stdout.write("\\n".join(d) + "\\n")
''')
        outitems = ['user_in(long long)'] * 128
        initems = ['a(int)'] * 128
        src = maz(initems, outitems, script=f,
                  pre='  user_in(long long) <== 9.\n',
                  post='  out ==> a(int) ==> next.\n')
        rc, so, se = comp_run(src)
        check('B11 128 项长链无上限', rc == 0 and so == '9\n', repr(so) + se[-160:])

        # ---------- B12 大输入临时文件中转 (>64 KiB) ----------
        f = fixture('big.py', '''import sys
d = sys.stdin.read()
print(len(d.splitlines()))
print(len(d))
''')
        big = 'x' * 240
        src = maz(['a(int)', 'a(long)'], ['"' + big + '"'] * 300, script=f,
                  post='  out ==> a(int) ==> "," ==> a(long) ==> next.\n')
        rc, so, se = comp_run(src)
        m = re.match(r'(\d+),(\d+)\n', so)
        check('B12 大输入 >64KiB 临时文件中转 (300 项)',
              rc == 0 and m and int(m.group(1)) == 300 and int(m.group(2)) > 65536,
              repr(so) + se[-160:])

        # ---------- B13/C06 契约与超时保护存在 (负向断言) ----------
        rsrc = open(os.path.join(ROOT, 'maz_runtime.c'), encoding='utf-8').read()
        check('B13/C06 子进程契约 + 30s 超时保护存在',
              'MAZ_FOREIGN_TIMEOUT_MS 30000' in rsrc
              and 'MAZ_FOREIGN_FILE_THRESHOLD (64 * 1024)' in rsrc
              and 'kill(pid, SIGKILL)' in rsrc, '')

        # ---------- B14 退出码归一化 ----------
        f = fixture('exit3.py', '''import sys
sys.exit(3)
''')
        src = maz([], [], script=f)
        rc, so, se = comp_run(src)
        check('B14 非零退出 E1074 且退出码非 0',
              rc != 0 and 'E1074' in se and '退出码 3' in se, 'rc=%d %s' % (rc, se[-160:]))

        # ---------- B15 out 项值含换行 (运行期 E1071) ----------
        w('nl.txt', 'a\nb\n')
        f = fixture('nl.py', '''import sys
sys.stdin.read()
print(1)
''')
        src = maz(['a(int)'], ['s(txt)'], script=f,
                  pre='  readfile "nl.txt" <== s(txt).\n')
        rc, so, se = comp_run(src)
        check('B15 字符串值含换行 E1071', rc != 0 and 'E1071' in se, se[-200:])

        # ---------- C01 行数不足 E1072 ----------
        f = fixture('short.py', '''import sys
sys.stdin.read()
print(1)
print(2)
''')
        src = maz(['a(int)', 'a(long)', 'a(double)'], ['user_in(long long)'], script=f)
        rc, so, se = comp_run(src)
        check('C01 stdout 行数不足 E1072 (附需要行数)',
              rc != 0 and 'E1072' in se and '需要 3 行' in se, se[-160:])

        # ---------- C02 多余行 E1073 警告 ----------
        f = fixture('extra.py', '''import sys
sys.stdin.read()
print(1)
print(2)
print(3)
print(4)
''')
        src = maz(['a(int)', 'a(long)', 'a(double)'], ['user_in(long long)'], script=f,
                  post='  out ==> a(int) ==> next.\n')
        rc, so, se = comp_run(src)
        check('C02 多余行 E1073 警告且退出码 0',
              rc == 0 and so == '1\n' and 'E1073' in se, repr(so) + se[-160:])

        # ---------- C03 解析失败 E1071 ----------
        f = fixture('bad.py', '''import sys
sys.stdout.buffer.write(b"abc\\n")
''')
        src = maz(['a(int)'], ['user_in(long long)'], script=f)
        rc, so, se = comp_run(src)
        check('C03 解析失败 E1071 + [行:列]',
              rc != 0 and re.search(r'\[E1071\]\[\d+:\d+\]', se) is not None, se[-160:])

        # ---------- C04 子进程非零退出 E1074 ----------
        f = fixture('exit7.py', '''import sys
sys.exit(7)
''')
        src = maz([], [], script=f)
        rc, so, se = comp_run(src)
        check('C04 子进程非零退出 E1074',
              rc != 0 and re.search(r'\[E1074\]\[\d+:\d+\]', se) is not None, se[-160:])

        # ---------- C05 无法启动 (set 阶段 E1075) ----------
        w('notexec', 'not an executable')
        src = '''set Python <== ("notexec").
main { }
'''
        r = comp(src)
        check('C05 指向不可执行文件 E1075',
              r.returncode != 0 and 'E1075' in r.stderr, r.stderr[-160:])

        # ---------- C14 stderr 合并进诊断 ----------
        f = fixture('stderr.py', '''import sys
sys.stderr.write("STDERR_MARKER_42\\n")
sys.stdin.read()
print(1)
''')
        src = maz(['a(int)'], ['user_in(long long)'], script=f)
        rc, so, se = comp_run(src)
        check('C14 stderr 文本不丢失', rc == 0 and 'STDERR_MARKER_42' in se, se[-160:])

        # ---------- C13 诊断格式统一 ----------
        diag_samples = [se]
        bad = []
        for d in diag_samples:
            for ln in d.splitlines():
                if re.match(r'^编译器小姐\[(?:error|warning|note)\]\[E', ln) and 'E1002' not in ln \
                        and 'E1045' not in ln and not re.search(r'\[E\d+\]\[\d+:\d+\]', ln):
                    bad.append(ln)
        check('C13 具体诊断 E码 + [行:列]', not bad, 'bad=%d' % len(bad))

        # ---------- E01/E02 平台矩阵: MinGW 交叉编译 ----------
        if MINGW:
            # 与 compare_win_io.py 同款: 独立目录里编一份指向 MinGW 的 C 回退 mazc
            cdir = os.path.join(tmp, 'cwin')
            os.makedirs(cdir, exist_ok=True)
            wrapper = os.path.join(cdir, 'cc')
            with open(wrapper, 'w') as f:
                f.write('#!/bin/sh\nargs=""\nfor a in "$@"; do\n'
                        '  case "$a" in --target=*|-lcurl|-lssl|-lcrypto) ;; '
                        '*) args="$args \\"$a\\"" ;; esac\ndone\n'
                        'eval exec ' + MINGW + ' $args -lws2_32\n')
            os.chmod(wrapper, 0o755)
            rt_o = os.path.join(cdir, 'maz_runtime.o')
            rc1 = run([MINGW, '-c', '-O2', '-w', '-DMAZ_ENABLE_CURL=0',
                       '-DMAZ_ENABLE_OPENSSL=0', os.path.join(ROOT, 'maz_runtime.c'),
                       '-o', rt_o])
            MINGW_AR = (shutil.which('x86_64-w64-mingw32-gcc-ar')
                        or shutil.which('x86_64-w64-mingw32-ar'))
            rc2 = run([MINGW_AR, 'rcs', os.path.join(cdir, 'libmaz.a'), rt_o])
            shutil.copy(os.path.join(ROOT, 'maz_runtime.h'),
                        os.path.join(cdir, 'maz_runtime.h'))
            mazc_w = os.path.join(cdir, 'mazc_w')
            rc3 = run([HOST_CC, '-O2', '-std=c99', '-w', '-D_GNU_SOURCE',
                       '-DMAZ_NET_LIBS=', '-DMAZ_CC="' + wrapper + '"',
                       os.path.join(ROOT, 'mazc.c'), '-o', mazc_w, '-lm'])
            w('win.txt', maz(['a(int)'], ['user_in(long long)'], script=STD))
            rw = run([mazc_w, '--allow-runtime', '--force-c', '--target', 'windows-x86_64',
                      'win.txt', '-o', 'win.exe'])
            check('E02 MinGW 交叉编译 C 回退 PE (含 P2 运行时核心)',
                  all(x.returncode == 0 for x in (rc1, rc2, rc3))
                  and rw.returncode == 0
                  and os.path.exists(os.path.join(tmp, 'win.exe')),
                  rw.stderr[-200:] or rc1.stderr[-200:])
            skipped.append('Windows PE 动态执行 (无 wine)')
        else:
            skipped.append('MinGW 交叉编译 (未安装 mingw-w64)')

        # ---------- D02 开启开关后正常 ----------
        src = maz(['a(int)', 'a(long)', 'a(double)'], ['user_in(long long)'],
                  post='  out ==> a(int) ==> next.\n')
        rc, so, se = comp_run(src)
        check('D02 --allow-runtime 开启后正常', rc == 0 and so == '7\n', repr(so))

        # ============================================================
        # I 组: §9 运行期路径变量 (字面量/变量两种形式并存)
        # ============================================================
        def maz_var(ins, outs, interp_arg='address(txt)', script_arg='code(txt)',
                    pre='', post='', create_extra=''):
            blk = ''
            if outs: blk += '    out ==> ' + ' ==> '.join(outs) + '.\n'
            if ins:  blk += '    in <== ' + ' <== '.join(ins) + '.\n'
            head = ('set Python <== ("%s").\n' % py) if interp_arg.startswith('"') else ''
            setline = '' if interp_arg.startswith('"') else \
                      '  set Python <== (%s).\n' % interp_arg
            return '''%smain {
  create address(txt), code(txt), a(int),a(long),a(double),user_in(long long)%s.
%s%s  let Python run (%s){
%s  }
%s}
''' % (head, (',' + create_extra) if create_extra else '', pre, setline,
       script_arg, blk, post)

        PROMPT_IN = '  out ==> "请输入您的Python解释器文件路径" ==> next.\n  in <== address(txt).\n'

        # I01 字面量形式不回退 (与 P2 完全一致)
        src = maz(['a(int)', 'a(long)', 'a(double)'], ['user_in(long long)'],
                  post='  out ==> a(int) ==> "," ==> a(long) ==> "," ==> a(double) ==> next.\n')
        rc, so, se = comp_run(src)
        check('I01 字面量硬编码形式仍正常', rc == 0 and so == '7,8,3.5\n', repr(so))

        # I02 解释器路径变量 (用户原话样例)
        src = maz_var(['a(int)', 'a(long)', 'a(double)'], ['user_in(long long)'],
                      script_arg='"std.py"', pre=PROMPT_IN,
                      post='  out ==> a(int) ==> "," ==> a(long) ==> "," ==> a(double) ==> next.\n')
        rc, so, se = comp_run(src, 'i02.out', stdin=py + '\n')
        check('I02 解释器路径变量 (in <== address(txt))',
              rc == 0 and '7,8,3.5\n' in so, repr(so) + se[-160:])

        # I03 脚本路径变量
        src = maz_var(['a(int)'], ['user_in(long long)'],
                      interp_arg='"%s"' % py,
                      pre='  code(txt) <== "std.py".\n',
                      post='  out ==> a(int) ==> next.\n')
        rc, so, se = comp_run(src, 'i03.out')
        check('I03 脚本路径变量 (let ... run (code(txt)))',
              rc == 0 and so.strip().endswith('7'), repr(so) + se[-160:])

        # I04 两个路径同时用变量
        src = maz_var(['a(int)', 'a(long)', 'a(double)'], ['user_in(long long)'],
                      pre=PROMPT_IN + '  code(txt) <== "std.py".\n',
                      post='  out ==> a(int) ==> "," ==> a(long) ==> "," ==> a(double) ==> next.\n')
        rc, so, se = comp_run(src, 'i04.out', stdin=py + '\n')
        check('I04 set 与 run 都用变量', rc == 0 and '7,8,3.5\n' in so,
              repr(so) + se[-160:])

        # I05 类型非 txt / 未 create
        r = comp('''main {
  create address(int).
  set Python <== (address(int)).
}
''')
        check('I05a 变量类型非 txt → E1078',
              r.returncode != 0 and 'E1078' in r.stderr, r.stderr[-160:])
        r = comp('''main {
  set Python <== (address(txt)).
}
''')
        check('I05b 变量未 create → E1078',
              r.returncode != 0 and 'E1078' in r.stderr, r.stderr[-160:])

        # I06 运行期路径审计 (坏路径 / 危险字符)
        src = maz_var(['a(int)'], ['user_in(long long)'], script_arg='"std.py"',
                      pre='  in <== address(txt).\n')
        r = comp(src, 'i06.out')
        c = r.returncode == 0
        for bad in ('/no/such/python3_xyz\n', py + '; rm -rf /\n'):
            e = run(['./i06.out'], stdin=bad) if c else r
            hit = re.search(r'\[E1075\]\[\d+:\d+\]', e.stderr)
            check('I06 运行期路径审计拒绝 %r' % bad.strip()[:24],
                  c and e.returncode != 0 and hit is not None,
                  e.stderr.strip()[:160])

        # I07 变量形式仍需信任开关
        src = maz_var(['a(int)'], ['user_in(long long)'], script_arg='"std.py"',
                      pre='  in <== address(txt).\n')
        w('t.txt', src)
        e = run([mazc, 't.txt', '-o', 'i07.out'])
        check('I07 不带 --allow-runtime → E1077',
              e.returncode != 0 and 'E1077' in e.stderr, e.stderr[-160:])
        e = run([mazc, '--trust-me', 't.txt', '-o', 'i07.out'])
        check('I07b --trust-me 不替代',
              e.returncode != 0 and 'E1077' in e.stderr, e.stderr[-160:])

        # I08 字面量顶层仍走编译期审计
        r = comp('''set Python <== ("/no/such/python3_xyz").
main { }
''')
        check('I08 字面量形式仍编译期 E1075',
              r.returncode != 0 and 'E1075' in r.stderr
              and ('E1002' in r.stderr or 'E1045' in r.stderr),
              r.stderr[-160:])

        # I09 变量形式 set 写在顶层
        r = comp('''set Python <== (address(txt)).
main { }
''')
        check('I09 顶层变量形式 → E1078',
              r.returncode != 0 and 'E1078' in r.stderr, r.stderr[-160:])

        # I10 WASM 仍排除
        r = comp(maz_var(['a(int)'], ['user_in(long long)'], script_arg='"std.py"'),
                 'z.wasm', ('--target', 'wasm'), force_c=False)
        check('I10 WASM 明确拒绝 (M2S9 统一到 E1096 + 替代方案), 不产 .wasm',
              r.returncode != 0 and 'E1096' in r.stderr
              and '标准库能力' in r.stderr
              and not os.path.exists(os.path.join(tmp, 'z.wasm')),
              r.stderr[-160:])

        # I11 防线不漏登记 (动态夹具: 删掉 c_gen_stmt 的 SET_RUNTIME 分支)
        csrc = open(os.path.join(ROOT, 'mazc.c'), encoding='utf-8').read()
        # 精确删 c_gen_stmt 里那处登记 (不是 infer/IR/collect 的), 才走 default → E1061
        marker = ('    case STMT_SET_RUNTIME:\n'
                  '        /* §9: 字面量形式仍是编译期登记 (no-op);')
        broken = csrc.replace(marker, '    /* I11 fixture: 登记已删 */\n'
                              '        /* §9: 字面量形式仍是编译期登记 (no-op);', 1)
        check('I11 夹具确实删掉了 c_gen_stmt 登记', broken != csrc, '')
        w('broken.c', broken)
        rb = run([HOST_CC, '-O2', '-std=c99', '-w', '-D_GNU_SOURCE',
                  '-DMAZ_NET_LIBS=', '-I', ROOT, 'broken.c', '-o', 'mazc_broken', '-lm'])
        if rb.returncode:
            check('I11 漏登记时 E1061 报出', False, rb.stderr[-200:])
        else:
            rr = run(['./mazc_broken', '--allow-runtime', '--force-c',
                      't.txt', '-o', 'b.out'])
            check('I11 漏登记时 E1061 报出',
                  'E1061' in rr.stderr or 'E1059' in rr.stderr, rr.stderr[-160:])

        # I12 MinGW 交叉编译变量形式
        if MINGW:
            w('win_var.txt', maz_var(['a(int)'], ['user_in(long long)'],
                                     script_arg='"std.py"',
                                     pre='  in <== address(txt).\n'))
            rw = run([mazc_w, '--allow-runtime', '--force-c', '--target',
                      'windows-x86_64', 'win_var.txt', '-o', 'win_var.exe'])
            check('I12 MinGW 交叉编译变量形式 C 回退 PE',
                  rw.returncode == 0
                  and os.path.exists(os.path.join(tmp, 'win_var.exe')),
                  rw.stderr[-200:])
        else:
            skipped.append('I12 MinGW 交叉编译变量形式 (未安装 mingw-w64)')

        # I13 审计落在运行期入口 (结构断言)
        rtsrc = open(os.path.join(ROOT, 'maz_runtime.c'), encoding='utf-8').read()
        check('I13 运行期审计在 maz_foreign_exec 入口',
              'maz_foreign_audit(interp, script, line, col)' in rtsrc
              and 'maz_foreign_path_ok' in rtsrc
              and 'MAZ_FOREIGN_DANGEROUS' in rtsrc
              and 'maz_foreign_fail(1075' in rtsrc, '')

        # I14 变量形式别名跨函数不可见; 字面量登记仍全局可见
        r = comp('''function f() -> int {
  create address(txt).
  set Python <== (address(txt)).
  return 1.
}
main {
  create a(int).
  let Python run ("std.py") { in <== a(int). }
}
''')
        check('I14 变量形式别名跨函数不可见 → E1070',
              r.returncode != 0 and 'E1070' in r.stderr, r.stderr[-160:])
        rc, so, se = comp_run(maz(['a(int)'], ['user_in(long long)'], script=STD),
                              'i14b.out')
        check('I14b 字面量顶层登记仍全局可见', rc == 0 and 'E1070' not in se,
              repr(so) + se[-160:])

        print('-' * 88)
        if skipped:
            print('SKIP:', '; '.join(skipped))
        print('结果:', '全部通过 —— P2 运行时核心有回归覆盖' if ok else '有失败项')
        return 0 if ok else 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
