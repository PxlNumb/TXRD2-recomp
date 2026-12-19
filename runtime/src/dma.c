/* EE DMA controller (10 channels), executed instantly when a channel is started.
 * GIF (ch2) feeds the GIF parser; VIF1 (ch1) forwards DIRECT data and logs the rest;
 * SPR channels copy; SIF/IPU complete immediately. */
#include <stdio.h>
#include <string.h>
#include "ee_gs.h"
#include "ee_kernel.h"
#include "r5900.h"

#define NCH 10
typedef struct { u32 chcr, madr, qwc, tadr, asr0, asr1, sadr; } Chan;
static Chan ch[NCH];
static u32 d_ctrl = 1u /* BIOS leaves DMAE set; the game never writes D_CTRL */, d_stat, d_pcr, d_sqwc, d_rbsr, d_rbor, d_stadr;
static const u32 chbase[NCH] = { 0x10008000, 0x10009000, 0x1000A000, 0x1000B000, 0x1000B400,
                                 0x1000C000, 0x1000C400, 0x1000C800, 0x1000D000, 0x1000D400 };
static u64 n_xfer[NCH], n_vif_direct, n_vif_other;

static int chan_of(u32 a, u32 *off) {
    for (int i = 0; i < NCH; i++)
        if (a >= chbase[i] && a < chbase[i] + 0x100) { *off = a - chbase[i]; return i; }
    return -1;
}

int ee_dma_handles(u32 a) { return a >= 0x10008000u && a < 0x1000E100u; }

static const u8 *phys(R5900Ctx *c, u32 a, int spr) {
    if (spr) return c->spad + (a & 0x3FFF);
    return c->ram + (a & 0x1FFFFFFFu & (EE_RAM_SIZE - 1));
}

/* VIF1 / VIF0 stream: minimal VIFcode walker.  DIRECT/DIRECTHL go to GIF path 2. */
static void vif_process(R5900Ctx *c, const u8 *d, u32 bytes, int unit) {
    (void)c;
    u32 pos = 0;
    while (pos + 4 <= bytes) {
        u32 code;
        memcpy(&code, d + pos, 4);
        pos += 4;
        u32 cmd = (code >> 24) & 0x7F, num = (code >> 16) & 0xFF, imm = code & 0xFFFF;
        if (cmd == 0x50 || cmd == 0x51) {                  /* DIRECT / DIRECTHL: imm qwords of GIF data */
            u32 n = (imm ? imm : 65536u) * 16;
            if (pos + n > bytes) n = bytes - pos;
            gif_process(d + pos, n, 2);
            pos += n;
            n_vif_direct++;
        } else if (cmd >= 0x60) {                          /* UNPACK */
            static const u32 bits[16] = { 32, 16, 8, 16, 0, 0, 0, 16, 128, 96, 64, 48, 32, 24, 16, 16 };  /* approx */
            u32 vn = ((cmd >> 2) & 3) + 1, vl = cmd & 3;
            static const u32 elem[4] = { 32, 16, 8, 16 };
            u32 nbits = vl == 3 ? 16 : elem[vl];
            u32 size = vl == 3 ? ((vn == 4) ? 16 : 0) : vn * nbits / 8;
            if (vl == 3 && vn == 4) size = 2;                /* V4-5 */
            (void)bits;
            u32 total = ((num ? num : 256) * (size ? size : 1) * 8 + 31) / 32 * 4;
            if (pos + total > bytes) total = bytes - pos;
            pos += total;
            n_vif_other++;
        } else {
            if (cmd == 0x4A || cmd == 0x4B || cmd == 0x20 || cmd == 0x4F) { n_vif_other++; }   /* MPG etc: size handled below */
            if (cmd == 0x4A) {                              /* MPG: num dwords*2 words of microcode */
                u32 n = (num ? num : 256) * 8;
                if (pos + n > bytes) n = bytes - pos;
                pos += n;
            }
            (void)unit;
        }
    }
}

