#!/usr/bin/env python3
"""Executes recompiled synthetic MIPS code and checks the results.

Builds small R5900 programs with a mini assembler, recompiles them with
tools/recomp.py, compiles the C with the host compiler and runs it through
tests/harness.c.  Needs gcc (or clang via CC=...).  No game data involved.

    python tests/test_recomp.py
"""
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..")
sys.path.insert(0, os.path.join(ROOT, "tools"))

import recomp  # noqa: E402

R = dict(zero=0, at=1, v0=2, v1=3, a0=4, a1=5, a2=6, a3=7, t0=8, t1=9, t2=10, t3=11, t4=12,
         t5=13, t6=14, t7=15, s0=16, s1=17, t8=24, t9=25, sp=29, ra=31)


class Asm:
    """Tiny assembler with labels. Registers are names from R."""

    def __init__(self, base):
        self.base, self.words, self.labels, self.fix = base, [], {}, []

    @property
    def pc(self):
        return self.base + 4 * len(self.words)

    def label(self, n):
        self.labels[n] = self.pc

    def w(self, v):
        self.words.append(v & 0xFFFFFFFF)

    def _r(self, op, rs, rt, rd, sa, fn):
        self.w((op << 26) | (R[rs] << 21) | (R[rt] << 16) | (R[rd] << 11) | (sa << 6) | fn)

    def _i(self, op, rs, rt, imm):
        self.w((op << 26) | (R[rs] << 21) | (R[rt] << 16) | (imm & 0xFFFF))

    def _b(self, op, rs, rt, lab):
        self.fix.append((len(self.words), lab, "b"))
        self._i(op, rs, rt, 0)

    def nop(self): self.w(0)
    def addu(self, d, s, t): self._r(0, s, t, d, 0, 33)
    def subu(self, d, s, t): self._r(0, s, t, d, 0, 35)
    def slt(self, d, s, t): self._r(0, s, t, d, 0, 42)
    def sll(self, d, t, sa): self._r(0, "zero", t, d, sa, 0)
    def sra(self, d, t, sa): self._r(0, "zero", t, d, sa, 3)
    def jr(self, s): self._r(0, s, "zero", "zero", 0, 8)
    def jalr(self, s, d="ra"): self._r(0, s, "zero", d, 0, 9)
    def mult(self, s, t): self._r(0, s, t, "zero", 0, 24)
    def div(self, s, t): self._r(0, s, t, "zero", 0, 26)
    def mflo(self, d): self._r(0, "zero", "zero", d, 0, 18)
    def mfhi(self, d): self._r(0, "zero", "zero", d, 0, 16)
    def addiu(self, t, s, i): self._i(9, s, t, i)
    def slti(self, t, s, i): self._i(10, s, t, i)
    def ori(self, t, s, i): self._i(13, s, t, i)
    def lui(self, t, i): self._i(15, "zero", t, i)
    def lw(self, t, off, s): self._i(35, s, t, off)
    def sw(self, t, off, s): self._i(43, s, t, off)
    def lwl(self, t, off, s): self._i(34, s, t, off)
    def lwr(self, t, off, s): self._i(38, s, t, off)
    def swl(self, t, off, s): self._i(42, s, t, off)
    def swr(self, t, off, s): self._i(46, s, t, off)
    def beq(self, s, t, lab): self._b(4, s, t, lab)
    def bne(self, s, t, lab): self._b(5, s, t, lab)
    def bgtz(self, s, lab): self._b(7, s, "zero", lab)
    def beql(self, s, t, lab): self._b(20, s, t, lab)
    def bnel(self, s, t, lab): self._b(21, s, t, lab)

    def j(self, lab):
        self.fix.append((len(self.words), lab, "j"))
        self.w(2 << 26)

    def jal(self, lab):
        self.fix.append((len(self.words), lab, "j"))
        self.w(3 << 26)

    def ret(self):
        self.jr("ra")
        self.nop()

    def finish(self, extern=None):
        labs = dict(extern or {})
        labs.update(self.labels)          # local labels win over global function names
        for idx, lab, kind in self.fix:
            t = labs[lab]
            pc = self.base + 4 * idx
            if kind == "b":
                self.words[idx] |= ((t - (pc + 4)) >> 2) & 0xFFFF
            else:
                self.words[idx] |= (t >> 2) & 0x3FFFFFF
        return self.words


