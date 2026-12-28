import sys, struct

def parse_pe(data):
    e_lfanew = struct.unpack('<I', data[0x3C:0x40])[0]
    num_sections = struct.unpack('<H', data[e_lfanew+6:e_lfanew+8])[0]
    opt_size = struct.unpack('<H', data[e_lfanew+20:e_lfanew+22])[0]
    image_base = struct.unpack('<Q', data[e_lfanew+24+24:e_lfanew+24+32])[0]
    size_of_image = struct.unpack('<I', data[e_lfanew+24+56:e_lfanew+24+60])[0]
    sec_off = e_lfanew + 24 + opt_size
    sections = []
    for i in range(num_sections):
        off = sec_off + i*40
        name = data[off:off+8].split(b'\x00')[0].decode('ascii', 'replace')
        vsize, vaddr, rsize, raddr = struct.unpack('<IIII', data[off+8:off+24])
        sections.append({'name': name, 'vaddr': vaddr, 'vsize': vsize, 'raddr': raddr, 'rsize': rsize})
    def rva_to_off(rva):
        for s in sections:
            if s['vaddr'] <= rva < s['vaddr'] + max(s['vsize'], s['rsize']):
                return s['raddr'] + (rva - s['vaddr'])
        return None
    return image_base, size_of_image, sections, rva_to_off

def find_strings(data, sections, rva_to_off, needles):
    res = {}
    for n in needles:
        nb = n.encode('ascii') + b'\x00'
        occ = []
        start = 0
        while True:
            i = data.find(nb, start)
            if i < 0: break
            rva = None
            for s in sections:
                if s['raddr'] <= i < s['raddr'] + s['rsize']:
                    rva = s['vaddr'] + (i - s['raddr'])
                    break
            if rva is not None:
                occ.append((rva, i))
            start = i + 1
        res[n] = occ
    return res

def xrefs_to(data, sections, rva_to_off, target_rva, text_section):
    ts = text_section
    base_rva = ts['vaddr']
    off = ts['raddr']
    size = ts['rsize']
    end = off + size
    hits = []
    i = off
    while i + 7 <= end:
        b0 = data[i]
        if (b0 in (0x48, 0x4c)) and data[i+1] == 0x8d and (data[i+2] & 0xc7) == 0x05:
            disp = struct.unpack('<i', data[i+3:i+7])[0]
            insn_rva = base_rva + (i - off)
            target = (insn_rva + 7) + disp
            if target == target_rva:
                hits.append(insn_rva)
            i += 7
            continue
        i += 1
    return hits

def main(path):
    with open(path, 'rb') as f:
        data = f.read()
    image_base, size_of_image, sections, rva_to_off = parse_pe(data)
    print('size', len(data))
    print('image_base', hex(image_base))
    print('size_of_image', hex(size_of_image))
    print('sections:')
    for s in sections:
        print(f"  {s['name']}: vaddr={s['vaddr']:#x} vsize={s['vsize']:#x} raddr={s['raddr']:#x} rsize={s['rsize']:#x}")

    text_sec = next(s for s in sections if s['name'] == '.text')
    rdata_sec = next((s for s in sections if s['name'] == '.rdata'), None)

    needles = ['game', 'DataModel', 'Humanoid', 'WalkSpeed', 'Players', 'Workspace',
               'LocalPlayer', 'Character', 'FindFirstChild', 'GetService']
    print('\n=== string occurrences ===')
    occs = find_strings(data, sections, rva_to_off, needles)
    for n, os_ in occs.items():
        print(f'  {n!r}: {len(os_)} occ')
        for rva, foff in os_[:8]:
            print(f'      RVA {rva:#x} (file {foff:#x})')

    print('\n=== xrefs (lea rip-rel) to key strings ===')
    for n in ['DataModel', 'Humanoid', 'WalkSpeed', 'Players', 'Workspace', 'LocalPlayer', 'Character', 'FindFirstChild', 'GetService']:
        for rva, foff in occs.get(n, [])[:4]:
            xs = xrefs_to(data, sections, rva_to_off, rva, text_sec)
            if xs:
                print(f'  string {n!r} @ {rva:#x} <- xrefs: ' + ', '.join(f'{x:#x}' for x in xs[:12]))

    print('\n=== vtable clusters in .rdata (>=6 consecutive .text ptrs) ===')
    if rdata_sec:
        off = rdata_sec['raddr']
        size = rdata_sec['rsize']
        base_rva = rdata_sec['vaddr']
        end = off + size
        i = off
        if i % 8: i += 8 - (i % 8)
        clusters = []
        run_start_off = i
        run_rvas = []
        while i + 8 <= end:
            q = struct.unpack('<Q', data[i:i+8])[0]
            rva = q - image_base
            target_off = rva_to_off(rva)
            in_text = target_off is not None and text_sec['raddr'] <= target_off < text_sec['raddr'] + text_sec['rsize']
            if in_text:
                if not run_rvas:
                    run_start_off = i
                run_rvas.append((rva, i))
            else:
                if len(run_rvas) >= 6:
                    clusters.append((run_start_off, list(run_rvas)))
                run_rvas = []
            i += 8
        if len(run_rvas) >= 6:
            clusters.append((run_start_off, list(run_rvas)))
        print(f'  found {len(clusters)} clusters')
        for soff, rv in clusters[:25]:
            rva = base_rva + (soff - rdata_sec['raddr'])
            print(f'  cluster @ rva {rva:#x} (file {soff:#x}) len={len(rv)} first={rv[0][0]:#x}')

if __name__ == '__main__':
    main(sys.argv[1])