static void dma_run(R5900Ctx *c, int i) {
    Chan *h = &ch[i];
    int mode = (h->chcr >> 2) & 3;
    n_xfer[i]++;
    int tte = (h->chcr >> 6) & 1;
    (void)tte;
    if (i == 2 || i == 1 || i == 0 || i == 9 || i == 8) {
        u32 tadr = h->tadr, madr = h->madr, qwc = h->qwc;
        int dir_from = (i == 8);
        for (int guard = 0; guard < 100000; guard++) {
            int tagid = 7, spr = 0;
            if (mode == 1) {                                /* chain: read tag at TADR */
                u32 ta = tadr;
                int tspr = (ta >> 31) & 1;
                const u8 *tp = phys(c, ta, tspr);
                u64 tag; memcpy(&tag, tp, 8);
                qwc = (u32)(tag & 0xFFFF);
                tagid = (int)((tag >> 28) & 7);
                u32 addr = (u32)(tag >> 32) & 0x7FFFFFFFu;
                spr = (int)((tag >> 63) & 1);
                switch (tagid) {
                case 0: madr = addr; tadr += 16; break;                /* REFE */
                case 1: madr = tadr + 16; tadr = madr + qwc * 16; break; /* CNT */
                case 2: madr = tadr + 16; tadr = addr; break;          /* NEXT */
                case 3: case 4: madr = addr; tadr += 16; break;        /* REF / REFS */
                case 5: madr = tadr + 16; h->asr1 = h->asr0; h->asr0 = tadr + 16 + qwc * 16; tadr = addr; break; /* CALL */
                case 6: madr = tadr + 16; tadr = h->asr0; h->asr0 = h->asr1; break;                               /* RET */
                default: madr = tadr + 16; break;                      /* END */
                }
                if (tagid == 7) tadr = 0;
            }
            if (qwc) {
                const u8 *src = phys(c, madr, spr);
                if (dir_from) {
                    memcpy(c->ram + (madr & (EE_RAM_SIZE - 1)), c->spad + (h->sadr & 0x3FFF), qwc * 16);
                } else if (i == 9) {                           /* toSPR */
                    { if (g_ee_watch[0] && 0x70000000u + (h->sadr & 0x3FFF) <= g_ee_watch[2] && 0x70000000u + (h->sadr & 0x3FFF) + qwc * 16 > g_ee_watch[1]) fprintf(stderr, "watchw: SPR dma into spad+%x len %x\n", h->sadr & 0x3FFF, qwc * 16); memcpy(c->spad + (h->sadr & 0x3FFF), src, qwc * 16); }
                    h->sadr += qwc * 16;
                } else if (i == 2) {
                    gif_process(src, qwc * 16, 3);
                } else if (i == 1) {
                    vif_process(c, src, qwc * 16, 1);
                }
                if (mode != 1) madr += qwc * 16;
            }
            if (mode != 1 || tagid == 0 || tagid == 7 || (tagid == 6 && tadr == 0)) break;
            if (mode == 1 && tagid == 6 && h->asr0 == 0 && 0) break;
        }
        h->madr = madr; h->tadr = tadr; h->qwc = 0;
    } else {
        h->qwc = 0;                                         /* SIF / IPU: nothing to move */
    }
    h->chcr &= ~0x100u;                                     /* STR = 0 */
    d_stat |= 1u << i;
    if ((d_stat >> 16) & (1u << i)) ee_kernel_raise_intc(c, 0x100 + i);
}

u32 ee_dma_read(R5900Ctx *c, u32 a) {
    (void)c;
    u32 off;
    int i = chan_of(a, &off);
    if (i >= 0) {
        Chan *h = &ch[i];
        switch (off) {
        case 0x00: return h->chcr; case 0x10: return h->madr; case 0x20: return h->qwc;
        case 0x30: return h->tadr; case 0x40: return h->asr0; case 0x50: return h->asr1; case 0x80: return h->sadr;
        }
        return 0;
    }
    switch (a & 0xFF0) {
    case 0xE00: return d_ctrl; case 0xE10: return d_stat; case 0xE20: return d_pcr; case 0xE30: return d_sqwc;
    case 0xE40: return d_rbsr; case 0xE50: return d_rbor; case 0xE60: return d_stadr;
    }
    return 0;
}

void ee_dma_write(R5900Ctx *c, u32 a, u32 v) {
    u32 off;
    int i = chan_of(a, &off);
    if (i >= 0) {
        Chan *h = &ch[i];
        switch (off) {
        case 0x00:
            h->chcr = v;
            if ((v & 0x100) && (d_ctrl & 1)) dma_run(c, i);
            else if (v & 0x100) h->chcr &= ~0x100u;           /* DMAE off: transfer never starts; clear to avoid hangs */
            break;
        case 0x10: h->madr = v; break; case 0x20: h->qwc = v & 0xFFFF; break;
        case 0x30: h->tadr = v; break; case 0x40: h->asr0 = v; break; case 0x50: h->asr1 = v; break;
        case 0x80: h->sadr = v & 0x3FFF; break;
        }
        return;
    }
    switch (a & 0xFF0) {
    case 0xE00: d_ctrl = v; break;
    case 0xE10: d_stat = (d_stat & ~(v & 0xFFFF)) ^ (v & 0xFFFF0000u); break;   /* low: clear on 1; high: mask toggle */
    case 0xE20: d_pcr = v; break; case 0xE30: d_sqwc = v; break; case 0xE40: d_rbsr = v; break;
    case 0xE50: d_rbor = v; break; case 0xE60: d_stadr = v; break;
    }
}

void ee_dma_print_stats(void) {
    fprintf(stderr, "dma: transfers per channel:");
    for (int i = 0; i < NCH; i++) fprintf(stderr, " %llu", (unsigned long long)n_xfer[i]);
    fprintf(stderr, "; vif direct %llu, other %llu\n", (unsigned long long)n_vif_direct, (unsigned long long)n_vif_other);
}
