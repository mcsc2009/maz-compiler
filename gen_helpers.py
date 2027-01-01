#!/usr/bin/env python3
# 将 maz_native_helpers.o 的 .text.mh_* 与 .rodata* 拼成一段无重定位的字节数组,
# 解析所有 PC32/PLT32 重定位, 生成 maz_native_helpers.h
import struct, sys

# blob 从 nc_emit_helpers 起发射在代码段偏移 0; ELF 代码段 VMA 见
# maz_native.h 的 NC_ELF_CODE_ADDR, 必须与之一致。
BLOB_VMA = 0x400100

obj = sys.argv[1]
out = sys.argv[2]
data = open(obj, 'rb').read()
assert data[:4] == b'\x7fELF' and data[4] == 2

e_shoff, = struct.unpack_from('<Q', data, 0x28)
e_shentsize, e_shnum, e_shstrndx = struct.unpack_from('<HHH', data, 0x3A)
secs = []
for i in range(e_shnum):
    off = e_shoff + i * e_shentsize
    name, stype, flags, addr, offset, size, link, info, align, entsize = struct.unpack_from('<IIQQQQIIQQ', data, off)
    secs.append(dict(name=name, type=stype, offset=offset, size=size, link=link, info=info, entsize=entsize))
shstr = secs[e_shstrndx]
def sname(s):
    p = shstr['offset'] + s['name']
    e = data.index(b'\0', p)
    return data[p:e].decode()

for s in secs: s['sname'] = sname(s)
symtab = next(s for s in secs if s['sname'] == '.symtab')
strtab = secs[symtab['link']]
syms = []
for off in range(symtab['offset'], symtab['offset'] + symtab['size'], 24):
    nm, info, other, shndx, val, sz = struct.unpack_from('<IBBHQQ', data, off)
    p = strtab['offset'] + nm
    e = data.index(b'\0', p)
    syms.append((data[p:e].decode(), shndx, val, sz))

ORDER = [
    'mh_alloc', 'mh_str_concat', 'mh_str_cmp', 'mh_str_at',
    'mh_str_set_at', 'mh_str_dup_n', 'mh_box_create', 'mh_box_len',
    'mh_box_at', 'mh_box_set', 'mh_box_push', 'mh_box_pop',
    'mh_box_clear', 'mh_ftoa', 'mh_itoa',
    'mh_scan_str', 'mh_scan_int', 'mh_readfile', 'mh_writefile',
    # P4: 顺序必须与 gen_helpers_win.py 的 ORDER 一致 (两边共用 MH_IDX_* 索引)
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
assert not [s for s in secs if '.text.unlikely' in s['sname']], \
    'gcc 冷分区 (.text.unlikely.*) 会破坏 blob 内偏移; 请用 -fno-reorder-blocks-and-partition'
text_secs = {s['sname'][6:]: s for s in secs if s['sname'].startswith('.text.mh_')}
rodata_secs = [s for s in secs if s['sname'].startswith('.rodata')]

blob = bytearray()
func_off = {}
for fn in ORDER:
    s = text_secs[fn]
    func_off[fn] = len(blob)
    blob += data[s['offset']:s['offset'] + s['size']]
rodata_off = {}
for s in rodata_secs:
    rodata_off[s['sname']] = len(blob)
    pad = (-len(blob)) % 8
    blob += b'\0' * pad
    rodata_off[s['sname']] = len(blob)
    blob += data[s['offset']:s['offset'] + s['size']]
code_end = len(blob)

def sym_addr(idx, addend):
    nm, shndx, val, sz = syms[idx]
    if nm in func_off: return func_off[nm]
    if shndx < len(secs):
        s = secs[shndx]
        if s['sname'] in rodata_off:
            return rodata_off[s['sname']] + val + addend
        # -fno-pic 下 gcc 对内联跳转表/CSWTCH 会用无名 section symbol
        # 指向 .text.mh_xxx 自身, 按 blob 内偏移解析即可。
        if s['sname'].startswith('.text.mh_'):
            return func_off[s['sname'][6:]] + val + addend
    raise RuntimeError(f'unresolved sym {nm} shndx={shndx} addend={addend}')

reloc_count = 0
for s in secs:
    if s['sname'] not in ['.rela.text.' + x for x in text_secs] : continue
    target_name = s['sname'][11:]
    base = func_off[target_name]
    for off in range(s['offset'], s['offset'] + s['size'], 24):
        r_offset, r_info, r_addend = struct.unpack_from('<QQq', data, off)
        rtype = r_info & 0xFFFFFFFF
        rsym = r_info >> 32
        assert rtype in (1, 2, 4, 10, 11), f'bad rtype {rtype}'
        S = sym_addr(rsym, r_addend)   # blob 内偏移
        P = base + r_offset
        if rtype in (10, 11):
            # R_X86_64_32 / 32S: -fno-pic 下 gcc 对 rodata (跳转表/字符串)
            # 生成 32 位绝对地址; blob 运行时基址 = NC_ELF_CODE_ADDR。
            struct.pack_into('<I', blob, P, (BLOB_VMA + S) & 0xFFFFFFFF)
        else:
            struct.pack_into('<I', blob, P, (S - P) & 0xFFFFFFFF)
        reloc_count += 1

# gcc 对多路分支会生成 64 位绝对地址跳转表 (.rodata.mh_xxx),
# 其重定位为 R_X86_64_64, 位于 .rela.rodata.* 而非 .rela.text.*;
# 表项必须写成 blob 运行时的绝对地址 (BLOB_VMA + 目标 blob 内偏移),
# 否则 jmp *table 会跳到 0。
for s in secs:
    if not s['sname'].startswith('.rela.rodata'): continue
    target = s['sname'].replace('.rela.', '.', 1)
    assert target in rodata_off, f'unknown rodata {target}'
    base = rodata_off[target]
    for off in range(s['offset'], s['offset'] + s['size'], 24):
        r_offset, r_info, r_addend = struct.unpack_from('<QQq', data, off)
        rtype = r_info & 0xFFFFFFFF
        assert rtype == 1, f'bad rodata rtype {rtype}'
        S = sym_addr(r_info >> 32, r_addend)
        struct.pack_into('<Q', blob, base + r_offset, (BLOB_VMA + S) & 0xFFFFFFFFFFFFFFFF)
        reloc_count += 1

lines = ['/* 由 maz_native_helpers.c 自动生成, 请勿手改 */',
         '#ifndef MAZ_NATIVE_HELPERS_H', '#define MAZ_NATIVE_HELPERS_H',
         'enum {']
for fn in ORDER:
    lines.append(f'    MH_{fn[3:].upper()} = {func_off[fn]},')
lines += ['};', 'enum {']
for i, fn in enumerate(ORDER):
    lines.append(f'    MH_IDX_{fn[3:].upper()} = {i},')
lines += [f'    MH_COUNT = {len(ORDER)},', '};', f'#define MAZ_HELPER_CODE_SIZE {len(blob)}',
          'static const unsigned char maz_helper_code[] = {']
for i in range(0, len(blob), 16):
    lines.append('    ' + ','.join(str(b) for b in blob[i:i+16]) + ',')
lines += ['};', 'static const uint32_t maz_helper_offs[MH_COUNT] = {']
lines.append('    ' + ','.join(str(func_off[fn]) for fn in ORDER) + ',')
lines += ['};', '#endif', '']
open(out, 'w').write('\n'.join(lines))
print(f'generated {out}: {len(blob)} bytes, {len(ORDER)} funcs, {reloc_count} relocs patched')
