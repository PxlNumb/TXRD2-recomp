/* R5900 MMI (multimedia) instructions: 128-bit SIMD on the integer registers.
 *
 * ee_mmi() is called by recompiled code with the raw instruction word.
 * Implemented from the EE Core user's manual semantics.  The parallel
 * multiply / multiply-accumulate family (PMULT*, PMADD*, PMSUB*, PHMADH,
 * PHMSBH, PDIV*), PMTHL and most PMFHL variants are NOT implemented because
 * this game does not use them: they report through ee_unimplemented().
 */
#include "r5900.h"

static s32 sat_s32(s64 v) { return v > INT32_MAX ? INT32_MAX : (v < INT32_MIN ? INT32_MIN : (s32)v); }
static s16 sat_s16(s32 v) { return v > 32767 ? 32767 : (v < -32768 ? -32768 : (s16)v); }
static s8 sat_s8(s32 v) { return v > 127 ? 127 : (v < -128 ? -128 : (s8)v); }
static u32 sat_u32(s64 v) { return v > 0xFFFFFFFFll ? 0xFFFFFFFFu : (v < 0 ? 0u : (u32)v); }
static u16 sat_u16(s32 v) { return v > 0xFFFF ? 0xFFFFu : (v < 0 ? 0u : (u16)v); }
static u8 sat_u8(s32 v) { return v > 0xFF ? 0xFFu : (v < 0 ? 0u : (u8)v); }

static int lzc_sign(s32 x) { /* leading bits equal to the sign bit, minus one */
    u32 u = (u32)(x < 0 ? ~x : x);
    int n = 0;
    for (int b = 31; b >= 0 && !((u >> b) & 1); b--) n++;
    return n - 1; /* the sign bit itself is always counted once */
}

