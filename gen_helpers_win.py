#!/usr/bin/env python3
# 将 x86_64-w64-mingw32-gcc 编译的 maz_native_helpers_win.o 的 .text$mh_* 与 .rdata
# 拼成 PE 代码段可直接嵌入的字节数组, 解析 COFF IMAGE_REL_AMD64_REL32 重定位:
#   - 本地 .text$mh_* 调用 -> blob 内相对偏移
#   - .rdata 浮点常量      -> blob 内 rodata 偏移
#   - __imp_<Win32 API>    -> PE IAT 固定槽位 NC_PE_IAT(n) - NC_PE_CODE_ADDR
# 生成 maz_native_helpers_win.h (与 maz_native.h 中的 PE_* / NC_PE_* 宏保持一致)
import struct, sys

obj = sys.argv[1]
out = sys.argv[2]
data = open(obj, 'rb').read()
machine, nsec, _ts, symptr, nsyms, optsz, _chars = struct.unpack_from('<HHIIIHH', data, 0)
assert machine == 0x8664, 'need x86-64 COFF object'

# 字符串表
strtab_off = symptr + nsyms * 18
strtab_sz, = struct.unpack_from('<I', data, strtab_off)
strtab = data[strtab_off:strtab_off + strtab_sz]

def cstr(buf, off):
    e = buf.index(b'\0', off)
    return buf[off:e].decode('latin1')

def sym_name(raw):
    if raw[:4] == b'\0\0\0\0':
        so, = struct.unpack_from('<I', raw, 4)
        return cstr(strtab, so)
    return raw.split(b'\0')[0].decode('latin1')

secs = []
for i in range(nsec):
    off = 20 + i * 40
    nm = data[off:off + 8]
    if nm[:1] == b'/':
        so = int(nm[1:].split(b'\0')[0].decode())  # COFF 长节名 /nnnn 为十进制 ASCII
        name = cstr(strtab, so)
    else:
        name = cstr(nm, 0)
    (vsize, vaddr, raw_sz, raw_ptr, rel_ptr, lno_ptr, nrel, nlno, chars) = \
        struct.unpack_from('<IIIIIIHHI', data, off + 8)
    secs.append(dict(name=name, raw_sz=raw_sz, raw_ptr=raw_ptr, rel_ptr=rel_ptr, nrel=nrel))

syms = []
# 保持与符号表索引一一对应 (含辅助符号条目), 否则 rsym 会错位
for i in range(nsyms):
    off = symptr + i * 18
    raw = data[off:off + 8]
    val, secnum, _typ, _sclass, naux = struct.unpack_from('<IhHBB', data, off + 8)
    syms.append((sym_name(raw), secnum, val, naux))

ORDER = [
    'mh_alloc', 'mh_str_concat', 'mh_str_cmp', 'mh_str_at',
    'mh_str_set_at', 'mh_str_dup_n', 'mh_box_create', 'mh_box_len',
    'mh_box_at', 'mh_box_set', 'mh_box_push', 'mh_box_pop',
    'mh_box_clear', 'mh_ftoa', 'mh_itoa',
    'mh_scan_str', 'mh_scan_int', 'mh_readfile', 'mh_writefile',
    'mh_fr_path_ok',
    'mh_foreign_exec', 'mh_foreign_next_line', 'mh_foreign_atoi',
    'mh_foreign_atod', 'mh_foreign_char',
    # §8: let 变换舍入 helper (两侧 ORDER 必须一致)
    'mh_round',
    # https_* 直译 (禁长链后交给直译后端); 两侧 ORDER 必须一致
    'mh_https',
    # S8: 堆复用 / 统计 / 字符串 builder (两侧 ORDER 必须一致, 末尾追加)
    'mh_free', 'mh_heap_stat', 'mh_sb_new', 'mh_sb_append', 'mh_sb_finish',
    # S8+: 堆增长平台钩子 (两侧 ORDER 必须一致, 末尾追加)
    'mh_heap_map', 'mh_heap_unmap',
    # M2S10: core 层扩展 helper (数学/容器/字符串), 两侧 ORDER 必须一致
    'mh_box_sum', 'mh_box_reverse', 'mh_str_find',
]
text_secs = {s['name'][6:]: s for s in secs if s['name'].startswith('.text$mh_')}
rdata_secs = [s for s in secs if s['name'].startswith('.rdata')]

blob = bytearray()
func_off = {}
for fn in ORDER:
    s = text_secs[fn]
    func_off[fn] = len(blob)
    blob += data[s['raw_ptr']:s['raw_ptr'] + s['raw_sz']]
