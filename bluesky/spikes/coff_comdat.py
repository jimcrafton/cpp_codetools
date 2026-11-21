import struct, sys
def comdats(path):
    d = open(path, 'rb').read()
    machine, nsec, _, symptr, nsym, optsz, _ = struct.unpack_from('<HHIIIHH', d, 0)
    secs = []
    off = 20 + optsz
    for i in range(nsec):
        name, vsize, vaddr, rawsize, rawptr, relptr, lnptr, nrel, nln, chars = struct.unpack_from('<8sIIIIIIHHI', d, off + 40 * i)
        secs.append((name.rstrip(b'\0').decode('latin1'), rawsize, chars))
    strtab = symptr + 18 * nsym
    def sname(raw):
        if raw[:4] == b'\0\0\0\0':
            o = struct.unpack('<I', raw[4:])[0]
            e = d.index(b'\0', strtab + o)
            return d[strtab + o:e].decode('latin1')
        return raw.rstrip(b'\0').decode('latin1')
    out = {}   # section index (1-based) -> symbol name
    i = 0
    while i < nsym:
        raw, value, secnum, typ, cls, aux = struct.unpack_from('<8sIhHBB', d, symptr + 18 * i)
        if cls == 2 and secnum > 0 and (typ >> 4) == 2:   # external, function
            out.setdefault(secnum, sname(raw))
        i += 1 + aux
    res = []
    for idx, (n, size, chars) in enumerate(secs, 1):
        if chars & 0x1000 and (chars & 0x20):   # COMDAT + code
            res.append((out.get(idx, '?'), size))
    return res
if __name__ == '__main__':
    r = comdats(sys.argv[1])
    print(len(r), 'comdat code sections', sum(s for _, s in r), 'bytes')
    for n, s in sorted(r, key=lambda x: -x[1])[:12]:
        print(s, n[:110])
