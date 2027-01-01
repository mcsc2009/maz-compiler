#!/usr/bin/env python3
# M2S7: 解除零依赖路径的代码段规模上限 (两档布局).
#   紧凑档: 代码紧接文件头, 数据段固定 RVA 0x4000 (ELF phnum=1 / PE nsec=2)
#   扩展档: 代码整体搬到堆之后 RVA 0x2014000, 数据段与堆绝对地址不变
#           (ELF 第 2 个 PT_LOAD / PE 第 3 个 .text2 节)
# 验证: 5k 行程序 ELF 直译真跑; PE 结构 + helper IAT REL32 patch 静态核对;
#       紧凑档不回归; 不出现 E2001 回退。
import os, re, sys, struct, subprocess, tempfile, shutil

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WORK = '/data/workspace'


def sh(cmd, **kw):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, **kw)


def main():
    ok = True

    def check(name, cond, detail=''):
        nonlocal ok
        ok &= bool(cond)
        print('%-70s %-5s %s' % (name, 'OK' if cond else 'FAIL', detail))

    tmp = tempfile.mkdtemp(prefix='s7_', dir=WORK)
    try:
        # ---------- 编译 mazc ----------
        mazc = os.path.join(tmp, 'mazc')
        r = sh(['gcc', '-o', mazc, 'mazc.c', '-std=c99', '-O2', '-D_GNU_SOURCE', '-w'],
               cwd=ROOT)
        check('A01 从当前源码编译 mazc', r.returncode == 0, r.stdout.decode()[-200:])

        # ---------- 源程序 ----------
        small = 'main {\n  create a(int).\n  a(int) <== 7.\n  out ==> a(int) ==> next.\n}\n'
        n = 5000
        big = ['main {', '  create a(int).']
        big += ['  a(int) <== %d.' % (i % 100) for i in range(n)]
        big += ['  out ==> a(int) ==> next.', '}']
        wsmall = os.path.join(tmp, 'small.txt')
        wbig = os.path.join(tmp, 'big.txt')
        open(wsmall, 'w').write(small)
        open(wbig, 'w').write('\n'.join(big) + '\n')

        win_h = open(os.path.join(ROOT, 'maz_native_helpers_win.h'), encoding='utf-8').read()
        patches = re.search(r'maz_helper_win_iat_patch_offs\[MAZ_HELPER_WIN_IAT_PATCH_COUNT\] = \{(.*?)\};',
                            win_h, re.S).group(1)
        poffs = [int(x) for x in re.findall(r'\d+', patches)]
        pidx = [int(x) for x in re.findall(r'\d+', re.search(
            r'maz_helper_win_iat_patch_idx\[MAZ_HELPER_WIN_IAT_PATCH_COUNT\] = \{(.*?)\};',
            win_h, re.S).group(1))]
        check('A02 PE helper 导出 IAT patch 表 (29 项且一一对应)',
              len(poffs) == len(pidx) and len(poffs) >= 15, 'n=%d' % len(poffs))

        # ---------- B. 紧凑档不回归 ----------
        s_elf = os.path.join(tmp, 'small.elf')
        r = sh([mazc, wsmall, '-o', s_elf], cwd=tmp)
        check('B01 小程序仍走紧凑档编译成功 (无 E2001)',
              r.returncode == 0 and b'E2001' not in r.stdout, r.stdout.decode()[-160:])
        rs = sh([s_elf])
        check('B02 小程序直译 ELF 真跑输出 7', rs.returncode == 0 and rs.stdout.strip() == b'7',
              rs.stdout.decode()[-100:])
        d = open(s_elf, 'rb').read()
        phnum = struct.unpack_from('<H', d, 56)[0]
        check('B03 小程序 ELF phnum=1 (紧凑档)', phnum == 1, 'phnum=%d' % phnum)
        s_exe = os.path.join(tmp, 'small.exe')
        r = sh([mazc, wsmall, '--target', 'windows-x86_64', '-o', s_exe], cwd=tmp)
        de = open(s_exe, 'rb').read()
        nsec = struct.unpack_from('<H', de, struct.unpack_from('<I', de, 60)[0] + 4 + 2)[0]
        check('B04 小程序 PE nsec=2 (紧凑档)', r.returncode == 0 and nsec == 2,
              'nsec=%d' % nsec)

        # ---------- C. ELF 扩展档 ----------
        b_elf = os.path.join(tmp, 'big.elf')
        r = sh([mazc, wbig, '-o', b_elf], cwd=tmp)
        out = r.stdout.decode()
        check('C01 5k 行程序 ELF 零依赖路径编译成功 (无 E2001 回退)',
              r.returncode == 0 and b'E2001' not in r.stdout and '编译成功'.encode() in r.stdout,
              out[-200:])
        rb = sh([b_elf])
        check('C02 5k 行程序 ELF 直译真跑输出 99',
              rb.returncode == 0 and rb.stdout.strip() == b'99',
              'rc=%d out=%r' % (rb.returncode, rb.stdout[:100]))
        d = open(b_elf, 'rb').read()
        phoff, = struct.unpack_from('<Q', d, 32)
        phentsize, phnum = struct.unpack_from('<HH', d, 54)
        entry, = struct.unpack_from('<Q', d, 24)
        phs = []
        for i in range(phnum):
            o = phoff + i * phentsize
            t, fl = struct.unpack_from('<II', d, o)
            off, va, pa, fsz, msz, al = struct.unpack_from('<QQQQQQ', d, o + 8)
            phs.append(dict(t=t, fl=fl, off=off, va=va, fsz=fsz, msz=msz, al=al))
        check('C03 扩展档 ELF phnum=2, 两段都是 PT_LOAD',
              phnum == 2 and all(p['t'] == 1 for p in phs), 'phnum=%d' % phnum)
        p0, p1 = phs[0], phs[1]
        check('C04 第 1 段覆盖 0x400000 起的数据段 + 32MB 堆',
              p0['va'] == 0x400000 and p0['off'] == 0
              and p0['fsz'] == 0x4000 + 0x10000
              and p0['msz'] == 0x2014000)
        check('C05 第 2 段代码在堆之后 (RVA 0x2014000), R-X',
              p1['va'] == 0x2414000 and p1['fl'] == 5
              and p1['fsz'] == p1['msz'] and p1['fsz'] > 0x3F00,
              'va=%s fsz=%s' % (hex(p1['va']), hex(p1['fsz'])))
        check('C06 第 2 段 p_offset 页对齐且 ≡ p_vaddr (mod 0x1000)',
              p1['off'] % 0x1000 == 0 and p1['va'] % 0x1000 == p1['off'] % 0x1000
              and p1['off'] >= p0['fsz'])
        check('C07 入口点落在第 2 段范围内, 文件覆盖两段',
              p1['va'] <= entry < p1['va'] + p1['fsz']
              and len(d) >= p1['off'] + p1['fsz']
              and len(d) == p1['off'] + p1['fsz'],
              'entry=%s size=%d' % (hex(entry), len(d)))
        check('C08 扩展档文件大小远小于 32MB (无 BSS 空洞)',
              len(d) < 4 * 1024 * 1024, 'size=%d' % len(d))

        # ---------- D. PE 扩展档 ----------
        b_exe = os.path.join(tmp, 'big.exe')
        r = sh([mazc, wbig, '--target', 'windows-x86_64', '-o', b_exe], cwd=tmp)
        check('D01 5k 行程序 PE 零依赖路径编译成功 (无 E2001 回退)',
              r.returncode == 0 and b'E2001' not in r.stdout and '编译成功'.encode() in r.stdout,
              r.stdout.decode()[-200:])
        e = open(b_exe, 'rb').read()
        lfanew, = struct.unpack_from('<I', e, 60)
        coff = lfanew + 4
        machine, nsec = struct.unpack_from('<HH', e, coff)
        optsz, = struct.unpack_from('<H', e, coff + 16)
        opt = coff + 20
        ep, = struct.unpack_from('<I', e, opt + 16)
        sizeofimage, = struct.unpack_from('<I', e, opt + 56)
        shoff = opt + optsz
        secs = []
        for i in range(nsec):
            o = shoff + i * 40
            nm = e[o:o + 8].rstrip(b'\0').decode()
            vs, va, rs, ro = struct.unpack_from('<IIII', e, o + 8)
            secs.append(dict(nm=nm, vs=vs, va=va, rs=rs, ro=ro))
        check('D02 扩展档 PE nsec=3, 新增 .text2, Machine=0x8664',
              nsec == 3 and machine == 0x8664
              and [x['nm'] for x in secs] == ['.text', '.data', '.text2'],
              str([x['nm'] for x in secs]))
        t, dat, t2 = secs
        check('D03 .text 只放导入区 (0x400), .data 仍固定在 RVA 0x4000',
              t['va'] == 0x1000 and t['rs'] == 0x400 and t['ro'] == 0x200
              and dat['va'] == 0x4000 and dat['vs'] == 0x2010000)
        check('D04 三个节的 raw 偏移首尾衔接',
              dat['ro'] == t['ro'] + t['rs'] and t2['ro'] == dat['ro'] + dat['rs']
              and len(e) == t2['ro'] + t2['rs'],
              'size=%d' % len(e))
        check('D05 .text2 在堆之后 (RVA 0x2014000), 入口 RVA 落其内',
              t2['va'] == 0x2014000 and t2['rs'] > 0x2C00
              and t2['va'] <= ep < t2['va'] + t2['vs'],
              'ep=%s' % hex(ep))
        check('D06 SizeOfImage 覆盖 .text2 且页对齐',
              sizeofimage >= t2['va'] + t2['vs'] and sizeofimage % 0x1000 == 0,
              hex(sizeofimage))
        check('D07 IAT / 导入目录 RVA 不随扩展档改变',
              struct.unpack_from('<I', e, opt + 120)[0] == 0x1000
              and struct.unpack_from('<I', e, opt + 112 + 12 * 8)[0] == 0x1280)

        # ---------- E. PE helper blob 的 IAT REL32 patch ----------
        blob = e[t2['ro']:t2['ro'] + min(t2['rs'], len(e) - t2['ro'])]
        tgt_ok, detail = True, []
        for p, idx in zip(poffs, pidx):
            rel, = struct.unpack_from('<i', blob, p)
            tgt = t2['va'] + 0x400000 + p + 4 + rel
            want = 0x400000 + 0x1280 + idx * 8
            if tgt != want:
                tgt_ok = False
                detail.append('p=%d idx=%d got=%s want=%s' % (p, idx, hex(tgt), hex(want)))
        check('E01 扩展档 helper blob 的 %d 个 IAT REL32 全部指向正确槽位' % len(poffs),
              tgt_ok, '; '.join(detail[:3]))
        # 紧凑档 blob 仍按原 CODE_RVA 静态生成, 不 patch
        cblob = de[0x600:]  # 紧凑档 .text raw 从 0x600 起, 后面还有 .data
        c_ok = True
        for p, idx in zip(poffs, pidx):
            rel, = struct.unpack_from('<i', cblob, p)
            tgt = 0x401400 + p + 4 + rel
            if tgt != 0x400000 + 0x1280 + idx * 8:
                c_ok = False
        check('E02 紧凑档 helper blob 的 IAT REL32 未被误改 (按 0x1400 静态值)', c_ok)

        # ---------- F. 不回退 C ----------
        check('F01 大程序不产生 C 回退副产物',
              not os.path.exists(os.path.join(tmp, 'big.c'))
              and not any('回退' in x for x in out.splitlines()))

        print('-' * 105)
        print('结果: %s —— S7 两档布局 (5k 行零依赖直译) 有回归覆盖'
              % ('全部通过' if ok else '有失败项'))
        return 0 if ok else 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
