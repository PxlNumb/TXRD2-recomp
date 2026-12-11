#!/usr/bin/env python3
"""R5900 -> C static recompiler.

Each guest function becomes `void func_XXXXXXXX(R5900Ctx *c)`.  Guest
registers live in the context; control flow inside a function is `goto`;
calls are native C calls; indirect calls go through `ee_call`.

Delay slots are emitted inline: the branch condition / jump target is
evaluated BEFORE the slot instruction runs, then the slot, then the transfer.
Branch-likely only runs the slot when the branch is taken.

Usage:
    recomp.py <game.elf> [--config config] [--out generated] [--per-file 120]
                         [--hle config/hle.toml]

Input (tools/analyze.py output): config/functions.toml, config/jumptables.toml
Output: generated/funcs.h, generated/func_table.c, generated/part_NNN.c,
        generated/stats.txt
"""
import argparse
import os
import re
import sys
from collections import Counter

from ps2elf import Image
from r5900 import decode

# --------------------------------------------------------------------------
# operand helpers (r0 is hard-wired to zero: reads fold to 0, writes vanish)


def U(n):
    return "0" if n == 0 else "c->r[%d].ud[0]" % n


def S(n):
    return "0" if n == 0 else "c->r[%d].sd[0]" % n


def W(n):
    return "0" if n == 0 else "c->r[%d].uw[0]" % n


def SW(n):
    return "0" if n == 0 else "c->r[%d].sw[0]" % n


def set64(n, e):
    return [] if n == 0 else ["c->r[%d].ud[0] = (u64)(%s);" % (n, e)]


def set32(n, e):
    """32-bit result, sign-extended into the low 64 bits"""
    return [] if n == 0 else ["c->r[%d].sd[0] = (s64)(s32)(%s);" % (n, e)]


def F(n):
    return "c->fpr[%d].f" % n


def sx16(x):
    return x - 0x10000 if x & 0x8000 else x


def u32lit(v):
    return "0x%xu" % (v & 0xFFFFFFFF)


def addr(rs, simm):
    return "(u32)(%s + %s)" % (W(rs), u32lit(simm))


R3 = {  # rd, rs, rt
    "addu": lambda d, s, t: set32(d, "%s + %s" % (W(s), W(t))),
    "add": lambda d, s, t: set32(d, "%s + %s" % (W(s), W(t))),
    "subu": lambda d, s, t: set32(d, "%s - %s" % (W(s), W(t))),
    "sub": lambda d, s, t: set32(d, "%s - %s" % (W(s), W(t))),
    "and": lambda d, s, t: set64(d, "%s & %s" % (U(s), U(t))),
    "or": lambda d, s, t: set64(d, "%s | %s" % (U(s), U(t))),
    "xor": lambda d, s, t: set64(d, "%s ^ %s" % (U(s), U(t))),
    "nor": lambda d, s, t: set64(d, "~(%s | %s)" % (U(s), U(t))),
    "slt": lambda d, s, t: set64(d, "(%s < %s)" % (S(s), S(t))),
    "sltu": lambda d, s, t: set64(d, "(%s < %s)" % (U(s), U(t))),
    "daddu": lambda d, s, t: set64(d, "%s + %s" % (U(s), U(t))),
    "dadd": lambda d, s, t: set64(d, "%s + %s" % (U(s), U(t))),
    "dsubu": lambda d, s, t: set64(d, "%s - %s" % (U(s), U(t))),
    "dsub": lambda d, s, t: set64(d, "%s - %s" % (U(s), U(t))),
}
SHIFT_I = {  # rd, rt, sa
    "sll": lambda d, t, a: set32(d, "%s << %d" % (W(t), a)),
    "srl": lambda d, t, a: set32(d, "%s >> %d" % (W(t), a)),
    "sra": lambda d, t, a: set32(d, "%s >> %d" % (SW(t), a)),
    "dsll": lambda d, t, a: set64(d, "%s << %d" % (U(t), a)),
    "dsrl": lambda d, t, a: set64(d, "%s >> %d" % (U(t), a)),
    "dsra": lambda d, t, a: set64(d, "%s >> %d" % (S(t), a)),
    "dsll32": lambda d, t, a: set64(d, "%s << %d" % (U(t), a + 32)),
    "dsrl32": lambda d, t, a: set64(d, "%s >> %d" % (U(t), a + 32)),
    "dsra32": lambda d, t, a: set64(d, "%s >> %d" % (S(t), a + 32)),
}
SHIFT_V = {  # rd, rt, rs
    "sllv": lambda d, t, s: set32(d, "%s << (%s & 31)" % (W(t), W(s))),
    "srlv": lambda d, t, s: set32(d, "%s >> (%s & 31)" % (W(t), W(s))),
    "srav": lambda d, t, s: set32(d, "%s >> (%s & 31)" % (SW(t), W(s))),
    "dsllv": lambda d, t, s: set64(d, "%s << (%s & 63)" % (U(t), U(s))),
    "dsrlv": lambda d, t, s: set64(d, "%s >> (%s & 63)" % (U(t), U(s))),
    "dsrav": lambda d, t, s: set64(d, "%s >> (%s & 63)" % (S(t), U(s))),
}
FP3 = {"add.s": "+", "sub.s": "-", "mul.s": "*", "div.s": "/"}
BRANCH_COND = {
    "beq": lambda s, t, w: "%s == %s" % (U(s), U(t)),
    "bne": lambda s, t, w: "%s != %s" % (U(s), U(t)),
    "blez": lambda s, t, w: "%s <= 0" % S(s),
    "bgtz": lambda s, t, w: "%s > 0" % S(s),
    "bltz": lambda s, t, w: "%s < 0" % S(s),
    "bgez": lambda s, t, w: "%s >= 0" % S(s),
}


