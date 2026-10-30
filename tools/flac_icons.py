"""The FlacOS app icons, drawn here (no icon theme): a rounded superellipse tile with a gradient, two faint diagonal
bands that echo the three diagonals of the FlacOS logo, a hairline light rim, and a white glyph with a soft shadow.
Everything is drawn at 1024 px and reduced, so the edges are smooth at every size. Used by tools/genicons.py;
run this file alone to get a contact sheet (build/icons_preview.png)."""
import math
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw, ImageFilter

S = 1024
WHITE = (255, 255, 255, 255)


def layer():
    return Image.new("RGBA", (S, S), (0, 0, 0, 0))


def round_line(d, pts, width, fill):
    """A polyline with round caps and joins: a circle is stamped every 2 px along it."""
    r = width / 2
    for (x0, y0), (x1, y1) in zip(pts, pts[1:]):
        n = max(1, int(math.hypot(x1 - x0, y1 - y0) / 2))
        for k in range(n + 1):
            x, y = x0 + (x1 - x0) * k / n, y0 + (y1 - y0) * k / n
            d.ellipse([x - r, y - r, x + r, y + r], fill=fill)


def rr(d, box, r, fill):
    d.rounded_rectangle(box, radius=r, fill=fill)


# ---- glyphs ------------------------------------------------------------------------------------------------------------

def g_folder(d):
    rr(d, [186, 252, 520, 420], 48, (255, 255, 255, 150))             # the tab of the back sheet
    rr(d, [186, 330, 838, 760], 62, (255, 255, 255, 150))             # the back sheet
    rr(d, [150, 420, 874, 780], 62, WHITE)                            # the front sheet


def g_terminal(d):
    round_line(d, [(300, 362), (508, 512), (300, 662)], 88, (70, 232, 204, 255))
    rr(d, [560, 624, 774, 690], 33, (235, 240, 245, 255))


def g_notepad(d):
    rr(d, [264, 180, 760, 846], 60, WHITE)
    for i, (x1, y) in enumerate([(676, 350), (676, 460), (676, 570), (556, 680)]):
        rr(d, [348, y - 22, x1, y + 22], 22, (238, 150, 40, 255 if i < 3 else 200))
    for x in (400, 624):                                               # two binding rings
        d.ellipse([x - 30, 150, x + 30, 210], fill=(190, 100, 20, 255))


def g_calc(d):
    rr(d, [250, 200, 774, 330], 40, (255, 255, 255, 235))
    for r_ in range(3):
        for c_ in range(3):
            x, y = 250 + c_ * 187, 380 + r_ * 150
            last = r_ == 2 and c_ == 2
            rr(d, [x, y, x + 150, y + 118], 34, (255, 214, 90, 255) if last else (255, 255, 255, 225))


def g_globe(d):
    d.ellipse([222, 222, 802, 802], outline=WHITE, width=44)
    d.ellipse([372, 222, 652, 802], outline=WHITE, width=34)
    rr(d, [222, 494, 802, 530], 18, WHITE)
    rr(d, [262, 354, 762, 386], 16, WHITE)
    rr(d, [262, 638, 762, 670], 16, WHITE)


def g_wave(d):
    for k, col in enumerate(((255, 255, 255), (216, 240, 250), (178, 224, 242))):
        y0 = 520 + k * 125
        pts = [(x, y0 + 48 * math.sin((x - 230) / 564 * 2 * math.pi * 1.5 + k * 0.9)) for x in range(230, 795, 8)]
        round_line(d, pts, 56, col + (255,))
    d.ellipse([610, 240, 760, 390], fill=(255, 224, 120, 255))


def g_chart(d):
    tops = [570, 420, 500, 320]
    for i, top in enumerate(tops):
        x = 240 + i * 150
        rr(d, [x, top, x + 108, 810], 32, (255, 255, 255, 235))
    pts = [(294 + i * 150, top - 70) for i, top in enumerate(tops)]
    round_line(d, pts, 34, (255, 214, 90, 255))
    for x, y in pts:
        d.ellipse([x - 30, y - 30, x + 30, y + 30], fill=(255, 214, 90, 255))


def g_sliders(d):
    for y, knob in ((330, 440), (512, 620), (694, 380)):
        rr(d, [250, y - 20, 774, y + 20], 20, (255, 255, 255, 110))
        rr(d, [250, y - 20, knob, y + 20], 20, WHITE)
        d.ellipse([knob - 70, y - 70, knob + 70, y + 70], fill=WHITE)
        d.ellipse([knob - 32, y - 32, knob + 32, y + 32], fill=(105, 116, 136, 255))


def g_install(d):
    round_line(d, [(512, 236), (512, 560)], 80, WHITE)
    head = [(352, 510), (672, 510), (512, 668)]
    d.polygon(head, fill=WHITE)
    round_line(d, head + [head[0]], 44, WHITE)
    round_line(d, [(268, 650), (268, 782), (756, 782), (756, 650)], 60, WHITE)


