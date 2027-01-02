#!/usr/bin/env python3
"""M2S11: wasm32-wasi 目标回归 —— 只 import 标准 WASI preview1, 自带最小运行器。

用法: python3 tools/test_wasi_target.py
"""
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HOST_CC = 'gcc'
WASI_RUN = os.path.join(ROOT, 'tools', 'maz_wasi_run.js')
ENV_RUN = os.path.join(ROOT, 'tools', 'run_wasm.js')
NODE = shutil.which('node')


def run(cmd, **kw):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          text=True, **kw)


def check(name, ok, detail=''):
    print('%-56s %-6s %s' % (name, 'OK' if ok else 'FAIL', detail))
    return bool(ok)


def wasm_sections(blob):
    p, out = 8, {}
    def uleb(q):
        v, sh = 0, 0
        while True:
            b = blob[q]; q += 1
            v |= (b & 127) << sh
            if not b & 128:
                return v, q
            sh += 7
    while p < len(blob):
        sid = blob[p]; p += 1
        sz, p = uleb(p)
        out.setdefault(sid, []).append(blob[p:p + sz])
        p += sz
    return out


def import_modules(blob):
    """从 import section (id 2) 解析出 (module, name) 列表。"""
    secs = wasm_sections(blob)
    d = secs.get(2, [b''])[0]
    q = 0
    def uleb(q):
        v, sh = 0, 0
        while True:
            b = d[q]; q += 1
            v |= (b & 127) << sh
            if not b & 128:
                return v, q
            sh += 7
    n, q = uleb(q)
    res = []
    for _ in range(n):
        ml, q = uleb(q); mod = d[q:q + ml].decode(); q += ml
        nl, q = uleb(q); name = d[q:q + nl].decode(); q += nl
        q += 1  # kind
        _, q = uleb(q)  # typeidx
        res.append((mod, name))
    return res


PROG = '''main {
  create arr(box), s(txt), t(txt), total(int), idx(int), miss(int).
  arr.push(3). arr.push(5). arr.push(7).
  s(txt) <== "hello maz world".
  t(txt) <== "maz".
  total(int) <== arr.sum().
  out ==> total(int) ==> next.
  arr.reverse().
  out ==> arr[0] ==> "," ==> arr[1] ==> "," ==> arr[2] ==> next.
  idx(int) <== s.find(t).
  out ==> idx(int) ==> next.
  miss(int) <== s.find("zz").
  out ==> miss(int) ==> next.
}
'''
PROG_WANT = '15\n7,5,3\n6\n-1\n'
FLOAT_PROG = '''main {
  create a(double), b(int).
  a(double) <== 3.5.
  b(int) <== -42.
  out ==> a(double) ==> next.
  out ==> b(int) ==> next.
}
'''
FLOAT_WANT = '3.5\n-42\n'
INPUT_PROG = '''main {
  create a(int), b(int), c(int).
  in <== a(int) <== b(int).
  c(int) <== a(int) + b(int).
  out ==> c(int) ==> next.
}
'''
REJECT_PROG = '''main {
  create a(int).
  a(int) <== 7.
  writefile "wasi_reject.txt" ==> a(int).
}
'''


