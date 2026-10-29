#!/usr/bin/env python3
"""Bakes the icon pack (user/icons/icons.pak) from tools/icons_src.

    python tools/genicons.py        # needs Pillow and PyMuPDF; the .pak is committed

Sources (both MIT, (c) Microsoft):
  * Fluent UI System Icons (SVG, monochrome)  -> alpha masks that are tinted with the theme colour
  * Fluent Emoji 3D (PNG)                      -> colour icons used for the apps

Pack format (little endian):
    'ICP1' | u32 count | count x { char name[24], u8 kind (0 = alpha mask, 1 = BGRA), u8 pad, u16 size, u32 offset } | data
    mask data: size*size bytes; BGRA data: size*size*4 bytes (straight alpha); offsets are from the start of the file.
"""
import struct
from pathlib import Path

import pymupdf
from PIL import Image, ImageDraw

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

APPS = {     # name -> png
    "folder": "file_folder_3d.png", "file": "page_facing_up_3d.png", "notepad": "spiral_notepad_3d.png",
    "chart": "bar_chart_3d.png", "clock": "alarm_clock_3d.png", "gear": "gear_3d.png", "globe": "globe_with_meridians_3d.png",
    "terminal": "black_large_square_3d.png", "desktop": "desktop_computer_3d.png", "calc": "unused",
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


TILES = {    # name -> (top colour, bottom colour, glyph svg or None)
    "folder": ((96, 205, 255), (18, 108, 238), "ic_fluent_folder_24_filled"),
    "file": ((120, 190, 255), (50, 120, 230), "ic_fluent_document_24_filled"),
    "notepad": ((90, 200, 190), (24, 140, 150), "ic_fluent_notepad_24_filled"),
    "chart": ((150, 120, 255), (90, 60, 210), "ic_fluent_data_bar_vertical_24_filled"),
    "clock": ((255, 130, 120), (225, 60, 80), "ic_fluent_clock_24_filled"),
    "gear": ((150, 160, 175), (85, 95, 110), "ic_fluent_settings_24_filled"),
    "globe": ((70, 190, 255), (20, 110, 225), "ic_fluent_globe_24_filled"),
    "terminal": ((52, 58, 66), (22, 26, 31), None),
    "calc": ((255, 159, 10), (230, 110, 0), "ic_fluent_calculator_24_filled"),
    "desktop": ((100, 170, 255), (40, 100, 215), "ic_fluent_desktop_24_filled"),
}


def glyph_white(svg_name, px):
    path = SRC / "svg" / (svg_name + ".svg")
    if not path.exists():
        path = SRC / "svg" / (svg_name.replace("_filled", "_regular") + ".svg")
    doc = pymupdf.open(str(path))
    page = doc[0]
    zoom = px / max(page.rect.width, page.rect.height)
    pix = page.get_pixmap(matrix=pymupdf.Matrix(zoom, zoom), alpha=True)
    return Image.frombytes("RGBA", (pix.width, pix.height), pix.samples).getchannel("A")


PAPIRUS = {"terminal": ("mactahoe", "terminal"), "folder": ("mactahoe", "file-manager"), "gear": ("mactahoe", "preferences-system")}   # MacTahoe icon theme (GPL-3.0), tools/icons_src/mactahoe


def papirus_image(src):
    """Renders an icon-theme SVG with resvg (MuPDF cannot do the gradients and filters these themes use)."""
    import io
    import resvg_py
    folder, svg = src
    b = resvg_py.svg_to_bytes(svg_path=str(SRC / folder / (svg + ".svg")), width=1024, height=1024)
    return Image.open(io.BytesIO(bytes(b))).convert("RGBA")

def app_image(name):
    if name in PAPIRUS:
        return papirus_image(PAPIRUS[name])
    """Flat Fluent-style app tile: vertical gradient rounded square with a white glyph (drawn at 4x, then reduced)."""
    S = 1024
    top, bot, svg = TILES[name]
    grad = Image.new("RGB", (S, S))
    gd = ImageDraw.Draw(grad)
    for y in range(S):
        t = y / (S - 1)
        gd.line([(0, y), (S, y)], fill=tuple(int(top[i] + (bot[i] - top[i]) * t) for i in range(3)))
    mask = Image.new("L", (S, S), 0)
    import math
    pts = []                                                    # a squircle (superellipse, n = 5), like modern desktop icons
    for k in range(720):
        a = 2 * math.pi * k / 720
        c, s = math.cos(a), math.sin(a)
        pts.append((S / 2 + (S / 2 - 24) * math.copysign(abs(c) ** (2 / 5), c), S / 2 + (S / 2 - 24) * math.copysign(abs(s) ** (2 / 5), s)))
    ImageDraw.Draw(mask).polygon(pts, fill=255)
    tile = grad.convert("RGBA")
    tile.putalpha(mask)
    shine = Image.new("L", (S, S), 0)                          # soft highlight on the upper edge
    sd = ImageDraw.Draw(shine)
    for y in range(0, 300):
        sd.line([(0, 24 + y), (S, 24 + y)], fill=int(46 * (1 - y / 300)))
    hl = Image.new("RGBA", (S, S), (255, 255, 255, 0))
    hl.putalpha(Image.composite(shine, Image.new("L", (S, S), 0), mask))
    tile = Image.alpha_composite(tile, hl)
    if svg:
        g = glyph_white(svg, 600)
        white = Image.new("RGBA", g.size, (255, 255, 255, 255))
        white.putalpha(g)
        tile.alpha_composite(white, ((S - g.width) // 2, (S - g.height) // 2))
    else:                                                       # terminal prompt: ">_"
        d = ImageDraw.Draw(tile)
        col = (45, 213, 183, 255)
        d.line([(300, 380), (480, 512), (300, 644)], fill=col, width=70, joint="curve")
        d.rounded_rectangle([540, 626, 740, 676], radius=24, fill=(240, 240, 240, 255))
    return tile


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
    for name in APPS:
        img = app_image(name)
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
