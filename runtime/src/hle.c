/* Hand-written replacements for SDK / libkernel routines (see config/hle.toml). */
#include "r5900.h"
#include <stdio.h>
#include "ee_sif.h"

/* 0x0011de08: kernel memory probe; no-op. Returns 0. */
void hle_kernel_probe(R5900Ctx *c) { c->r[2].ud[0] = 0; }

/* 0x00117160 sceSifInitRpc: nothing to handshake with. */
void hle_sif_init_rpc(R5900Ctx *c) { c->r[2].ud[0] = 0; }

/* 0x0011d2d0 sceSifRebootIop(img): the (simulated) IOP is always "rebooted" at once. */
void hle_sif_reboot_iop(R5900Ctx *c) {
    fprintf(stderr, "hle: sceSifRebootIop(\"%s\")\n", (const char *)ee_ptr(c, c->r[4].uw[0]));
    c->r[2].ud[0] = 1;
}
/* 0x0011d280 sceSifSyncIop: IOP always ready. */
void hle_sif_sync_iop(R5900Ctx *c) { c->r[2].ud[0] = 1; }

/* 0x0011cda0 sceSifLoadModule(path, args, argp): IRX modules are not run; their services
 * are HLE (runtime/src/sif.c).  Returns a fresh positive module id. */
void hle_sif_load_module(R5900Ctx *c) {
    static int next_id = 1;
    fprintf(stderr, "hle: sceSifLoadModule(\"%s\")\n", (const char *)ee_ptr(c, c->r[4].uw[0]));
    c->r[2].sd[0] = next_id++;
}

/* 0x00114168: DECI2 open; not available. */
void hle_deci2_open(R5900Ctx *c) { c->r[2].sd[0] = -1; }

/* 0x00116db0 sceSifSendCmd(cmd, mode, packet, psize, src, dest, size): the IOP is simulated.
 * User command 0x80000001 is the game's own sound driver handshake: the IOP module answers by
 * setting SIF SREG 31 (EE copy of the register table at 0x3E6740). */
void hle_sif_send_cmd(R5900Ctx *c) {
    u32 cmd = c->r[4].uw[0];
    if (cmd == 0x80000001u) ee_wr32(c, 0x3E6740u + 31 * 4, 1);
    else fprintf(stderr, "sif: SendCmd %08x (ignored)\n", cmd);
    c->r[2].sd[0] = 1;
}
