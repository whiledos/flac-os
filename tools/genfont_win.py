#!/usr/bin/env python3
"""Bakes FlacOS bitmap fonts from the fonts of a Windows PC (Segoe UI, Arial, Calibri, Tahoma) into build/fonts_win/.

    python tools/genfont_win.py

The Windows fonts are not free software, so they are never committed: this runs on your own machine, reads
C:\\Windows\\Fonts, and the result stays in build/ (which is ignored by git). build.py puts whatever is in
build/fonts_win/ on the disk image, and Settings > Appearance > Font lists the families that are installed.
Only the baked glyph bitmaps of the sizes used by the UI are produced, for use on that same machine.
"""
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import genfont2  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "build" / "fonts_win"
WINFONTS = Path(os.environ.get("WINDIR", r"C:\Windows")) / "Fonts"

# prefix (see FontFamilyFiles in user/lib/gfx.c): regular, bold, UI size
FAMILIES = {
    "segoe":   ("segoeui.ttf", "segoeuib.ttf", 14),
    "arial":   ("arial.ttf",   "arialbd.ttf",  14),
    "calibri": ("calibri.ttf", "calibrib.ttf", 15),
    "tahoma":  ("tahoma.ttf",  "tahomabd.ttf", 14),
}


def bake_all(quiet=False):
    made = []
    if not WINFONTS.is_dir():
        return made
    for prefix, (regular, bold, size) in FAMILIES.items():
        if not (WINFONTS / regular).exists():
            continue
        bold_file = bold if (WINFONTS / bold).exists() else regular
        target = OUT / (prefix + "-ui.fnt")
        if target.exists() and target.stat().st_mtime >= (WINFONTS / regular).stat().st_mtime:
            made.append(prefix)
            continue
        spec = [("ui", regular, size, genfont2.RANGES), ("ui-b", bold_file, size, genfont2.RANGES),
                ("ui-s", regular, size - 2, genfont2.RANGES), ("ui-h", bold_file, 22, genfont2.RANGES),
                ("ui-xl", regular, 44, genfont2.ASCII_ONLY)]
        for name, fname, px, ranges in spec:
            genfont2.bake(prefix + "-" + name, fname, px, ranges, src=WINFONTS, out_dir=OUT)
        made.append(prefix)
    return made


if __name__ == "__main__":
    fams = bake_all()
    print("baked families:", ", ".join(fams) if fams else "none (no Windows fonts found in %s)" % WINFONTS)
