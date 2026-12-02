/* VU0 in macro mode (COP2): the instructions the game uses, done on the host.
 *
 * Approximations (documented in docs/NOTES.md): IEEE round-to-nearest instead of the VU's
 * round-toward-zero; denormals flush to zero; infinities/NaN clamp to +-FLT_MAX; MAC/STATUS
 * flags follow the manual (MAC: sign b3..0, zero b7..4, underflow b11..8, overflow b15..12,
 * lane x = highest bit of each nibble) but have not been checked against hardware.
 * VU0 micro-programs (vcallms) are not supported yet.
 */
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "r5900.h"

#define DEST(w) (((w) >> 21) & 15)           /* bit3 = x ... bit0 = w */
#define FT(w) (((w) >> 16) & 31)
#define FS(w) (((w) >> 11) & 31)
#define FD(w) (((w) >> 6) & 31)

static inline u32 f2u(float f) { u32 u; memcpy(&u, &f, 4); return u; }
static inline float u2f(u32 u) { float f; memcpy(&f, &u, 4); return f; }

static Reg128 vget(R5900Ctx *c, int r) {
    Reg128 v;
    if (r == 0) { v.f[0] = v.f[1] = v.f[2] = 0.0f; v.f[3] = 1.0f; return v; }
    return c->vf[r];
}

/* clamp one result lane and return its MAC bits (index 0..3 = x..w, bit n of the return value) */
typedef struct { u32 sign, zero, under, over; } LaneFlags;

static float clampf(float v, int lane, LaneFlags *lf) {
    u32 u = f2u(v), e = (u >> 23) & 0xFF, bit = 8u >> lane;
    if (e == 0xFF) {                                      /* inf / nan -> +-max, overflow */
        lf->over |= bit;
        v = u2f((u & 0x80000000u) | 0x7F7FFFFFu);
    } else if (e == 0) {                                  /* zero / denormal -> +-0 */
        if (u & 0x007FFFFFu) lf->under |= bit;
        v = u2f(u & 0x80000000u);
        lf->zero |= bit;
    }
    if (f2u(v) & 0x80000000u) lf->sign |= bit;
    return v;
}

static void set_flags(R5900Ctx *c, const LaneFlags *lf) {
    u32 mac = lf->sign | (lf->zero << 4) | (lf->under << 8) | (lf->over << 12);
    c->vu_mac = mac;
    u32 st = c->vu_status & 0xFC0u;                       /* keep sticky bits 6..11 */
    if (lf->zero) st |= 1u | (1u << 6);
    if (lf->sign) st |= 2u | (1u << 7);
    if (lf->under) st |= 4u | (1u << 8);
    if (lf->over) st |= 8u | (1u << 9);
    c->vu_status = st;
}

/* store masked result into vf[reg] (or ACC) and update flags */
static void commit(R5900Ctx *c, int reg, int acc, int dest, const float r[4]) {
    LaneFlags lf = {0, 0, 0, 0};
    float out[4];
    for (int i = 0; i < 4; i++)
        out[i] = (dest & (8 >> i)) ? clampf(r[i], i, &lf) : 0.0f;
    set_flags(c, &lf);
    Reg128 *t = acc ? &c->vacc : &c->vf[reg];
    if (!acc && reg == 0) return;
    for (int i = 0; i < 4; i++)
        if (dest & (8 >> i)) t->f[i] = out[i];
}

enum { OP_ADD, OP_SUB, OP_MUL, OP_MADD, OP_MSUB, OP_MAX, OP_MIN };
enum { B_VEC, B_BC, B_Q, B_I };

