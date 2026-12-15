#!/usr/bin/env python3
"""FIO-SAVE I2 host fixtures: FAT16/FAT32 images for the Save As tests.

Run as: /usr/bin/python3 -I -B mkfat_fixtures.py OUTDIR

Volumes are formatted by mkfs.fat (dosfstools); MBR, BPB patches and special
directory entries are written here by raw byte manipulation (independent of
fat_io_lib). Every special entry is re-read from the image and verified from
its raw 32-byte record (dump_check). A manifest with SHA-256 identities is
written to OUTDIR/fixtures.json.
"""
import hashlib
import json
import os
import struct
import subprocess
import sys

SECTOR = 512
MKFS = "/usr/sbin/mkfs.fat"


def run_mkfs(path, fat, sectors, extra):
    if os.path.exists(path):
        os.remove(path)
    cmd = [MKFS, "-C", "-F", str(fat), "-s", "1", "-i", "4B494C4F", "-n", "KILOSAVE"] + extra + [
        path, str(sectors // 2)]
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    with open(path, "rb") as f:
        data = bytearray(f.read())
    os.remove(path)
    return data


def mbr_image(volume, start, ptype):
    img = bytearray(start * SECTOR) + volume
    e = 446
    img[e] = 0x00
    img[e + 4] = ptype
    struct.pack_into("<II", img, e + 8, start, len(volume) // SECTOR)
    img[510] = 0x55
    img[511] = 0xAA
    # hidden sectors field of the BPB
    struct.pack_into("<I", img, start * SECTOR + 28, start)
    return img


class Vol:
    """Minimal raw FAT writer used only for fixtures."""

    def __init__(self, img, base):
        self.img, self.base = img, base
        b = base * SECTOR
        self.spc = img[b + 13]
        self.rsvd, = struct.unpack_from("<H", img, b + 14)
        self.nfats = img[b + 16]
        self.rootent, = struct.unpack_from("<H", img, b + 17)
        fatsz16, = struct.unpack_from("<H", img, b + 22)
        self.fatsz = fatsz16 or struct.unpack_from("<I", img, b + 36)[0]
        tot16, = struct.unpack_from("<H", img, b + 19)
        self.tot = tot16 or struct.unpack_from("<I", img, b + 32)[0]
        self.rootsec = self.rootent * 32 // SECTOR
        self.fat0 = base + self.rsvd
        self.data = self.fat0 + self.nfats * self.fatsz + self.rootsec
        self.clusters = (self.tot - self.rsvd - self.nfats * self.fatsz - self.rootsec) // self.spc
        self.fat32 = self.clusters >= 65525
        self.rootclus = struct.unpack_from("<I", img, b + 44)[0] if self.fat32 else 0

    def fat_get(self, c):
        if self.fat32:
            return struct.unpack_from("<I", self.img, self.fat0 * SECTOR + 4 * c)[0] & 0x0FFFFFFF
        return struct.unpack_from("<H", self.img, self.fat0 * SECTOR + 2 * c)[0]

    def fat_set(self, c, v):
        for k in range(self.nfats):
            off = (self.fat0 + k * self.fatsz) * SECTOR
            if self.fat32:
                struct.pack_into("<I", self.img, off + 4 * c, v)
            else:
                struct.pack_into("<H", self.img, off + 2 * c, v)

    def eoc(self):
        return 0x0FFFFFFF if self.fat32 else 0xFFFF

    def alloc(self, n):
        out = []
        c = 2
        while len(out) < n:
            if c > self.clusters + 1:
                raise RuntimeError("volume full")
            if self.fat_get(c) == 0:
                out.append(c)
                self.fat_set(c, self.eoc())
            c += 1
        for a, b in zip(out, out[1:]):
            self.fat_set(a, b)
        return out

    def lba(self, c):
        return self.data + (c - 2) * self.spc

    def dir_slots(self, dircl):
        """Yield byte offsets of every 32-byte slot of a directory."""
        if dircl == 0:
            start = self.fat0 + self.nfats * self.fatsz
            for i in range(self.rootent):
                yield start * SECTOR + 32 * i
            return
        c = dircl
        while True:
            for i in range(self.spc * SECTOR // 32):
                yield self.lba(c) * SECTOR + 32 * i
            nxt = self.fat_get(c)
            if nxt >= (0x0FFFFFF8 if self.fat32 else 0xFFF8):
                return
            c = nxt

    def free_slots(self, dircl, n):
        run = []
        for off in self.dir_slots(dircl):
            if self.img[off] in (0x00, 0xE5):
                run.append(off)
                if len(run) == n:
                    return run
            else:
                run = []
        if dircl == 0:
            raise RuntimeError("root full")
        # extend the directory by one zeroed cluster
        last = dircl
        while self.fat_get(last) < (0x0FFFFFF8 if self.fat32 else 0xFFF8):
            last = self.fat_get(last)
        c = self.alloc(1)[0]
        self.fat_set(last, c)
        o = self.lba(c) * SECTOR
        self.img[o:o + self.spc * SECTOR] = bytes(self.spc * SECTOR)
        return self.free_slots(dircl, n)

    def root(self):
        return self.rootclus if self.fat32 else 0


def sfn_checksum(sfn):
    s = 0
    for ch in sfn:
        s = (((s & 1) << 7) + (s >> 1) + ch) & 0xFF
    return s


def lfn_entries(name, sfn):
    units = [ord(ch) for ch in name]
    if len(units) % 13:
        units.append(0)
        while len(units) % 13:
            units.append(0xFFFF)
    n = len(units) // 13
    out = []
    chk = sfn_checksum(sfn)
    for i in range(n, 0, -1):
        part = units[(i - 1) * 13:i * 13]
        e = bytearray(32)
        e[0] = i | (0x40 if i == n else 0)
        for k, u in enumerate(part[:5]):
            struct.pack_into("<H", e, 1 + 2 * k, u)
        e[11] = 0x0F
        e[13] = chk
        for k, u in enumerate(part[5:11]):
            struct.pack_into("<H", e, 14 + 2 * k, u)
        for k, u in enumerate(part[11:13]):
            struct.pack_into("<H", e, 28 + 2 * k, u)
        out.append(bytes(e))
    return out


def add_entry(v, dircl, sfn, attr, data=b"", lfn=None, is_dir=False):
    sfn = sfn.encode("ascii")
    assert len(sfn) == 11
    first = 0
    size = 0
    if is_dir:
        c = v.alloc(1)[0]
        o = v.lba(c) * SECTOR
        v.img[o:o + v.spc * SECTOR] = bytes(v.spc * SECTOR)
        first = c
    elif data:
        n = (len(data) + v.spc * SECTOR - 1) // (v.spc * SECTOR)
        chain = v.alloc(n)
        first = chain[0]
        for i, c in enumerate(chain):
            chunk = data[i * v.spc * SECTOR:(i + 1) * v.spc * SECTOR]
            o = v.lba(c) * SECTOR
            v.img[o:o + len(chunk)] = chunk
        size = len(data)
    ents = lfn_entries(lfn, sfn) if lfn else []
    slots = v.free_slots(dircl, len(ents) + 1)
    for off, e in zip(slots, ents):
        v.img[off:off + 32] = e
    e = bytearray(32)
    e[0:11] = sfn
    e[11] = attr
    struct.pack_into("<HH", e, 20, first >> 16, 0)
    struct.pack_into("<H", e, 26, first & 0xFFFF)
    struct.pack_into("<I", e, 28, size)
    v.img[slots[-1]:slots[-1] + 32] = e
    return first, slots[-1]


def dump_check(img, off, sfn, attr, lfn_count):
    """Independent re-read of the raw record (and the LFN entries before it)."""
    rec = img[off:off + 32]
    assert rec[0:11] == sfn.encode("ascii"), (rec[0:11], sfn)
    assert rec[11] == attr
    for k in range(1, lfn_count + 1):
        assert img[off - 32 * k + 11] == 0x0F
    if lfn_count == 0 and off % SECTOR >= 32:
        assert img[off - 32 + 11] != 0x0F or img[off - 32] in (0x00, 0xE5)


def specials(v):
    """Special entries in the root directory; returns the dump records."""
    root = v.root()
    rec = []
    def put(sfn, attr, data=b"", lfn=None, is_dir=False, parent=None):
        first, off = add_entry(v, root if parent is None else parent, sfn, attr, data, lfn, is_dir)
        rec.append((off, sfn, attr, len(lfn_entries(lfn, sfn.encode())) if lfn else 0))
        return first
    put("FOO     C  ", 0x20, b"foo-sfn-only\n")
    put("BAR     MD ", 0x20, b"bar\n")
    srcc = put("SRC     C  ", 0x10, is_dir=True)
    put("E       TXT", 0x20)                                   # existing empty file
    put("N       TXT", 0x20, b"non-empty\n")
    put("H       TXT", 0x22, b"hidden\n")
    put("S       TXT", 0x24, b"system\n")
    put("R       TXT", 0x21, b"readonly\n")
    put("README~1TXT", 0x20, b"lfn\n", lfn="Readme.Txt")
    put("ALONGF~1TXT", 0x20, b"alias\n", lfn="a long filename.txt")
    put("DOCS       ", 0x10, is_dir=True)
    put("F       TXT", 0x20, b"file-not-dir\n")
    put("STUFF~1 TXT", 0x20, b"fold\n", lfn="ſtuff.txt")   # fold-equivalent of stuff.txt
    put("CAF~1   TXT", 0x20, b"cafe\n", lfn="café.txt")    # unfoldable
    put("DUP     TXT", 0x20, b"dup1\n")                          # ambiguous pair
    put("DUP~1   TXT", 0x20, b"dup2\n", lfn="dup.txt")
    put("DIR        ", 0x10, is_dir=True)                         # parent ...
    put("DIR~1      ", 0x10, is_dir=True, lfn="dİr")         # ... with a fold twin
    put("X       TXT", 0x20, b"inside\n", parent=srcc)            # inside SFN-only dir SRC.C
    put("MIX     TXT", 0x20, b"one\ntwo\r\nthree")               # mixed line endings
    put("CRLF    TXT", 0x20, b"alpha\r\nbeta\r\n")              # uniform CRLF
    return rec


def fill(v, leave):
    """Allocate all but 'leave' free clusters to an SFN-only filler file."""
    free = sum(1 for c in range(2, v.clusters + 2) if v.fat_get(c) == 0)
    n = free - leave
    if n > 0:
        add_entry(v, v.root(), "FILL    BIN", 0x20, b"\xaa" * (n * v.spc * SECTOR))


def fill_root(v):
    """FAT16: occupy every remaining root slot."""
    i = 0
    while True:
        try:
            add_entry(v, 0, "R%06d TXT" % i, 0x20)
        except RuntimeError:
            return
        i += 1


def main(out):
    os.makedirs(out, exist_ok=True)
    tmp = os.path.join(out, "tmp.vol")
    f32 = run_mkfs(tmp, 32, 69632, [])
    f16 = run_mkfs(tmp, 16, 16384, ["-r", "512"])
    f16s = run_mkfs(tmp, 16, 4608, ["-r", "64"])
    images = {
        "f32": mbr_image(bytearray(f32), 2048, 0x0C),
        "f32sf": bytearray(f32),
        "f16": mbr_image(bytearray(f16), 2048, 0x06),
        "f16sf": bytearray(f16),
    }
    # non-mirrored FAT32: ExtFlags 0x81 (only FAT 1 active)
    nm = bytearray(images["f32"])
    struct.pack_into("<H", nm, 2048 * SECTOR + 40, 0x0081)
    bk, = struct.unpack_from("<H", nm, 2048 * SECTOR + 50)
    struct.pack_into("<H", nm, (2048 + bk) * SECTOR + 40, 0x0081)    # backup boot sector too
    images["f32nm"] = nm
    # special entries (FAT32 MBR and FAT16 MBR)
    manifest = {}
    for name, base in (("f32", 2048), ("f16", 2048)):
        img = bytearray(images[name])
        v = Vol(img, base)
        recs = specials(v)
        for off, sfn, attr, nl in recs:
            dump_check(img, off, sfn, attr, nl)
        images[name + "x"] = img
        manifest[name + "x_records"] = len(recs)
    # near-full FAT16 (small), 3 free clusters; and a completely full one
    small = mbr_image(bytearray(f16s), 2048, 0x06)
    v = Vol(small, 2048)
    assert not v.fat32 and v.clusters >= 4085, v.clusters
    for leave, tag in ((3, "f16full3"), (0, "f16full0")):
        img = bytearray(small)
        fill(Vol(img, 2048), leave)
        images[tag] = img
    img = bytearray(small)
    fill_root(Vol(img, 2048))
    images["f16rootfull"] = img
    # FAT32: root cluster full and no free cluster (directory cannot grow)
    img = bytearray(images["f32"])
    v = Vol(img, 2048)
    used = sum(1 for off in v.dir_slots(v.root()) if img[off] not in (0x00, 0xE5))
    for i in range(16 - used - 1):
        add_entry(v, v.root(), "Q%06d TXT" % i, 0x20)
    fill(v, 0)                      # the filler entry takes the last root slot
    assert all(img[off] not in (0x00, 0xE5) for off in v.dir_slots(v.root()))
    images["f32full0"] = img
    # FAT32: directory /T holding all 999 numeric tails of the basis LONGNAME.TXT
    img = bytearray(images["f32"])
    v = Vol(img, 2048)
    t = add_entry(v, v.root(), "T          ", 0x10, is_dir=True)[0]
    for n in range(1, 1000):
        tail = "~%d" % n
        base = "LONGNAME"[:8 - len(tail)] + tail
        add_entry(v, t, "%-8sTXT" % base, 0x20)
    images["f32tails"] = img
    # raw fixture writes do not maintain FSInfo: mark its values unknown
    for name, img in images.items():
        base = 0 if name.endswith("sf") else 2048
        v = Vol(img, base)
        if v.fat32:
            fsinfo, = struct.unpack_from("<H", img, base * SECTOR + 48)
            struct.pack_into("<II", img, (base + fsinfo) * SECTOR + 488, 0xFFFFFFFF, 0xFFFFFFFF)
    for name, img in images.items():
        p = os.path.join(out, name + ".img")
        with open(p, "wb") as f:
            f.write(img)
        manifest[name] = dict(sectors=len(img) // SECTOR, sha256=hashlib.sha256(img).hexdigest())
    with open(os.path.join(out, "fixtures.json"), "w") as f:
        json.dump(manifest, f, indent=1, sort_keys=True)
    print("fixtures:", " ".join(sorted(k for k in manifest if not k.endswith("_records"))))


if __name__ == "__main__":
    main(sys.argv[1])
