#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""P4 原生 ELF 外部运行时编排回归 (裸 syscall, 零 libc)。

自包含: 临时目录内编译 mazc 与若干 Python 脚本, 生成直译 ELF 后真跑,
覆盖目标样例值往返、换行协议、诊断格式/退出码、stderr 回显、
§9 运行期路径变量与审计、静态零 libc 证据、WASM 边界。
"""
import os, re, sys, shutil, struct, subprocess, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PY = sys.executable
HOST_CC = 'gcc'


def main():
    tmp = tempfile.mkdtemp(prefix='maz_foreign_elf_')
    ok = True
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
            print('%-60s %-5s %s' % (name, 'OK' if cond else 'FAIL', detail))

        mazc = os.path.join(tmp, 'mazc')
        r = run([HOST_CC, '-O2', '-std=c99', '-w', '-DMAZ_NET_LIBS=', '-D_GNU_SOURCE',
                 os.path.join(ROOT, 'mazc.c'), '-o', mazc, '-lm'])
        if r.returncode:
            print('编译 mazc 失败:\n' + r.stderr[-2000:]); return 1

        # ---------- fixtures ----------
        w('std.py', 'import sys\nsys.stdin.read()\nprint(7)\nprint(8)\nprint(3.5)\n')
        w('crlf.py', 'import sys\nsys.stdin.read()\n'
                     'sys.stdout.write("7\\r\\n\\n8\\r\\nhello world\\n3.5\\n")\n')
        w('few.py', 'import sys\nsys.stdin.read()\nprint(7)\n')
        w('many.py', 'import sys\nsys.stdin.read()\nprint(7)\nprint(8)\nprint(3.5)\nprint("EXTRA")\n')
        w('bad.py', 'import sys\nsys.stdin.read()\nprint("abc")\n')
        w('fail.py', 'import sys\nsys.stdin.read()\n'
                     'sys.stderr.write("STDERR_MARKER_42\\n")\nsys.exit(3)\n')
        w('long.py', 'import sys\nsys.stdin.read()\n'
                     'print("\\n".join(str(i) for i in range(64)))\n')

        def maz(script, inset, outline, extra=''):
            return '''set Python <== ("%s").
main {
  create a(int),b(long),c(double),t(txt),user_in(long long)%s.
  user_in(long long) <== 42.
  let Python run ("%s") {
%s
%s
  }
%s
}
''' % (PY, extra, script, outline, inset,
       '  out ==> a(int) ==> "," ==> b(long) ==> "," ==> c(double) ==> next.\n')

        def comp(src, out='z.elf', extra=()):
            w('t.txt', src)
            return run([mazc, '--allow-runtime', 't.txt', '-o', out, *extra])

        def comp_run(src, out='z.elf', stdin=None, extra=()):
            r = comp(src, out, extra)
            if r.returncode:
                return r.returncode, '', r.stderr
            e = run(['./' + out], stdin=stdin)
            return e.returncode, e.stdout, e.stderr + r.stderr

        INS = '    in <== a(int) <== b(long) <== c(double).'
        OUT = '    out ==> user_in(long long).'

        # ---------- E05 目标样例 + 零 libc ----------
        src = maz('std.py', INS, OUT)
        rc, so, se = comp_run(src)
        check('E05a 目标样例原生 ELF 值往返 7,8,3.5',
              rc == 0 and so == '7,8,3.5\n', repr(so) + se[-160:])
        c = comp(src, 'n.elf')
        check('E05b 编译无 E2001 回退 (原生 ELF 直译)',
              c.returncode == 0 and 'E2001' not in c.stderr
              and os.path.exists(os.path.join(tmp, 'n.elf')), c.stderr.strip()[:160])
        d = open(os.path.join(tmp, 'n.elf'), 'rb').read()
        phoff, = struct.unpack_from('<Q', d, 32)
        phentsize, phnum = struct.unpack_from('<HH', d, 54)
        ptypes = [struct.unpack_from('<I', d, phoff + i * phentsize)[0]
                  for i in range(phnum)]
        check('E05c 无 PT_INTERP / 无动态段 (不链 libc)',
              2 not in ptypes and 3 not in ptypes and phnum == 1,
              'phnum=%d types=%s' % (phnum, ptypes))
        ldd = subprocess.run(['ldd', os.path.join(tmp, 'n.elf')],
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        check('E05d ldd 不出现 libc',
              'libc' not in (ldd.stdout + ldd.stderr).lower(),
              (ldd.stdout + ldd.stderr).strip()[:120])

        # ---------- 换行协议 ----------
        src = maz('crlf.py',
                  '    in <== a(int) <== b(long) <== t(txt) <== c(double).', OUT,
                  extra='')
        # 输出里带 t(txt) 才能验行内空格
        src = src.replace('out ==> a(int) ==> "," ==> b(long) ==> "," ==> c(double) ==> next.',
                          'out ==> a(int) ==> "," ==> b(long) ==> "," ==> t(txt) ==> "," ==> c(double) ==> next.')
        rc, so, se = comp_run(src)
        check('B04/B05/B06 \\r\\n + 空行 + txt 行内空格',
              rc == 0 and so == '7,8,hello world,3.5\n', repr(so) + se[-160:])

        # ---------- 诊断路径 ----------
        diag_cases = [
            ('C01 行数不足 E1072', 'few.py', INS, OUT, 1072, 1, ''),
            ('C03 解析失败 E1071', 'bad.py', '    in <== a(int).', '', 1071, 1, ''),
            ('C04 非零退出 E1074', 'fail.py', '    in <== a(int).', '', 1074, 1,
             'STDERR_MARKER_42'),
        ]
        for name, script, ins, out, ecode, exp_rc, marker in diag_cases:
            rc, so, se = comp_run(maz(script, ins, out))
            hit = re.search(r'\[E' + str(ecode) + r'\]\[\d+:\d+\]', se)
            check(name + ' + [行:列] + 退出码',
                  rc == exp_rc and hit is not None and (not marker or marker in se),
                  'rc=%d %s' % (rc, se.strip()[:160]))
        rc, so, se = comp_run(maz('many.py', INS, OUT))
        check('C02 多余行 E1073 警告且退出码 0',
              rc == 0 and re.search(r'\[E1073\]\[\d+:\d+\]', se) is not None
              and so == '7,8,3.5\n', 'rc=%d out=%r err=%r' % (rc, so, se.strip()[:120]))
        # C13 诊断格式统一 (具体 E 码都带 [行:列])
        bad = [ln for ln in se.splitlines()
               if re.match(r'^编译器小姐\[(?:error|warning|note)\]\[E', ln) and 'E1002' not in ln
               and 'E1045' not in ln and not re.search(r'\[E\d+\]\[\d+:\d+\]', ln)]
        check('C13 具体诊断均为 E码 + [行:列]', not bad, 'bad=%d' % len(bad))

        # ---------- §9 运行期路径变量 + 审计 (ELF 直译路径) ----------
        VAR = '''main {
  create address(txt), code(txt), a(int),b(long),c(double),user_in(long long).
  out ==> "请输入您的Python解释器文件路径" ==> next.
  in <== address(txt).
  code(txt) <== "std.py".
  set Python <== (address(txt)).
  user_in(long long) <== 42.
  let Python run (code(txt)) {
    out ==> user_in(long long).
    in <== a(int) <== b(long) <== c(double).
  }
  out ==> a(int) ==> "," ==> b(long) ==> "," ==> c(double) ==> next.
}
'''
        rc, so, se = comp_run(VAR, 'v.elf', stdin=PY + '\n')
        check('I02 §9 解释器/脚本路径都走变量 (ELF 直译)',
              rc == 0 and '7,8,3.5\n' in so, repr(so) + se[-160:])
        for tag, badpath in (('坏路径', '/no/such/python3_xyz\n'),
                            ('危险字符', PY + '; rm -rf /\n')):
            r = run(['./v.elf'], stdin=badpath)
            check('I06 运行期路径审计拒绝 %s → E1075' % tag,
                  r.returncode != 0
                  and re.search(r'\[E1075\]\[\d+:\d+\]', r.stderr) is not None,
                  r.stderr.strip()[:160])

        # ---------- 64 项长链 (ELF 代码段到数据段物理间距 0x3F00, 不测 128 项以免触上限) ----------
        items = ','.join('v%d(int)' % i for i in range(64))
        recv = ' <== '.join('v%d(int)' % i for i in range(64))
        src = '''set Python <== ("%s").
main {
  create %s,user_in(long long).
  user_in(long long) <== 42.
  let Python run ("long.py") {
    out ==> user_in(long long).
    in <== %s.
  }
  out ==> v0(int) ==> "," ==> v63(int) ==> next.
}
''' % (PY, items, recv)
        rc, so, se = comp_run(src, 'L.elf')
        check('B08 64 项 in 长链 (原生 ELF)',
              rc == 0 and so == '0,63\n', repr(so) + se[-160:])

        # ---------- 超时 / 裸 syscall 结构断言 ----------
        hs = open(os.path.join(ROOT, 'maz_native_helpers.c'), encoding='utf-8').read()
        check('E05e 裸 syscall 序列齐备 (pipe2/fork/execve/wait4/poll/kill)',
              all(x in hs for x in ('SYS_PIPE2', 'SYS_FORK', 'SYS_EXECVE',
                                    'SYS_WAIT4', 'SYS_POLL', 'SYS_KILL', 'SYS_DUP2')), '')
        check('B13 30s 超时保护存在',
              'FR_TIMEOUT' in hs and 'mh_sys3(SYS_KILL, pid, 9, 0)' in hs
              and 'FR_TIMEOUT 30000u' in hs, '')
        # 两侧 helper ORDER 一致 (共用 MH_IDX_FOREIGN_* 索引)
        g1 = open(os.path.join(ROOT, 'gen_helpers.py'), encoding='utf-8').read()
        g2 = open(os.path.join(ROOT, 'gen_helpers_win.py'), encoding='utf-8').read()
        order_tail = "'mh_fr_path_ok',\n    'mh_foreign_exec', 'mh_foreign_next_line', 'mh_foreign_atoi',\n    'mh_foreign_atod', 'mh_foreign_char',"
        check('P4 两份 helper blob 的 ORDER 尾部一致',
              order_tail in g1.replace('    # P4: 顺序必须与 gen_helpers_win.py 的 ORDER 一致 (两边共用 MH_IDX_* 索引)\n', '')
              and "'mh_fr_path_ok',\n    'mh_foreign_exec', 'mh_foreign_next_line', 'mh_foreign_atoi'," in g2
              and "'mh_round'," in g1 and "'mh_round'," in g2
              and "'mh_https'," in g1 and "'mh_https'," in g2
              and 'MH_COUNT = 34' in open(os.path.join(ROOT, 'maz_native_helpers.h')).read()
              and 'MAZ_HELPER_WIN_COUNT 34' in open(os.path.join(ROOT, 'maz_native_helpers_win.h')).read()
              and all(("'mh_%s'," % n) in g1 and (("'mh_%s'," % n) in g2)
                  for n in ('free','heap_stat','sb_new','sb_append','sb_finish',
                            'heap_map','heap_unmap')), '')

        # ---------- 边界 ----------
        r = comp(src, 'z.wasm', ('--target', 'wasm'))
        check('E08 WASM 仍专属拒绝 spawn (M2S9 统一到 E1096 + 替代方案)',
              r.returncode != 0 and 'E1096' in r.stderr
              and '沙箱无法 spawn 进程' in r.stderr
              and not os.path.exists(os.path.join(tmp, 'z.wasm')),
              r.stderr.strip()[:160])
        # PE 代码段上限只有 0x2C00, 这里用小样例验证不回归 (128 项链属 ELF 用例)
        w('t.txt', maz('std.py', INS, OUT))
        r = run([mazc, '--allow-runtime', '--target', 'windows-x86_64',
                 't.txt', '-o', 'z.exe'])
        check('P3 PE 直译仍可生成 (不回归)',
              r.returncode == 0 and os.path.exists(os.path.join(tmp, 'z.exe')),
              r.stderr.strip()[:160])

        print('-' * 94)
        print('结果:', '全部通过 —— P4 原生 ELF 外部运行时编排有回归覆盖' if ok else '有失败项')
        return 0 if ok else 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