void ee_mmi(R5900Ctx *c, u32 w) {
    const int rs = (w >> 21) & 31, rt = (w >> 16) & 31, rd = (w >> 11) & 31;
    const int sa = (w >> 6) & 31, fn = w & 63;
    const Reg128 s = c->r[rs], t = c->r[rt];
    Reg128 d = c->r[rd];
    int i;
    int write = 1;

#define W4(expr) for (i = 0; i < 4; i++) { expr; }
#define H8(expr) for (i = 0; i < 8; i++) { expr; }
#define B16(expr) for (i = 0; i < 16; i++) { expr; }

    switch (fn) {
    /* ---- shifts by immediate ------------------------------------------------ */
    case 0x34: H8(d.uh[i] = (u16)(t.uh[i] << (sa & 15))); break;                 /* PSLLH */
    case 0x36: H8(d.uh[i] = (u16)(t.uh[i] >> (sa & 15))); break;                 /* PSRLH */
    case 0x37: H8(d.sh[i] = (s16)(t.sh[i] >> (sa & 15))); break;                 /* PSRAH */
    case 0x3C: W4(d.uw[i] = t.uw[i] << sa); break;                               /* PSLLW */
    case 0x3E: W4(d.uw[i] = t.uw[i] >> sa); break;                               /* PSRLW */
    case 0x3F: W4(d.sw[i] = t.sw[i] >> sa); break;                               /* PSRAW */
    case 0x04: /* PLZCW */
        d.ud[0] = (u32)lzc_sign(s.sw[0]) | ((u64)(u32)lzc_sign(s.sw[1]) << 32);
        if (rd != 0) c->r[rd].ud[0] = d.ud[0];
        return;
    case 0x30: /* PMFHL */
        if (sa == 0) { /* LW */
            d.uw[0] = (u32)c->lo; d.uw[1] = (u32)c->hi;
            d.uw[2] = (u32)c->lo1; d.uw[3] = (u32)c->hi1;
            break;
        }
        ee_unimplemented(c, w, 0);
        return;
    case 0x08: /* MMI0 */
        switch (sa) {
        case 0x00: W4(d.uw[i] = s.uw[i] + t.uw[i]); break;                       /* PADDW */
        case 0x01: W4(d.uw[i] = s.uw[i] - t.uw[i]); break;                       /* PSUBW */
        case 0x02: W4(d.uw[i] = s.sw[i] > t.sw[i] ? ~0u : 0); break;             /* PCGTW */
        case 0x03: W4(d.sw[i] = s.sw[i] > t.sw[i] ? s.sw[i] : t.sw[i]); break;   /* PMAXW */
        case 0x04: H8(d.uh[i] = (u16)(s.uh[i] + t.uh[i])); break;                /* PADDH */
        case 0x05: H8(d.uh[i] = (u16)(s.uh[i] - t.uh[i])); break;                /* PSUBH */
        case 0x06: H8(d.uh[i] = s.sh[i] > t.sh[i] ? 0xFFFFu : 0); break;         /* PCGTH */
        case 0x07: H8(d.sh[i] = s.sh[i] > t.sh[i] ? s.sh[i] : t.sh[i]); break;   /* PMAXH */
        case 0x08: B16(d.ub[i] = (u8)(s.ub[i] + t.ub[i])); break;                /* PADDB */
        case 0x09: B16(d.ub[i] = (u8)(s.ub[i] - t.ub[i])); break;                /* PSUBB */
        case 0x0A: B16(d.ub[i] = s.sb[i] > t.sb[i] ? 0xFF : 0); break;           /* PCGTB */
        case 0x10: W4(d.sw[i] = sat_s32((s64)s.sw[i] + t.sw[i])); break;         /* PADDSW */
        case 0x11: W4(d.sw[i] = sat_s32((s64)s.sw[i] - t.sw[i])); break;         /* PSUBSW */
        case 0x12: /* PEXTLW */
            d.uw[0] = t.uw[0]; d.uw[1] = s.uw[0]; d.uw[2] = t.uw[1]; d.uw[3] = s.uw[1]; break;
        case 0x13: /* PPACW */
            d.uw[0] = t.uw[0]; d.uw[1] = t.uw[2]; d.uw[2] = s.uw[0]; d.uw[3] = s.uw[2]; break;
        case 0x14: H8(d.sh[i] = sat_s16((s32)s.sh[i] + t.sh[i])); break;         /* PADDSH */
        case 0x15: H8(d.sh[i] = sat_s16((s32)s.sh[i] - t.sh[i])); break;         /* PSUBSH */
        case 0x16: /* PEXTLH */
            for (i = 0; i < 4; i++) { d.uh[2 * i] = t.uh[i]; d.uh[2 * i + 1] = s.uh[i]; }
            break;
        case 0x17: /* PPACH */
            for (i = 0; i < 4; i++) { d.uh[i] = t.uh[2 * i]; d.uh[4 + i] = s.uh[2 * i]; }
            break;
        case 0x18: B16(d.sb[i] = sat_s8((s32)s.sb[i] + t.sb[i])); break;         /* PADDSB */
        case 0x19: B16(d.sb[i] = sat_s8((s32)s.sb[i] - t.sb[i])); break;         /* PSUBSB */
        case 0x1A: /* PEXTLB */
            for (i = 0; i < 8; i++) { d.ub[2 * i] = t.ub[i]; d.ub[2 * i + 1] = s.ub[i]; }
            break;
        case 0x1B: /* PPACB */
            for (i = 0; i < 8; i++) { d.ub[i] = t.ub[2 * i]; d.ub[8 + i] = s.ub[2 * i]; }
            break;
        case 0x1E: /* PEXT5 */
            W4(u32 v = t.uw[i];
               d.uw[i] = ((v & 0x1F) << 3) | (((v >> 5) & 0x1F) << 11) |
                         (((v >> 10) & 0x1F) << 19) | (((v >> 15) & 1) << 31));
            break;
        case 0x1F: /* PPAC5 */
            W4(u32 v = t.uw[i];
               d.uw[i] = ((v >> 3) & 0x1F) | (((v >> 11) & 0x1F) << 5) |
                         (((v >> 19) & 0x1F) << 10) | (((v >> 31) & 1) << 15));
            break;
        default: ee_unimplemented(c, w, 0); return;
        }
        break;
    case 0x28: /* MMI1 */
        switch (sa) {
        case 0x01: W4(d.sw[i] = t.sw[i] == INT32_MIN ? INT32_MAX : (t.sw[i] < 0 ? -t.sw[i] : t.sw[i])); break; /* PABSW */
        case 0x02: W4(d.uw[i] = s.uw[i] == t.uw[i] ? ~0u : 0); break;            /* PCEQW */
        case 0x03: W4(d.sw[i] = s.sw[i] < t.sw[i] ? s.sw[i] : t.sw[i]); break;   /* PMINW */
        case 0x04: /* PADSBH */
            for (i = 0; i < 4; i++) d.uh[i] = (u16)(s.uh[i] - t.uh[i]);
            for (i = 4; i < 8; i++) d.uh[i] = (u16)(s.uh[i] + t.uh[i]);
            break;
        case 0x05: H8(d.sh[i] = t.sh[i] == INT16_MIN ? INT16_MAX : (t.sh[i] < 0 ? (s16)-t.sh[i] : t.sh[i])); break; /* PABSH */
        case 0x06: H8(d.uh[i] = s.uh[i] == t.uh[i] ? 0xFFFFu : 0); break;        /* PCEQH */
        case 0x07: H8(d.sh[i] = s.sh[i] < t.sh[i] ? s.sh[i] : t.sh[i]); break;   /* PMINH */
        case 0x0A: B16(d.ub[i] = s.ub[i] == t.ub[i] ? 0xFF : 0); break;          /* PCEQB */
        case 0x10: W4(d.uw[i] = sat_u32((s64)s.uw[i] + t.uw[i])); break;         /* PADDUW */
        case 0x11: W4(d.uw[i] = sat_u32((s64)s.uw[i] - t.uw[i])); break;         /* PSUBUW */
        case 0x12: /* PEXTUW */
            d.uw[0] = t.uw[2]; d.uw[1] = s.uw[2]; d.uw[2] = t.uw[3]; d.uw[3] = s.uw[3]; break;
        case 0x14: H8(d.uh[i] = sat_u16((s32)s.uh[i] + t.uh[i])); break;         /* PADDUH */
        case 0x15: H8(d.uh[i] = sat_u16((s32)s.uh[i] - t.uh[i])); break;         /* PSUBUH */
        case 0x16: /* PEXTUH */
            for (i = 0; i < 4; i++) { d.uh[2 * i] = t.uh[4 + i]; d.uh[2 * i + 1] = s.uh[4 + i]; }
            break;
        case 0x18: B16(d.ub[i] = sat_u8((s32)s.ub[i] + t.ub[i])); break;         /* PADDUB */
        case 0x19: B16(d.ub[i] = sat_u8((s32)s.ub[i] - t.ub[i])); break;         /* PSUBUB */
        case 0x1A: /* PEXTUB */
            for (i = 0; i < 8; i++) { d.ub[2 * i] = t.ub[8 + i]; d.ub[2 * i + 1] = s.ub[8 + i]; }
            break;
        case 0x1B: { /* QFSRV: (rs:rt) >> SA, low 128 bits */
            u64 limb[6] = {t.ud[0], t.ud[1], s.ud[0], s.ud[1], 0, 0};
            u32 n = c->sa & 127u, wsh = n >> 6, b = n & 63u;
            for (i = 0; i < 2; i++) {
                u64 lo = limb[wsh + i], hi = limb[wsh + i + 1];
                d.ud[i] = b ? (lo >> b) | (hi << (64 - b)) : lo;
            }
            break;
        }
        default: ee_unimplemented(c, w, 0); return;
        }
        break;
    case 0x09: /* MMI2 */
        switch (sa) {
        case 0x02: for (i = 0; i < 2; i++) d.sd[i] = (s64)(s32)(t.uw[2 * i] << (s.uw[2 * i] & 31)); break; /* PSLLVW */
        case 0x03: for (i = 0; i < 2; i++) d.sd[i] = (s64)(s32)(t.uw[2 * i] >> (s.uw[2 * i] & 31)); break; /* PSRLVW */
        case 0x08: d.ud[0] = c->hi; d.ud[1] = c->hi1; break;                     /* PMFHI */
        case 0x09: d.ud[0] = c->lo; d.ud[1] = c->lo1; break;                     /* PMFLO */
        case 0x0A: /* PINTH */
            for (i = 0; i < 4; i++) { d.uh[2 * i] = t.uh[i]; d.uh[2 * i + 1] = s.uh[4 + i]; }
            break;
        case 0x0E: d.ud[0] = t.ud[0]; d.ud[1] = s.ud[0]; break;                  /* PCPYLD */
        case 0x12: d.ud[0] = s.ud[0] & t.ud[0]; d.ud[1] = s.ud[1] & t.ud[1]; break; /* PAND */
        case 0x13: d.ud[0] = s.ud[0] ^ t.ud[0]; d.ud[1] = s.ud[1] ^ t.ud[1]; break; /* PXOR */
        case 0x1A: /* PEXEH */
            d = t; d.uh[0] = t.uh[2]; d.uh[2] = t.uh[0]; d.uh[4] = t.uh[6]; d.uh[6] = t.uh[4]; break;
        case 0x1B: /* PREVH */
            for (i = 0; i < 4; i++) { d.uh[i] = t.uh[3 - i]; d.uh[4 + i] = t.uh[7 - i]; }
            break;
        case 0x1E: d.uw[0] = t.uw[2]; d.uw[1] = t.uw[1]; d.uw[2] = t.uw[0]; d.uw[3] = t.uw[3]; break; /* PEXEW */
        case 0x1F: d.uw[0] = t.uw[1]; d.uw[1] = t.uw[2]; d.uw[2] = t.uw[0]; d.uw[3] = t.uw[3]; break; /* PROT3W */
        default: ee_unimplemented(c, w, 0); return;
        }
        break;
    case 0x29: /* MMI3 */
        switch (sa) {
        case 0x03: for (i = 0; i < 2; i++) d.sd[i] = (s64)(s32)(t.sw[2 * i] >> (s.uw[2 * i] & 31)); break; /* PSRAVW */
        case 0x08: c->hi = s.ud[0]; c->hi1 = s.ud[1]; write = 0; break;          /* PMTHI */
        case 0x09: c->lo = s.ud[0]; c->lo1 = s.ud[1]; write = 0; break;          /* PMTLO */
        case 0x0A: /* PINTEH */
            for (i = 0; i < 4; i++) { d.uh[2 * i] = t.uh[2 * i]; d.uh[2 * i + 1] = s.uh[2 * i]; }
            break;
        case 0x0E: d.ud[0] = s.ud[1]; d.ud[1] = t.ud[1]; break;                  /* PCPYUD */
        case 0x12: d.ud[0] = s.ud[0] | t.ud[0]; d.ud[1] = s.ud[1] | t.ud[1]; break; /* POR */
        case 0x13: d.ud[0] = ~(s.ud[0] | t.ud[0]); d.ud[1] = ~(s.ud[1] | t.ud[1]); break; /* PNOR */
        case 0x1A: /* PEXCH */
            d = t; d.uh[1] = t.uh[2]; d.uh[2] = t.uh[1]; d.uh[5] = t.uh[6]; d.uh[6] = t.uh[5]; break;
        case 0x1B: /* PCPYH */
            for (i = 0; i < 4; i++) { d.uh[i] = t.uh[0]; d.uh[4 + i] = t.uh[4]; }
            break;
        case 0x1E: d.uw[0] = t.uw[0]; d.uw[1] = t.uw[2]; d.uw[2] = t.uw[1]; d.uw[3] = t.uw[3]; break; /* PEXCW */
        default: ee_unimplemented(c, w, 0); return;
        }
        break;
    default:
        ee_unimplemented(c, w, 0);
        return;
    }
    if (write && rd != 0) c->r[rd] = d;
}