class FakeImage:
    def __init__(self):
        self.mem = {}

    def put(self, base, words):
        for i, w in enumerate(words):
            self.mem[base + 4 * i] = w

    def u32(self, a):
        return self.mem.get(a, 0)


def build():
    img, funcs, jt, labs = FakeImage(), {}, [], {}
    progs = []

    def func(name, base, body):
        a = Asm(base)
        body(a)
        progs.append((name, base, a))
        labs.update({name: base})
        labs.update({"%s.%s" % (name, k): v for k, v in a.labels.items()})
        return a

    # 1. condition evaluated before the delay slot runs (not taken)
    def f(a):
        a.addiu("t0", "zero", 1)
        a.beq("t0", "zero", "skip")
        a.addiu("t0", "zero", 0)          # slot: runs, but must not affect the branch
        a.addiu("v0", "zero", 7)
        a.label("skip")
        a.ret()
    func("cond_before_slot", 0x1000, f)

    # 2. taken branch still runs its delay slot
    def f(a):
        a.addiu("a1", "zero", 3)
        a.bne("a1", "zero", "L")
        a.addiu("v1", "zero", 11)         # slot
        a.addiu("v1", "zero", 99)         # skipped
        a.label("L")
        a.ret()
    func("slot_on_taken", 0x1100, f)

    # 3. branch-likely: slot only when taken
    def f(a):
        a.beql("zero", "zero", "L1")
        a.addiu("v0", "zero", 5)          # runs (taken)
        a.addiu("v0", "zero", 100)
        a.label("L1")
        a.bnel("zero", "zero", "L2")
        a.addiu("v1", "zero", 9)          # must NOT run (not taken)
        a.addiu("a0", "zero", 1)
        a.label("L2")
        a.ret()
    func("likely", 0x1200, f)

    # 4. recursion: fact(n) with jal, stack frame, mult
    def f(a):
        a.addiu("sp", "sp", -16)
        a.sw("ra", 0, "sp")
        a.sw("a0", 4, "sp")
        a.slti("t0", "a0", 2)
        a.beq("t0", "zero", "rec")
        a.nop()
        a.addiu("v0", "zero", 1)
        a.j("end")
        a.nop()
        a.label("rec")
        a.addiu("a0", "a0", -1)
        a.jal("fact")
        a.nop()
        a.lw("a0", 4, "sp")
        a.mult("a0", "v0")
        a.mflo("v0")
        a.label("end")
        a.lw("ra", 0, "sp")
        a.addiu("sp", "sp", 16)
        a.ret()
    func("fact", 0x1300, f)

    # 5. switch through a jump table (data at 0x2000)
    def f(a):
        a.slti("at", "a0", 3)
        a.beq("at", "zero", "dflt")
        a.nop()
        a.lui("v1", 0)
        a.sll("v0", "a0", 2)
        a.addiu("v1", "v1", 0x2000)
        a.addu("v0", "v0", "v1")
        a.lw("v0", 0, "v0")
        a.nop()
        a.label("jr")
        a.jr("v0")
        a.nop()
        a.label("c0")
        a.addiu("v0", "zero", 100)
        a.ret()
        a.label("c1")
        a.addiu("v0", "zero", 101)
        a.ret()
        a.label("c2")
        a.addiu("v0", "zero", 102)
        a.ret()
        a.label("dflt")
        a.addiu("v0", "zero", -1)
        a.ret()
    sw = func("switch", 0x1400, f)
    img.put(0x2000, [sw.labels["c0"], sw.labels["c1"], sw.labels["c2"]])
    jt.append((sw.labels["jr"], [sw.labels["c0"], sw.labels["c1"], sw.labels["c2"]]))

    # 6. unaligned load/store halves
    def f(a):
        a.lwr("v0", 1, "a0")
        a.lwl("v0", 4, "a0")
        a.addiu("t0", "zero", 0)
        a.lui("t0", 0xAABB)
        a.ori("t0", "t0", 0xCCDD)
        a.swr("t0", 0, "a1")
        a.swl("t0", 3, "a1")
        a.ret()
    func("unaligned", 0x1500, f)

    # 7. div / signed arithmetic / sign extension
    def f(a):
        a.addiu("a0", "zero", -7)
        a.addiu("a1", "zero", 2)
        a.div("a0", "a1")
        a.mflo("v0")
        a.mfhi("v1")
        a.lui("t1", 0x8000)
        a.slt("t2", "t1", "zero")
        a.ret()
    func("divsign", 0x1600, f)

    # 8. loop with back edge: sum 10..1
    def f(a):
        a.addiu("v0", "zero", 0)
        a.addiu("t0", "zero", 10)
        a.label("loop")
        a.addu("v0", "v0", "t0")
        a.addiu("t0", "t0", -1)
        a.bgtz("t0", "loop")
        a.nop()
        a.ret()
    func("loop", 0x1700, f)

    # 9. tail call (j to another function) and indirect call (jalr)
    def f(a):
        a.j("tail_target")
        a.addiu("a0", "a0", 1)            # slot runs before the transfer
    func("tail", 0x1800, f)

    def f(a):
        a.addu("v0", "a0", "a0")
        a.ret()
    func("tail_target", 0x1900, f)

    def f(a):
        a.addiu("sp", "sp", -16)
        a.sw("ra", 0, "sp")
        a.lui("t9", 0)
        a.ori("t9", "t9", 0x1900)
        a.jalr("t9")
        a.addiu("a0", "a0", 10)           # slot of jalr
        a.addiu("v1", "v0", 1)
        a.lw("ra", 0, "sp")
        a.addiu("sp", "sp", 16)
        a.ret()
    func("indirect", 0x1A00, f)

    for name, base, a in progs:
        words = a.finish(labs)
        img.put(base, words)
        funcs[base] = base + 4 * len(words)
    return img, funcs, jt, labs


