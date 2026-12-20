#!/usr/bin/env python3
"""nsp_uncompress.py IN.nsp OUT.nsp

Rewrites an ExeFS (PFS0) so that its NSO ("main") has uncompressed
segments. elf2nso compresses them with LZ4, which Brotli can't shrink much
further; uncompressed, the app's romfs packs the chat agent in about a
fifth less space (1.27 MB instead of 1.60 MB with Brotli), and the
sysmodule in 190 KB instead of 234. Atmosphère's loader reads either form. Every segment is checked
against the SHA-256 the NSO carries.
"""
import hashlib
import struct
import sys


def lz4_block(src, size):
    dst = bytearray()
    i, n = 0, len(src)
    while i < n:
        tok = src[i]
        i += 1
        lit = tok >> 4
        if lit == 15:
            while True:
                b = src[i]
                i += 1
                lit += b
                if b != 255:
                    break
        dst += src[i:i + lit]
        i += lit
        if i >= n:
            break
        off = src[i] | (src[i + 1] << 8)
        i += 2
        ml = tok & 15
        if ml == 15:
            while True:
                b = src[i]
                i += 1
                ml += b
                if b != 255:
                    break
        ml += 4
        start = len(dst) - off
        if off <= 0 or start < 0:
            raise ValueError("bad LZ4 match")
        if off >= ml:
            dst += dst[start:start + ml]
        else:
            for k in range(ml):
                dst.append(dst[start + k])
    if len(dst) != size:
        raise ValueError("LZ4 block gave %d bytes, wanted %d" % (len(dst), size))
    return bytes(dst)


def uncompress_nso(nso):
    if nso[:4] != b"NSO0":
        raise ValueError("not an NSO")
    flags = struct.unpack_from("<I", nso, 0xC)[0]
    segs = []
    for k in range(3):
        foff, moff, size = struct.unpack_from("<III", nso, 0x10 + 0x10 * k)
        fsize = struct.unpack_from("<I", nso, 0x60 + 4 * k)[0]
        data = nso[foff:foff + fsize]
        if flags & (1 << k):
            data = lz4_block(data, size)
        if len(data) != size:
            raise ValueError("segment %d: %d bytes, wanted %d" % (k, len(data), size))
        if flags & (8 << k):
            want = nso[0xA0 + 0x20 * k:0xC0 + 0x20 * k]
            if hashlib.sha256(data).digest() != want:
                raise ValueError("segment %d: SHA-256 differs" % k)
        segs.append((foff, data))
    head = bytearray(nso[:min(s[0] for s in segs)])   # the header and the module name
    struct.pack_into("<I", head, 0xC, flags & ~7)
    out = bytearray(head)
    for k, (_, data) in enumerate(segs):
        struct.pack_into("<I", out, 0x10 + 0x10 * k, len(out))
        struct.pack_into("<I", out, 0x60 + 4 * k, len(data))
        out += data
    return bytes(out)


def read_pfs0(b):
    if b[:4] != b"PFS0":
        raise ValueError("not a PFS0")
    count, strsize = struct.unpack_from("<II", b, 4)
    strtab = b[0x10 + 0x18 * count:0x10 + 0x18 * count + strsize]
    base = 0x10 + 0x18 * count + strsize
    files = []
    for i in range(count):
        off, size, name_off = struct.unpack_from("<QQI", b, 0x10 + 0x18 * i)
        name = strtab[name_off:strtab.index(b"\0", name_off)].decode()
        files.append((name, b[base + off:base + off + size]))
    return files, strtab


def write_pfs0(files, strtab):
    out = bytearray(b"PFS0" + struct.pack("<II", len(files), len(strtab)) + b"\0" * 4)
    off = 0
    names = []
    for name, data in files:
        names.append(strtab.index(name.encode() + b"\0"))
    for (name, data), name_off in zip(files, names):
        out += struct.pack("<QQII", off, len(data), name_off, 0)
        off += len(data)
    out += strtab
    for _, data in files:
        out += data
    return bytes(out)


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    with open(sys.argv[1], "rb") as f:
        files, strtab = read_pfs0(f.read())
    files = [(n, uncompress_nso(d) if n == "main" else d) for n, d in files]
    out = write_pfs0(files, strtab)
    # Read back: the same files, the NSO whole.
    again, _ = read_pfs0(out)
    assert [n for n, _ in again] == [n for n, _ in files]
    uncompress_nso(dict(again)["main"])
    with open(sys.argv[2], "wb") as f:
        f.write(out)


if __name__ == "__main__":
    main()