def branch_cond(ins):
    mn = ins.mn
    w = ins.word
    s, t = (w >> 21) & 31, (w >> 16) & 31
    base = mn.rstrip("l") if mn.endswith("l") and mn not in ("bl",) else mn
    if base.endswith("al"):
        base = base[:-2]
    if mn.startswith("bc1"):
        return "(c->fcr31 & FCR31_C) != 0" if mn[3] == "t" else "(c->fcr31 & FCR31_C) == 0"
    if mn.startswith("bc0"):
        return "ee_cop0_cond(c)" if mn[3] == "t" else "!ee_cop0_cond(c)"
    if mn.startswith("bc2"):
        return "ee_cop2_cond(c)" if mn[3] == "t" else "!ee_cop2_cond(c)"
    if mn in ("bltzal", "bltzall"):
        return "%s < 0" % S(s)
    if mn in ("bgezal", "bgezall"):
        return "%s >= 0" % S(s)
    f = BRANCH_COND.get(base)
    return f(s, t, w) if f else None


def insn_stmts(ins, stats):
    """C statements for a non-control-flow instruction (None = unsupported)."""
    w, pc, mn = ins.word, ins.pc, ins.mn
    op = w >> 26
    rs, rt, rd = (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31
    sa = (w >> 6) & 31
    imm = w & 0xFFFF
    simm = sx16(imm)
    A = addr(rs, simm)

    if mn == "nop" or mn in ("sync", "cache", "pref"):
        return []
    if mn in R3:
        return R3[mn](rd, rs, rt)
    if mn in SHIFT_I:
        return SHIFT_I[mn](rd, rt, sa)
    if mn in SHIFT_V:
        return SHIFT_V[mn](rd, rt, rs)
    if mn == "movz":
        return [] if rd == 0 else ["if (%s == 0) c->r[%d].ud[0] = %s;" % (U(rt), rd, U(rs))]
    if mn == "movn":
        return [] if rd == 0 else ["if (%s != 0) c->r[%d].ud[0] = %s;" % (U(rt), rd, U(rs))]
    if mn in ("addi", "addiu"):
        return set32(rt, "%s + %s" % (W(rs), u32lit(simm)))
    if mn in ("daddi", "daddiu"):
        return set64(rt, "%s + (u64)(s64)(%d)" % (U(rs), simm))
    if mn == "slti":
        return set64(rt, "(%s < (s64)(%d))" % (S(rs), simm))
    if mn == "sltiu":
        return set64(rt, "(%s < (u64)(s64)(%d))" % (U(rs), simm))
    if mn == "andi":
        return set64(rt, "%s & 0x%xull" % (U(rs), imm))
    if mn == "ori":
        return set64(rt, "%s | 0x%xull" % (U(rs), imm))
    if mn == "xori":
        return set64(rt, "%s ^ 0x%xull" % (U(rs), imm))
    if mn == "lui":
        return set32(rt, u32lit(imm << 16))
    # ---- hi/lo ------------------------------------------------------------
    sfx = "1" if mn.endswith("1") and mn[:-1] in ("mfhi", "mflo", "mthi", "mtlo", "mult", "multu", "div", "divu", "madd", "maddu") else ""
    m = mn[:-1] if sfx else mn
    HI, LO = ("c->hi1", "c->lo1") if sfx else ("c->hi", "c->lo")
    if m == "mfhi":
        return set64(rd, HI)
    if m == "mflo":
        return set64(rd, LO)
    if m == "mthi":
        return ["%s = %s;" % (HI, U(rs))]
    if m == "mtlo":
        return ["%s = %s;" % (LO, U(rs))]
    if m in ("mult", "multu"):
        st = ["{"]
        if m == "mult":
            st.append("    s64 p = (s64)%s * (s64)%s;" % (SW(rs), SW(rt)))
        else:
            st.append("    u64 p = (u64)%s * (u64)%s;" % (W(rs), W(rt)))
        st += ["    %s = (s64)(s32)p;" % LO, "    %s = (s64)(s32)(p >> 32);" % HI]
        if rd:
            st.append("    c->r[%d].sd[0] = (s64)%s;" % (rd, LO))
        return st + ["}"]
    if m in ("madd", "maddu"):
        prod = ("(u64)((s64)%s * (s64)%s)" % (SW(rs), SW(rt))) if m == "madd" else \
            ("(u64)%s * (u64)%s" % (W(rs), W(rt)))
        st = ["{", "    u64 acc = ((u64)(u32)%s << 32) | (u32)%s;" % (HI, LO),
              "    acc += %s;" % prod,
              "    %s = (s64)(s32)acc;" % LO, "    %s = (s64)(s32)(acc >> 32);" % HI]
        if rd:
            st.append("    c->r[%d].sd[0] = (s64)%s;" % (rd, LO))
        return st + ["}"]
    if m == "div":
        return ["ee_div(&%s, &%s, %s, %s);" % (HI, LO, SW(rs), SW(rt))]
    if m == "divu":
        return ["ee_divu(&%s, &%s, %s, %s);" % (HI, LO, W(rs), W(rt))]
    if mn == "mfsa":
        return set64(rd, "c->sa")
    if mn == "mtsa":
        return ["c->sa = %s;" % W(rs)]
    if mn == "mtsab":
        return ["c->sa = ((%s & 15) ^ %d) * 8;" % (W(rs), imm & 15)]
    if mn == "mtsah":
        return ["c->sa = ((%s & 7) ^ %d) * 16;" % (W(rs), imm & 7)]
    if mn == "syscall":
        return ["ee_syscall(c);"]
    if mn == "break":
        return ["ee_break(c, 0x%xu);" % pc]
    # ---- loads / stores ----------------------------------------------------
    d = None if rt == 0 else "c->r[%d]" % rt
    ld = {
        "lb": "(s64)(s8)ee_rd8(c, %s)", "lbu": "(u64)ee_rd8(c, %s)",
        "lh": "(s64)(s16)ee_rd16(c, %s)", "lhu": "(u64)ee_rd16(c, %s)",
        "lw": "(s64)(s32)ee_rd32(c, %s)", "lwu": "(u64)ee_rd32(c, %s)",
        "ld": "(u64)ee_rd64(c, %s)",
    }
    if mn in ld:
        return [] if d is None else ["%s.sd[0] = (s64)(%s);" % (d, ld[mn] % A)] if mn not in ("lbu", "lhu", "lwu", "ld") \
            else ["%s.ud[0] = %s;" % (d, ld[mn] % A)]
    if mn == "lq":
        return [] if d is None else ["%s = ee_rd128(c, %s);" % (d, A)]
    if mn in ("lwl", "lwr"):
        if d is None:
            return []
        return ["{ u32 a = %s;" % A,
                "  %s.sd[0] = (s64)(s32)ee_%s(%s, a, ee_rd32(c, a & ~3u)); }" % (d, mn, W(rt))]
    if mn in ("ldl", "ldr"):
        if d is None:
            return []
        return ["{ u32 a = %s;" % A,
                "  %s.ud[0] = ee_%s(%s, a, ee_rd64(c, a & ~7u)); }" % (d, mn, U(rt))]
    st = {"sb": "ee_wr8(c, %s, (u8)%s);", "sh": "ee_wr16(c, %s, (u16)%s);",
          "sw": "ee_wr32(c, %s, (u32)%s);", "sd": "ee_wr64(c, %s, (u64)%s);"}
    if mn in st:
        return [st[mn] % (A, U(rt) if mn == "sd" else W(rt))]
    if mn == "sq":
        if rt == 0:
            return ["{ Reg128 z; z.ud[0] = z.ud[1] = 0; ee_wr128(c, %s, z); }" % A]
        return ["ee_wr128(c, %s, c->r[%d]);" % (A, rt)]
    if mn in ("swl", "swr"):
        return ["{ u32 a = %s; u32 m = ee_rd32(c, a & ~3u);" % A,
                "  ee_wr32(c, a & ~3u, ee_%s(m, a, %s)); }" % (mn, W(rt))]
    if mn in ("sdl", "sdr"):
        return ["{ u32 a = %s; u64 m = ee_rd64(c, a & ~7u);" % A,
                "  ee_wr64(c, a & ~7u, ee_%s(m, a, %s)); }" % (mn, U(rt))]
    # ---- COP1 -------------------------------------------------------------
    if mn == "lwc1":
        return ["c->fpr[%d].u = ee_rd32(c, %s);" % (rt, A)]
    if mn == "swc1":
        return ["ee_wr32(c, %s, c->fpr[%d].u);" % (A, rt)]
    if mn == "mfc1":
        return set32(rt, "c->fpr[%d].u" % rd)
    if mn == "mtc1":
        return ["c->fpr[%d].u = %s;" % (rd, W(rt))]
    if mn == "cfc1":
        return set32(rt, "c->fcr31" if rd == 31 else "0x2E00u")
    if mn == "ctc1":
        return ["c->fcr31 = %s;" % W(rt)] if rd == 31 else []
    if op == 17:
        fs, ft, fd = rd, rt, sa
        if mn in FP3:
            return ["%s = %s %s %s;" % (F(fd), F(fs), FP3[mn], F(ft))]
        if mn == "sqrt.s":
            return ["%s = sqrtf(%s);" % (F(fd), F(fs))]
        if mn == "abs.s":
            return ["%s = fabsf(%s);" % (F(fd), F(fs))]
        if mn == "mov.s":
            return ["%s = %s;" % (F(fd), F(fs))]
        if mn == "neg.s":
            return ["%s = -%s;" % (F(fd), F(fs))]
        if mn == "rsqrt.s":
            return ["%s = %s / sqrtf(%s);" % (F(fd), F(fs), F(ft))]
        if mn == "adda.s":
            return ["c->facc = %s + %s;" % (F(fs), F(ft))]
        if mn == "suba.s":
            return ["c->facc = %s - %s;" % (F(fs), F(ft))]
        if mn == "mula.s":
            return ["c->facc = %s * %s;" % (F(fs), F(ft))]
        if mn == "madd.s":
            return ["%s = c->facc + %s * %s;" % (F(fd), F(fs), F(ft))]
        if mn == "msub.s":
            return ["%s = c->facc - %s * %s;" % (F(fd), F(fs), F(ft))]
        if mn == "madda.s":
            return ["c->facc += %s * %s;" % (F(fs), F(ft))]
        if mn == "msuba.s":
            return ["c->facc -= %s * %s;" % (F(fs), F(ft))]
        if mn == "max.s":
            return ["%s = %s > %s ? %s : %s;" % (F(fd), F(fs), F(ft), F(fs), F(ft))]
        if mn == "min.s":
            return ["%s = %s < %s ? %s : %s;" % (F(fd), F(fs), F(ft), F(fs), F(ft))]
        if mn == "cvt.w.s":
            return ["c->fpr[%d].s = ee_f2i(%s);" % (fd, F(fs))]
        if mn == "cvt.s.w":
            return ["%s = (float)c->fpr[%d].s;" % (F(fd), fs)]
        cmp = {"c.f.s": None, "c.eq.s": "==", "c.lt.s": "<", "c.le.s": "<="}
        if mn in cmp:
            if cmp[mn] is None:
                return ["c->fcr31 &= ~FCR31_C;"]
            return ["c->fcr31 = (c->fcr31 & ~FCR31_C) | ((%s %s %s) ? FCR31_C : 0);" % (F(fs), cmp[mn], F(ft))]
    # ---- COP0 -------------------------------------------------------------
    if mn == "mfc0":
        return set32(rt, "ee_cop0_read(c, %d)" % rd)
    if mn == "mtc0":
        return ["ee_cop0_write(c, %d, %s);" % (rd, W(rt))]
    if mn in ("tlbr", "tlbwi", "tlbwr", "tlbp", "eret", "ei", "di"):
        return ["ee_cop0_op(c, 0x%08xu);" % w]
    # ---- COP2 / MMI (runtime helpers) --------------------------------------
    if mn == "qmfc2":
        return [] if rt == 0 else ["c->r[%d] = c->vf[%d];" % (rt, rd)]
    if mn == "qmtc2":
        return (["c->vf[%d] = c->r[%d];" % (rd, rt)] if rt else
                ["c->vf[%d].ud[0] = c->vf[%d].ud[1] = 0;" % (rd, rd)])
    if mn == "cfc2":
        return set32(rt, "ee_cfc2(c, %d)" % rd)
    if mn == "ctc2":
        return ["ee_ctc2(c, %d, %s);" % (rd, W(rt))]
    if mn == "lqc2":
        return ["c->vf[%d] = ee_rd128(c, %s);" % (rt, A)]
    if mn == "sqc2":
        return ["ee_wr128(c, %s, c->vf[%d]);" % (A, rt)]
    if op == 18:
        stats["cop2"][mn] += 1
        return ["ee_cop2(c, 0x%08xu);" % w]
    if op == 28:
        stats["mmi"][mn] += 1
        return ["ee_mmi(c, 0x%08xu);" % w]
    return None


# --------------------------------------------------------------------------


class Gen:
    def __init__(self, img, funcs, jumptables, hle=None):
        self.img = img
        self.funcs = funcs                      # {start: end}
        self.jt = {jr: ents for jr, ents in jumptables}
        self.hle = hle or {}
        self.stats = {"mmi": Counter(), "cop2": Counter(), "unimpl": Counter(),
                      "unresolved": Counter(), "slot_branch": 0, "insns": 0, "fallthrough": 0}

    def gen(self, start, end):
        if start in self.hle:
            return ("void func_%08x(R5900Ctx *c) { hle_%s(c); }\n" % (start, self.hle[start]))
        img, st = self.img, self.stats
        dec = {pc: decode(img.u32(pc), pc) for pc in range(start, end, 4)}
        st["insns"] += len(dec)

        def getdec(pc):
            return dec.get(pc) or decode(img.u32(pc), pc)

        labels = set()
        for pc, ins in dec.items():
            if ins.kind in ("b", "bl", "j") and start <= ins.target < end:
                labels.add(ins.target)
            if ins.kind == "jr" and pc in self.jt:
                labels.update(t for t in self.jt[pc] if start <= t < end)
        out = ["void func_%08x(R5900Ctx *c) {" % start]
        if getattr(self, "index", None) and start in self.index:
            out.append("    EE_ENTER(%d);" % self.index[start])

        def emit(lines, ind=1):
            for ln in lines:
                out.append("    " * ind + ln)

        def transfer(target, frm=None):
            if start <= target < end:
                if frm is not None and target <= frm:
                    return "EE_TICK(c, 0x%08xu); goto L_%08x;" % (start, target)      # backward edge: preemption point
                return "goto L_%08x;" % target
            if target in self.funcs:
                return "func_%08x(c); return;" % target
            st["unresolved"][target] += 1
            return "ee_call(c, 0x%08xu); return;" % target

        def call(target):
            if target in self.funcs:
                return "func_%08x(c);" % target
            st["unresolved"][target] += 1
            return "ee_call(c, 0x%08xu);" % target

        def slot_stmts(pc):
            s = getdec(pc + 4)
            if s.kind not in (None,) and s.kind != "syscall":
                st["slot_branch"] += 1
                return ["/* branch in delay slot at %08x unsupported */" % (pc + 4)]
            r = insn_stmts(s, st)
            if r is None:
                st["unimpl"][s.mn] += 1
                return ["ee_unimplemented(c, 0x%08xu, 0x%08xu);" % (s.word, s.pc)]
            return r

        def ra(pc):
            return "c->r[31].sd[0] = (s64)(s32)0x%xu;" % (pc + 8)

        pc = start
        last_terminal = False
        while pc < end:
            ins = getdec(pc)
            if pc in labels:
                out.append("L_%08x:;" % pc)
            k = ins.kind
            last_terminal = k in ("j", "ret", "jr", "syscall") or ins.mn == "break"
            if k in ("b", "bl", "bal", "j", "jal", "jalr", "ret", "jr"):
                sl = slot_stmts(pc)
                label_in_slot = (pc + 4) in labels
                if k in ("b", "bl"):
                    cond = branch_cond(ins)
                    if cond is None:
                        st["unimpl"][ins.mn] += 1
                        emit(["ee_unimplemented(c, 0x%08xu, 0x%08xu);" % (ins.word, pc)])
                    elif k == "b":
                        emit(["{", "    int cond = %s;" % cond] + ["    " + x for x in sl] +
                             ["    if (cond) { %s }" % transfer(ins.target, pc), "}"])
                    else:
                        emit(["if (%s) {" % cond] + ["    " + x for x in sl] +
                             ["    %s" % transfer(ins.target, pc), "}"])
                elif k == "bal":
                    cond = branch_cond(ins) or "1"
                    likely = ins.mn.endswith("l")
                    body = ["{", "    int cond = %s;" % cond, "    " + ra(pc)]
                    if likely:
                        body += ["    if (cond) {"] + ["        " + x for x in sl] + \
                                ["        " + call(ins.target), "    }", "}"]
                    else:
                        body += ["    " + x for x in sl] + ["    if (cond) { %s }" % call(ins.target), "}"]
                    emit(body)
                elif k == "j":
                    emit(sl + [transfer(ins.target, pc)])
                elif k == "jal":
                    emit([ra(pc)] + sl + [call(ins.target)])
                elif k == "jalr":
                    rs_, rd_ = (ins.word >> 21) & 31, (ins.word >> 11) & 31
                    emit(["{", "    u32 t = %s;" % W(rs_)] +
                         (["    c->r[%d].sd[0] = (s64)(s32)0x%xu;" % (rd_, pc + 8)] if rd_ else []) +
                         ["    " + x for x in sl] + ["    ee_call(c, t);", "}"])
                elif k == "ret":
                    emit(sl + ["return;"])
                else:  # jr (not ra)
                    rs_ = (ins.word >> 21) & 31
                    if pc in self.jt:
                        tg = []
                        for t in self.jt[pc]:
                            if t not in tg:
                                tg.append(t)
                        emit(["{", "    u32 t = %s;" % W(rs_)] + ["    " + x for x in sl] +
                             ["    switch (t) {"] +
                             ["    case 0x%08xu: goto L_%08x;" % (t, t) for t in tg] +
                             ["    default: ee_call(c, t); return;", "    }", "}"])
                    else:
                        emit(["{", "    u32 t = %s;" % W(rs_)] + ["    " + x for x in sl] +
                             ["    ee_call(c, t);", "    return;", "}"])
                if label_in_slot:
                    out.append("    goto S_%08x;" % pc)
                    out.append("L_%08x:;" % (pc + 4))
                    emit(sl)
                    out.append("S_%08x:;" % pc)
                pc += 8
                continue
            if k == "unk":
                st["unimpl"][".word"] += 1
                emit(["ee_unimplemented(c, 0x%08xu, 0x%08xu);" % (ins.word, pc)])
            else:
                r = insn_stmts(ins, st)
                if r is None:
                    st["unimpl"][ins.mn] += 1
                    r = ["ee_unimplemented(c, 0x%08xu, 0x%08xu);" % (ins.word, pc)]
                emit(r)
            pc += 4
        if not last_terminal:
            # control can run off the end of the function: continue in whatever follows
            st["fallthrough"] += 1
            nxt = end
            for _ in range(16):                    # skip alignment padding
                if img.u32(nxt) != 0:
                    break
                nxt += 4
            emit([call(nxt)])
        out.append("    return;")
        out.append("}")
        return "\n".join(out) + "\n"


PRELUDE = '#include "r5900.h"\n#include <math.h>\n#include "funcs.h"\n\n'


def load_config(cfgdir):
    t = open(os.path.join(cfgdir, "functions.toml")).read()
    funcs = {}
    for a, sz in re.findall(r"vram = 0x([0-9A-Fa-f]+)\nsize = 0x([0-9A-Fa-f]+)", t):
        funcs[int(a, 16)] = int(a, 16) + int(sz, 16)
    jt = []
    p = os.path.join(cfgdir, "jumptables.toml")
    if os.path.exists(p):
        for _v, jr, ents in re.findall(r"vram = 0x([0-9A-Fa-f]+)\njr = 0x([0-9A-Fa-f]+)\nentries = \[([^\]]*)\]",
                                       open(p).read()):
            jt.append((int(jr, 16), [int(x, 16) for x in ents.split(",") if x.strip()]))
    return funcs, jt


def load_hle(path):
    hle = {}
    if path and os.path.exists(path):
        for a, name in re.findall(r'vram = 0x([0-9A-Fa-f]+)\s*\nname = "([A-Za-z0-9_]+)"', open(path).read()):
            hle[int(a, 16)] = name
    return hle


def write_outputs(gen, funcs, outdir, per_file):
    os.makedirs(outdir, exist_ok=True)
    for fn in os.listdir(outdir):
        if fn.startswith("part_") or fn in ("funcs.h", "func_table.c", "hle_decls.h"):
            os.remove(os.path.join(outdir, fn))
    starts = sorted(funcs)
    gen.index = {a: i for i, a in enumerate(starts)}
    with open(os.path.join(outdir, "funcs.h"), "w") as f:
        f.write('#include "r5900.h"\n#include "hle_decls.h"\n')
        for a in starts:
            f.write("void func_%08x(R5900Ctx *c);\n" % a)
    with open(os.path.join(outdir, "hle_decls.h"), "w") as f:
        f.write('#include "r5900.h"\n')
        for name in sorted(set(gen.hle.values())):
            f.write("void hle_%s(R5900Ctx *c);\n" % name)
    with open(os.path.join(outdir, "func_table.c"), "w") as f:
        f.write('#include "funcs.h"\n\nconst EEFuncEntry ee_func_table[] = {\n')
        for a in starts:
            f.write("    {0x%08xu, func_%08x},\n" % (a, a))
        f.write("};\nconst u32 ee_func_count = %d;\n" % len(starts))
    nfiles = 0
    for i in range(0, len(starts), per_file):
        with open(os.path.join(outdir, "part_%03d.c" % nfiles), "w") as f:
            f.write(PRELUDE)
            for a in starts[i:i + per_file]:
                f.write(gen.gen(a, funcs[a]))
                f.write("\n")
        nfiles += 1
    return nfiles


def stats_text(gen, nfiles, nfuncs):
    s = gen.stats
    lines = ["functions: %d  instructions: %d  files: %d" % (nfuncs, s["insns"], nfiles),
             "delay-slot branches (unsupported): %d" % s["slot_branch"],
             "functions that can fall through their last instruction: %d" % s["fallthrough"],
             "unresolved call/tail targets (not function starts): %d distinct" % len(s["unresolved"]),
             "unimplemented mnemonics: " + (", ".join("%s(%d)" % kv for kv in s["unimpl"].most_common()) or "none"),
             "", "MMI mnemonics needing runtime support:",
             "  " + ", ".join("%s(%d)" % kv for kv in s["mmi"].most_common()),
             "", "VU0 macro mnemonics needing runtime support:",
             "  " + ", ".join("%s(%d)" % kv for kv in s["cop2"].most_common())]
    if s["unresolved"]:
        lines += ["", "unresolved targets:"] + ["  0x%08x (x%d)" % kv for kv in sorted(s["unresolved"].items())[:60]]
    return "\n".join(lines) + "\n"


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    ap = argparse.ArgumentParser()
    ap.add_argument("elf")
    ap.add_argument("--config", default=os.path.join(here, "..", "config"))
    ap.add_argument("--out", default=os.path.join(here, "..", "generated"))
    ap.add_argument("--per-file", type=int, default=120)
    ap.add_argument("--hle", default=os.path.join(here, "..", "config", "hle.toml"))
    a = ap.parse_args()
    img = Image(a.elf)
    funcs, jt = load_config(a.config)
    gen = Gen(img, funcs, jt, load_hle(a.hle))
    nfiles = write_outputs(gen, funcs, a.out, a.per_file)
    txt = stats_text(gen, nfiles, len(funcs))
    open(os.path.join(a.out, "stats.txt"), "w").write(txt)
    print(txt)


if __name__ == "__main__":
    main()
