#!/usr/bin/env python3
"""Static analysis of a stripped PS2 EE ELF.

Finds code ranges, function boundaries, jump tables, function-pointer tables
and syscall stubs, and writes:

    config/functions.toml   one [[function]] per detected function
    config/jumptables.toml  switch tables (address, entries, owning jr)
    config/syscalls.toml    `syscall` instructions with the number loaded in $v1
    config/ptrtables.toml   tables of code pointers found in data (vtables etc.)
    config/report.txt       statistics and suspicious spots to review by hand

Usage: analyze.py <game.elf> [outdir]

Nothing here is final: the output is a first draft meant to be refined by
hand (Ghidra / PCSX2 debugger) and fed back in as the real config.
"""
import os
import sys
from collections import Counter

from ps2elf import Image
from r5900 import decode

JR_RA = 0x03E00008
WIN = 128          # words per window when classifying code vs data
MIN_RANGE = 0x10000
EXTRA_RANGES = [(0x3E0C00, 0x3E1AB8)]  # C++ static constructors, see main()


def sx16(x):
    return x - 0x10000 if x & 0x8000 else x


def is_prologue(w):
    """addiu/daddiu sp, sp, -N"""
    return (w >> 16) in (0x27BD, 0x67BD) and (w & 0x8000) != 0


def find_code_ranges(img, W):
    """Long runs of windows with (almost) no invalid opcodes are code; data
    decodes as invalid R5900 instructions often enough to be told apart.  The
    end of a range is trimmed back to the last `jr ra` + delay slot."""
    base = img.base
    runs, cur = [], None
    for i in range(0, len(W) - WIN + 1, WIN):
        a = base + i * 4
        inv = 0
        for k in range(WIN):
            if decode(W[i + k], a + k * 4).kind == "unk":
                inv += 1
                if inv > 2:
                    break
        ok = inv <= 2
        if ok:
            if cur is None:
                cur = [a, a + WIN * 4]
            else:
                cur[1] = a + WIN * 4
        elif cur:
            runs.append(cur)
            cur = None
    if cur:
        runs.append(cur)
    out = []
    for s, e in runs:
        if e - s < MIN_RANGE:
            continue
        # trim back to last jr ra (+ delay slot)
        a = e - 4
        while a > s and W[(a - base) >> 2] != JR_RA:
            a -= 4
        out.append((s, a + 8))
    return out


