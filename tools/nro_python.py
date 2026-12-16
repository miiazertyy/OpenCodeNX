#!/usr/bin/env python3
"""Appends python-wasi.zip (CPython for WASI) to OpenCodeNX.nro.

The runtime goes after the NRO's assets (icon, NACP, romfs), with a footer
python3 finds it by (src/core/nxsh_python.cpp):

    [python-wasi.zip][u64 unpacked size][u64 zip size]["OCNXPY01"]

The loader and the Homebrew Menu read the NRO by its header and its assets
section, so the bytes after them change nothing there, and a mini-app
exported from the app (src/core/miniapp.cpp) copies only up to the assets'
end, so it goes without Python. Run again, it replaces the runtime the NRO
carries; with --strip it only takes it off.

Usage: tools/nro_python.py OpenCodeNX.nro [python-wasi.zip | --strip]
"""
import os
import struct
import sys
import zipfile

MAGIC = b"OCNXPY01"
FOOTER = 24


def strip(nro):
    with open(nro, "r+b") as f:
        f.seek(0, os.SEEK_END)
        end = f.tell()
        if end < FOOTER:
            return 0
        f.seek(end - FOOTER)
        foot = f.read(FOOTER)
        if foot[16:] != MAGIC:
            return 0
        size = struct.unpack("<Q", foot[8:16])[0]
        cut = end - FOOTER - size
        if cut < 0:
            sys.exit(f"{nro}: its Python footer is damaged")
        f.truncate(cut)
        return end - cut


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__.strip().splitlines()[-1])
    nro, what = sys.argv[1], sys.argv[2]
    with open(nro, "rb") as f:
        head = f.read(0x20)
    if head[0x10:0x14] != b"NRO0":
        sys.exit(f"{nro} is not an .nro")
    removed = strip(nro)
    if what == "--strip":
        print(f"{nro}: {removed} bytes of Python taken off" if removed else f"{nro} carries no Python")
        return
    with zipfile.ZipFile(what) as z:
        names = z.namelist()
        if "python/python.wasm" not in names:
            sys.exit(f"{what} is not a python-wasi.zip (no python/python.wasm in it)")
        unpacked = sum(i.file_size for i in z.infolist())
    data = open(what, "rb").read()
    with open(nro, "ab") as f:
        f.write(data)
        f.write(struct.pack("<QQ", unpacked, len(data)))
        f.write(MAGIC)
    print(f"{nro}: CPython added ({len(data)} bytes, {unpacked} unpacked)")


if __name__ == "__main__":
    main()
