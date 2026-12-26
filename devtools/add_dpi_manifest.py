"""Makes the built Fallout4.exe declare that it handles high-DPI displays itself ("dpiAware"), in its own manifest.

Why: the original executable does not say so. On a display with Windows scaling (150 %, say) Windows then enlarges the
game's window, and at the display's full resolution only the top-left part of the picture fits on the screen. A
HIGHDPIAWARE compatibility flag in the registry hides that, but only for the one folder it was recorded for. With the
manifest the game is right in any folder, however it is started.

How: the manifest resource is written again, with the declaration, into the unused end of the .rsrc section; its entry
points there. No section moves in memory. mt.exe / UpdateResource cannot be used: they cut the .reloc section to its
directory size, and the executable builder keeps more than relocations in that section.

usage: python devtools/add_dpi_manifest.py <built Fallout4.exe>      (build_custom.ps1 runs it)
"""
import hashlib, struct, sys

ADD = (b'<application xmlns="urn:schemas-microsoft-com:asm.v3"><windowsSettings>'
       b'<dpiAware xmlns="http://schemas.microsoft.com/SMI/2005/WindowsSettings">true</dpiAware>'
       b'</windowsSettings></application>')


def sections(b):
    pe, = struct.unpack_from('<I', b, 0x3c)
    assert b[pe:pe + 4] == b'PE\0\0' and struct.unpack_from('<H', b, pe + 24)[0] == 0x20b, 'not a 64-bit image'
    n, = struct.unpack_from('<H', b, pe + 6)
    at = pe + 24 + struct.unpack_from('<H', b, pe + 20)[0]
    # (header offset, name, virtual size, virtual address, raw size, raw offset)
    return pe, [(at + 40 * i,) + struct.unpack_from('<8sIIII', b, at + 40 * i) for i in range(n)]


def main(path):
    b = bytearray(open(path, 'rb').read())
    pe, secs = sections(b)
    k = next(i for i, s in enumerate(secs) if s[1].rstrip(b'\0') == b'.rsrc')
    head, _, vsize, va, rsize, raw = secs[k]
    opt = pe + 24
    file_align, = struct.unpack_from('<I', b, opt + 36)

    def entry(directory, wanted):          # the first entry, or the one with this id: offset of its target, is it a directory
        named, ids = struct.unpack_from('<HH', b, raw + directory + 12)
        for i in range(named + ids):
            ident, to = struct.unpack_from('<II', b, raw + directory + 16 + 8 * i)
            if wanted is None or ident == wanted:
                return to & 0x7fffffff, bool(to & 0x80000000)
        raise SystemExit('no manifest resource in the executable')
    at, _ = entry(0, 24)                   # RT_MANIFEST
    at, _ = entry(at, 1)
    at, deeper = entry(at, None)
    assert not deeper
    rva, size = struct.unpack_from('<II', b, raw + at)
    text = bytes(b[raw + rva - va:raw + rva - va + size])
    if b'<dpiAware' in text:
        print('already declares dpiAware:', path); return
    end = text.rindex(b'</assembly>')
    text = text[:end] + ADD + text[end:]

    new_at = (vsize + 7) & ~7
    new_vsize = new_at + len(text)
    room = (secs[k + 1][3] if k + 1 < len(secs) else 1 << 32) - va
    assert new_vsize <= room, 'no room behind .rsrc in memory'
    new_rsize = max(rsize, (new_vsize + file_align - 1) // file_align * file_align)
    grow = new_rsize - rsize
    before = {i: hashlib.sha256(b[s[5]:s[5] + s[4]]).digest() for i, s in enumerate(secs) if i != k}

    b[raw + rsize:raw + rsize] = bytes(grow)
    b[raw + new_at:raw + new_at + len(text)] = text
    struct.pack_into('<II', b, raw + at, va + new_at, len(text))
    struct.pack_into('<I', b, head + 8, new_vsize)
    struct.pack_into('<I', b, head + 16, new_rsize)
    for i, s in enumerate(secs):
        if s[5] > raw:
            struct.pack_into('<I', b, s[0] + 20, s[5] + grow)
    init, = struct.unpack_from('<I', b, opt + 8)
    struct.pack_into('<I', b, opt + 8, init + grow)                         # SizeOfInitializedData
    struct.pack_into('<I', b, opt + 112 + 2 * 8 + 4, new_vsize)             # size of the resource directory
    dbg, dbg_size = struct.unpack_from('<II', b, opt + 112 + 6 * 8)         # debug entries carry file offsets
    for s in secs:
        if dbg and s[3] <= dbg < s[3] + s[4]:
            o = s[5] + (grow if s[5] > raw else 0) + dbg - s[3]
            for i in range(dbg_size // 28):
                p, = struct.unpack_from('<I', b, o + 28 * i + 24)
                if p > raw:
                    struct.pack_into('<I', b, o + 28 * i + 24, p + grow)

    _, now = sections(b)
    for i, s in enumerate(now):
        assert s[3] == secs[i][3], 'a section moved'
        assert i == k or hashlib.sha256(b[s[5]:s[5] + s[4]]).digest() == before[i], 'section %d changed' % i
    open(path, 'wb').write(b)
    print('dpiAware added to the manifest of %s; the other %d sections are unchanged' % (path, len(secs) - 1))


if __name__ == '__main__':
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    main(sys.argv[1])
