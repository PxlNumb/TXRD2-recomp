/* GIF packet parser: splits a GIF stream into GS register writes (PACKED / REGLIST / IMAGE).
 * The GS backend (gs.c, later a Vulkan renderer) consumes gs_write_reg / gs_write_image. */
#include <string.h>
#include "ee_gs.h"

typedef struct {
    u32 nloop_left;      /* loops remaining in the current tag, 0 = expecting a tag */
    u32 nregs, regs_n;   /* NREG, number of regs in descriptor */
    u64 regs;            /* 4-bit reg descriptors */
    u32 flg, eop, pre_done;
    u32 reg_idx;
} GifState;
static GifState g[4];

static u64 rd64(const u8 *p) { u64 v; memcpy(&v, p, 8); return v; }

/* PACKED-format register ids: 0 PRIM, 1 RGBAQ, 2 ST, 3 UV, 4 XYZF2, 5 XYZ2, 6 TEX0_1, 7 TEX0_2, 8 CLAMP_1,
 * 9 CLAMP_2, 10 FOG, 12 XYZF3, 13 XYZ3, 14 A+D (data = addr/data pair), 15 NOP */
static void packed_reg(int id, const u8 *q) {
    u64 lo = rd64(q), hi = rd64(q + 8);
    switch (id) {
    case 0: gs_write_reg(0x00, lo); break;                                              /* PRIM */
    case 1: {                                                                            /* RGBAQ: R,G,B,A in low bytes of each word, Q from ST */
        u64 v = (lo & 0xFF) | ((lo >> 32 & 0xFF) << 8) | ((hi & 0xFF) << 16) | ((hi >> 32 & 0xFF) << 24);
        extern float gs_q;
        gs_write_reg(0x01, v);
        (void)gs_q;
        break;
    }
    case 2: { extern void gs_set_q(u32); gs_write_reg(0x02, lo); gs_set_q((u32)hi); break; }   /* ST (S,T), Q in the third word */
    case 3: gs_write_reg(0x03, lo & 0x3FFF3FFF); break;                                 /* UV */
    case 4: {                                                                            /* XYZF2: ADC in bit 111 */
        u64 xy = (lo & 0xFFFF) | (((lo >> 32) & 0xFFFF) << 16);
        u64 z = (hi >> 4) & 0xFFFFFF, f = (hi >> 36) & 0xFF;
        u64 v = xy | (z << 32) | (f << 56);
        gs_write_reg((hi >> 47) & 1 ? 0x0C : 0x04, v);
        break;
    }
    case 5: {                                                                            /* XYZ2 */
        u64 xy = (lo & 0xFFFF) | (((lo >> 32) & 0xFFFF) << 16);
        u64 z = (hi & 0xFFFFFFFFull);
        gs_write_reg((hi >> 47) & 1 ? 0x0D : 0x05, xy | (z << 32));
        break;
    }
    case 6: gs_write_reg(0x06, lo); break;
    case 7: gs_write_reg(0x07, lo); break;
    case 8: gs_write_reg(0x08, lo); break;
    case 9: gs_write_reg(0x09, lo); break;
    case 10: gs_write_reg(0x0A, (hi >> 36) << 56); break;                               /* FOG */
    case 12: gs_write_reg(0x0C, ((lo & 0xFFFF) | (((lo >> 32) & 0xFFFF) << 16)) | (((hi >> 4) & 0xFFFFFF) << 32) | (((hi >> 36) & 0xFF) << 56)); break;
    case 13: gs_write_reg(0x0D, ((lo & 0xFFFF) | (((lo >> 32) & 0xFFFF) << 16)) | ((hi & 0xFFFFFFFFull) << 32)); break;
    case 14: gs_write_reg((u8)(hi & 0x7F), lo); break;                                   /* A+D */
    default: break;
    }
}

float gs_q = 1.0f;

void gif_process(const u8 *d, u32 bytes, int path) {
    GifState *s = &g[path & 3];
    u32 q = 0, nq = bytes / 16;
    while (q < nq) {
        const u8 *p = d + q * 16;
        if (s->nloop_left == 0) {                       /* GIFtag */
            u64 lo = rd64(p), hi = rd64(p + 8);
            s->nloop_left = (u32)(lo & 0x7FFF);
            s->eop = (u32)((lo >> 15) & 1);
            s->flg = (u32)((lo >> 58) & 3);
            s->nregs = (u32)((lo >> 60) & 15);
            if (s->nregs == 0) s->nregs = 16;
            s->regs = hi;
            s->reg_idx = 0;
            if ((lo >> 46) & 1) gs_write_reg(0x00, (lo >> 47) & 0x7FF);                  /* PRE: PRIM */
            q++;
            continue;
        }
        if (s->flg == 0) {                                /* PACKED */
            int id = (int)((s->regs >> (4 * s->reg_idx)) & 15);
            packed_reg(id, p);
            q++;
            if (++s->reg_idx == s->nregs) { s->reg_idx = 0; s->nloop_left--; }
        } else if (s->flg == 1) {                         /* REGLIST: 2 regs per qword */
            for (int k = 0; k < 2; k++) {
                int id = (int)((s->regs >> (4 * s->reg_idx)) & 15);
                if (id != 15) gs_write_reg((u8)id, rd64(p + 8 * k));
                if (++s->reg_idx == s->nregs) { s->reg_idx = 0; s->nloop_left--; if (!s->nloop_left && k == 0) break; }
            }
            q++;
        } else {                                          /* IMAGE (flg 2) / disabled (3) */
            u32 n = s->nloop_left < nq - q ? s->nloop_left : nq - q;
            if (s->flg == 2) gs_write_image(p, n * 16);
            q += n;
            s->nloop_left -= n;
        }
    }
}
