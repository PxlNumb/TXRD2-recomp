/* HLE of the IOP-side RPC servers the game talks to.  Each one answers the way the real
 * IRX module would, as far as the game's own checks show (see docs/NOTES.md). */
#include <stdio.h>
#include "ee_sif.h"

/* Logitech wheel driver (lgDev.irx), id 0x046D046D.
 * cmd 12 = init: reply buffer word[1] must be the driver version 0x010B2400
 * (liblgdev checks for exactly that, mask 0xFFFF0000 == 0x010B0000 gives a warning only). */
static s32 lgdev(R5900Ctx *c, u32 num, u32 send, u32 ssize, u32 recv, u32 rsize) {
    (void)send; (void)ssize;
    for (u32 i = 0; i < rsize; i++) ee_wr8(c, recv + i, 0);
    if (num == 12 && rsize >= 8) ee_wr32(c, recv + 4, 0x010B2400u);
    else fprintf(stderr, "lgdev: cmd %u (zero reply)\n", num);
    return 0;
}

/* Memory card server (mcserv.irx), id 0x80000400.  There is no card: cmd 254 (sceMcInit) succeeds and reports
 * server versions; every other command answers result = -10 (sceMcResultNoCard; -1 means 'card changed' and makes the game re-poll GetInfo forever).  The game (libmc) treats a
 * missing server handle as error -100 and never finishes its first queued card request otherwise. */
static s32 mcserv(R5900Ctx *c, u32 num, u32 send, u32 ssize, u32 recv, u32 rsize) {
    (void)send; (void)ssize;
    for (u32 i = 0; i < rsize; i++) ee_wr8(c, recv + i, 0);
    static int seen[256];
    if (num == 254) {
        if (rsize >= 12) { ee_wr32(c, recv, 0); ee_wr32(c, recv + 4, 0x20eu); ee_wr32(c, recv + 8, 0x20eu); }
    } else {
        if (rsize >= 4) ee_wr32(c, recv, (u32)-10); /* sceMcResultNoCard */
        if (num < 256 && !seen[num]++) fprintf(stderr, "mcserv: cmd %u -> no card\n", num);
    }
    return 0;
}

/* The game's own sound driver (id 0x00099900).  Commands complete at once.  When the caller
 * armed the completion callback (globals 0x4C5978 = function, 0x4C597C = context), call it the
 * way the IOP's completion message would: callback(0, &result, context) with result[0] = 1.
 * WORK IN PROGRESS: the real protocol (slot table at *0x502DD0) is only partly understood. */
static s32 sound_drv(R5900Ctx *c, u32 num, u32 send, u32 ssize, u32 recv, u32 rsize) {
    (void)send; (void)ssize;
    for (u32 i = 0; i < rsize; i++) ee_wr8(c, recv + i, 0);
    if (rsize >= 4) ee_wr32(c, recv, 1);
    u32 cb = ee_rd32(c, 0x4C5978u), ctx = ee_rd32(c, 0x4C597Cu);
    if (cb) {
        ee_wr32(c, 0x4C5978u, 0);
        ee_wr32(c, 0x4C597Cu, 0);
        R5900Ctx saved = *c;
        c->r[4].ud[0] = 0;
        c->r[5].ud[0] = recv;
        c->r[6].ud[0] = ctx;
        ee_call(c, cb);
        *c = saved;
    }
    (void)num;
    return 0;
}

void ee_iop_services_init(void) {
    ee_sif_register(0x00099900u, sound_drv);
    ee_sif_register(0x046D046Du, lgdev);
    ee_sif_register(0x80000400u, mcserv);
    ee_cdvd_init();
}
