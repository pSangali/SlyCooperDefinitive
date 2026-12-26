"""Sly Cooper 1 (NTSC-U, SCUS-971.98) disc reader and extractor.

Reads the user's own ISO read-only. Formats follow OpenThievius/sly1-decomp docs/DISC.md:
the game's data lies outside ISO 9660, found by 32-byte XOR-masked records in the
executable's .rodata/.data; levels are LZSS (8 KiB window, 13-bit offset, 3-bit length+3).

Usage:
  python -I sly_disc.py info    <iso>
  python -I sly_disc.py index   <iso> <out.json>
  python -I sly_disc.py extract <iso> <outdir> [--levels-only]
"""
import hashlib
import json
import os
import struct
import sys

SECTOR = 2048
EXPECTED_ISO_SHA256 = "b7d46b478efd1455f2142c00a0c81c3cf900bf46a72d0808e6d8bc477d25f49a"
EXPECTED_ELF_SHA256 = "d4ba3ce30047ffb2a825ef13d37a48c4df63aa57977157a194f66bd0b859796c"
ELF_SECTOR = 276
ELF_SIZE = 1712328
DATA_FIRST_SECTOR = 12345

# US virtual addresses (sly1-decomp matching/config/names/data.tsv).
TABLES = {
    "soundBanks":   (0x00244F40, 7, 0x20, 0x00),
    "levels":       (0x00247AF0, 46, 0x2C, 0x00),
    "streamVoices": (0x002482D8, 7, 0x20, 0x00),
    "memcardIcon":  (0x00248470, 1, 0x20, 0x00),
    "logoMovie":    (0x00248490, 1, 0x20, 0x00),
    "levelMusic":   (0x00248748, 33, 0x2C, 0x08),  # LevelEntry: key at +0x08 (commentary)
}


class Disc:
    def __init__(self, path):
        self.path = path
        self.f = open(path, "rb")  # read-only, never written
        self.size = os.path.getsize(path)

    def read(self, sector, nbytes):
        self.f.seek(sector * SECTOR)
        data = self.f.read(nbytes)
        if len(data) != nbytes:
            raise IOError(f"short read at sector {sector}: {len(data)}/{nbytes}")
        return data

    def elf(self):
        data = self.read(ELF_SECTOR, ELF_SIZE)
        if data[:4] != b"\x7fELF":
            raise ValueError("SCUS_971.98 not found at its sector")
        return Elf(data)


class Elf:
    def __init__(self, data):
        self.data = data
        phoff = struct.unpack_from("<I", data, 28)[0]
        _, self.off, self.va, _, self.filesz, _, _, _ = struct.unpack_from("<8I", data, phoff)

    def at(self, va, n):
        o = va - self.va + self.off
        if not (self.off <= o and o + n <= self.off + self.filesz):
            raise ValueError(f"VA {va:#x} outside the file image")
        return self.data[o:o + n]

    def u32(self, va):
        return struct.unpack("<I", self.at(va, 4))[0]

    def cstr(self, va):
        o = va - self.va + self.off
        return self.data[o:self.data.index(b"\0", o)].decode("latin-1")


def decode_key(raw):
    w = struct.unpack("<8I", raw)
    return {"sector": w[0] ^ w[5], "size": w[1] ^ w[7], "id": w[2] ^ w[6]}


def build_index(elf):
    idx = {}
    for name, (va, count, stride, keyoff) in TABLES.items():
        rows = []
        for i in range(count):
            base = va + i * stride
            key = decode_key(elf.at(base + keyoff, 0x20))
            if name == "levels":
                key["levelId"] = elf.u32(base + 0x20)
                key["name"] = elf.cstr(elf.u32(base + 0x24))
                key["flags"] = elf.u32(base + 0x28)
            elif name == "levelMusic":
                key["levelId"] = elf.u32(base)
            key["index"] = i
            rows.append(key)
        idx[name] = rows
    return idx


def unpack_lzss(src):
    """LZSS as UnpackBufferedStream decodes it: ring of 0x2000 indexed by output position."""
    ring = bytearray(0x2000)
    out = bytearray()
    i, n, flags = 0, len(src), 0
    while i < n:
        flags >>= 1
        if not (flags & 0x100):
            flags = src[i] | 0xFF00
            i += 1
            if i >= n:
                break
        low = src[i]
        i += 1
        if flags & 1:
            ring[len(out) & 0x1FFF] = low
            out.append(low)
        else:
            if i >= n:
                break
            copy = low | (src[i] << 8)
            i += 1
            length = (copy >> 13) + 3
            s = copy & 0x1FFF
            for _ in range(length):
                b = ring[s & 0x1FFF]
                s += 1
                ring[len(out) & 0x1FFF] = b
                out.append(b)
    return bytes(out)


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def cmd_info(iso):
    d = Disc(iso)
    elf_data = d.read(ELF_SECTOR, ELF_SIZE)
    print("iso bytes      ", d.size, f"({d.size // SECTOR} sectors)")
    print("elf sha256 ok  ", hashlib.sha256(elf_data).hexdigest() == EXPECTED_ELF_SHA256)
    idx = build_index(Elf(elf_data))
    for k, rows in idx.items():
        live = [r for r in rows if r["size"]]
        print(f"{k:13s} {len(live):3d} records, {sum(r['size'] for r in live) / 2**20:8.1f} MiB")


def cmd_index(iso, out):
    idx = build_index(Disc(iso).elf())
    with open(out, "w", encoding="utf-8") as f:
        json.dump(idx, f, indent=1)
    print("wrote", out)


def cmd_extract(iso, outdir, levels_only=False):
    d = Disc(iso)
    idx = build_index(d.elf())
    os.makedirs(outdir, exist_ok=True)
    manifest = []
    for table, rows in idx.items():
        if levels_only and table != "levels":
            continue
        tdir = os.path.join(outdir, table)
        os.makedirs(tdir, exist_ok=True)
        for r in rows:
            if not r["size"]:
                continue
            raw = d.read(r["sector"], r["size"])
            stem = f"{r['index']:02d}"
            if table == "levels":
                stem += f"_{r['levelId']:04x}"
                data = unpack_lzss(raw)
                ext = ".lvl"
            else:
                data, ext = raw, ".bin"
            path = os.path.join(tdir, stem + ext)
            with open(path, "wb") as f:
                f.write(data)
            manifest.append({**r, "table": table, "file": os.path.relpath(path, outdir),
                             "outBytes": len(data), "sha256": hashlib.sha256(data).hexdigest()})
    with open(os.path.join(outdir, "manifest.json"), "w", encoding="utf-8") as f:
        json.dump(manifest, f, indent=1)
    print(f"extracted {len(manifest)} files to {outdir}")


if __name__ == "__main__":
    a = sys.argv[1:]
    if len(a) >= 2 and a[0] == "info":
        cmd_info(a[1])
    elif len(a) == 3 and a[0] == "index":
        cmd_index(a[1], a[2])
    elif len(a) >= 3 and a[0] == "extract":
        cmd_extract(a[1], a[2], "--levels-only" in a)
    else:
        print(__doc__)
        sys.exit(2)
