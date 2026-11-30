"""R5900 (PS2 Emotion Engine) instruction decoder / disassembler.

decode(word, pc) -> Insn(pc, word, mn, ops, kind, target)

kind:  None      plain instruction
       'b'       conditional branch (has delay slot); target = taken address
       'bl'      branch-likely (delay slot only executed when taken)
       'j'       unconditional j / b (target known)
       'jal'     call with known target
       'bal'     bgezal / bltzal style call
       'jr'      indirect jump (not ra)
       'ret'     jr ra
       'jalr'    indirect call
       'syscall'
       'unk'     not a valid R5900 encoding (probably data)
"""
import sys
from collections import namedtuple

Insn = namedtuple("Insn", "pc word mn ops kind target")

REG = ["zero", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2", "t3", "t4", "t5",
       "t6", "t7", "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1",
       "gp", "sp", "fp", "ra"]


def R(r):
    return "$" + REG[r]


def F(r):
    return "$f%d" % r


def V(r):
    return "$vf%d" % r


def sx16(x):
    return x - 0x10000 if x & 0x8000 else x


SPECIAL3 = {32: "add", 33: "addu", 34: "sub", 35: "subu", 36: "and", 37: "or", 38: "xor", 39: "nor",
            42: "slt", 43: "sltu", 44: "dadd", 45: "daddu", 46: "dsub", 47: "dsubu",
            10: "movz", 11: "movn"}
SPECIAL_SH = {0: "sll", 2: "srl", 3: "sra", 56: "dsll", 58: "dsrl", 59: "dsra",
              60: "dsll32", 62: "dsrl32", 63: "dsra32"}
SPECIAL_SHV = {4: "sllv", 6: "srlv", 7: "srav", 20: "dsllv", 22: "dsrlv", 23: "dsrav"}
SPECIAL_MULDIV = {24: "mult", 25: "multu", 26: "div", 27: "divu"}
SPECIAL_TRAP = {48: "tge", 49: "tgeu", 50: "tlt", 51: "tltu", 52: "teq", 54: "tne"}

IMM_OPS = {8: "addi", 9: "addiu", 10: "slti", 11: "sltiu", 24: "daddi", 25: "daddiu"}
LOGIC_IMM = {12: "andi", 13: "ori", 14: "xori"}
LOADS = {26: "ldl", 27: "ldr", 30: "lq", 32: "lb", 33: "lh", 34: "lwl", 35: "lw", 36: "lbu",
         37: "lhu", 38: "lwr", 39: "lwu", 55: "ld"}
STORES = {31: "sq", 40: "sb", 41: "sh", 42: "swl", 43: "sw", 44: "sdl", 45: "sdr", 46: "swr", 63: "sd"}
BR2 = {4: "beq", 5: "bne", 20: "beql", 21: "bnel"}
BR1 = {6: "blez", 7: "bgtz", 22: "blezl", 23: "bgtzl"}

REGIMM = {0: "bltz", 1: "bgez", 2: "bltzl", 3: "bgezl", 16: "bltzal", 17: "bgezal",
          18: "bltzall", 19: "bgezall"}
REGIMM_TRAPI = {8: "tgei", 9: "tgeiu", 10: "tlti", 11: "tltiu", 12: "teqi", 14: "tnei"}

MMI0 = {0: "paddw", 1: "psubw", 2: "pcgtw", 3: "pmaxw", 4: "paddh", 5: "psubh", 6: "pcgth",
        7: "pmaxh", 8: "paddb", 9: "psubb", 10: "pcgtb", 16: "paddsw", 17: "psubsw",
        18: "pextlw", 19: "ppacw", 20: "paddsh", 21: "psubsh", 22: "pextlh", 23: "ppach",
        24: "paddsb", 25: "psubsb", 26: "pextlb", 27: "ppacb", 30: "pext5", 31: "ppac5"}
MMI1 = {1: "pabsw", 2: "pceqw", 3: "pminw", 4: "padsbh", 5: "pabsh", 6: "pceqh", 7: "pminh",
        10: "pceqb", 16: "padduw", 17: "psubuw", 18: "pextuw", 20: "padduh", 21: "psubuh",
        22: "pextuh", 24: "paddub", 25: "psubub", 26: "pextub", 27: "qfsrv"}