static void arith(R5900Ctx *c, u32 w, int op, int bsel, int bc, int to_acc) {
    int dest = DEST(w);
    Reg128 s = vget(c, FS(w)), t = vget(c, FT(w));
    float r[4];
    for (int i = 0; i < 4; i++) {
        float a = s.f[i], b;
        switch (bsel) {
        case B_VEC: b = t.f[i]; break;
        case B_BC: b = t.f[bc]; break;
        case B_Q: b = c->vq; break;
        default: b = c->vi_i; break;
        }
        float acc = c->vacc.f[i];
        switch (op) {
        case OP_ADD: r[i] = a + b; break;
        case OP_SUB: r[i] = a - b; break;
        case OP_MUL: r[i] = a * b; break;
        case OP_MADD: r[i] = acc + a * b; break;
        case OP_MSUB: r[i] = acc - a * b; break;
        case OP_MAX: r[i] = a > b ? a : b; break;
        default: r[i] = a < b ? a : b; break;
        }
    }
    /* destination: vd for the plain forms; for ACC forms the accumulator */
    commit(c, FD(w), to_acc, dest, r);
}

static int comp_ok(int sel) { return sel & 3; }

void ee_cop2(R5900Ctx *c, u32 w) {
    u32 fn = w & 63;
    if (fn < 0x3C) {
        int bc = fn & 3;
        if (fn < 4) { arith(c, w, OP_ADD, B_BC, bc, 0); return; }
        if (fn < 8) { arith(c, w, OP_SUB, B_BC, bc, 0); return; }
        if (fn < 12) { arith(c, w, OP_MADD, B_BC, bc, 0); return; }
        if (fn < 16) { arith(c, w, OP_MSUB, B_BC, bc, 0); return; }
        if (fn < 20) { arith(c, w, OP_MAX, B_BC, bc, 0); return; }
        if (fn < 24) { arith(c, w, OP_MIN, B_BC, bc, 0); return; }
        if (fn < 28) { arith(c, w, OP_MUL, B_BC, bc, 0); return; }
        switch (fn) {
        case 28: arith(c, w, OP_MUL, B_Q, 0, 0); return;      /* vmulq */
        case 29: arith(c, w, OP_MAX, B_I, 0, 0); return;      /* vmaxi */
        case 30: arith(c, w, OP_MUL, B_I, 0, 0); return;      /* vmuli */
        case 31: arith(c, w, OP_MIN, B_I, 0, 0); return;      /* vminii */
        case 32: arith(c, w, OP_ADD, B_Q, 0, 0); return;      /* vaddq */
        case 33: arith(c, w, OP_MADD, B_Q, 0, 0); return;     /* vmaddq */
        case 34: arith(c, w, OP_ADD, B_I, 0, 0); return;      /* vaddi */
        case 35: arith(c, w, OP_MADD, B_I, 0, 0); return;     /* vmaddi */
        case 36: arith(c, w, OP_SUB, B_Q, 0, 0); return;      /* vsubq */
        case 37: arith(c, w, OP_MSUB, B_Q, 0, 0); return;     /* vmsubq */
        case 38: arith(c, w, OP_SUB, B_I, 0, 0); return;      /* vsubi */
        case 39: arith(c, w, OP_MSUB, B_I, 0, 0); return;     /* vmsubi */
        case 40: arith(c, w, OP_ADD, B_VEC, 0, 0); return;    /* vadd */
        case 41: arith(c, w, OP_MADD, B_VEC, 0, 0); return;   /* vmadd */
        case 42: arith(c, w, OP_MUL, B_VEC, 0, 0); return;    /* vmul */
        case 43: arith(c, w, OP_MAX, B_VEC, 0, 0); return;    /* vmax */
        case 44: arith(c, w, OP_SUB, B_VEC, 0, 0); return;    /* vsub */
        case 45: arith(c, w, OP_MSUB, B_VEC, 0, 0); return;   /* vmsub */
        case 47: arith(c, w, OP_MIN, B_VEC, 0, 0); return;    /* vmini */
        case 46: {                                            /* vopmsub: fd.xyz = ACC - fs x ft */
            Reg128 s = vget(c, FS(w)), t = vget(c, FT(w));
            float r[4] = { c->vacc.f[0] - s.f[1] * t.f[2], c->vacc.f[1] - s.f[2] * t.f[0],
                           c->vacc.f[2] - s.f[0] * t.f[1], 0 };
            commit(c, FD(w), 0, DEST(w) & 14, r);
            return;
        }
        case 48: case 49: case 50: case 52: case 53: {         /* viadd visub viaddi viand vior: VI regs */
            int is = FS(w) & 15, it = FT(w) & 15, id = FD(w) & 15;
            u32 a = is ? c->vi[is] : 0, b = it ? c->vi[it] : 0, r;
            if (fn == 48) r = a + b; else if (fn == 49) r = a - b;
            else if (fn == 50) r = a + (u32)((s32)(FD(w) << 27) >> 27);
            else if (fn == 52) r = a & b; else r = a | b;
            int dst = fn == 50 ? it : id;
            if (dst) c->vi[dst] = r & 0xFFFF;
            return;
        }
        default: ee_unimplemented(c, w, 0xC0C20000u | fn); return;
        }
    }
    int row = (w >> 6) & 31, col = w & 3;
    switch (row) {
    case 0: arith(c, w, OP_ADD, B_BC, col, 1); return;        /* vaddax.. */
    case 1: arith(c, w, OP_SUB, B_BC, col, 1); return;
    case 2: arith(c, w, OP_MADD, B_BC, col, 1); return;
    case 3: arith(c, w, OP_MSUB, B_BC, col, 1); return;
    case 6: arith(c, w, OP_MUL, B_BC, col, 1); return;
    case 4: case 5: {                                         /* vitof / vftoi (dest = ft, src = fs) */
        static const int sh[4] = { 0, 4, 12, 15 };
        Reg128 s = vget(c, FS(w));
        int dest = DEST(w), ft = FT(w);
        for (int i = 0; i < 4; i++) {
            if (!(dest & (8 >> i)) || ft == 0) continue;
            if (row == 4) {
                c->vf[ft].f[i] = (float)s.sw[i] / (float)(1 << sh[col]);
            } else {
                double v = (double)s.f[i] * (double)(1 << sh[col]);
                c->vf[ft].sw[i] = v >= 2147483647.0 ? 0x7FFFFFFF : v <= -2147483648.0 ? (s32)0x80000000 : (s32)v;
            }
        }
        return;
    }
    case 7:
        if (col == 0) { arith(c, w, OP_MUL, B_Q, 0, 1); return; }       /* vmulaq */
        if (col == 2) { arith(c, w, OP_MUL, B_I, 0, 1); return; }       /* vmulai */
        if (col == 1) {                                                  /* vabs ft, fs */
            Reg128 s = vget(c, FS(w));
            int ft = FT(w);
            for (int i = 0; i < 4; i++)
                if ((DEST(w) & (8 >> i)) && ft) c->vf[ft].uw[i] = s.uw[i] & 0x7FFFFFFFu;
            return;
        }
        {   /* vclipw.xyz fs, ft */
            Reg128 s = vget(c, FS(w)), t = vget(c, FT(w));
            float lim = fabsf(t.f[3]);
            u32 bits = 0;
            for (int i = 0; i < 3; i++) {
                if (s.f[i] > lim) bits |= 1u << (2 * i);
                if (s.f[i] < -lim) bits |= 1u << (2 * i + 1);
            }
            c->vu_clip = ((c->vu_clip << 6) | bits) & 0xFFFFFFu;
            return;
        }
    case 8:
        if (col == 0) { arith(c, w, OP_ADD, B_Q, 0, 1); return; }       /* vaddaq */
        if (col == 1) { arith(c, w, OP_MADD, B_Q, 0, 1); return; }      /* vmaddaq */
        if (col == 2) { arith(c, w, OP_ADD, B_I, 0, 1); return; }
        arith(c, w, OP_MADD, B_I, 0, 1); return;
    case 9:
        if (col == 0) { arith(c, w, OP_SUB, B_Q, 0, 1); return; }
        if (col == 1) { arith(c, w, OP_MSUB, B_Q, 0, 1); return; }
        if (col == 2) { arith(c, w, OP_SUB, B_I, 0, 1); return; }
        arith(c, w, OP_MSUB, B_I, 0, 1); return;
    case 10:
        if (col == 0) { arith(c, w, OP_ADD, B_VEC, 0, 1); return; }     /* vadda */
        if (col == 1) { arith(c, w, OP_MADD, B_VEC, 0, 1); return; }    /* vmadda */
        if (col == 2) { arith(c, w, OP_MUL, B_VEC, 0, 1); return; }     /* vmula */
        break;
    case 11:
        if (col == 0) { arith(c, w, OP_SUB, B_VEC, 0, 1); return; }     /* vsuba */
        if (col == 1) { arith(c, w, OP_MSUB, B_VEC, 0, 1); return; }    /* vmsuba */
        if (col == 3) return;                                           /* vnop */
        {   /* vopmula: ACC.xyz = fs x ft */
            Reg128 s = vget(c, FS(w)), t = vget(c, FT(w));
            float r[4] = { s.f[1] * t.f[2], s.f[2] * t.f[0], s.f[0] * t.f[1], 0 };
            commit(c, 0, 1, DEST(w) & 14, r);
            return;
        }
    case 12: {                                                          /* vmove / vmr32 (ft <- fs) */
        Reg128 s = vget(c, FS(w)), r;
        int ft = FT(w);
        if (col == 0) r = s;
        else { r.f[0] = s.f[1]; r.f[1] = s.f[2]; r.f[2] = s.f[3]; r.f[3] = s.f[0]; }
        if (col > 1 || !ft) return;
        for (int i = 0; i < 4; i++)
            if (DEST(w) & (8 >> i)) c->vf[ft].f[i] = r.f[i];
        return;
    }
    case 14: {                                                          /* vdiv vsqrt vrsqrt vwaitq */
        if (col == 3) return;                                           /* vwaitq: division is instant */
        Reg128 s = vget(c, FS(w)), t = vget(c, FT(w));
        float a = s.f[comp_ok(w >> 10)], b = t.f[comp_ok(w >> 8)], q;
        u32 st = c->vu_status & ~0x30u;
        if (col == 1) {                                                 /* vsqrt */
            if (b < 0) st |= 0x10;
            q = sqrtf(fabsf(b));
        } else {
            float d = col == 0 ? b : sqrtf(fabsf(b));
            if (col == 2 && b < 0) st |= 0x10;
            if (d == 0.0f) {
                st |= (a == 0.0f ? 0x10u : 0x20u);
                q = u2f(((f2u(a) ^ f2u(d)) & 0x80000000u) | 0x7F7FFFFFu);
            } else {
                q = a / d;
            }
        }
        LaneFlags lf = {0, 0, 0, 0};
        c->vq = clampf(q, 0, &lf);
        c->vu_status = st | (((st >> 4) & 3u) << 10);
        return;
    }
    default: break;
    }
    ee_unimplemented(c, w, 0xC0C20100u | row);
}

