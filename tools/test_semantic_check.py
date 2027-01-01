#!/usr/bin/env python3
# M1S1: 独立、后端无关语义分析 pass 的负向用例集与 E 码快照。
# 自包含: 临时目录内编译 mazc, 不依赖运行时库/交叉工具链/wine。
import os, sys, re, subprocess, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PY = sys.executable


def main():
    tmp = tempfile.mkdtemp(prefix='maz_sem_')
    ok = True
    try:
        def run(args, **kw):
            return subprocess.run(args, cwd=tmp, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, text=True, **kw)

        def w(name, text):
            with open(os.path.join(tmp, name), 'w', encoding='utf-8') as f:
                f.write(text)

        def check(name, cond, detail=''):
            nonlocal ok
            ok &= bool(cond)
            print('%-60s %-5s %s' % (name, 'OK' if cond else 'FAIL', detail))

        mazc = os.path.join(tmp, 'mazc')
        r = run(['gcc', '-O2', '-std=c99', '-w', '-D_GNU_SOURCE',
                 os.path.join(ROOT, 'mazc.c'), '-o', mazc, '-lm'])
        if r.returncode:
            print('编译 mazc 失败:\n' + r.stderr[-2000:]); return 1

        csrc = open(os.path.join(ROOT, 'mazc.c'), encoding='utf-8').read()
        native = open(os.path.join(ROOT, 'maz_native.h'), encoding='utf-8').read()

        def comp(src, out, extra=()):
            w('t.maz', src)
            p = os.path.join(tmp, out)
            if os.path.exists(p): os.remove(p)
            r = run([mazc, *extra, 't.maz', '-o', out])
            return r, os.path.exists(p)

        def negative(tag, src, ecode, extra=(), also=()):
            r, artifact = comp(src, tag, extra)
            err = r.stderr
            okk = (r.returncode != 0 and ('[E%s]' % ecode) in err
                   and not artifact and '内部错误' not in err
                   and '自动回退' not in err
                   and re.search(r'\[E\d+\]\[\d+:\d+\]', err) is not None)
            for a in also: okk &= (a in err)
            check('%s %s 稳定报错/非0退出/无产物/无回退' % (tag, ecode), okk,
                  err.strip().replace('\n', ' | ')[:170])
            return err

        # ---------- A. 三类实测漏检 + 负向用例集 ----------
        negative('A01 未声明赋值', '''main {
  y(int) <== 1.
}
''', '1042')
        negative('A02 跨语句重复 create', '''main {
  create x(int).
  create x(int).
}
''', '1043')
        negative('A03 同列表重复 create', '''main {
  create x(int),x(int).
}
''', '1043')
        negative('A04 类型不匹配 txt->int', '''main {
  create x(int).
  x(int) <== "oops".
}
''', '1090', also=('期望 int, 实际 txt',))
        negative('A05 类型不匹配 int->txt', '''main {
  create s(txt).
  s(txt) <== 1.
}
''', '1090', also=('期望 txt, 实际 int',))
        negative('A06 实参个数', '''main {
  out ==> itos().
}
''', '1091', also=('期望 1 个, 实际 0 个',))
        negative('A07 字段不存在', '''struct Point {
  x(int).
  y(double).
}.
main {
  create p(Point).
  p.z <== 1.
}
''', '1092', also=("没有字段 'z'",))

        # ---------- B. 所有编译入口都不能绕过语义错误 ----------
        bad = '''main {
  create x(int).
  x(int) <== "oops".
}
'''
        for tag, extra in (('B01 --force-c', ('--force-c',)),
                           ('B02 -C', ('-C',)),
                           ('B03 -S', ('-S',)),
                           ('B04 -c', ('-c',))):
            negative(tag, bad, '1090', extra=extra)

        # ---------- C. 合法代码不被误伤 ----------
        legal = '''main {
  create a(int),a(long),a(double).
  a(int) <== 1.
  a(long) <== 2.
  a(double) <== 3.5.
  out ==> a(int) ==> a(long) ==> a(double) ==> next.
}
'''
        r, artifact = comp(legal, 'c1.out')
        e = run(['./c1.out']) if artifact else None
        check('C01 同名多类型合法声明/赋值不被误伤',
              r.returncode == 0 and e is not None and e.stdout.strip() == '123.5',
              (e.stdout.strip() if e else r.stderr.strip())[:120])
        r, artifact = comp('''main {
  create x(int).
  x(int) <== 3.14.
  out ==> x(int) ==> next.
}
''', 'c2.out')
        check('C02 数值组隐式转换仍放行', r.returncode == 0, r.stderr.strip()[:120])
        r, artifact = comp('''main {
  create s(txt).
  s(txt) <== "hi".
  out ==> s(txt) ==> next.
}
''', 'c3.out')
        check('C03 字符串赋值仍放行', r.returncode == 0, r.stderr.strip()[:120])
        r, artifact = comp('''struct Point {
  x(int).
  y(double).
}.
main {
  create p(Point).
  p.x <== 7.
}
''', 'c4.out')
        check('C04 合法字段赋值仍放行', r.returncode == 0, r.stderr.strip()[:120])

        # ---------- D. 三类诊断分类 ----------
        check('D01 独立语义 pass 定义且 5 个编译入口统一调用',
              'static int semantic_check_program(Stmt *prog)' in csrc
              and csrc.count('semantic_check_program(prog)') == 5, '')
        check('D02 声明表按 (name,type) 复合键跨语句查重',
              'g_sem_decls' in csrc and 'sem_decl_reset' in csrc
              and 'sem_decl_find(nm, at)' in csrc, '')
        check('D03 赋值兼容检查给期望/实际类型',
              'sem_assignable' in csrc and 'maz_type_name(want)' in csrc, '')
        check('D04 内部编译器错误统一 E1099 且带断言位置/最小复现',
              '#define MAZ_SEM_BUG' in native and '[E1099][%d:%d]' in native
              and '__LINE__' in native and '请附最小复现' in native
              and 'MAZ_SEM_BUG(err, errsz' in native, '')
        check('D05 裸「内部错误」文案已从生成层清除',
              len([l for l in native.splitlines()
                   if '内部错误' in l and not l.lstrip().startswith('*')
                   and not l.lstrip().startswith('/*')]) == 0, '')
        check('D06 三类 E 码分工 (用户错 1090-1092 / 内部 1099 / 后端 2001)',
              all(('109%d' % i) in csrc for i in (0, 1, 2))
              and 'E1099' in native and 'E2001' in native, '')
        # 合法但直译后端不支持: 仍明确 E2001 + 自动回退, 不是内部错误
        r, _ = comp('''struct S {
  a(txt).
}.
main {
  create s(S).
}
''', 'd1.out')
        check('D07 合法但后端不支持仍 E2001 + 明确回退, 不混成内部错误',
              '[E2001]' in r.stderr and '自动回退' in r.stderr
              and 'E1099' not in r.stderr and '内部错误' not in r.stderr,
              r.stderr.strip().replace('\n', ' | ')[:160])

        print('-' * 100)
        print('结果: %s —— M1S1 语义检查 pass 有负向用例集与 E 码快照覆盖'
              % ('全部通过' if ok else '有失败项'))
        return 0 if ok else 1
    finally:
        import shutil
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
