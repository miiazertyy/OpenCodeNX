#!/usr/bin/env python3
"""pack_js.py DIR: puts a folder's .js files together in a few packs, for the
NRO's romfs (the Makefile runs it before Brotli, which does better on many
files at once: about 90 KB for Node's library).

DIR/pack0, DIR/pack1... hold the files one after the other, and DIR/index has a
line for each: its name (without .js), its pack, where it starts and its size.
The .js files are removed. What every node loads comes first, so a small script
unpacks one pack (read_node_lib in src/core/nxsh_js.cpp).
"""
import os
import sys

SIZE = 512 * 1024   # a pack is full from here on

FIRST = """
bootstrap events util internal_inspect util_types path internal_options
internal_process_warning internal_assert internal_errors internal_validators
internal_util tty stream internal_streams_operators internal_event_target
internal_streams_end_of_stream internal_streams_utils internal_streams_compose
internal_streams_pipeline internal_streams_destroy internal_streams_duplex
internal_streams_legacy internal_streams_readable buffer
internal_buffer_binding internal_buffer internal_streams_add_abort_signal
internal_util_debuglog internal_streams_state string_decoder
internal_streams_from internal_streams_writable stream_promises
internal_streams_transform internal_streams_passthrough
internal_streams_duplexpair fs
""".split()


def main():
    folder = sys.argv[1]
    names = sorted(n[:-3] for n in os.listdir(folder) if n.endswith(".js"))
    names = [n for n in FIRST if n in names] + [n for n in names if n not in FIRST]
    packs, index = [bytearray()], []
    for name in names:
        with open(os.path.join(folder, name + ".js"), "rb") as f:
            data = f.read()
        if len(packs[-1]) >= SIZE:
            packs.append(bytearray())
        index.append(f"{name} {len(packs) - 1} {len(packs[-1])} {len(data)}\n")
        packs[-1] += data
    for i, pack in enumerate(packs):
        with open(os.path.join(folder, f"pack{i}"), "wb") as f:
            f.write(pack)
    with open(os.path.join(folder, "index"), "w", encoding="utf-8") as f:
        f.write("".join(index))
    for name in names:
        os.remove(os.path.join(folder, name + ".js"))


if __name__ == "__main__":
    main()
