"""Helpers to render icon-theme SVGs with MuPDF: inline gradient stops that are inherited through xlink:href,
and turn style="..." properties into plain attributes (MuPDF ignores some of them)."""
import copy
import re
import xml.etree.ElementTree as ET

NS = {"svg": "http://www.w3.org/2000/svg", "xlink": "http://www.w3.org/1999/xlink"}
ET.register_namespace("", NS["svg"])
ET.register_namespace("xlink", NS["xlink"])
HREF = "{%s}href" % NS["xlink"]


def fix_svg(text):
    text = re.sub(r'style="([^"]*)"', lambda m: " ".join('%s="%s"' % tuple(p.split(":", 1)) for p in m.group(1).split(";") if ":" in p), text)
    root = ET.fromstring(text)
    grads = {g.get("id"): g for g in root.iter() if g.tag.endswith("Gradient")}

    def stops(g, depth=0):
        found = [s for s in g if s.tag.endswith("stop")]
        if found or depth > 8:
            return found
        ref = g.get(HREF) or g.get("href")
        if ref and ref.startswith("#") and ref[1:] in grads:
            return stops(grads[ref[1:]], depth + 1)
        return []

    for g in grads.values():
        if not [s for s in g if s.tag.endswith("stop")]:
            for s in stops(g):
                g.append(copy.deepcopy(s))
    return ET.tostring(root, encoding="unicode")