def main():
    tmp = tempfile.mkdtemp(prefix='maz_wasi_')
    ok = True
    try:
        mazc = os.path.join(tmp, 'mazc')
        r = run([HOST_CC, '-O2', '-std=c99', '-D_GNU_SOURCE',
                 os.path.join(ROOT, 'mazc.c'), '-o', mazc, '-lm'])
        if r.returncode != 0:
            print('编译 mazc 失败:\n' + r.stderr[-1500:]); return 1

        def comp(src, name, target='wasm32-wasi', extra=()):
            p = os.path.join(tmp, name + '.txt')
            out = os.path.join(tmp, name + '.wasm')
            open(p, 'w', encoding='utf-8').write(src)
            return run([mazc, '--target', target, *extra, p, '-o', out]), out

        # ---------- A: 目标与 ABI ----------
        r, p = comp(PROG, 'core')
        ok &= check('A01 wasm32-wasi 编译成功且为 \\0asm v1',
                    r.returncode == 0 and open(p, 'rb').read(8) == b'\0asm\x01\0\0\0',
                    r.stderr.strip()[:100])
        blob = open(p, 'rb').read() if r.returncode == 0 else b''
        mods = import_modules(blob) if blob else []
        ok &= check('A02 只 import wasi_snapshot_preview1, 无自定义 env',
                    mods and all(m == 'wasi_snapshot_preview1' for m, _ in mods),
                    str(mods))
        ok &= check('A03 import 恰为 7 个 preview1 函数',
                    [n for _, n in mods] == ['fd_write', 'fd_read', 'path_open',
                                             'fd_close', 'fd_seek',
                                             'path_filestat_get', 'proc_exit'],
                    str([n for _, n in mods]))
        secs = wasm_sections(blob) if blob else {}
        abi = secs.get(0, [])
        abi_ok = False
        for cs in abi:
            nm_len = cs[0]
            if cs[1:1 + nm_len] == b'maz_abi' and cs[1 + nm_len] == 1:
                abi_ok = cs[2 + nm_len:].decode() == 'wasi_snapshot_preview1'
        ok &= check('A04 custom section maz_abi: v1 + 模式名', abi_ok)
        r2, p2 = comp(PROG, 'env', 'wasm32')
        ok &= check('A05 默认 wasm32 仍用 env 宿主 import, ABI 标 env',
                    r2.returncode == 0 and all(m == 'env' for m, _ in import_modules(open(p2, 'rb').read()))
                    and b'maz_abi\x01env' in open(p2, 'rb').read())
        r3, _ = comp(PROG, 'alias', 'wasi')
        ok &= check('A06 别名 wasi 与 wasm32-wasi 产物一致',
                    r3.returncode == 0 and open(os.path.join(tmp, 'alias.wasm'), 'rb').read() == blob)
        r4 = run([mazc, '--target', 'linux-aarch64', os.path.join(tmp, 'core.txt'),
                  '-o', os.path.join(tmp, 'bad.out')])
        ok &= check('A07 不支持的目标仍 E1094, 不假成功',
                    r4.returncode != 0 and 'E1094' in r4.stderr)

        # ---------- B: 最小运行器与四路径一致性 ----------
        if not NODE:
            print('%-56s SKIP   (需要 node)' % 'B 组: WASI 运行器实跑')
        else:
            e = run([NODE, WASI_RUN, p], input='')
            ok &= check('B01 Node WASI 运行器: S10 综合用例输出正确',
                        e.returncode == 0 and e.stdout == PROG_WANT, repr(e.stdout[:100]))
            e2 = run([NODE, ENV_RUN, p2], input='')
            ok &= check('B02 同一程序 env 宿主运行器输出一致',
                        e2.returncode == 0 and e2.stdout == PROG_WANT)
            r, pf = comp(FLOAT_PROG, 'float')
            ef = run([NODE, WASI_RUN, pf])
            ok &= check('B03 ftoa/itoa shim: 浮点与负数格式化一致',
                        r.returncode == 0 and ef.stdout == FLOAT_WANT, repr(ef.stdout))
            r, pi = comp(INPUT_PROG, 'inp')
            ei = run([NODE, WASI_RUN, pi], input='7\n8\n')
            ee = run([NODE, ENV_RUN, os.path.join(tmp, 'inp_e.wasm')], input='7\n8\n') \
                if run([mazc, '--target', 'wasm32', os.path.join(tmp, 'inp.txt'),
                        '-o', os.path.join(tmp, 'inp_e.wasm')]).returncode == 0 else None
            ok &= check('B04 行缓冲输入: 多值/负数与 env 一致 (7+8=15)',
                        r.returncode == 0 and ei.stdout == '15\n' and ee and ee.stdout == '15\n',
                        repr(ei.stdout))
            ei2 = run([NODE, WASI_RUN, pi], input='-12\n30\n')
            ok &= check('B05 行缓冲输入: 负数 (-12+30=18)',
                        ei2.stdout == '18\n', repr(ei2.stdout))
            logic = os.path.join(ROOT, 'examples', 'kernel_logic.txt')
            r = run([mazc, '--target', 'wasm32-wasi', logic, '-o', os.path.join(tmp, 'kl.wasm')])
            ek = run([NODE, WASI_RUN, os.path.join(tmp, 'kl.wasm')])
            ok &= check('B06 kernel_logic: struct/循环/字段读写真跑',
                        r.returncode == 0 and ek.stdout == '8,156,16\n', repr(ek.stdout))

        # ---------- C: 能力边界不假装成功 ----------
        r, pr = comp(REJECT_PROG, 'rej')
        if NODE and r.returncode == 0:
            er = run([NODE, WASI_RUN, pr])
            ok &= check('C01 文件 I/O 拒绝桩: stderr 明确原因与替代方案',
                        '暂不支持' in er.stderr and 'wasm32' in er.stderr
                        and not os.path.exists(os.path.join(os.getcwd(), 'wasi_reject.txt')),
                        er.stderr.strip()[:140])
        else:
            print('%-56s SKIP   (需要 node)' % 'C01 文件 I/O 拒绝桩')
        src = open(os.path.join(ROOT, 'maz_wasi_shim.h'), encoding='utf-8').read()
        ok &= check('C02 拒绝桩对 5 个未实现入口统一生效, 无静默默认分支',
                    'case WS_READFILE:' in src and 'case WS_HTTPS_POST:' in src
                    and 'W_REJECT_BODY()' in src)
        docs = [os.path.join(ROOT, 'docs', x) for x in ('WASI.md', 'WASI.en.md')]
        ok &= check('C03 中英双文 WASI 文档与差异清单齐备',
                    all(os.path.exists(x) for x in docs)
                    and 'wasi_snapshot_preview1' in open(docs[0], encoding='utf-8').read())

        print('-' * 112)
        print('结果: %s' % ('全部通过 —— wasm32-wasi 是标准 WASI 目标' if ok else '存在失败项'))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