def g_clock(d):
    d.ellipse([212, 212, 812, 812], fill=WHITE)
    for a in range(0, 360, 30):
        big = a % 90 == 0
        r0, r1 = (236, 272) if big else (254, 272)
        x0, y0 = 512 + r0 * math.sin(math.radians(a)), 512 - r0 * math.cos(math.radians(a))
        x1, y1 = 512 + r1 * math.sin(math.radians(a)), 512 - r1 * math.cos(math.radians(a))
        round_line(d, [(x0, y0), (x1, y1)], 22 if big else 14, (238, 132, 138, 255))
    round_line(d, [(512, 352), (512, 512), (638, 572)], 44, (220, 56, 78, 255))
    d.ellipse([486, 486, 538, 538], fill=(220, 56, 78, 255))


def g_file(d):
    rr(d, [284, 160, 740, 864], 54, WHITE)
    d.polygon([(560, 150), (750, 150), (750, 340)], fill=(0, 0, 0, 0))
    d.polygon([(560, 160), (740, 340), (560, 340)], fill=(184, 212, 255, 255))
    for y, x1 in ((470, 664), (570, 664), (670, 540)):
        rr(d, [366, y - 22, x1, y + 22], 22, (110, 142, 214, 255))


APPS = {     # name -> (top colour, bottom colour, glyph)
    "folder":   ((92, 188, 255), (30, 96, 226), g_folder),
    "file":     ((132, 168, 255), (70, 98, 224), g_file),
    "notepad":  ((255, 206, 84), (240, 128, 34), g_notepad),
    "chart":    ((170, 130, 255), (96, 62, 214), g_chart),
    "clock":    ((255, 140, 126), (224, 62, 92), g_clock),
    "gear":     ((158, 168, 188), (78, 88, 108), g_sliders),
    "globe":    ((82, 196, 255), (40, 100, 232), g_globe),
    "terminal": ((58, 66, 82), (20, 24, 32), g_terminal),
    "desktop":  ((110, 130, 255), (54, 70, 214), g_install),
    "calc":     ((70, 212, 164), (18, 136, 116), g_calc),
    "netsurf":  ((60, 218, 226), (12, 118, 196), g_wave),
}


def squircle_mask():
    pts = []
    for k in range(720):
        a = 2 * math.pi * k / 720
        c, s = math.cos(a), math.sin(a)
        pts.append((S / 2 + (S / 2 - 24) * math.copysign(abs(c) ** 0.5, c), S / 2 + (S / 2 - 24) * math.copysign(abs(s) ** 0.5, s)))   # n = 4
    m = Image.new("L", (S, S), 0)
    ImageDraw.Draw(m).polygon(pts, fill=255)
    return m


MASK = squircle_mask()


def app_image(name):
    top, bot, draw = APPS[name]
    grad = Image.new("RGB", (S, S))
    gd = ImageDraw.Draw(grad)
    for y in range(S):
        t = y / (S - 1)
        gd.line([(0, y), (S, y)], fill=tuple(int(top[i] + (bot[i] - top[i]) * t) for i in range(3)))
    tile = grad.convert("RGBA")
    tile.putalpha(MASK)

    bands = layer()                                              # two faint diagonal bands, like the FlacOS mark
    bd = ImageDraw.Draw(bands)
    bd.polygon([(0, 560), (0, 700), (700, 0), (560, 0)], fill=(255, 255, 255, 22))
    bd.polygon([(0, 860), (0, 960), (960, 0), (860, 0)], fill=(255, 255, 255, 14))
    bands.putalpha(ImageChops.multiply(bands.getchannel("A"), MASK))
    tile = Image.alpha_composite(tile, bands)

    glyph = layer()
    draw(ImageDraw.Draw(glyph))
    shadow = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    sa = glyph.getchannel("A").filter(ImageFilter.GaussianBlur(22)).point(lambda v: v * 90 // 255)
    shadow.putalpha(ImageChops.offset(sa, 0, 16))
    tile = Image.alpha_composite(tile, shadow)
    tile = Image.alpha_composite(tile, glyph)

    rim = ImageChops.subtract(MASK, MASK.filter(ImageFilter.MinFilter(9)))      # a hairline of light along the edge
    rim_layer = Image.new("RGBA", (S, S), (255, 255, 255, 0))
    rim_layer.putalpha(rim.point(lambda v: v * 70 // 255))
    return Image.alpha_composite(tile, rim_layer)


if __name__ == "__main__":
    out = Path(__file__).resolve().parent.parent / "build" / "icons_preview.png"
    out.parent.mkdir(exist_ok=True)
    names = list(APPS)
    sheet = Image.new("RGBA", (6 * 220 + 20, 2 * 220 + 20), (236, 238, 244, 255))
    sheet2 = Image.new("RGBA", sheet.size, (24, 26, 32, 255))
    for i, n in enumerate(names):
        im = app_image(n).resize((200, 200), Image.LANCZOS)
        for sh in (sheet, sheet2):
            sh.alpha_composite(im, (20 + (i % 6) * 220, 20 + (i // 6) * 220))
    both = Image.new("RGBA", (sheet.width, sheet.height * 2))
    both.paste(sheet, (0, 0))
    both.paste(sheet2, (0, sheet.height))
    both.save(out)
    print(out)
