#!/usr/bin/env python3
# M1S3: --target 精确分派与「假成功」防线 (断言二进制头字段, 不看成功文案)。
# 自包含: 临时目录内编译 mazc, 不依赖运行时库/交叉工具链/wine。
import os, sys, re, subprocess, tempfile, shutil

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = '''main {
  out ==> "hi" ==> next.
}
'''


def elf_ok(d):
    return (len(d) >= 20 and d[:4] == b'\x7fELF' and d[4] == 2 and d[5] == 1
            and int.from_bytes(d[18:20], 'little') == 62)


def pe_ok(d):
    if len(d) < 64 or d[:2] != b'MZ': return False
    off = int.from_bytes(d[0x3c:0x40], 'little')
    return (off + 8 <= len(d) and d[off:off+4] == b'PE\0\0'
            and int.from_bytes(d[off+4:off+6], 'little') == 0x8664)


def wasm_ok(d):
    return len(d) >= 8 and d[:4] == b'\0asm' and d[4:8] == b'\x01\0\0\0'


def main():
    tmp = tempfile.mkdtemp(prefix='maz_target_')
    ok = True
    try:
        def run(args, **kw):
            return subprocess.run(args, cwd=tmp, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, text=True, **kw)

        def check(name, cond, detail=''):
            nonlocal ok
            ok &= bool(cond)
            print('%-64s %-5s %s' % (name, 'OK' if cond else 'FAIL', detail))

        mazc = os.path.join(tmp, 'mazc')
        def build(out, src=None):
            return run(['gcc', '-O2', '-std=c99', '-w', '-D_GNU_SOURCE',
                        '-I', ROOT, src or os.path.join(ROOT, 'mazc.c'), '-o', out, '-lm'])

        r = build(mazc)
        if r.returncode:
            print('编译 mazc 失败:\n' + r.stderr[-2000:]); return 1
        csrc = open(os.path.join(ROOT, 'mazc.c'), encoding='utf-8').read()
        with open(os.path.join(tmp, 't.maz'), 'w', encoding='utf-8') as f: f.write(SRC)

        def comp(target, out, extra=()):
            p = os.path.join(tmp, out)
            if os.path.exists(p): os.remove(p)
            args = [mazc, *extra]
            if target: args += ['--target', target]
            r = run(args + ['t.maz', '-o', out])
            d = open(p, 'rb').read() if os.path.exists(p) else None
            return r, d

        # ---------- A. 支持的目标: 断言二进制头字段 ----------
        for tag, tgt, verifier in (('A01 linux-x86_64', 'linux-x86_64', elf_ok),
                                   ('A02 linux 别名', 'linux', elf_ok),
                                   ('A03 windows-x86_64', 'windows-x86_64', pe_ok),
                                   ('A04 windows 别名', 'windows', pe_ok),
                                   ('A05 wasm32', 'wasm32', wasm_ok),
                                   ('A06 wasm 别名', 'wasm', wasm_ok)):
            r, d = comp(tgt, 'a.out')
            check('%s 产出正确头字段' % tag,
                  r.returncode == 0 and d is not None and verifier(d),
                  r.stderr.strip()[:100])
        r, d = comp(None, 'd.out')
        check('A07 未指定 --target 按宿主推导 (Linux x86-64 → e_machine=62)',
              r.returncode == 0 and d is not None and elf_ok(d), r.stderr.strip()[:100])

        # ---------- B. 不支持的目标: 一律明确失败, 不产产物 ----------
        bad = ('linux-aarch64', 'aarch64', 'arm64', 'riscv64', 'riscv',
               'macos', 'macos-arm64', 'darwin', 'linux-riscv64', 'bogus-target')
        for t in bad:
            r, d = comp(t, 'b.out')
            check('B01 %s 报 E1094/非 0/无产物' % t,
                  r.returncode != 0 and '[E1094]' in r.stderr
                  and d is None and '编译成功' not in r.stdout,
                  r.stderr.strip().splitlines()[0][:110] if r.stderr.strip() else '')
        check('B02 E1094 文案列出支持清单',
              'linux-x86_64 / windows-x86_64 / wasm32' in
              comp('aarch64', 'b2.out')[0].stderr, '')
        # 三路径 + --force-c 语义一致
        for mode in ((), ('-C',), ('-S',), ('-c',), ('--force-c',)):
            tag = ' '.join(mode) or '默认直译'
            r, d = comp('linux-aarch64', 'c.out', mode)
            extras = [os.path.join(tmp, x) for x in ('c.out.ll', 't.ll', 'c.out')]
            check('B03 %s 同样 E1094 拒绝, 不假成功' % tag,
                  r.returncode != 0 and '[E1094]' in r.stderr
                  and not any(os.path.exists(x) for x in extras), r.stderr.strip()[:100])

        # ---------- C. 显式 target 与输出后缀冲突 ----------
        r, d = comp('wasm', 'x.exe')
        check('C01 --target wasm + .exe 冲突报 E1094, 无产物',
              r.returncode != 0 and '[E1094]' in r.stderr and d is None,
              r.stderr.strip()[:110])
        r, d = comp('windows', 'x.wasm')
        check('C02 --target windows + .wasm 冲突报 E1094, 无产物',
              r.returncode != 0 and '[E1094]' in r.stderr and d is None,
              r.stderr.strip()[:110])
        r, d = comp('linux', 'x.wasm')
        check('C03 --target linux + .wasm 也拒绝 (不靠后缀猜)',
              r.returncode != 0 and '[E1094]' in r.stderr, '')
        r, d = comp('wasm', 'x.wasm')
        check('C04 一致后缀不误伤', r.returncode == 0 and d is not None and wasm_ok(d), '')

        # ---------- D. 结构断言: 精确表 + 文件头兜底 ----------
        check('D01 目标解析走精确表 (无 strstr 模糊回退)',
              'static const MazTargetEnt g_targets[]' in csrc
              and 'strcmp(raw, g_targets[i].name) == 0' in csrc
              and 'M1S3' in csrc, '')
        check('D02 校验在 main 唯一入口, 覆盖所有 CLI 模式',
              'maz_target_resolve(target_raw, output, &tk, &canon)' in csrc
              and csrc.count('maz_target_resolve(') == 2, '')
        check('D03 成功分支有产物头校验 (魔数/e_machine/Machine)',
              'if (!maz_verify_output_header(output, nkind)) return 1;' in csrc
              and 'h[18] == 62' in csrc and "ph[4] == 0x64 && ph[5] == 0x86" in csrc, '')
        check('D04 新 E 码登记到稳定表',
              '{1094, "目标架构不支持或与输出格式冲突"}' in csrc
              and '{1095, "产物文件头与目标格式不符"}' in csrc, '')
        check('D05 --help 目标行不再宣称 aarch64/riscv64/macos',
              '--target <目标>' in csrc and 'linux/windows/macos/arm64/riscv64' not in csrc, '')

        # ---------- E. 动态夹具: 兜底真能拦住假成功 ----------
        # 把校验调用改成传错 kind (声明 PE 却产 ELF), 重编后应 E1095 且删产物
        marker = 'if (!maz_verify_output_header(output, nkind)) return 1;'
        assert marker in csrc
        broken = csrc.replace(marker,
                              'if (!maz_verify_output_header(output, MAZ_NATIVE_PE)) return 1;')
        bp = os.path.join(tmp, 'broken.c')
        open(bp, 'w', encoding='utf-8').write(broken)
        bmazc = os.path.join(tmp, 'mazc_broken')
        br = build(bmazc, bp)
        if br.returncode == 0:
            p = os.path.join(tmp, 'fx.out')
            if os.path.exists(p): os.remove(p)
            fr = run([bmazc, 't.maz', '-o', 'fx.out'])
            check('E01 文件头不符报 E1095/删产物/不回退 C',
                  fr.returncode != 0 and '[E1095]' in fr.stderr
                  and not os.path.exists(p) and '自动回退' not in fr.stderr,
                  fr.stderr.strip().replace('\n', ' | ')[:140])
        else:
            check('E01 文件头不符报 E1095/删产物/不回退 C', False, br.stderr[-200:])

        print('-' * 100)
        print('结果: %s —— M1S3 --target 分派有头字段断言与假成功防线覆盖'
              % ('全部通过' if ok else '有失败项'))
        return 0 if ok else 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
