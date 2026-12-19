#!/usr/bin/env python3
"""Checks what a release gets: only OpenCodeNX.nro, unpacked.

    python3 tools/release_check.py <folder> <version>

The folder (the release job's download of the build's artifact) must hold
exactly one file, OpenCodeNX.nro, and it must be the app itself: an NRO
(NRO0 at 0x10), not a zip (GitHub's artifacts are zips; download-artifact
unpacks them), whose NACP names OpenCodeNX at that version, not OpenCodeNX
Dev Installer (devinstaller/, which is never in a release).

    python3 tools/release_check.py --file <path> <version>

checks one file the same way (the copy downloaded back from the release).
"""
import os
import struct
import sys

ZIP_MAGIC = (b"PK\x03\x04", b"PK\x05\x06", b"PK\x07\x08")


def fail(msg):
    print("::error::" + msg)
    sys.exit(1)


def nacp_field(nacp, at, size):
    return nacp[at:at + size].split(b"\0", 1)[0].decode("utf-8", "replace")


def check_nro(path, version):
    if os.path.islink(path) or not os.path.isfile(path):
        fail(f"{path} isn't a plain file.")
    with open(path, "rb") as f:
        data = f.read()
    if data[:4] in ZIP_MAGIC:
        fail(f"{path} is a zip, not the unpacked NRO.")
    if len(data) < 0x80 or data[0x10:0x14] != b"NRO0":
        fail(f"{path} isn't an NRO (no NRO0 at 0x10).")
    nro_size = struct.unpack_from("<I", data, 0x18)[0]
    if nro_size + 0x38 > len(data) or data[nro_size:nro_size + 4] != b"ASET":
        fail(f"{path} has no assets after its {nro_size} bytes of code (no icon, no NACP).")
    _icon_at, _icon_size, nacp_at, nacp_size = struct.unpack_from("<QQQQ", data, nro_size + 8)
    nacp = data[nro_size + nacp_at:nro_size + nacp_at + nacp_size]
    if nacp_size < 0x4000 or len(nacp) < 0x4000:
        fail(f"{path} has no NACP.")
    title = nacp_field(nacp, 0, 0x200)
    shown = nacp_field(nacp, 0x3060, 0x10)
    if title != "OpenCodeNX":
        fail(f"{path} is \"{title}\", not OpenCodeNX.")
    if shown != version:
        fail(f"{path} says it is version {shown}, not {version}.")
    print(f"{path}: OpenCodeNX {shown}, an unpacked NRO of {len(data)} bytes")


def main(argv):
    if len(argv) == 4 and argv[1] == "--file":
        check_nro(argv[2], argv[3])
        return
    if len(argv) != 3:
        print(__doc__.strip())
        sys.exit(2)
    folder, version = argv[1], argv[2]
    found = []
    for root, dirs, files in os.walk(folder):
        for name in dirs + files:
            found.append(os.path.relpath(os.path.join(root, name), folder))
    if sorted(found) != ["OpenCodeNX.nro"]:
        fail("The release would get " + (", ".join(sorted(found)) or "nothing") + "; it gets only OpenCodeNX.nro.")
    check_nro(os.path.join(folder, "OpenCodeNX.nro"), version)


if __name__ == "__main__":
    main(sys.argv)