MMI2 = {0: "pmaddw", 2: "psllvw", 3: "psrlvw", 4: "pmsubw", 8: "pmfhi", 9: "pmflo", 10: "pinth",
        12: "pmultw", 13: "pdivw", 14: "pcpyld", 16: "pmaddh", 17: "phmadh", 18: "pand",
        19: "pxor", 20: "pmsubh", 21: "phmsbh", 26: "pexeh", 27: "prevh", 28: "pmulth",
        29: "pdivbw", 30: "pexew", 31: "prot3w"}
MMI3 = {0: "pmadduw", 3: "psravw", 8: "pmthi", 9: "pmtlo", 10: "pinteh", 12: "pmultuw",
        13: "pdivuw", 14: "pcpyud", 18: "por", 19: "pnor", 26: "pexch", 27: "pcpyh", 30: "pexcw"}
# MMI sa-less forms
MMI_SHIFT = {52: "psllh", 54: "psrlh", 55: "psrah", 60: "psllw", 62: "psrlw", 63: "psraw"}
# mnemonics whose operands are (rd, rs, rt) unless listed otherwise
MMI_NOOPS_RS_RT = {"pmfhi", "pmflo"}          # rd only
MMI_RS_ONLY = {"pmthi", "pmtlo"}              # rs only
MMI_RT_ONLY_RD = {"pabsw", "pabsh", "pexeh", "prevh", "pexew", "prot3w", "pexch", "pcpyh",
                  "pexcw", "ppac5", "pext5", "pmfhi"}  # rd, rt
MMI_RS_RT = {"pmultw", "pmultuw", "pmulth", "pdivw", "pdivuw", "pdivbw", "pmaddw", "pmadduw",
             "pmsubw", "pmaddh", "phmadh", "pmsubh", "phmsbh"}  # also write rd (hi/lo)

COP1_S = {0: "add.s", 1: "sub.s", 2: "mul.s", 3: "div.s", 4: "sqrt.s", 5: "abs.s", 6: "mov.s",
          7: "neg.s", 22: "rsqrt.s", 24: "adda.s", 25: "suba.s", 26: "mula.s", 28: "madd.s",
          29: "msub.s", 30: "madda.s", 31: "msuba.s", 36: "cvt.w.s", 40: "max.s", 41: "min.s",
          48: "c.f.s", 50: "c.eq.s", 52: "c.lt.s", 54: "c.le.s"}
COP1_S_2OP = {"sqrt.s", "abs.s", "mov.s", "neg.s", "cvt.w.s"}      # fd, ft / fs
COP1_S_CMP = {"c.f.s", "c.eq.s", "c.lt.s", "c.le.s", "adda.s", "suba.s", "mula.s", "madda.s",
              "msuba.s"}                                           # fs, ft

# VU0 macro mode (COP2, bit 25 set).  Names for the common "special1" ops.
VU_BC = "xyzw"
_VU1 = {}
for i, c in enumerate(VU_BC):
    _VU1[0 + i] = "vadd" + c
    _VU1[4 + i] = "vsub" + c
    _VU1[8 + i] = "vmadd" + c
    _VU1[12 + i] = "vmsub" + c
    _VU1[16 + i] = "vmax" + c
    _VU1[20 + i] = "vmini" + c
    _VU1[24 + i] = "vmul" + c
_VU1.update({28: "vmulq", 29: "vmaxi", 30: "vmuli", 31: "vminii", 32: "vaddq", 33: "vmaddq",
             34: "vaddi", 35: "vmaddi", 36: "vsubq", 37: "vmsubq", 38: "vsubi", 39: "vmsubi",
             40: "vadd", 41: "vmadd", 42: "vmul", 43: "vmax", 44: "vsub", 45: "vmsub",
             46: "vopmsub", 47: "vmini", 48: "viadd", 49: "visub", 50: "viaddi", 52: "viand",
             53: "vior", 56: "vcallms", 57: "vcallmsr"})
