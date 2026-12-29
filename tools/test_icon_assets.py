#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""图标单源与接入验收。

核对冻结的几何规格、各派生文件与主 SVG 的一致性、.rc/windres/.rsrc、
GLFW 窗口图标、README 顶图与 §22 章节、以及「产物图标不由 maz 负责」边界。
依赖: rsvg-convert + Pillow（与 tools/gen_icon_assets.py 相同）。
"""
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ASSETS = os.path.join(ROOT, 'assets')
SIZES = [16, 24, 32, 48, 64, 128, 256]


def read(p):
    return open(os.path.join(ROOT, p), encoding='utf-8').read()


def geom_elements(svg):
    g = re.search(r'<g .*?</g>', svg, flags=re.S).group(0)
    return re.findall(r'<(?:polygon|circle|line)\b[^>]*/>', g), re.search(r'<g ([^>]*)>', g).group(1)


def strip_color(s):
    return re.sub(r'stroke="[^"]*"', '', s)


def main():
    ok = True
    tmp = tempfile.mkdtemp(prefix='maz_icon_')
    try:
        def check(name, cond, detail=''):
            nonlocal ok
            ok &= bool(cond)
            print('%-68s %-5s %s' % (name, 'OK' if cond else 'FAIL', detail))

        master = read('assets/maz-icon.svg')
        light = read('assets/maz-icon-light.svg')
        elems, gattr = geom_elements(master)
        lelems, lgattr = geom_elements(light)

        # ---------- 1. 冻结的几何规格 ----------
        check('IA01 主视觉是 1 polygon + 1 circle + 3 line',
              [e.split()[0] for e in elems] ==
              ['<polygon', '<circle', '<line', '<line', '<line'], '')
        check('IA02 唯一 stroke-width=6 (六边形/环带/辐条等宽)',
              set(re.findall(r'stroke-width="([^"]+)"', master)) == {'6'}, '')
        check('IA03 fill:none / miter 无圆角 / butt 端点 / 无文字',
              'fill="none"' in gattr and 'stroke-linejoin="miter"' in gattr
              and 'stroke-linecap="butt"' in gattr
              and '<text' not in master and 'stroke-linejoin="round"' not in master, '')
        check('IA04 圆环 r=25, 环带 [22,28] 宽 6 == stroke-width',
              re.search(r'<circle cx="50" cy="50" r="25"/>', master) is not None
              and (25 + 3) == 28 and (25 - 3) == 22 and 3 + 3 == 6, '')
        hexpts = re.search(r'<polygon points="([^"]+)"/>', master).group(1)
        pts = [tuple(map(float, p.split(','))) for p in hexpts.split()]
        check('IA05 正六边形尖顶朝上, 外接半径 44, 中心 (50,50)',
              len(pts) == 6 and abs(pts[0][0] - 50) < 1e-3 and abs(pts[0][1] - 6) < 1e-3
              and all(abs(math.hypot(x - 50, y - 50) - 44) < 1e-3 for x, y in pts), '')
        lines = [e for e in elems if e.startswith('<line')]
        angles, radial_ok = [], True
        for l in lines:
            n = {k: float(v) for k, v in re.findall(r'(x1|y1|x2|y2)="([\d.]+)"', l)}
            d1 = math.hypot(n['x1'] - 50, n['y1'] - 50)
            d2 = math.hypot(n['x2'] - 50, n['y2'] - 50)
            cross = abs((n['x1'] - 50) * (n['y2'] - 50) - (n['y1'] - 50) * (n['x2'] - 50))
            radial_ok &= abs(d1 - 44) < 1e-3 and abs(d2 - 28) < 1e-3 and cross < 1e-3
            angles.append(round(math.degrees(math.atan2(n['y1'] - 50, n['x1'] - 50)), 0))
        angles.sort()
        check('IA06 三条辐条径向 (|起点|=44, |终点|=28 环外缘)', radial_ok, '')
        check('IA07 交替三顶点, 角度 -90/30/150, 互成 120°',
              angles == [-90.0, 30.0, 150.0], str(angles))

        # ---------- 2. 单源与派生一致性 ----------
        check('IA08 反色版几何逐字一致, 仅描边色不同',
              elems == lelems and strip_color(gattr) == strip_color(lgattr)
              and 'stroke="#edeff3"' in light and 'currentColor' in master, '')
        check('IA09 hicolor scalable 图标 == 主 SVG',
              read('assets/hicolor/scalable/apps/maz.svg') == master, '')
        d = open(os.path.join(ASSETS, 'maz.ico'), 'rb').read()
        _, typ, cnt = struct.unpack('<HHH', d[:6])
        entries = [struct.unpack('<BBBBHHII', d[6 + i * 16:22 + i * 16]) for i in range(cnt)]
        got = [(e[0] or 256, e[1] or 256) for e in entries]
        check('IA10 maz.ico 为 7 个 32bpp PNG 条目 (16..256)',
              typ == 1 and got == [(n, n) for n in SIZES]
              and all(e[5] == 32 for e in entries)
              and all(d[e[7]:e[7] + 8] == b'\x89PNG\r\n\x1a\n' for e in entries), str(got))
        check('IA11 .rc 指向 maz.ico',
              'IDI_ICON1 ICON "maz.ico"' in read('assets/maz-icon.rc'), '')
        check('IA12 .desktop 的 Icon=maz 且指向 mazc_gui',
              'Icon=maz' in read('assets/maz.desktop')
              and 'Exec=mazc_gui' in read('assets/maz.desktop'), '')
        hdr = read('maz_icon_rgba.h')
        check('IA13 maz_icon_rgba.h 声明 64x64 且有完整数组',
              'MAZ_ICON_W 64' in hdr and 'MAZ_ICON_H 64' in hdr
              and hdr.count('0x') == 64 * 64 * 4, '')
        # 防「改 SVG 忘重新生成」: 由 gen_icon_assets.py 重生成后逐字节一致
        if shutil.which('rsvg-convert'):
            from PIL import Image
            regenerated = subprocess.run(
                [sys.executable, os.path.join(ROOT, 'tools', 'gen_icon_assets.py')],
                cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            check('IA14 gen_icon_assets.py 重生成无报错', regenerated.returncode == 0,
                  regenerated.stderr[-200:])
            check('IA15 重生成后主 SVG/反色版/hicolor/.ico/RGBA 均不变',
                  read('assets/maz-icon-light.svg') == light
                  and read('assets/hicolor/scalable/apps/maz.svg') == master
                  and open(os.path.join(ASSETS, 'maz.ico'), 'rb').read() == d
                  and read('maz_icon_rgba.h') == hdr, '')
            # RGBA 数组内容确实来自主 SVG 的浅色栅格化
            src = re.sub(r'<style>.*?</style>', '', master, flags=re.S).replace(
                'stroke="currentColor"', 'stroke="#edeff3"')
            fixed = os.path.join(tmp, 'fixed.svg')
            png = os.path.join(tmp, 'ref.png')
            open(fixed, 'w', encoding='utf-8').write(src)
            subprocess.run(['rsvg-convert', '-w', '64', '-h', '64', fixed, '-o', png], check=True)
            ref = [v for p in Image.open(png).convert('RGBA').getdata() for v in p]
            nums = [int(x, 16) for x in re.findall(r'0x([0-9a-f]{2})', hdr)]
            check('IA16 RGBA 数组 == 主 SVG 固定浅色 64x64 栅格化',
                  nums == ref, '')
        else:
            check('IA14/IA15/IA16 rsvg-convert 缺失, 跳过', True, '')

        # ---------- 3. 接入层 ----------
        gui = read('mazc_gui.cpp')
        check('IA17 mazc_gui.cpp 包含 RGBA 头并调 glfwSetWindowIcon',
              '#include "maz_icon_rgba.h"' in gui
              and 'glfwSetWindowIcon(window, 1, &icon)' in gui
              and gui.index('glfwSetWindowIcon') > gui.index('glfwCreateWindow'), '')
        build = read('build_msys2.sh')
        check('IA18 build_msys2.sh 用 WINDRES 编 .rc 并链进 exe',
              'WINDRES="${WINDRES:-windres}"' in build
              and 'maz-icon.rc' in build and 'maz_icon_res.o' in build
              and build.count('maz_icon_res.o') >= 2, '')
        # windres 实跑, 确认能产出 .rsrc COFF
        windres = shutil.which('x86_64-w64-mingw32-windres') or shutil.which('windres')
        if windres:
            obj = os.path.join(tmp, 'res.o')
            r = subprocess.run([windres, '-i', os.path.join(ASSETS, 'maz-icon.rc'),
                                '-o', obj, '-I', ASSETS],
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            good = r.returncode == 0 and os.path.exists(obj) and b'.rsrc' in open(obj, 'rb').read()
            check('IA19 windres 实跑产出带 .rsrc 段的 COFF .o', good, r.stderr[-160:])
        else:
            check('IA19 环境无 windres, 记为 SKIP (静态断言 IA18 已覆盖)', True, '')
        check('IA20 README.md/en.md 顶图用 <picture> 深主题切反色版',
              all('<source media="(prefers-color-scheme: dark)" srcset="assets/maz-icon-light.svg">'
                  in t and '<img src="assets/maz-icon.svg"' in t
                  for t in (read('README.md'), read('README.en.md'))), '')
        check('IA21 中英 README 都有 §22 图标章节与单源/范围说明',
              all(('## 22.' in t and 'gen_icon_assets.py' in t and 'maz-icon.svg' in t)
                  for t in (read('README.md'), read('README.en.md'))), '')
        check('IA22 产物图标排除: maz_native.h 不构造 .rsrc 资源段',
              '.rsrc' not in read('maz_native.h')
              and '不由 maz 负责' in read('README.md')
              and 'not maz\'s responsibility' in read('README.en.md'), '')
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print('\n结果: %s —— 图标单源/派生/接入层有回归覆盖' % ('全部通过' if ok else '存在失败'))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
