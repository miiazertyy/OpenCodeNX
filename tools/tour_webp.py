#!/usr/bin/env python3
"""Makes the README's animated WebP from the frames `opencodenx-ui --tour DIR`
records (DIR/frames/NNNN.png and frames.txt, "NNNN.png <ms>" per line).

    python3 tools/tour_webp.py DIR/frames assets/tour.webp [--width 960] [--quality 82]

Needs Pillow with WebP.
"""
import argparse
import os
import sys

from PIL import Image


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("frames", help="the folder with frames.txt")
    ap.add_argument("out", help="the .webp to write")
    ap.add_argument("--width", type=int, default=960, help="scale to this width (0 keeps the size)")
    ap.add_argument("--quality", type=int, default=82, help="WebP quality, 0-100")
    ap.add_argument("--lossless", action="store_true", help="lossless frames")
    a = ap.parse_args()

    entries = []
    with open(os.path.join(a.frames, "frames.txt")) as f:
        for line in f:
            name, ms = line.split()
            entries.append((name, int(ms)))
    if not entries:
        sys.exit("no frames in " + a.frames)
    images, durations = [], []
    for name, ms in entries:
        im = Image.open(os.path.join(a.frames, name)).convert("RGB")
        if a.width and im.width != a.width:
            im = im.resize((a.width, round(im.height * a.width / im.width)), Image.LANCZOS)
        images.append(im)
        durations.append(ms)
    durations[-1] = max(durations[-1], 1500)   # rest on the last frame before it loops
    images[0].save(a.out, save_all=True, append_images=images[1:], duration=durations, loop=0,
                   lossless=a.lossless, quality=a.quality, method=6, minimize_size=True, allow_mixed=not a.lossless)
    print("%s: %d frames, %.1f s, %d bytes" % (a.out, len(images), sum(durations) / 1000, os.path.getsize(a.out)))


if __name__ == "__main__":
    main()
