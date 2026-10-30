#!/usr/bin/env python3
"""Bakes the icon pack (user/icons/icons.pak) from tools/icons_src.

    python tools/genicons.py        # needs Pillow and PyMuPDF; the .pak is committed

Sources:
  * Fluent UI System Icons (SVG, monochrome, MIT, (c) Microsoft) -> alpha masks that are tinted with the theme colour
  * the app icons are drawn by tools/flac_icons.py (our own artwork)

Pack format (little endian):
    'ICP1' | u32 count | count x { char name[24], u8 kind (0 = alpha mask, 1 = BGRA), u8 pad, u16 size, u32 offset } | data
    mask data: size*size bytes; BGRA data: size*size*4 bytes (straight alpha); offsets are from the start of the file.
"""
import struct
import sys
from pathlib import Path

import pymupdf
from PIL import Image

import flac_icons

sys.path.insert(0, str(Path(__file__).resolve().parent))
ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "tools" / "icons_src"
OUT = ROOT / "user" / "icons" / "icons.pak"

GLYPH_SIZES = [16, 20, 24]
APP_SIZES = [16, 20, 24, 32, 40, 48, 64]

GLYPHS = {   # name -> svg file
    "up": "ic_fluent_arrow_up_24_regular", "left": "ic_fluent_arrow_left_24_regular", "right": "ic_fluent_arrow_right_24_regular",
    "sync": "ic_fluent_arrow_sync_24_regular", "reload": "ic_fluent_arrow_clockwise_24_regular", "add": "ic_fluent_add_24_regular",
    "delete": "ic_fluent_delete_24_regular", "search": "ic_fluent_search_24_regular", "power": "ic_fluent_power_24_regular",
    "close": "ic_fluent_dismiss_24_regular", "min": "ic_fluent_subtract_24_regular", "max": "ic_fluent_maximize_24_regular",
    "restore": "ic_fluent_square_multiple_24_regular", "chev_r": "ic_fluent_chevron_right_24_regular",
    "chev_d": "ic_fluent_chevron_down_24_regular", "check": "ic_fluent_checkmark_24_regular", "person": "ic_fluent_person_24_filled",
    "list": "ic_fluent_text_bullet_list_24_regular", "grid": "ic_fluent_grid_24_regular", "rename": "ic_fluent_rename_24_regular",
    "save": "ic_fluent_save_24_regular", "settings": "ic_fluent_settings_24_regular", "display": "ic_fluent_desktop_24_regular",
    "brush": "ic_fluent_color_24_regular", "keyboard": "ic_fluent_keyboard_24_regular", "info": "ic_fluent_info_24_regular",
    "clock": "ic_fluent_clock_24_regular", "chart": "ic_fluent_data_bar_vertical_24_regular", "notepad": "ic_fluent_notepad_24_regular",
    "globe": "ic_fluent_globe_24_regular", "lock": "ic_fluent_lock_closed_24_regular", "star": "ic_fluent_star_24_regular",
    "home": "ic_fluent_home_24_filled", "folder": "ic_fluent_folder_24_regular", "file": "ic_fluent_document_24_regular",
}

def glyph(svg_name, size):
    doc = pymupdf.open(str(SRC / "svg" / (svg_name + ".svg")))
    page = doc[0]
    zoom = size / max(page.rect.width, page.rect.height)
    pix = page.get_pixmap(matrix=pymupdf.Matrix(zoom, zoom), alpha=True)
    img = Image.frombytes("RGBA", (pix.width, pix.height), pix.samples).getchannel("A")
    canvas = Image.new("L", (size, size), 0)
    canvas.paste(img, ((size - img.width) // 2, (size - img.height) // 2))
    return canvas.tobytes()


def bgra(img, size):
    im = img.resize((size, size), Image.LANCZOS)
    r, g, b, a = im.split()
    return Image.merge("RGBA", (b, g, r, a)).tobytes()


def main():
    entries, blob = [], bytearray()
    for name, svg in GLYPHS.items():
        for size in GLYPH_SIZES:
            entries.append(("g." + name, 0, size, len(blob)))
            blob += glyph(svg, size)
    for name in flac_icons.APPS:
        img = flac_icons.app_image(name)
        for size in APP_SIZES:
            entries.append(("app." + name, 1, size, len(blob)))
            blob += bgra(img, size)
    header = 8 + 32 * len(entries)
    out = bytearray(b"ICP1" + struct.pack("<I", len(entries)))
    for name, kind, size, off in entries:
        out += struct.pack("<24sBBHI", name.encode(), kind, 0, size, header + off)
    out += blob
    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_bytes(out)
    print("%d icons, %d bytes -> %s" % (len(entries), len(out), OUT.relative_to(ROOT)))


if __name__ == "__main__":
    main()
