"""Minimal ELF32 loader for PS2 EE executables.

Builds a flat memory image of the PT_LOAD segments so the other tools can
read words by virtual address.
"""
import struct


class Image:
    def __init__(self, path):
        with open(path, "rb") as f:
            d = f.read()
        if d[:4] != b"\x7fELF":
            raise ValueError("not an ELF file")
        (_type, _machine, _ver, self.entry, phoff, _shoff, _flags, _ehsize,
         phentsize, phnum, _shentsize, _shnum, _shstrndx) = struct.unpack_from("<HHIIIIIHHHHHH", d, 16)
        self.segments = []
        for i in range(phnum):
            p_type, off, vaddr, _paddr, filesz, memsz, flags, _align = struct.unpack_from(
                "<8I", d, phoff + i * phentsize
            )
            if p_type == 1 and memsz:  # PT_LOAD
                self.segments.append((vaddr, off, filesz, memsz))
        if not self.segments:
            raise ValueError("no PT_LOAD segments")
        self.base = min(s[0] for s in self.segments)
        self.end = max(s[0] + s[3] for s in self.segments)
        self.mem = bytearray(self.end - self.base)
        for vaddr, off, filesz, _memsz in self.segments:
            self.mem[vaddr - self.base : vaddr - self.base + filesz] = d[off : off + filesz]
        # words available (file-backed part only; BSS is zero)
        self.file_end = max(v + fs for v, _o, fs, _m in self.segments)

    def contains(self, addr):
        return self.base <= addr < self.end

    def u32(self, addr):
        o = addr - self.base
        return struct.unpack_from("<I", self.mem, o)[0]

    def words(self, start, end):
        o = start - self.base
        n = (end - start) // 4
        return struct.unpack_from("<%dI" % n, self.mem, o)

    def cstring(self, addr, maxlen=256):
        o = addr - self.base
        e = self.mem.find(b"\0", o, o + maxlen)
        if e < 0:
            return None
        return bytes(self.mem[o:e])
