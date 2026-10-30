#!/usr/bin/env python3
"""Builds the FlacOS boot disk: a GPT disk with one FAT32 (EFI System) partition.

No external tools needed. Usage from build.py:

    img = Fat32Image(sectors, label="STATIC")
    img.add_file("/boot/static.sys", data)
    img.mkdir("/tmp")
    write_disk("build/static.img", img, total_sectors)
"""
import datetime
import struct
import uuid
import zlib

SECTOR = 512
EOC = 0x0FFFFFFF
PART_START = 2048


def _fat_dt(dt):
    date = ((dt.year - 1980) << 9) | (dt.month << 5) | dt.day
    time = (dt.hour << 11) | (dt.minute << 5) | (dt.second // 2)
    return date, time


def _checksum(short):
    s = 0
    for b in short:
        s = (((s & 1) << 7) | (s >> 1)) + b & 0xFF
    return s


_SHORT_OK = set(b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789$%'-_@~`!(){}^#&")


def make_short(name, existing):
    """Returns (short11, nt_flags, needs_lfn)."""
    if "." in name[1:]:
        i = name.rindex(".")
        base, ext = name[:i], name[i + 1:]
    else:
        base, ext = name, ""
    ok = lambda s: all(ord(c) < 128 and ord(c) in _SHORT_OK for c in s)
    if len(base) <= 8 and len(ext) <= 3 and "." not in base and ok(base) and ok(ext):
        lb, ub = any(c.islower() for c in base), any(c.isupper() for c in base)
        le, ue = any(c.islower() for c in ext), any(c.isupper() for c in ext)
        if not (lb and ub) and not (le and ue):
            short = (base.upper().ljust(8) + ext.upper().ljust(3)).encode("ascii")
            return short, (0x08 if lb else 0) | (0x10 if le else 0), False
    clean = lambda s, n: "".join(
        c.upper() if ord(c) < 128 and ord(c) in _SHORT_OK else "_" for c in s if c not in " ."
    )[:n]
    basis, ext_c = clean(base, 8), clean(ext, 3)
    n = 1
    while True:
        tail = "~%d" % n
        short = (basis[: 8 - len(tail)] + tail).ljust(8) + ext_c.ljust(3)
        short = short.encode("ascii")
        if short not in existing:
            return short, 0, True
        n += 1


def _dirent(short, attr, flags, cluster, size, dt):
    date, time = _fat_dt(dt)
    return struct.pack(
        "<11sBBBHHHHHHHI", short, attr, flags, 0, time, date, date, cluster >> 16, time, date, cluster & 0xFFFF, size
    )


def _lfn_entries(name, short):
    utf = name.encode("utf-16-le")
    chars = list(struct.unpack("<%dH" % (len(utf) // 2), utf))
    n = (len(chars) + 12) // 13
    ck = _checksum(short)
    out = []
    for seq in range(n, 0, -1):
        part = chars[(seq - 1) * 13: seq * 13]
        if len(part) < 13:
            part = part + [0] + [0xFFFF] * (12 - len(part))
        ordv = seq | (0x40 if seq == n else 0)
        out.append(
            struct.pack("<B5HBBB6HH2H", ordv, *part[:5], 0x0F, 0, ck, *part[5:11], 0, *part[11:13])
        )
    return out


class _Dir:
    def __init__(self, cluster, parent):
        self.cluster = cluster
        self.parent = parent
        self.subdirs = {}
        self.files = {}  # name -> (cluster, size)


class Fat32Image:
    def __init__(self, sectors, label="STATIC", spc=1, reserved=32, nfats=2):
        self.total = sectors
        self.spc = spc
        self.reserved = reserved
        self.nfats = nfats
        self.label = label
        fat = 1
        while True:
            clusters = (sectors - reserved - nfats * fat) // spc
            need = ((clusters + 2) * 4 + SECTOR - 1) // SECTOR
            if need <= fat:
                break
            fat = need
        self.fat_sectors = fat
        self.clusters = clusters
        self.cb = spc * SECTOR
        self.fat = [0] * (clusters + 2)
        self.fat[0] = 0x0FFFFFF8
        self.fat[1] = EOC
        self.data = bytearray(clusters * self.cb)
        self.next = 2
        self.now = datetime.datetime.now()
        self.root = _Dir(self._alloc(1)[0], None)

    # -- allocation --
    def _alloc(self, n):
        if self.next + n > self.clusters + 2:
            raise RuntimeError("disk image full")
        cl = list(range(self.next, self.next + n))
        self.next += n
        for a, b in zip(cl, cl[1:]):
            self.fat[a] = b
        self.fat[cl[-1]] = EOC
        return cl

    def _write_clusters(self, cl, data):
        for i, c in enumerate(cl):
            chunk = data[i * self.cb:(i + 1) * self.cb]
            off = (c - 2) * self.cb
            self.data[off:off + len(chunk)] = chunk

    # -- namespace --
    def _walk(self, path, create):
        d = self.root
        for part in [p for p in path.split("/") if p]:
            if part not in d.subdirs:
                if not create:
                    raise KeyError(path)
                d.subdirs[part] = _Dir(self._alloc(1)[0], d)
            d = d.subdirs[part]
        return d

    def mkdir(self, path):
        return self._walk(path, True)

    def add_file(self, path, data):
        parent, _, name = path.rstrip("/").rpartition("/")
        d = self._walk(parent, True)
        if data:
            cl = self._alloc((len(data) + self.cb - 1) // self.cb)
            self._write_clusters(cl, data)
            d.files[name] = (cl[0], len(data))
        else:
            d.files[name] = (0, 0)

    # -- serialization --
    def _finalize_dir(self, d, is_root):
        dt = self.now
        entries = []
        if not is_root:
            up = 0 if d.parent is self.root else d.parent.cluster
            entries.append(_dirent(b".          ", 0x10, 0, d.cluster, 0, dt))
            entries.append(_dirent(b"..         ", 0x10, 0, up, 0, dt))
        existing = set()
        items = [(n, True, sd.cluster, 0) for n, sd in d.subdirs.items()]
        items += [(n, False, c, s) for n, (c, s) in d.files.items()]
        for name, is_dir, cluster, size in items:
            short, flags, lfn = make_short(name, existing)
            existing.add(short)
            if lfn:
                entries.extend(_lfn_entries(name, short))
            entries.append(_dirent(short, 0x10 if is_dir else 0x20, flags, cluster, size, dt))
        raw = b"".join(entries)
        n = max(1, (len(raw) + self.cb - 1) // self.cb)
        cl = [d.cluster]
        if n > 1:
            extra = self._alloc(n - 1)
            self.fat[d.cluster] = extra[0]
            cl += extra
        self._write_clusters(cl, raw.ljust(n * self.cb, b"\0"))
        for sd in d.subdirs.values():
            self._finalize_dir(sd, False)

    def to_bytes(self):
        self._finalize_dir(self.root, True)
        out = bytearray(self.total * SECTOR)

        boot = bytearray(SECTOR)
        boot[0:3] = b"\xEB\x58\x90"
        boot[3:11] = b"STATICFS"
        struct.pack_into("<HBHBHHBHHHIIIHHIHH", boot, 11,
                         SECTOR, self.spc, self.reserved, self.nfats, 0, 0, 0xF8, 0, 63, 255,
                         PART_START, self.total, self.fat_sectors, 0, 0, self.root.cluster, 1, 6)
        boot[64] = 0x80
        boot[66] = 0x29
        struct.pack_into("<I", boot, 67, zlib.crc32(self.label.encode()) & 0xFFFFFFFF)
        boot[71:82] = self.label.upper().ljust(11)[:11].encode("ascii")
        boot[82:90] = b"FAT32   "
        boot[510:512] = b"\x55\xAA"

        free = sum(1 for c in self.fat[2:] if c == 0)
        fsinfo = bytearray(SECTOR)
        struct.pack_into("<I", fsinfo, 0, 0x41615252)
        struct.pack_into("<I", fsinfo, 484, 0x61417272)
        struct.pack_into("<II", fsinfo, 488, free, self.next)
        struct.pack_into("<I", fsinfo, 508, 0xAA550000)

        out[0:SECTOR] = boot
        out[SECTOR:2 * SECTOR] = fsinfo
        out[6 * SECTOR:7 * SECTOR] = boot
        out[7 * SECTOR:8 * SECTOR] = fsinfo

        fat_bytes = struct.pack("<%dI" % len(self.fat), *self.fat).ljust(self.fat_sectors * SECTOR, b"\0")
        for k in range(self.nfats):
            o = (self.reserved + k * self.fat_sectors) * SECTOR
            out[o:o + len(fat_bytes)] = fat_bytes
        data_off = (self.reserved + self.nfats * self.fat_sectors) * SECTOR
        out[data_off:data_off + len(self.data)] = self.data
        return bytes(out)


def _gpt_entry(type_guid, part_guid, first, last, name):
    return struct.pack("<16s16sQQQ72s", type_guid.bytes_le, part_guid.bytes_le, first, last, 0,
                       name.encode("utf-16-le").ljust(72, b"\0"))


def write_disk(path, make_fat, total_sectors):
    """make_fat(part_sectors) -> Fat32Image. Writes a GPT disk image to `path`."""
    part_sectors = total_sectors - PART_START - 34
    fat = make_fat(part_sectors)
    part = fat.to_bytes()

    disk = bytearray(total_sectors * SECTOR)
    # protective MBR
    mbr = bytearray(SECTOR)
    struct.pack_into("<B3sB3sII", mbr, 446, 0, b"\x00\x02\x00", 0xEE, b"\xFF\xFF\xFF", 1,
                     min(total_sectors - 1, 0xFFFFFFFF))
    mbr[510:512] = b"\x55\xAA"
    disk[0:SECTOR] = mbr

    esp = uuid.UUID("C12A7328-F81F-11D2-BA4B-00A0C93EC93B")
    entries = bytearray(128 * 128)
    entries[0:128] = _gpt_entry(esp, uuid.UUID("7A5AC0DE-5747-4C45-8E2B-5354415449C0"),
                                PART_START, PART_START + part_sectors - 1, "STATIC")
    entries_crc = zlib.crc32(entries) & 0xFFFFFFFF
    disk_guid = uuid.UUID("5354415A-1C00-4C45-9000-5354415449C1")

    def header(my, alt, entries_lba):
        h = bytearray(92)
        struct.pack_into("<8sIIIIQQQQ16sQIII", h, 0, b"EFI PART", 0x00010000, 92, 0, 0, my, alt, 34,
                         total_sectors - 34, disk_guid.bytes_le, entries_lba, 128, 128, entries_crc)
        struct.pack_into("<I", h, 16, zlib.crc32(h) & 0xFFFFFFFF)
        return bytes(h).ljust(SECTOR, b"\0")

    disk[SECTOR:2 * SECTOR] = header(1, total_sectors - 1, 2)
    disk[2 * SECTOR:2 * SECTOR + len(entries)] = entries
    bo = (total_sectors - 33) * SECTOR
    disk[bo:bo + len(entries)] = entries
    disk[(total_sectors - 1) * SECTOR:total_sectors * SECTOR] = header(total_sectors - 1, 1, total_sectors - 33)

    disk[PART_START * SECTOR:PART_START * SECTOR + len(part)] = part
    with open(path, "wb") as f:
        f.write(disk)
