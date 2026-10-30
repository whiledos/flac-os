#!/usr/bin/env python3
"""Downloads the NetSurf 3.11 sources and the libraries it needs into third_party/netsurf/ (not part of the repository).

    python tools/netsurf/fetch.py
"""
import io
import sys
import tarfile
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DEST = ROOT / "third_party" / "netsurf"
LIBS = "https://download.netsurf-browser.org/libs/releases/"
SOURCES = [
    ("https://download.netsurf-browser.org/netsurf/releases/source/netsurf-3.11-src.tar.gz", "netsurf"),
    (LIBS + "libwapcaplet-0.4.3-src.tar.gz", "libwapcaplet"),
    (LIBS + "libparserutils-0.2.5-src.tar.gz", "libparserutils"),
    (LIBS + "libhubbub-0.3.8-src.tar.gz", "libhubbub"),
    (LIBS + "libcss-0.9.2-src.tar.gz", "libcss"),
    (LIBS + "libdom-0.4.2-src.tar.gz", "libdom"),
    (LIBS + "libnsutils-0.1.1-src.tar.gz", "libnsutils"),
    (LIBS + "libutf8proc-2.4.0-1-src.tar.gz", "libutf8proc"),
    (LIBS + "libnslog-0.1.3-src.tar.gz", "libnslog"),
    (LIBS + "libnspsl-0.1.7-src.tar.gz", "libnspsl"),
    (LIBS + "libnsbmp-0.1.7-src.tar.gz", "libnsbmp"),
    (LIBS + "libnsgif-1.0.0-src.tar.gz", "libnsgif"),
    (LIBS + "libsvgtiny-0.1.8-src.tar.gz", "libsvgtiny"),
    (LIBS + "nsgenbind-0.9-src.tar.gz", "nsgenbind"),        # generates the JavaScript bindings (needs flex and bison to build)
    ("https://github.com/libexpat/libexpat/releases/download/R_2_6_4/expat-2.6.4.tar.gz", "expat"),
    ("https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz", "zlib"),
]


def main():
    DEST.mkdir(parents=True, exist_ok=True)
    for url, name in SOURCES:
        target = DEST / name
        if target.exists():
            print("have", name)
            continue
        print("fetch", url)
        data = urllib.request.urlopen(url, timeout=120).read()
        print("   %d KiB" % (len(data) // 1024))
        with tarfile.open(fileobj=io.BytesIO(data)) as t:
            top = {m.name.split("/")[0] for m in t.getmembers() if m.name}
            ok = [m for m in t.getmembers() if not any(c in m.name for c in '<>:"|?*') and "/test" not in m.name]   # fuzz corpora have names Windows cannot store
            t.extractall(DEST / "_x", members=ok)
        (DEST / "_x" / sorted(top)[0]).rename(target)
        (DEST / "_x").rmdir()


if __name__ == "__main__":
    sys.exit(main())