def main():
    path = sys.argv[1]
    outdir = sys.argv[2] if len(sys.argv) > 2 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "config")
    os.makedirs(outdir, exist_ok=True)
    img = Image(path)
    base, fend = img.base, img.file_end
    W = img.words(base, base + ((fend - base) // 4) * 4)

    def word(a):
        return W[(a - base) >> 2]

    ranges = find_code_ranges(img, W)
    # Static-constructor stubs live after the data, outside the main code block; the
    # table that points to them (0x3e1ac0..0x3e1b1c, walked by crt0's __do_global_ctors
    # at 0x100fd0) was found by hand.  Range ends right after the last `jr ra` + slot.
    ranges += EXTRA_RANGES
    ranges.sort()

    def code_range(a):
        for s, e in ranges:
            if s <= a < e:
                return (s, e)
        return None

    def in_code(a):
        return (a & 3) == 0 and code_range(a) is not None

    # ------------------------------------------------------------------ calls
    jal = Counter()
    stray_jal = 0
    for s, e in ranges:
        for a in range(s, e, 4):
            w = word(a)
            if (w >> 26) == 3:
                t = ((w & 0x3FFFFFF) << 2) | ((a + 4) & 0xF0000000)
                if in_code(t):
                    jal[t] += 1
                else:
                    stray_jal += 1
    seeds = set(jal) | {img.entry}

    # --------------------------------------------------------- jump tables
    # lui rX,hi ; [addiu rY,rX,lo] ; sll/addu index ; lw rt, off(rb) ; jr rt
    jumptables = []  # (table_addr, [targets], jr_addr)
    for s, e in ranges:
        for pc in range(s, e, 4):
            w = word(pc)
            if (w >> 26) != 0 or (w & 0x3F) != 8:
                continue
            rs = (w >> 21) & 31
            if rs == 31:
                continue
            lo = max(s, pc - 24 * 4)
            j = None
            for a in range(pc - 4, lo - 4, -4):
                x = word(a)
                if (x >> 26) == 35 and ((x >> 16) & 31) == rs:   # lw rs, off(rb)
                    j, off = a, sx16(x & 0xFFFF)
                    break
            if j is None:
                continue
            bound = None
            for a in range(j - 4, max(s, j - 30 * 4) - 4, -4):
                x = word(a)
                if (x >> 26) == 11:  # sltiu
                    bound = x & 0xFFFF
                    break
            cands = []          # nearest lui first; for each lui the addiu/ori form before the bare form
            for a in range(j - 4, lo - 4, -4):
                x = word(a)
                if (x >> 26) == 15:  # lui rd, hi
                    rd, hi = (x >> 16) & 31, x & 0xFFFF
                    for b in range(a + 4, j, 4):
                        y = word(b)
                        if (y >> 26) in (9, 13) and ((y >> 21) & 31) == rd:  # addiu/ori rd'
                            lo16 = sx16(y & 0xFFFF) if (y >> 26) == 9 else (y & 0xFFFF)
                            cands.append((hi << 16) + lo16 + off)
                    cands.append((hi << 16) + off)  # lui only
            found = []
            for addr in cands:
                if not (base <= addr < fend) or addr & 3:
                    continue
                tg = []
                limit = bound if bound else 512
                while len(tg) < limit and addr + len(tg) * 4 < fend:
                    t = word(addr + len(tg) * 4)
                    cr = code_range(pc)
                    if not in_code(t) or not (cr[0] <= t < cr[1]) or abs(t - pc) > 0x40000:
                        break
                    tg.append(t)
                if len(tg) >= 2:
                    found.append((addr, tg))
            done = False
            if found:
                exact = [f for f in found if bound is not None and len(f[1]) == bound]
                addr, tg = (exact or found)[0]
                jumptables.append((addr, tg, pc))
                done = True
            if done:
                continue
    jt_targets = {t for _a, tg, _p in jumptables for t in tg}
    jt_ranges = sorted((a, a + 4 * len(tg)) for a, tg, _p in jumptables)

    def in_jt(a):
        return any(s <= a < e for s, e in jt_ranges)

    # -------------------------------------------------- function boundaries
    jt_jrs = {pc for _a, _tg, pc in jumptables}

    def noflow_before(t):
        """True when control cannot fall into `t`: the code just before it (ignoring
        zero padding) is jr ra / unconditional jump plus its delay slot."""
        p = t
        while p - 4 >= base and word(p - 4) == 0:
            p -= 4
        cands = [p - 8] + ([p - 4] if p < t else [])   # slot non-zero / slot swallowed by padding
        for q in cands:
            if q >= base and q not in jt_jrs:
                k = decode(word(q), q).kind
                if k in ("ret", "j") or (k == "jr"):
                    return True
        return False

    def after_return(a):
        return noflow_before(a)

    def build(seed_set):
        starts = {a for a in seed_set if in_code(a)}
        for s, e in ranges:
            for a in range(s, e - 8, 4):
                if word(a) == JR_RA:
                    n = a + 8
                    while n < e and word(n) == 0:          # alignment padding
                        n += 4
                    if n < e and is_prologue(word(n)) and n not in jt_targets:
                        starts.add(n)
                elif (word(a) >> 16) == 0x1000:            # unconditional `b`: a function can end with it
                    n = a + 8
                    while n < e and word(n) == 0:
                        n += 4
                    if (n < e and is_prologue(word(n)) and n not in jt_targets
                            and not crossed(n)):
                        starts.add(n)
        for s, e in ranges:
            a = s
            while a < e - 4 and word(a) == 0:      # skip leading padding (entry is usually s+8)
                a += 4
            starts.add(a)
            # SDK syscall stubs have no prologue and are only reached via jal;
            # a stub starts at `addiu v1, zero, N` right before `syscall`
            for b in range(s + 4, e, 4):
                if (word(b) == 0x0000000C and (word(b - 4) >> 16) == 0x2403
                        and noflow_before(b - 4)):      # else: inline syscall inside a function
                    starts.add(b - 4)
        return sorted(starts)

    # Direct branches/jumps, and which addresses are "crossed" by a conditional
    # branch or switch (so they are inside a function, not a function start).
    xb = []
    diff = [0] * (len(W) + 2)

    def mark(lo, hi):          # marks lo < t <= hi
        diff[((lo - base) >> 2) + 1] += 1
        diff[((hi - base) >> 2) + 1] -= 1

    for s_, e_ in ranges:
        for pc in range(s_, e_, 4):
            ins = decode(word(pc), pc)
            if ins.kind in ("b", "bl", "j", "bal") and ins.target is not None and in_code(ins.target):
                xb.append((pc, ins.target, ins.kind))
                if ins.kind in ("b", "bl"):
                    mark(min(pc, ins.target), max(pc, ins.target))
    for _a, tg, pc in jumptables:
        mark(min([pc] + tg), max([pc] + tg))
    crossed_map = bytearray(len(W) + 2)
    acc = 0
    for i_ in range(len(W)):
        acc += diff[i_]
        crossed_map[i_] = 1 if acc > 0 else 0

    def crossed(t):
        return bool(crossed_map[(t - base) >> 2])

    starts = build(seeds)
    startset = set(starts)

    # code pointer tables in data (vtables, callback tables)
    ptr_seed, ptr_tables = set(), []
    n = len(W)
    i = 0
    while i < n:
        a = base + i * 4
        if code_range(a) is None and not in_jt(a) and in_code(W[i]):
            j = i
            ok = 0
            while j < n and in_code(W[j]):
                t = W[j]
                if t in startset or is_prologue(word(t)) or after_return(t):
                    ok += 1
                j += 1
            run = j - i
            if run >= 2 and ok >= max(2, run * 3 // 4):
                tbl = [W[k] for k in range(i, j)]
                ptr_tables.append((a, tbl))
                for t in tbl:
                    if (t not in startset and (is_prologue(word(t)) or after_return(t))
                            and t not in jt_targets and not crossed(t)):
                        ptr_seed.add(t)
            i = max(j, i + 1)
        else:
            i += 1
    starts = build(seeds | ptr_seed)
    startset = set(starts)

    # addresses materialised in code (lui + addiu/ori, often stored as callbacks): when the
    # address is exactly where a function can start (after jr ra / unconditional b + slot,
    # not crossed by a branch) it is a function start, also for leaf functions
    # without a stack frame prologue.
    lui_seed = set()
    scan = [a for (rs, re_) in ranges for a in range(rs, re_ - 20, 4)]
    for a in scan:
        w = word(a)
        if (w >> 26) != 0x0F:
            continue
        rt = (w >> 16) & 31
        hi = (w & 0xFFFF) << 16
        for k in range(1, 17):
            w2 = word(a + 4 * k)
            op2 = w2 >> 26
            if op2 in (0x09, 0x0D) and ((w2 >> 21) & 31) == rt and ((w2 >> 16) & 31) == rt:
                lo = w2 & 0xFFFF
                v = (hi + (lo - 0x10000 if op2 == 0x09 and lo & 0x8000 else lo)) & 0xFFFFFFFF
                if (v & 3) == 0 and in_code(v) and v not in startset and v not in jt_targets \
                        and after_return(v) and not crossed(v):
                    lui_seed.add(v)
                break
            if ((w2 >> 16) & 31) == rt and op2 not in (0x2B, 0x2F, 0x3F, 0x23):   # rt overwritten
                break
    starts = build(seeds | ptr_seed | lui_seed)
    startset = set(starts)
    seeds_lui = lui_seed

    # branch/jump targets that leave their own function are tail calls into another
    # function: make them starts when control cannot fall into them (iterate: new
    # starts can expose more cross-function references)
    import bisect
    xseeds = set()
    for _round in range(3):
        extra = set()
        for pc, t, _k in xb:
            if t in startset or t in jt_targets or crossed(t):
                continue
            if bisect.bisect_right(starts, pc) != bisect.bisect_right(starts, t) and noflow_before(t):
                extra.add(t)
        if not extra:
            break
        xseeds |= extra
        starts = build(seeds | ptr_seed | seeds_lui | xseeds)
        startset = set(starts)

    # ---------------------------------------------------------- function sizes
    funcs = []
    for idx, s in enumerate(starts):
        cr = code_range(s)
        e = starts[idx + 1] if idx + 1 < len(starts) and starts[idx + 1] < cr[1] else cr[1]
        # trim trailing padding, but never the delay slot of a final jump/branch
        while e - 4 > s and word(e - 4) == 0 and decode(word(e - 8), e - 8).kind in (None, "unk", "syscall"):
            e -= 4
        funcs.append({"start": s, "end": e, "called": jal.get(s, 0),
                      "indirect": s in ptr_seed, "entry": s == img.entry})

    # ---------------------------------------------------------- syscall stubs
    syscalls = {}
    for s, e in ranges:
        for a in range(s, e, 4):
            if word(a) == 0x0000000C:
                num = None
                for b in range(a - 4, max(s, a - 16), -4):
                    x = word(b)
                    if (x >> 16) == 0x2403:   # addiu v1, zero, N
                        num = sx16(x & 0xFFFF)
                        break
                syscalls[a] = num

    # ------------------------------------------------------------- statistics
    sizes = sorted((f["end"] - f["start"]) // 4 for f in funcs)
    align = Counter()
    for f in funcs:
        for al in (64, 16, 8, 4):
            if f["start"] % al == 0:
                align[al] += 1
                break
    scount = Counter(v for v in syscalls.values() if v is not None)
    nvthunk = sum(1 for s, e in ranges for a in range(s, e, 4)
                  if word(a) == 0x03200008)  # jr $t9

    big = [f for f in funcs if (f["end"] - f["start"]) // 4 > 4000]
    rep = []
    rep.append("entry       : 0x%08x" % img.entry)
    rep.append("code ranges : " + ", ".join("0x%08x-0x%08x" % r for r in ranges))
    rep.append("functions   : %d  (jal: %d, ptr tables: %d, cross-function jumps: %d, rest: prologue after ret / syscall stubs)" % (
        len(funcs), len(jal), len(ptr_seed), len(xseeds)))
    rep.append("jal outside code ranges (data false positives, ignored): %d" % stray_jal)
    rep.append("size (insn) : min %d  median %d  max %d" % (sizes[0], sizes[len(sizes) // 2], sizes[-1]))
    rep.append("alignment   : " + ", ".join("%d-byte: %d" % (k, v) for k, v in sorted(align.items(), reverse=True)))
    rep.append("jump tables : %d (%d entries)" % (len(jumptables), sum(len(t) for _a, t, _p in jumptables)))
    rep.append("jr $t9      : %d (virtual-call thunks / indirect calls, C++ vtables)" % nvthunk)
    rep.append("ptr tables  : %d (%d entries)" % (len(ptr_tables), sum(len(t) for _a, t in ptr_tables)))
    rep.append("syscalls    : %d sites, %d distinct numbers" % (len(syscalls), len(scount)))
    rep.append("")
    rep.append("functions larger than 4000 instructions (check boundaries): %d" % len(big))
    for f in big[:20]:
        rep.append("  0x%08x  %d insns" % (f["start"], (f["end"] - f["start"]) // 4))
    rep.append("")
    rep.append("syscall numbers: " + ", ".join("%d(x%d)" % kv for kv in sorted(scount.items())))
    open(os.path.join(outdir, "report.txt"), "w").write("\n".join(rep) + "\n")

    with open(os.path.join(outdir, "functions.toml"), "w") as f:
        f.write("# Generated by tools/analyze.py - first draft, review by hand.\n")
        f.write("# vram/size in bytes. `src` says why the function was created.\n\n")
        for fn in funcs:
            src = ("entry" if fn["entry"] else "call" if fn["called"]
                   else "ptr" if fn["indirect"] else "prologue")
            f.write("[[function]]\nvram = 0x%08X\nsize = 0x%X\nsrc = \"%s\"\n\n" % (
                fn["start"], fn["end"] - fn["start"], src))
    with open(os.path.join(outdir, "jumptables.toml"), "w") as f:
        f.write("# Generated by tools/analyze.py\n\n")
        for addr, tg, pc in sorted(jumptables):
            f.write("[[jumptable]]\nvram = 0x%08X\njr = 0x%08X\nentries = [%s]\n\n" % (
                addr, pc, ", ".join("0x%08X" % t for t in tg)))
    with open(os.path.join(outdir, "ptrtables.toml"), "w") as f:
        f.write("# Generated by tools/analyze.py: runs of code pointers in data\n\n")
        for addr, tbl in ptr_tables:
            f.write("[[ptrtable]]\nvram = 0x%08X\nentries = [%s]\n\n" % (
                addr, ", ".join("0x%08X" % t for t in tbl)))
    with open(os.path.join(outdir, "syscalls.toml"), "w") as f:
        f.write("# Generated by tools/analyze.py: `syscall` insn address -> number in $v1 (-1 = unknown)\n\n")
        for a, num in sorted(syscalls.items()):
            f.write("[[syscall]]\nvram = 0x%08X\nnumber = %d\n\n" % (a, num if num is not None else -1))
    print("\n".join(rep[:10]))
    print("wrote", os.path.normpath(outdir))


if __name__ == "__main__":
    main()
