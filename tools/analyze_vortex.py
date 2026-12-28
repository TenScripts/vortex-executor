import sys, struct

def rva_to_off(data, rva):
    e_lfanew = struct.unpack('<I', data[0x3C:0x40])[0]
    num_sections = struct.unpack('<H', data[e_lfanew+6:e_lfanew+8])[0]
    opt_size = struct.unpack('<H', data[e_lfanew+20:e_lfanew+22])[0]
    sec_off = e_lfanew + 24 + opt_size
    for i in range(num_sections):
        off = sec_off + i*40
        vsize, vaddr, rsize, raddr = struct.unpack('<IIII', data[off+8:off+24])
        if vaddr <= rva < vaddr + max(vsize, rsize):
            return raddr + (rva - vaddr)
    return None

def main(path):
    with open(path, 'rb') as f:
        data = f.read()
    print('size', len(data))
    e_lfanew = struct.unpack('<I', data[0x3C:0x40])[0]
    image_base = struct.unpack('<Q', data[e_lfanew+24+24:e_lfanew+24+32])[0]
    print('image_base', hex(image_base))
    size_of_image = struct.unpack('<I', data[e_lfanew+24+56:e_lfanew+24+60])[0]
    print('size_of_image', hex(size_of_image))

    print('\n=== instance string cluster RVA 0x59c2000 (0x600 bytes) ===')
    off = rva_to_off(data, 0x59c2000)
    chunk = data[off:off+0x600]
    for i in range(0, len(chunk), 16):
        hexs = ' '.join(f'{b:02x}' for b in chunk[i:i+16])
        asc = ''.join(chr(b) if 32 <= b < 127 else '.' for b in chunk[i:i+16])
        print(f'{0x59c2000+i:08x}  {hexs:<47}  {asc}')

    print('\n=== guard str RVA 0x7a128c0 (64 bytes) ===')
    off = rva_to_off(data, 0x7a128c0)
    print(data[off:off+64])

    try:
        import capstone
        md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        print('\n=== disasm around 0x2321600..0x23216a0 ===')
        off = rva_to_off(data, 0x2321600)
        code = data[off:off+0xa0]
        for ins in md.disasm(code, 0x2321600):
            print(f'{ins.address:08x}: {ins.mnemonic} {ins.op_str}')
    except Exception as e:
        print('capstone unavailable:', e)

    for rva in [0x5322f90, 0x5326330, 0x59c2000]:
        off = rva_to_off(data, rva)
        print(f'\nRVA {rva:#x} off {off:#x} first 16 bytes: {data[off:off+16].hex()}')

if __name__ == '__main__':
    main(sys.argv[1])
