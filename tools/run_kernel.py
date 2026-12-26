#!/usr/bin/env python3
"""用 Unicorn 模拟执行 maz 编译出的 freestanding 内核 ELF,
拦截 COM1 端口 I/O (0x3FD 状态 / 0x3F8 数据), 捕获串口输出并校验。

依赖: pip install unicorn
用法: python3 tools/run_kernel.py <kernel.elf> [期望输出]
"""
import struct
import sys

try:
    from unicorn import (Uc, UC_ARCH_X86, UC_MODE_64,
                         UC_HOOK_INSN, UC_HOOK_CODE)
    from unicorn.x86_const import (UC_X86_INS_IN, UC_X86_INS_OUT,
                                   UC_X86_REG_RIP, UC_X86_REG_RSP)
except ImportError as e:
    # 作为模块被 test_kernel 导入时, 让调用方按 ImportError 优雅 SKIP;
    # 独立运行才提示安装并退出。
    if __name__ == '__main__':
        sys.stderr.write('需要 unicorn: pip install unicorn\n')
        sys.exit(2)
    raise ImportError('unicorn 未安装 (可选依赖)') from e


def load_elf(path):
    d = open(path, 'rb').read()
    if d[:4] != b'\x7fELF':
        raise ValueError('不是 ELF 文件')
    entry = struct.unpack_from('<Q', d, 24)[0]
    phoff = struct.unpack_from('<Q', d, 32)[0]
    phentsize, phnum = struct.unpack_from('<HH', d, 54)
    segs = []
    for i in range(phnum):
        off = phoff + i * phentsize
        p_type = struct.unpack_from('<I', d, off)[0]
        if p_type == 1:  # PT_LOAD
            p_offset, p_vaddr = struct.unpack_from('<QQ', d, off + 8)
            p_filesz, p_memsz = struct.unpack_from('<QQ', d, off + 32)
            segs.append((p_vaddr, d[p_offset:p_offset + p_filesz], p_memsz))
    return entry, segs


def emulate(path, max_insn=2000000):
    entry, segs = load_elf(path)
    uc = Uc(UC_ARCH_X86, UC_MODE_64)
    uc.mem_map(0, 16 * 1024 * 1024)
    for vaddr, data, memsz in segs:
        if data:
            uc.mem_write(vaddr, data)
    RET_ADDR = 0xF00000
    uc.mem_write(RET_ADDR - 8, struct.pack('<Q', RET_ADDR))
    uc.reg_write(UC_X86_REG_RSP, RET_ADDR - 8)

    out = bytearray()
    state = {'insn': 0, 'halted': False}

    def hook_in(uc, port, size, user_data):
        if (port & 0xFFFF) == 0x3FD:  # COM1 LSR: 发送缓冲区空 (bit5=1)
            return 0x20
        return 0

    def hook_out(uc, port, size, value, user_data):
        if (port & 0xFFFF) == 0x3F8:  # COM1 TX
            out.append(value & 0xFF)

    def hook_code(uc, address, size, user_data):
        state['insn'] += 1
        if address == RET_ADDR or state['insn'] >= max_insn:
            state['halted'] = True
            uc.emu_stop()
        if bytes(uc.mem_read(address, 1)) == b'\xf4':  # hlt
            state['halted'] = True
            uc.emu_stop()

    uc.hook_add(UC_HOOK_INSN, hook_in, None, 1, 0, UC_X86_INS_IN)
    uc.hook_add(UC_HOOK_INSN, hook_out, None, 1, 0, UC_X86_INS_OUT)
    uc.hook_add(UC_HOOK_CODE, hook_code)
    try:
        uc.emu_start(entry, RET_ADDR, count=max_insn)
    except Exception as e:
        sys.stderr.write(f'模拟异常: {e}\n')
    return out.decode('latin1'), state['insn']


def main():
    if len(sys.argv) < 2:
        sys.stderr.write('用法: python3 tools/run_kernel.py <kernel.elf> [期望输出]\n')
        return 2
    text, insn = emulate(sys.argv[1])
    print(f'执行指令数: {insn}')
    print(f'COM1 输出: {text!r}')
    if len(sys.argv) >= 3:
        want = sys.argv[2].replace('\\n', '\n')
        if text == want:
            print('验证通过: COM1 输出与预期逐字一致')
            return 0
        print(f'验证失败: 期望 {want!r}')
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
