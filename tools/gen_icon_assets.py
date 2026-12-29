#!/usr/bin/env python3
"""由 assets/maz-icon.svg 单源重新生成全部图标派生文件。

依赖: rsvg-convert (SVG 栅格化) + Pillow (ICO 打包 / RGBA 读取)。

产物:
  assets/maz.ico                       多尺寸 Windows 图标 (16..256, PNG 压缩条目)
  assets/maz-icon-light.svg           固定浅色反色版 (结构逐字相同)
  assets/hicolor/scalable/apps/maz.svg   Linux hicolor 主题图标 (主 SVG 副本)
  maz_icon_rgba.h                      64x64 RGBA 数组, 供 glfwSetWindowIcon 用

主视觉规格冻结于 assets/maz-icon.svg 的注释块; 本脚本只做栅格化与打包,
不改变几何。生成后请跑 tools/test_icon_assets.py 核对结构一致性。
"""
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ASSETS = os.path.join(ROOT, 'assets')
SVG = os.path.join(ASSETS, 'maz-icon.svg')
SIZES = [16, 24, 32, 48, 64, 128, 256]
DARK_LINE = '#1b1d22'   # 浅底用 (任务栏 / 资源管理器)
LIGHT_LINE = '#edeff3'  # 深底用 (IDE 暗色主题的窗口图标)


def need(cmd):
    if shutil.which(cmd) is None:
        sys.exit('缺少 %s, 无法生成图标素材' % cmd)


def fixed_color_svg(src, color):
    """rsvg 不吃 prefers-color-scheme: 去掉 <style> 块并把 currentColor 换成实色。"""
    s = re.sub(r'<style>.*?</style>', '', src, flags=re.S)
    assert 'currentColor' in s
    return s.replace('stroke="currentColor"', 'stroke="%s"' % color)


def raster(svg_text, size, out, tmp):
    p = os.path.join(tmp, 'in.svg')
    open(p, 'w', encoding='utf-8').write(svg_text)
    subprocess.run(['rsvg-convert', '-w', str(size), '-h', str(size), p, '-o', out], check=True)


def main():
    need('rsvg-convert')
    from PIL import Image
    src = open(SVG, encoding='utf-8').read()
    with tempfile.TemporaryDirectory() as tmp:
        # ---- 多尺寸 PNG -> ICO ----
        pngs = []
        for n in SIZES:
            p = os.path.join(tmp, 'maz_%d.png' % n)
            raster(fixed_color_svg(src, DARK_LINE), n, p, tmp)
            pngs.append(p)
            print('  导出 %3dx%-3d' % (n, n))
        Image.open(pngs[-1]).convert('RGBA').save(
            os.path.join(ASSETS, 'maz.ico'), format='ICO',
            sizes=[(n, n) for n in SIZES])
        d = open(os.path.join(ASSETS, 'maz.ico'), 'rb').read()
        _, typ, cnt = struct.unpack('<HHH', d[:6])
        assert typ == 1 and cnt == len(SIZES), 'ICO 条目数不对'
        print('  -> assets/maz.ico (%d 条目, %d B)' % (cnt, len(d)))

        # ---- GLFW 窗口图标 RGBA 数组 ----
        p = os.path.join(tmp, 'maz_64_light.png')
        raster(fixed_color_svg(src, LIGHT_LINE), 64, p, tmp)
        px = list(Image.open(p).convert('RGBA').getdata())
        assert len(px) == 64 * 64
        with open(os.path.join(ROOT, 'maz_icon_rgba.h'), 'w', encoding='utf-8') as f:
            f.write('''/* 由 assets/maz-icon.svg 栅格化生成 (64x64 RGBA), 供 GLFW 窗口图标使用。
 * 生成脚本: tools/gen_icon_assets.py —— 请勿手工编辑数组。
 * 主视觉单源仍是 assets/maz-icon.svg; 此处仅为避免引入 PNG 解码依赖。 */
#ifndef MAZ_ICON_RGBA_H
#define MAZ_ICON_RGBA_H
#define MAZ_ICON_W 64
#define MAZ_ICON_H 64
static const unsigned char maz_icon_rgba[MAZ_ICON_W * MAZ_ICON_H * 4] = {
''')
            for y in range(64):
                row = px[y * 64:(y + 1) * 64]
                f.write('    ' + ','.join('0x%02x' % v
                                         for r, g, b, a in row
                                         for v in (r, g, b, a)) + ',\n')
            f.write('};\n#endif /* MAZ_ICON_RGBA_H */\n')
        print('  -> maz_icon_rgba.h')

    # ---- 反色版: 结构逐字相同, 只换描边色 ----
    light = re.sub(r'\s*<style>.*?</style>', '', src, flags=re.S)
    light = light.replace('stroke="currentColor"', 'stroke="%s"' % LIGHT_LINE)
    # 保留主文件的规格注释, 只把颜色一行换成反色版说明
    light = light.replace(
        '颜色: currentColor, 随系统深浅主题自适应; 反色版见 maz-icon-light.svg -->',
        '颜色: 固定浅色 %s, 供深底场合; 主文件 maz-icon.svg 用 currentColor 自适应 -->'
        % LIGHT_LINE)
    open(os.path.join(ASSETS, 'maz-icon-light.svg'), 'w', encoding='utf-8').write(light)
    print('  -> assets/maz-icon-light.svg')

    # ---- hicolor scalable 主题图标: 主 SVG 副本 ----
    hic = os.path.join(ASSETS, 'hicolor', 'scalable', 'apps')
    os.makedirs(hic, exist_ok=True)
    shutil.copyfile(SVG, os.path.join(hic, 'maz.svg'))
    print('  -> assets/hicolor/scalable/apps/maz.svg')
    print('完成。')


if __name__ == '__main__':
    main()
