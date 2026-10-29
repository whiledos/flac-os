"""A tiny FAT32 reader for the boot disk (GPT, one partition): used by build.py to carry the user's files
(settings, documents) over when the image is regenerated."""
import struct
from pathlib import Path


def _lfn_part(e):
    raw = e[1:11] + e[14:26] + e[28:32]
    out = []
    for i in range(0, len(raw), 2):
        ch = struct.unpack_from("<H", raw, i)[0]
        if ch in (0, 0xFFFF):
            break
        out.append(chr(ch))
    return "".join(out)


class Fat32:
    def __init__(self, data, part_lba):
        self.d = data
        b = part_lba * 512
        bps, spc, rsv, nfat = struct.unpack_from("<HBHB", data, b + 11)
        spf, = struct.unpack_from("<I", data, b + 36)
        self.root, = struct.unpack_from("<I", data, b + 44)
        self.bps, self.spc = bps, spc
        self.fat_off = b + rsv * bps
        self.data_off = self.fat_off + nfat * spf * bps
        self.csize = bps * spc

    def _next(self, c):
        return struct.unpack_from("<I", self.d, self.fat_off + c * 4)[0] & 0x0FFFFFFF

    def _chain(self, c):
        out = []
        while 2 <= c < 0x0FFFFFF8 and len(out) < 1 << 20:
            out.append(c)
            c = self._next(c)
        return out

    def _read(self, c):
        return b"".join(self.d[self.data_off + (x - 2) * self.csize: self.data_off + (x - 1) * self.csize] for x in self._chain(c))

    def listdir(self, cluster):
        """Yields (name, is_dir, first_cluster, size)."""
        raw = self._read(cluster)
        lfn = []
        for i in range(0, len(raw), 32):
            e = raw[i:i + 32]
            if e[0] == 0:
                break
            if e[0] == 0xE5:
                lfn = []
                continue
            if e[11] == 0x0F:
                lfn.insert(0, _lfn_part(e))
                continue
            if e[11] & 0x08:
                lfn = []
                continue
            if lfn:
                name = "".join(lfn)
            else:
                base, ext = e[0:8].decode("latin-1").rstrip(), e[8:11].decode("latin-1").rstrip()
                if e[12] & 0x08: base = base.lower()                 # NT case flags: lower-case base / extension
                if e[12] & 0x10: ext = ext.lower()
                name = base + ("." + ext if ext else "")
            lfn = []
            if name in (".", ".."):
                continue
            clus = (struct.unpack_from("<H", e, 20)[0] << 16) | struct.unpack_from("<H", e, 26)[0]
            yield name, bool(e[11] & 0x10), clus, struct.unpack_from("<I", e, 28)[0]

    def find(self, path):
        c = self.root
        for part in [p for p in path.split("/") if p]:
            for name, is_dir, clus, _ in self.listdir(c):
                if name.lower() == part.lower() and is_dir:
                    c = clus
                    break
            else:
                return None
        return c

    def walk(self, cluster, prefix, files, dirs):
        for name, is_dir, clus, size in self.listdir(cluster):
            p = prefix + "/" + name
            if is_dir:
                dirs.append(p)
                self.walk(clus, p, files, dirs)
            else:
                files[p] = self._read(clus)[:size] if size else b""


def extract_tree(img_path, directory):
    """Returns ({path: bytes}, [dirs]) for everything below `directory` on the first partition, or ({}, [])."""
    p = Path(img_path)
    if not p.exists():
        return {}, []
    data = p.read_bytes()
    try:
        entry = struct.unpack_from("<Q", data, 1024)[0]          # first GPT entry: starting LBA at +32 of the entry
        first_lba = struct.unpack_from("<Q", data, 1024 + 32)[0]
        del entry
        fs = Fat32(data, first_lba)
        start = fs.find(directory)
        if start is None:
            return {}, []
        files, dirs = {}, []
        fs.walk(start, directory.rstrip("/"), files, dirs)
        return files, dirs
    except Exception as e:                                       # a damaged or older image: just start fresh
        print("note: could not read user data from the old image (%s)" % e)
        return {}, []