rdata_off = {}
for s in rdata_secs:
    pad = (-len(blob)) % 8
    blob += b'\0' * pad
    rdata_off[s['name']] = len(blob)
    blob += data[s['raw_ptr']:s['raw_ptr'] + s['raw_sz']]

IMPORTS = [
    'GetStdHandle', 'WriteFile', 'ExitProcess',
    'ReadFile', 'CreateFileA', 'GetFileSize', 'CloseHandle',
    'CreatePipe', 'SetHandleInformation', 'CreateProcessA',
    'PeekNamedPipe', 'WaitForSingleObject', 'GetExitCodeProcess',
    'TerminateProcess', 'GetTickCount',
    'VirtualAlloc', 'VirtualFree',
]
IAT_RVA = 0x1300    # 与 maz_native.h 的 NC_PE_IAT_RVA 一致 (P3 重布局)
CODE_RVA = 0x1400   # 与 NC_PE_CODE_RVA 一致; helper blob 从此处发射

reloc_count = 0
# S7: 记录 blob 内所有 "到 PE IAT 固定槽位" 的 REL32 位置, 供扩展代码档
# (代码段搬到堆之后) 时按新代码基址重算; blob 字节本身仍按 CODE_RVA 生成。
iat_patches = []   # (blob 内偏移, IMPORTS 索引)
for fn in ORDER:
    s = text_secs[fn]
    base = func_off[fn]
    for i in range(s['nrel']):
        r_off, rsym, rtype = struct.unpack_from('<IIH', data, s['rel_ptr'] + i * 10)
        assert rtype == 4, f'bad COFF reloc type {rtype} in {fn}'
        nm, secnum, val, _ = syms[rsym]
        if nm.startswith('.text$mh_') and nm[6:] in func_off:
            S = func_off[nm[6:]]
        elif nm == '.rdata':
            S = rdata_off['.rdata']
        elif nm.startswith('__imp_'):
            api = nm[6:]
            assert api in IMPORTS, f'unknown Win32 import {api}'
            # 目标绝对地址 = NC_IMAGE_BASE + IAT_RVA + idx*8; blob 起始 = NC_IMAGE_BASE + CODE_RVA
            S = IAT_RVA + IMPORTS.index(api) * 8 - CODE_RVA
            iat_patches.append((None, IMPORTS.index(api)))  # 偏移在下面按 P 填
        else:
            raise RuntimeError(f'unresolved sym {nm} in {fn}')
        P = base + r_off
        if iat_patches and iat_patches[-1][0] is None:
            iat_patches[-1] = (P, iat_patches[-1][1])
        # COFF REL32 的 addend 编码在指令原有 disp32 中 (如 comisd 0x10(%rip))
        in_place, = struct.unpack_from('<i', blob, P)
        disp = (S + in_place - (P + 4)) & 0xFFFFFFFF  # IMAGE_REL_AMD64_REL32
        struct.pack_into('<I', blob, P, disp)
        reloc_count += 1

lines = ['/* 由 maz_native_helpers_win.c + gen_helpers_win.py 自动生成, 请勿手改 */',
         '#ifndef MAZ_NATIVE_HELPERS_WIN_H', '#define MAZ_NATIVE_HELPERS_WIN_H',
         f'#define MAZ_HELPER_WIN_CODE_SIZE {len(blob)}',
         'static const unsigned char maz_helper_win_code[] = {']
for i in range(0, len(blob), 16):
    lines.append('    ' + ','.join(str(b) for b in blob[i:i + 16]) + ',')
lines += ['};', f'#define MAZ_HELPER_WIN_COUNT {len(ORDER)}',
          'static const uint32_t maz_helper_win_offs[MAZ_HELPER_WIN_COUNT] = {']
lines.append('    ' + ','.join(str(func_off[fn]) for fn in ORDER) + ',')
lines += ['};',
          f'#define MAZ_HELPER_WIN_IAT_PATCH_COUNT {len(iat_patches)}',
          'static const uint32_t maz_helper_win_iat_patch_offs[MAZ_HELPER_WIN_IAT_PATCH_COUNT] = {']
lines.append('    ' + ','.join(str(p) for p, _ in iat_patches) + ',')
lines += ['};',
          'static const uint8_t maz_helper_win_iat_patch_idx[MAZ_HELPER_WIN_IAT_PATCH_COUNT] = {']
lines.append('    ' + ','.join(str(i) for _, i in iat_patches) + ',')
lines += ['};', '#endif', '']
open(out, 'w').write('\n'.join(lines))
print(f'generated {out}: {len(blob)} bytes, {len(ORDER)} funcs, '
      f'{reloc_count} relocs patched, {len(iat_patches)} IAT patches exported')