/* ---- control registers ------------------------------------------------------------------ */
u32 ee_cfc2(R5900Ctx *c, int r) {
    if (r < 16) return r ? (c->vi[r] & 0xFFFF) : 0;
    switch (r) {
    case 16: return c->vu_status;
    case 17: return c->vu_mac;
    case 18: return c->vu_clip;
    case 20: return f2u(c->vr);
    case 21: return f2u(c->vi_i);
    case 22: return f2u(c->vq);
    case 28: return 0;            /* FBRST: no reset/force-break pending */
    case 29: return 0;            /* VPU_STAT: VU0 and VU1 idle */
    default: return 0;
    }
}

void ee_ctc2(R5900Ctx *c, int r, u32 v) {
    if (r < 16) { if (r) c->vi[r] = v & 0xFFFF; return; }
    switch (r) {
    case 16: c->vu_status = v & 0xFFF; break;
    case 17: c->vu_mac = v; break;
    case 18: c->vu_clip = v & 0xFFFFFF; break;
    case 20: c->vr = u2f(v); break;
    case 21: c->vi_i = u2f(v); break;
    case 22: c->vq = u2f(v); break;
    default: break;               /* FBRST, CMSAR0, ...: ignored (no micro-programs on VU0 yet) */
    }
}

int ee_cop2_cond(R5900Ctx *c) { (void)c; return 0; }   /* BC2F/T: VU0 never busy */
