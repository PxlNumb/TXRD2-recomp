#!/usr/bin/env python3
"""UCL (uclpack) container + NRV2B decompressor, as used by BUILD.DAT entries.

Container (all integers big endian), verified on real entries:
    8   magic      00 e9 'U' 'C' 'L' ff 01 1a
    4   flags      (0 here; no checksums)
    1   method     0x2b = NRV2B   (0x2d NRV2D / 0x2e NRV2E are not implemented)
    1   level
    4   block_size (equals the TOC `aux` field = uncompressed size for small files)
  then blocks:
    4   out_len    (0 = end of stream)
    4   in_len     (in_len == out_len means the block is stored uncompressed)
    in_len bytes
The bit stream is NRV2B in its *LE32* flavour (ucl_nrv2b_decompress_le32): control bits come from
32-bit little-endian words (MSB first) interleaved with the literal / offset bytes.
A plain uclpack 8-bit stream (ucl_nrv2b_decompress_8) does NOT decode these files.

Usage: ucl.py <in.bin> [out.bin]      (prints the header; writes the data if out given)
"""
import struct
import sys

MAGIC = b"\x00\xe9UCL\xff\x01\x1a"


class UclError(Exception):
    pass


def nrv2b_decompress(src, out_len):
    ip, op, bb, bc = 0, bytearray(), 0, 0
    n = len(src)

    def getbit():
        """ucl_nrv2b_decompress_le32 bit reader: 32-bit little-endian words, MSB first"""
        nonlocal ip, bb, bc
        if bc > 0:
            bc -= 1
            return (bb >> bc) & 1
        if ip + 4 > n:
            raise UclError("input overrun")
        bb = struct.unpack_from("<I", src, ip)[0]
        ip += 4
        bc = 31
        return (bb >> 31) & 1

    last_off = 1
    while True:
        while getbit():                                  # literal run
            if ip >= n:
                raise UclError("input overrun (literal)")
            op.append(src[ip])
            ip += 1
        m_off = 1
        while True:
            m_off = m_off * 2 + getbit()
            if m_off > 0xFFFFFF + 3:
                raise UclError("offset overflow")
            if getbit():
                break
        if m_off == 2:
            m_off = last_off
        else:
            if ip >= n:
                raise UclError("input overrun (offset)")
            m_off = (m_off - 3) * 256 + src[ip]
            ip += 1
            if m_off == 0xFFFFFFFF:                       # end-of-block marker
                break
            m_off += 1
            last_off = m_off
        m_len = getbit()
        m_len = m_len * 2 + getbit()
        if m_len == 0:
            m_len = 1
            while True:
                m_len = m_len * 2 + getbit()
                if m_len > 0xFFFFFF:
                    raise UclError("length overflow")
                if getbit():
                    break
            m_len += 2
        if m_off > 0xD00:
            m_len += 1
        if m_off > len(op):
            raise UclError("lookbehind overrun")
        pos = len(op) - m_off
        for _ in range(m_len + 1):                        # byte by byte: ranges may overlap
            op.append(op[pos])
            pos += 1
    if len(op) != out_len:
        raise UclError("size mismatch: got %d, header says %d" % (len(op), out_len))
    if ip != n:
        raise UclError("%d unused input byte(s)" % (n - ip))
    return bytes(op)


def unpack(data):
    """Returns (bytes, info dict)."""
    if data[:8] != MAGIC:
        raise UclError("not a UCL stream")
    flags, method, level, block = struct.unpack_from(">IBBI", data, 8)
    if method != 0x2B:
        raise UclError("unsupported UCL method 0x%02x" % method)
    pos, out, nblocks = 18, bytearray(), 0
    while True:
        (olen,) = struct.unpack_from(">I", data, pos)
        pos += 4
        if olen == 0:
            break
        (ilen,) = struct.unpack_from(">I", data, pos)
        pos += 4
        blk = data[pos:pos + ilen]
        if len(blk) != ilen:
            raise UclError("truncated block")
        pos += ilen
        out += blk if ilen == olen else nrv2b_decompress(blk, olen)
        nblocks += 1
    if pos != len(data):
        raise UclError("%d trailing byte(s) after end marker" % (len(data) - pos))
    return bytes(out), {"flags": flags, "method": method, "level": level,
                        "block_size": block, "blocks": nblocks}


def main(argv):
    data = open(argv[1], "rb").read()
    out, info = unpack(data)
    print("%s: %d -> %d bytes, %s" % (argv[1], len(data), len(out), info))
    print("first bytes:", out[:16].hex(" "), "|", "".join(chr(c) if 32 <= c < 127 else "." for c in out[:16]))
    if len(argv) > 2:
        open(argv[2], "wb").write(out)


if __name__ == "__main__":
    main(sys.argv)