_VU_S2 = [
    ["vaddax", "vadday", "vaddaz", "vaddaw"],
    ["vsubax", "vsubay", "vsubaz", "vsubaw"],
    ["vmaddax", "vmadday", "vmaddaz", "vmaddaw"],
    ["vmsubax", "vmsubay", "vmsubaz", "vmsubaw"],
    ["vitof0", "vitof4", "vitof12", "vitof15"],
    ["vftoi0", "vftoi4", "vftoi12", "vftoi15"],
    ["vmulax", "vmulay", "vmulaz", "vmulaw"],
    ["vmulaq", "vabs", "vmulai", "vclipw"],
    ["vaddaq", "vmaddaq", "vaddai", "vmaddai"],
    ["vsubaq", "vmsubaq", "vsubai", "vmsubai"],
    ["vadda", "vmadda", "vmula", None],
    ["vsuba", "vmsuba", "vopmula", "vnop"],
    ["vmove", "vmr32", None, None],
    ["vlqi", "vsqi", "vlqd", "vsqd"],
    ["vdiv", "vsqrt", "vrsqrt", "vwaitq"],
    ["vmtir", "vmfir", "vilwr", "viswr"],
    ["vrnext", "vrget", "vrinit", "vrxor"],
]


def _vu_name(w):
    fn = w & 63
    if fn >= 0x3C:
        row, col = (w >> 6) & 31, w & 3
        if row < len(_VU_S2) and _VU_S2[row][col]:
            return _VU_S2[row][col]
        return "vu.s2.%02x.%d" % (row, col)
    return _VU1.get(fn, "vu.s1.%02x" % fn)


