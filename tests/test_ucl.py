#!/usr/bin/env python3
"""Round-trip tests for tools/ucl.py using a small NRV2B-LE32 *encoder* written here.

The encoder mirrors the decoder's bit consumption exactly (control word allocated at
the position where the first bit is needed), so every branch of the decoder is hit:
literals, new offsets, last-offset reuse, short / extended lengths, offsets > 0xD00
(length bonus), multi-block and stored-block containers.  No game data involved.
"""
import os
import random
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
import ucl  # noqa: E402


class Enc:
    def __init__(self):
        self.out, self.pos, self.left, self.cur, self.last = bytearray(), 0, 0, 0, 1
        self.ref = bytearray()          # what the decoder must produce

    def bit(self, b):
        if self.left == 0:
            self.pos = len(self.out)
            self.out += b"\0\0\0\0"
            self.left, self.cur = 32, 0
        self.left -= 1
        self.cur |= (b & 1) << self.left
        struct.pack_into("<I", self.out, self.pos, self.cur)

    def varbits(self, v):               # v >= 2: bits below the leading 1, each followed by a stop flag
        bs = bin(v)[3:]
        for i, ch in enumerate(bs):
            self.bit(int(ch))
            self.bit(1 if i == len(bs) - 1 else 0)

    def lit(self, data):
        for c in data:
            self.bit(1)
            self.out.append(c)
            self.ref.append(c)

    def match(self, off, count, allow_reuse=True):
        assert count >= 2 and off <= len(self.ref)
        self.bit(0)                                         # end of literal run
        if allow_reuse and off == self.last:
            self.varbits(2)
        else:
            self.varbits(((off - 1) >> 8) + 3)
            self.out.append((off - 1) & 255)
            self.last = off
        raw = count - 1 - (1 if off > 0xD00 else 0)
        assert raw >= 1
        if raw <= 3:
            self.bit((raw >> 1) & 1)
            self.bit(raw & 1)
        else:
            self.bit(0)
            self.bit(0)
            self.varbits(raw - 2)
        for _ in range(count):
            self.ref.append(self.ref[-off])

    def finish(self):
        self.bit(0)
        self.varbits(0x1000002)
        self.out.append(0xFF)
        return bytes(self.out)


def comp(e):
    """(olen, compressed payload) for a compressed block. A packed size equal to the
    unpacked size would be read as a *stored* block (uclpack convention), so refuse it."""
    stream = e.finish()
    assert len(stream) != len(e.ref), "test case collides with the stored-block rule; make it bigger"
    return len(e.ref), stream


def container(blocks):
    """blocks: list of (olen, payload); payload len == olen means stored."""
    out = ucl.MAGIC + struct.pack(">IBBI", 0, 0x2B, 7, max(o for o, _ in blocks))
    for olen, payload in blocks:
        out += struct.pack(">II", olen, len(payload)) + payload
    return out + struct.pack(">I", 0)


def check(name, got, want):
    ok = got == want
    print("  %-52s %s" % (name, "ok" if ok else "FAIL"))
    return ok


def main():
    rnd = random.Random(1234)
    results = []

    e = Enc(); e.lit(b"HELLO WORLD")
    results.append(check("literals only", ucl.unpack(container([comp(e)]))[0], bytes(e.ref)))

    e = Enc(); e.lit(b"A"); e.match(1, 10)
    results.append(check("run (offset 1, overlapping copy)", ucl.unpack(container([comp(e)]))[0], bytes(e.ref)))

    e = Enc(); e.lit(b"abc"); e.match(3, 30); e.lit(b"Q"); e.match(3, 20); e.match(3, 2, allow_reuse=False)
    results.append(check("repeat pattern + last-offset reuse + explicit", ucl.unpack(container([comp(e)]))[0], bytes(e.ref)))

    e = Enc(); e.lit(b"0123456789"); e.match(5, 300); e.match(10, 2); e.match(7, 40)
    results.append(check("extended lengths (300, 40) and short (2)", ucl.unpack(container([comp(e)]))[0], bytes(e.ref)))

    big = bytes(rnd.randrange(256) for _ in range(5000))
    e = Enc(); e.lit(big); e.match(4000, 50); e.match(0xD00, 17); e.match(0xD01, 17); e.match(4900, 3)
    results.append(check("far offsets around 0xD00 (length bonus)", ucl.unpack(container([comp(e)]))[0], bytes(e.ref)))

    e1 = Enc(); e1.lit(b"first block "); e1.match(6, 20)
    stored = b"stored block, not compressed"
    e2 = Enc(); e2.lit(b"third"); e2.match(5, 12)
    out, info = ucl.unpack(container([comp(e1), (len(stored), stored), comp(e2)]))
    results.append(check("multi-block incl. stored block", out, bytes(e1.ref) + stored + bytes(e2.ref)))
    results.append(check("multi-block header info", info["blocks"], 3))

    # error handling
    for name, blob in (("bad magic", b"\0" * 40),
                       ("truncated block", container([(10, b"\x80\0\0\0")])[:-8]),
                       ("size mismatch", container([(99, Enc().finish())]))):
        try:
            ucl.unpack(blob)
            results.append(check("error: " + name, "no error", "error"))
        except (ucl.UclError, struct.error):
            results.append(check("error: " + name, "error", "error"))

    print("\n%d/%d passed" % (sum(results), len(results)))
    sys.exit(0 if all(results) else 1)


if __name__ == "__main__":
    main()
