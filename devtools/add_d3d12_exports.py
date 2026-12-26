"""Adds the two data exports D3D12SDKVersion and D3D12SDKPath to an executable, in a new section.

With them, Windows loads the Direct3D 12 runtime (and its debug layer) from the folder .\\D3D12\\ beside the executable
instead of the system's own; without that folder nothing changes. A development aid for rhi/native: this machine has no
Direct3D debug layer installed. Run it on the staged copy of the custom executable only, never on the plain-code image.

usage: python devtools/add_d3d12_exports.py C:\\FO4_dx12\\Fallout4.exe [sdk version, default 616]
"""
import struct, sys

def main(path, version):
    b = bytearray(open(path, 'rb').read())
    pe = struct.unpack_from('<I', b, 0x3c)[0]
    assert b[pe:pe + 4] == b'PE\0\0'
    nsec, = struct.unpack_from('<H', b, pe + 6)
    optsize, = struct.unpack_from('<H', b, pe + 20)
    opt = pe + 24
    assert struct.unpack_from('<H', b, opt)[0] == 0x20b, 'not a 64-bit image'
    image_base, = struct.unpack_from('<Q', b, opt + 24)
    sec_align, file_align = struct.unpack_from('<II', b, opt + 32)
    dirs = opt + 112
    exp_rva, exp_size = struct.unpack_from('<II', b, dirs)
    rel_rva, rel_size = struct.unpack_from('<II', b, dirs + 5 * 8)
    sect = opt + optsize
    secs = [struct.unpack_from('<8sIIIIIIHHI', b, sect + 40 * i) for i in range(nsec)]
    first_raw = min(s[4] for s in secs if s[4])
    assert sect + 40 * (nsec + 1) <= first_raw, 'no room for another section header'

    def off(rva):
        for s in secs:
            if s[2] <= rva < s[2] + max(s[1], s[3]):
                return rva - s[2] + s[4]
        raise ValueError(hex(rva))

    def cstr(rva):
        o = off(rva); return bytes(b[o:b.index(0, o)])

    # the exports the image already has
    (_, _, _, _, name_rva, base, nfunc, nname, funcs_rva, names_rva, ords_rva) = struct.unpack_from('<IIHHIIIIIII', b, off(exp_rva))
    funcs = list(struct.unpack_from('<%dI' % nfunc, b, off(funcs_rva)))
    names = [cstr(r) for r in struct.unpack_from('<%dI' % nname, b, off(names_rva))]
    ords = list(struct.unpack_from('<%dH' % nname, b, off(ords_rva)))
    if b'D3D12SDKVersion' in names:
        print('already has the exports'); return
    for f in funcs:
        assert not (exp_rva <= f < exp_rva + exp_size), 'forwarded exports are not handled'
    dll_name = cstr(name_rva)

    new_rva = max((s[2] + max(s[1], s[3]) + sec_align - 1) // sec_align * sec_align for s in secs)
    data = bytearray()
    def put(x):
        at = len(data); data.extend(x)
        while len(data) % 8: data.append(0)
        return new_rva + at
    # data first (outside the export directory's range, or the loader would read the entries as forwarders)
    path_rva = put(b'.\\D3D12\\\0')
    version_rva = put(struct.pack('<I', version))
    pointer_rva = put(struct.pack('<Q', image_base + path_rva))
    # base relocations: the old table plus one block for the pointer
    old_rel = bytes(b[off(rel_rva):off(rel_rva) + rel_size])
    page = pointer_rva & ~0xfff
    block = struct.pack('<IIHH', page, 12, (10 << 12) | (pointer_rva - page), 0)
    new_rel_rva = put(old_rel + block); new_rel_size = len(old_rel) + len(block)
    # the export directory
    all_names = sorted(list(zip(names, ords)) + [(b'D3D12SDKVersion', nfunc), (b'D3D12SDKPath', nfunc + 1)])
    funcs += [version_rva, pointer_rva]
    dir_start = len(data)
    table = 40
    funcs_at = table; names_at = funcs_at + 4 * len(funcs); ords_at = names_at + 4 * len(all_names)
    strings_at = ords_at + 2 * len(all_names)
    strings = bytearray(); name_rvas = []
    dll_at = strings_at; strings.extend(dll_name + b'\0')
    for n, _ in all_names:
        name_rvas.append(new_rva + dir_start + strings_at + len(strings)); strings.extend(n + b'\0')
    d = bytearray(struct.pack('<IIHHIIIIIII', 0, 0, 0, 0, new_rva + dir_start + dll_at, base, len(funcs), len(all_names),
                              new_rva + dir_start + funcs_at, new_rva + dir_start + names_at, new_rva + dir_start + ords_at))
    d += struct.pack('<%dI' % len(funcs), *funcs) + struct.pack('<%dI' % len(name_rvas), *name_rvas)
    d += struct.pack('<%dH' % len(all_names), *[o for _, o in all_names]) + strings
    new_exp_rva = put(d); new_exp_size = len(d)

    raw_size = (len(data) + file_align - 1) // file_align * file_align
    raw_at = (len(b) + file_align - 1) // file_align * file_align
    b.extend(b'\0' * (raw_at - len(b))); b.extend(data); b.extend(b'\0' * (raw_size - len(data)))
    struct.pack_into('<8sIIIIIIHHI', b, sect + 40 * nsec, b'.f4exp\0\0', len(data), new_rva, raw_size, raw_at, 0, 0, 0, 0, 0x40000040)
    struct.pack_into('<H', b, pe + 6, nsec + 1)
    struct.pack_into('<I', b, opt + 56, (new_rva + len(data) + sec_align - 1) // sec_align * sec_align)   # SizeOfImage
    struct.pack_into('<II', b, dirs, new_exp_rva, new_exp_size)
    struct.pack_into('<II', b, dirs + 5 * 8, new_rel_rva, new_rel_size)
    open(path, 'wb').write(b)
    print('added D3D12SDKVersion=%d and D3D12SDKPath to %s (%d exports now)' % (version, path, len(funcs)))

if __name__ == '__main__':
    main(sys.argv[1], int(sys.argv[2]) if len(sys.argv) > 2 else 616)
