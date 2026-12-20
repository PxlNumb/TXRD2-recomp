#include <stdlib.h>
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

/* IOP heap server (0x80000003): cmd 1 = sceSifAllocIopHeap(size) -> recv[0] = IOP address (0 = failure),
 * cmd 2 = sceSifFreeIopHeap(addr) -> 0.  Simple bump allocator over the part of IOP RAM above the
 * resident modules; the addresses are only ever handed back to the IOP side, which is simulated. */
static s32 iopheap(R5900Ctx *c, u32 num, u32 send, u32 ssize, u32 recv, u32 rsize) {
    static u32 next = 0x00180000u;
    for (u32 i = 0; i < rsize; i++) ee_wr8(c, recv + i, 0);
    if (num == 1) {
        u32 size = ssize >= 4 ? ee_rd32(c, send) : 0;
        u32 addr = next;
        next += (size + 63u) & ~63u;
        if (next > 0x00200000u) { next = 0x00180000u; addr = next; next += (size + 63u) & ~63u; }
        if (rsize >= 4) ee_wr32(c, recv, addr);
    }
    return 0;
}

/* LoadFile server (0x80000006): the game only sends its init command (255). */
static s32 loadfile(R5900Ctx *c, u32 num, u32 send, u32 ssize, u32 recv, u32 rsize) {
    (void)num; (void)send; (void)ssize;
    for (u32 i = 0; i < rsize; i++) ee_wr8(c, recv + i, 0);
    return 0;
}

/* dbcman server (0x80001300, libdbc): cmd 0x80001363 = version query, the game wants 3.1x in recv[0]
 * (anything else prints "libdbc: Module version mismatch").  Other commands: logged, zero reply. */
static s32 dbcman(R5900Ctx *c, u32 num, u32 send, u32 ssize, u32 recv, u32 rsize) {
    static int logged[64];
    u32 first = ssize >= 4 ? ee_rd32(c, send) : 0;
    if (getenv("EE_TRACE_DBC") && logged[num & 63]++ < 12)
        fprintf(stderr, "dbc: cmd %08x ssize=%u rsize=%u words=%08x %08x %08x %08x %08x %08x\n", num, ssize, rsize, first,
                ee_rd32(c, send + 4), ee_rd32(c, send + 8), ee_rd32(c, send + 12), ee_rd32(c, send + 16), ee_rd32(c, send + 20));
    for (u32 i = 0; i < rsize; i++) ee_wr8(c, recv + i, 0);
    if (num == 0x80001363u && rsize >= 4) ee_wr32(c, recv, 0x00000310u);
    return 0;
}

void ee_iop_services_init(void) {
    for (u32 id = 0x80001300u; id < 0x80001320u; id++) ee_sif_register(id, dbcman);
    ee_sif_register(0x00099900u, sound_drv);
    ee_sif_register(0x046D046Du, lgdev);
    ee_sif_register(0x80000400u, mcserv);
    ee_sif_register(0x80000003u, iopheap);
    ee_sif_register(0x80000006u, loadfile);
    ee_cdvd_init();
}