def decode(w, pc):
    op = w >> 26
    rs = (w >> 21) & 31
    rt = (w >> 16) & 31
    rd = (w >> 11) & 31
    sa = (w >> 6) & 31
    fn = w & 63
    imm = w & 0xFFFF
    simm = sx16(imm)

    def mk(mn, ops="", kind=None, target=None):
        return Insn(pc, w, mn, ops, kind, target)

    def unk():
        return mk(".word", "0x%08x" % w, "unk")

    if w == 0:
        return mk("nop")

    if op == 0:  # SPECIAL
        if fn in SPECIAL_SH:
            return mk(SPECIAL_SH[fn], "%s, %s, %d" % (R(rd), R(rt), sa))
        if fn in SPECIAL_SHV:
            return mk(SPECIAL_SHV[fn], "%s, %s, %s" % (R(rd), R(rt), R(rs)))
        if fn in SPECIAL3:
            return mk(SPECIAL3[fn], "%s, %s, %s" % (R(rd), R(rs), R(rt)))
        if fn == 8:
            if rs == 31:
                return mk("jr", R(rs), "ret")
            return mk("jr", R(rs), "jr")
        if fn == 9:
            return mk("jalr", "%s, %s" % (R(rd), R(rs)), "jalr")
        if fn == 12:
            return mk("syscall", "", "syscall")
        if fn == 13:
            return mk("break")
        if fn == 15:
            return mk("sync")
        if fn in (16, 18):
            return mk("mfhi" if fn == 16 else "mflo", R(rd))
        if fn in (17, 19):
            return mk("mthi" if fn == 17 else "mtlo", R(rs))
        if fn == 40:
            return mk("mfsa", R(rd))
        if fn == 41:
            return mk("mtsa", R(rs))
        if fn in SPECIAL_MULDIV:
            # R5900 mult/multu also have a 3-operand form writing rd
            if fn in (24, 25) and rd:
                return mk(SPECIAL_MULDIV[fn], "%s, %s, %s" % (R(rd), R(rs), R(rt)))
            return mk(SPECIAL_MULDIV[fn], "%s, %s" % (R(rs), R(rt)))
        if fn in SPECIAL_TRAP:
            return mk(SPECIAL_TRAP[fn], "%s, %s" % (R(rs), R(rt)))
        return unk()

    if op == 1:  # REGIMM
        t = pc + 4 + simm * 4
        if rt in REGIMM:
            mn = REGIMM[rt]
            kind = "bal" if rt >= 16 else ("bl" if mn.endswith("l") else "b")
            return mk(mn, "%s, 0x%08x" % (R(rs), t), kind, t)
        if rt in REGIMM_TRAPI:
            return mk(REGIMM_TRAPI[rt], "%s, %d" % (R(rs), simm))
        if rt == 24:
            return mk("mtsab", "%s, %d" % (R(rs), simm))
        if rt == 25:
            return mk("mtsah", "%s, %d" % (R(rs), simm))
        return unk()

    if op in (2, 3):
        t = ((w & 0x3FFFFFF) << 2) | ((pc + 4) & 0xF0000000)
        return mk("j" if op == 2 else "jal", "0x%08x" % t, "j" if op == 2 else "jal", t)

    if op in BR2:
        t = pc + 4 + simm * 4
        mn = BR2[op]
        kind = "bl" if mn.endswith("l") else "b"
        if op == 4 and rs == rt:
            return mk("b", "0x%08x" % t, "j", t)
        return mk(mn, "%s, %s, 0x%08x" % (R(rs), R(rt), t), kind, t)
    if op in BR1:
        t = pc + 4 + simm * 4
        mn = BR1[op]
        return mk(mn, "%s, 0x%08x" % (R(rs), t), "bl" if mn.endswith("l") else "b", t)

    if op in IMM_OPS:
        return mk(IMM_OPS[op], "%s, %s, %d" % (R(rt), R(rs), simm))
    if op in LOGIC_IMM:
        return mk(LOGIC_IMM[op], "%s, %s, 0x%x" % (R(rt), R(rs), imm))
    if op == 15:
        return mk("lui", "%s, 0x%x" % (R(rt), imm))
    if op in LOADS:
        return mk(LOADS[op], "%s, %d(%s)" % (R(rt), simm, R(rs)))
    if op in STORES:
        return mk(STORES[op], "%s, %d(%s)" % (R(rt), simm, R(rs)))
    if op == 47:
        return mk("cache", "%d, %d(%s)" % (rt, simm, R(rs)))
    if op == 51:
        return mk("pref", "%d, %d(%s)" % (rt, simm, R(rs)))
    if op == 49:
        return mk("lwc1", "%s, %d(%s)" % (F(rt), simm, R(rs)))
    if op == 57:
        return mk("swc1", "%s, %d(%s)" % (F(rt), simm, R(rs)))
    if op == 54:
        return mk("lqc2", "%s, %d(%s)" % (V(rt), simm, R(rs)))
    if op == 62:
        return mk("sqc2", "%s, %d(%s)" % (V(rt), simm, R(rs)))

    if op == 28:  # MMI
        if fn in MMI_SHIFT:
            return mk(MMI_SHIFT[fn], "%s, %s, %d" % (R(rd), R(rt), sa))
        if fn == 0:
            return mk("madd", "%s, %s, %s" % (R(rd), R(rs), R(rt)))
        if fn == 1:
            return mk("maddu", "%s, %s, %s" % (R(rd), R(rs), R(rt)))
        if fn == 32:
            return mk("madd1", "%s, %s, %s" % (R(rd), R(rs), R(rt)))
        if fn == 33:
            return mk("maddu1", "%s, %s, %s" % (R(rd), R(rs), R(rt)))
        if fn == 4:
            return mk("plzcw", "%s, %s" % (R(rd), R(rs)))
        if fn in (16, 18):
            return mk("mfhi1" if fn == 16 else "mflo1", R(rd))
        if fn in (17, 19):
            return mk("mthi1" if fn == 17 else "mtlo1", R(rs))
        if fn in (24, 25):
            return mk("mult1" if fn == 24 else "multu1", "%s, %s, %s" % (R(rd), R(rs), R(rt)))
        if fn in (26, 27):
            return mk("div1" if fn == 26 else "divu1", "%s, %s" % (R(rs), R(rt)))
        if fn == 48:
            n = {0: "pmfhl.lw", 1: "pmfhl.uw", 2: "pmfhl.slw", 3: "pmfhl.lh", 4: "pmfhl.sh"}.get(sa)
            return mk(n, R(rd)) if n else unk()
        if fn == 49:
            return mk("pmthl.lw", R(rs)) if sa == 0 else unk()
        tab = {8: MMI0, 40: MMI1, 9: MMI2, 41: MMI3}.get(fn)
        if tab is not None:
            n = tab.get(sa)
            if n is None:
                return unk()
            if n in MMI_NOOPS_RS_RT:
                return mk(n, R(rd))
            if n in MMI_RS_ONLY:
                return mk(n, R(rs))
            if n in MMI_RT_ONLY_RD:
                return mk(n, "%s, %s" % (R(rd), R(rt)))
            return mk(n, "%s, %s, %s" % (R(rd), R(rs), R(rt)))
        return unk()

    if op == 16:  # COP0
        if rs == 0:
            return mk("mfc0", "%s, $%d" % (R(rt), rd))
        if rs == 4:
            return mk("mtc0", "%s, $%d" % (R(rt), rd))
        if rs == 8:
            t = pc + 4 + simm * 4
            n = {0: "bc0f", 1: "bc0t", 2: "bc0fl", 3: "bc0tl"}.get(rt)
            return mk(n, "0x%08x" % t, "bl" if rt >= 2 else "b", t) if n else unk()
        if rs == 16:
            n = {1: "tlbr", 2: "tlbwi", 6: "tlbwr", 8: "tlbp", 24: "eret", 56: "ei", 57: "di"}.get(fn)
            return mk(n) if n else unk()
        return unk()

    if op == 17:  # COP1
        if rs == 0:
            return mk("mfc1", "%s, %s" % (R(rt), F(rd)))
        if rs == 2:
            return mk("cfc1", "%s, $%d" % (R(rt), rd))
        if rs == 4:
            return mk("mtc1", "%s, %s" % (R(rt), F(rd)))
        if rs == 6:
            return mk("ctc1", "%s, $%d" % (R(rt), rd))
        if rs == 8:
            t = pc + 4 + simm * 4
            n = {0: "bc1f", 1: "bc1t", 2: "bc1fl", 3: "bc1tl"}.get(rt)
            return mk(n, "0x%08x" % t, "bl" if rt >= 2 else "b", t) if n else unk()
        if rs == 16:
            n = COP1_S.get(fn)
            if not n:
                return unk()
            fs, ft, fd = rd, rt, sa
            if n in COP1_S_2OP:
                return mk(n, "%s, %s" % (F(fd), F(fs)))
            if n in COP1_S_CMP:
                return mk(n, "%s, %s" % (F(fs), F(ft)))
            return mk(n, "%s, %s, %s" % (F(fd), F(fs), F(ft)))
        if rs == 20 and fn == 32:
            return mk("cvt.s.w", "%s, %s" % (F(sa), F(rd)))
        return unk()

    if op == 18:  # COP2
        if w & 0x02000000:
            return mk(_vu_name(w), "0x%07x" % (w & 0x1FFFFFF))
        n = {1: "qmfc2", 2: "cfc2", 5: "qmtc2", 6: "ctc2"}.get(rs)
        if n:
            return mk(n, "%s, %s" % (R(rt), V(rd)))
        if rs == 8:
            t = pc + 4 + simm * 4
            n = {0: "bc2f", 1: "bc2t", 2: "bc2fl", 3: "bc2tl"}.get(rt)
            return mk(n, "0x%08x" % t, "bl" if rt >= 2 else "b", t) if n else unk()
        return unk()

    return unk()


def fmt(i):
    return "%08x:  %08x  %-8s %s" % (i.pc, i.word, i.mn, i.ops)


def main(argv):
    from ps2elf import Image
    img = Image(argv[1])
    start = int(argv[2], 0)
    count = int(argv[3], 0) if len(argv) > 3 else 32
    for k in range(count):
        pc = start + 4 * k
        print(fmt(decode(img.u32(pc), pc)))


if __name__ == "__main__":
    main(sys.argv)
