#!/usr/bin/env python3
"""Bakes proportional anti-aliased fonts (Inter, SIL OFL) into compact binary .fnt files.

    python tools/genfont2.py        # needs Pillow; output goes to user/fonts/ and is committed

File format (little endian):
    u32 magic 'FNT1' | i16 ascent | i16 descent | i16 line_height | u16 count
    count x { u32 codepoint, i16 bearing_x, i16 bearing_y, u16 w, u16 h, u16 advance, u32 offset }  (sorted)
    alpha blob: w*h bytes per glyph at 'offset' (relative to the start of the blob)
"""
import struct
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "tools" / "fonts"
OUT = ROOT / "user" / "fonts"

RANGES = [(0x20, 0x7E), (0xA0, 0x17F), (0x400, 0x45F), (0x490, 0x491),
          (0x2010, 0x2015), (0x2020, 0x2022), (0x2030, 0x2030), (0x2032, 0x2033), (0x2039, 0x203A), (0x20AC, 0x20AC), (0x2116, 0x2116), (0x2122, 0x2122), (0x2212, 0x2212),
          (0x2018, 0x201E), (0x2026, 0x2026),
          (0x2190, 0x2193), (0x2713, 0x2713)]
ASCII_ONLY = [(0x20, 0x7E)]

FONTS = [  # name, file, size, ranges
    ("ui",    "Inter-Regular.otf",  14, RANGES),
    ("ui-b",  "Inter-SemiBold.otf", 14, RANGES),
    ("ui-s",  "Inter-Regular.otf",  12, RANGES),
    ("ui-h",  "Inter-SemiBold.otf", 22, RANGES),
    ("ui-xl", "Inter-Regular.otf",  44, ASCII_ONLY),
    ("mono",  "JetBrainsMono-Regular.ttf", 15, RANGES + [(0x2500, 0x257F), (0x2580, 0x259F)]),   # terminal (OFL)
]


def bake(name, fname, size, ranges, src=SRC, out_dir=OUT):
    font = ImageFont.truetype(str(src / fname), size)
    ascent, descent = font.getmetrics()
    entries, blob = [], bytearray()
    for a, b in ranges:
        for cp in range(a, b + 1):
            ch = chr(cp)
            adv = int(round(font.getlength(ch)))
            bbox = font.getbbox(ch)
            if cp == 0x20 or bbox[2] <= bbox[0] or bbox[3] <= bbox[1]:
                entries.append((cp, 0, 0, 0, 0, adv, len(blob)))
                continue
            w, h = bbox[2] - bbox[0], bbox[3] - bbox[1]
            img = Image.new("L", (w, h), 0)
            ImageDraw.Draw(img).text((-bbox[0], -bbox[1]), ch, font=font, fill=255)
            entries.append((cp, bbox[0], ascent - bbox[1], w, h, adv, len(blob)))
            blob += img.tobytes()
    entries.sort()
    out = struct.pack("<4shhhH", b"FNT1", ascent, descent, ascent + descent, len(entries))
    for e in entries:
        out += struct.pack("<IhhHHHI", *e)
    out += bytes(blob)
    out_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / (name + ".fnt")).write_bytes(out)
    print("%-6s %2dpx  %3d glyphs  %6d bytes" % (name, size, len(entries), len(out)))


if __name__ == "__main__":
    for f in FONTS:
        bake(*f)