def cc():
    return os.environ.get("CC", "gcc")


def main():
    img, funcs, jt, labs = build()
    tmp = tempfile.mkdtemp(prefix="recomp_test_")
    gen = recomp.Gen(img, funcs, jt)
    recomp.write_outputs(gen, funcs, tmp, 50)
    exe = os.path.join(tmp, "t.out")
    srcs = [os.path.join(tmp, f) for f in os.listdir(tmp) if f.endswith(".c")]
    cmd = [cc(), "-O1", "-Wall", "-Wno-unused-label", "-Wno-unused-variable", "-I", tmp,
           "-I", os.path.join(ROOT, "runtime", "include"), "-o", exe,
           os.path.join(HERE, "harness.c"), os.path.join(ROOT, "runtime", "src", "dispatch.c"),
           os.path.join(ROOT, "runtime", "src", "mmi.c")] + srcs + ["-lm"]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        print(r.stderr)
        sys.exit("compile failed (generated code in %s)" % tmp)
    if r.stderr.strip():
        print("compiler warnings:\n" + r.stderr)

    def run(name, regs=None, mem=None, dump=()):
        args = [exe, "%x" % labs[name]]
        args += ["r%d=%x" % (R[k], v) for k, v in (regs or {}).items()]
        args += ["m32@%x=%x" % kv for kv in (mem or {}).items()]
        args += ["dump@%x" % d for d in dump]
        try:
            p = subprocess.run(args, capture_output=True, text=True, timeout=10)
        except subprocess.TimeoutExpired:
            raise RuntimeError("%s: timed out (infinite loop?) args=%s" % (name, args[1:]))
        if p.returncode:
            raise RuntimeError("%s: harness failed: %s" % (name, p.stderr.strip()))
        out = {}
        for line in p.stdout.split():
            k, v = line.split("=")
            out[k] = int(v, 16)
        return out

    def reg(o, n):
        return o["r%d" % R[n]]

    M64 = (1 << 64) - 1
    fails = []

    def check(label, got, want):
        ok = got == want
        print("  %-48s %s" % (label, "ok" if ok else "FAIL got %#x want %#x" % (got, want)))
        if not ok:
            fails.append(label)

    print("running %d programs from %s" % (len(funcs), tmp))
    o = run("cond_before_slot")
    check("cond evaluated before slot: v0", reg(o, "v0"), 7)
    check("cond evaluated before slot: slot ran (t0)", reg(o, "t0"), 0)
    o = run("slot_on_taken")
    check("slot runs on taken branch: v1", reg(o, "v1"), 11)
    o = run("likely")
    check("beql taken runs slot: v0", reg(o, "v0"), 5)
    check("bnel not taken skips slot: v1", reg(o, "v1"), 0)
    check("fallthrough after bnel: a0", reg(o, "a0"), 1)
    for n, want in ((1, 1), (5, 120), (6, 720), (10, 3628800)):
        o = run("fact", {"a0": n})
        check("fact(%d) recursion/stack/mult" % n, reg(o, "v0"), want)
        check("fact(%d) restores sp" % n, reg(o, "sp"), 0x1FF000)
    for n, want in ((0, 100), (1, 101), (2, 102), (3, M64), (50, M64)):
        o = run("switch", {"a0": n}, {0x2000 + 4 * i: img.u32(0x2000 + 4 * i) for i in range(3)})
        check("switch(%d) via jump table" % n, reg(o, "v0"), want)
    o = run("unaligned", {"a0": 0x3000, "a1": 0x3011},
            {0x3000: 0x44332211, 0x3004: 0x88776655}, dump=[0x3010, 0x3014])
    check("lwr+lwl unaligned load", reg(o, "v0"), 0x55443322)
    check("swr+swl unaligned store low", o["m32@3010"], 0xBBCCDD00)
    check("swr+swl unaligned store high", o["m32@3014"], 0x000000AA)
    o = run("divsign")
    check("div -7/2 quotient", reg(o, "v0"), (-3) & M64)
    check("div -7/2 remainder", reg(o, "v1"), (-1) & M64)
    check("lui 0x8000 sign-extends to 64 bits", reg(o, "t1"), 0xFFFFFFFF80000000)
    check("slt on sign-extended value", reg(o, "t2"), 1)
    o = run("loop")
    check("loop sum 10..1", reg(o, "v0"), 55)
    o = run("tail", {"a0": 20})
    check("tail call: slot ran, callee result", reg(o, "v0"), 42)
    o = run("indirect", {"a0": 5})
    check("jalr: slot runs before call", reg(o, "v0"), 30)
    check("jalr: continues after call", reg(o, "v1"), 31)
    print()
    print("MMI unit tests:")
    mexe = os.path.join(tmp, "test_mmi")
    r = subprocess.run([cc(), "-O1", "-Wall", "-I", os.path.join(ROOT, "runtime", "include"),
                        os.path.join(HERE, "test_mmi.c"), os.path.join(ROOT, "runtime", "src", "mmi.c"),
                        "-o", mexe], capture_output=True, text=True)
    if r.returncode:
        print(r.stderr)
        fails.append("mmi build")
    else:
        p = subprocess.run([mexe], capture_output=True, text=True)
        print("  " + p.stdout.strip().splitlines()[-1])
        if p.returncode:
            fails.append("mmi tests")
    print("Kernel tests:")
    kexe = os.path.join(tmp, "test_kernel")
    r = subprocess.run([cc(), "-O1", "-Wall", "-I", os.path.join(ROOT, "runtime", "include"),
                        os.path.join(HERE, "test_kernel.c"), os.path.join(ROOT, "runtime", "src", "kernel.c"),
                        os.path.join(ROOT, "runtime", "src", "dispatch.c"), "-o", kexe],
                       capture_output=True, text=True)
    if r.returncode:
        print(r.stderr)
        fails.append("kernel build")
    else:
        p = subprocess.run([kexe], capture_output=True, text=True, timeout=60)
        print("  " + p.stdout.strip().splitlines()[-1])
        if p.returncode:
            fails.append("kernel tests")
    print("stats:", dict(gen.stats["unimpl"]) or "no unimplemented mnemonics")
    if fails:
        sys.exit("%d check(s) failed" % len(fails))
    print("all checks passed")


if __name__ == "__main__":
    main()
