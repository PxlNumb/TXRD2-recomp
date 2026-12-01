#!/usr/bin/env python3
"""BUILD.TOC parser for Tokyo Xtreme Racer: Drift 2 (SLUS-21394).

Layout (little endian), verified against the real file:

    header  16 bytes : u32 entry_count, 3 x u32 (unknown, probably ids/checksums)
    entry   16 bytes : u32 start_sector   (2048-byte sectors inside BUILD.DAT)
                       u32 size           (bytes)
                       u32 aux            uncompressed size (confirmed on 4 samples: it equals the
                                           block_size of the UCL stream stored in the entry; 0 for
                                           ~270 entries, probably stored raw - unconfirmed)
                       u32 flags          (0 on three samples, 11 on entry 10000: type id? - unknown)

Each compressed entry is a UCL container (NRV2B, LE32 bit stream): see tools/ucl.py.

Entries are contiguous (start[i+1] == start[i] + ceil(size[i] / 2048)) except
for entries 3027..3098, a different structure that lives in the video area
(entry 3027 is ~1.1 GB).  See docs/NOTES.md.

Usage:
    toc.py BUILD.TOC                       summary
    toc.py BUILD.TOC list [first] [count]  print entries
    toc.py BUILD.TOC extract BUILD.DAT INDEX OUT   copy the raw bytes of one entry
    toc.py BUILD.TOC unpack BUILD.DAT INDEX OUT    same, but decompress UCL entries
"""
import struct
import sys

SECTOR = 2048


class Toc:
    def __init__(self, path):
        d = open(path, "rb").read()
        self.count, *self.header_words = struct.unpack_from("<4I", d, 0)
        if 16 + self.count * 16 != len(d):
            raise ValueError("size mismatch: %d entries do not fit in %d bytes" % (self.count, len(d)))
        self.entries = [struct.unpack_from("<4I", d, 16 + i * 16) for i in range(self.count)]

    def raw_extent(self, i):
        s, size, _aux, _flags = self.entries[i]
        return s * SECTOR, size

    def irregular(self):
        """indices whose successor does not start right after them"""
        out = []
        for i in range(self.count - 1):
            s, size = self.entries[i][0], self.entries[i][1]
            if s + (size + SECTOR - 1) // SECTOR != self.entries[i + 1][0]:
                out.append(i)
        return out


def main(argv):
    toc = Toc(argv[1])
    cmd = argv[2] if len(argv) > 2 else "summary"
    if cmd == "summary":
        irr = toc.irregular()
        last = toc.entries[-1]
        print("entries   :", toc.count)
        print("header    :", ", ".join("0x%08x" % w for w in toc.header_words))
        print("irregular :", len(irr), "(indices %d..%d)" % (irr[0], irr[-1]) if irr else "")
        print("DAT size  : %d KB (from last entry)" % (((last[0] + (last[1] + SECTOR - 1) // SECTOR) * SECTOR) // 1024))
    elif cmd == "list":
        first = int(argv[3]) if len(argv) > 3 else 0
        n = int(argv[4]) if len(argv) > 4 else 20
        for i in range(first, min(first + n, toc.count)):
            s, size, aux, fl = toc.entries[i]
            print("%5d  sector %7d  offset 0x%010x  size %10d  aux %10d  flags %d" % (i, s, s * SECTOR, size, aux, fl))
    elif cmd == "extract":
        dat, idx, out = argv[3], int(argv[4]), argv[5]
        off, size = toc.raw_extent(idx)
        with open(dat, "rb") as f:
            f.seek(off)
            open(out, "wb").write(f.read(size))
        print("wrote %d bytes from offset 0x%x" % (size, off))
    elif cmd == "unpack":
        import ucl
        dat, idx, out = argv[3], int(argv[4]), argv[5]
        off, size = toc.raw_extent(idx)
        with open(dat, "rb") as f:
            f.seek(off)
            raw = f.read(size)
        if raw[:8] == ucl.MAGIC:
            data, info = ucl.unpack(raw)
            aux = toc.entries[idx][2]
            note = "" if aux == len(data) else "  WARNING: TOC aux=%d differs" % aux
            print("entry %d: %d -> %d bytes (UCL)%s" % (idx, size, len(data), note))
        else:
            data = raw
            print("entry %d: %d bytes, not UCL: written as is" % (idx, size))
        open(out, "wb").write(data)
    else:
        print(__doc__)


if __name__ == "__main__":
    main(sys.argv)
