/* SIF RPC layer, simulated: the IOP does not exist, every RPC server is HLE.
 *
 * sceSifBindRpc / sceSifCallRpc of the game's SDK copy are replaced (config/hle.toml)
 * by hle_sif_bind_rpc / hle_sif_call_rpc.  Services register a handler by RPC id;
 * calls complete synchronously, so "async" calls look instantly finished.
 *
 * SifRpcClientData layout (ps2sdk): +0x04 rpc_id (bound), +0x10 command, +0x14 buff,
 * +0x18 cbuff, +0x1c end_function, +0x20 end_param, +0x24 server (non-zero once bound).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "r5900.h"
#include "ee_sif.h"

#define MAX_SERVICES 64
static struct { u32 id; SifRpcHandler fn; } svc[MAX_SERVICES];
static int nsvc;

void ee_sif_register(u32 id, SifRpcHandler fn) {
    if (nsvc < MAX_SERVICES) { svc[nsvc].id = id; svc[nsvc].fn = fn; nsvc++; }
}

static SifRpcHandler find(u32 id) {
    for (int i = 0; i < nsvc; i++) if (svc[i].id == id) return svc[i].fn;
    return 0;
}

/* int sceSifBindRpc(SifRpcClientData *cd, u32 rpc_id, u32 mode) */
void hle_sif_bind_rpc(R5900Ctx *c) {
    u32 cd = c->r[4].uw[0], id = c->r[5].uw[0];
    ee_wr32(c, cd + 0x04, id);
    ee_wr32(c, cd + 0x24, 0x00000001u);          /* fake server handle: "bound" */
    if (!find(id)) fprintf(stderr, "sif: bind to unknown RPC id %08x\n", id);
    c->r[2].sd[0] = 0;
}

static struct { u32 f, p; } pend[32];
static int npend, in_pend;
/* int sceSifCallRpc(cd, rpc_number, mode, send, ssize, recv, rsize, end_func, end_param) */
void hle_sif_call_rpc(R5900Ctx *c) {
    u32 cd = c->r[4].uw[0], num = c->r[5].uw[0];
    u32 send = c->r[7].uw[0], ssize = c->r[8].uw[0], recv = c->r[9].uw[0], rsize = c->r[10].uw[0];
    u32 endf = c->r[11].uw[0], endp = ee_rd32(c, c->r[29].uw[0]);   /* 9th arg: caller's sp+0 */
    u32 id = ee_rd32(c, cd + 0x04);
    SifRpcHandler h = find(id);
    s32 rc = 0;
    static int count_calls = -1;
    if (count_calls < 0) count_calls = getenv("EE_TRACE_RPC") != 0;
    static unsigned long traced_rpc;
    if (count_calls && ++traced_rpc <= 3000) fprintf(stderr, "rpc %08x #%u send=%08x ssize=%u recv=%08x rsize=%u ra=%08x\n", id, num, send, ssize, recv, rsize, c->r[31].uw[0]);
    if (h) {
        rc = h(c, num, send, ssize, recv, rsize);
    } else {
        static u64 seen[64];
        static int nseen;
        u64 key = ((u64)id << 32) | num;
        int known = 0;
        for (int i = 0; i < nseen; i++) if (seen[i] == key) known = 1;
        if (!known && nseen < 64) {
            seen[nseen++] = key;
            fprintf(stderr, "sif: call id=%08x num=%u ssize=%u rsize=%u (no handler, recv zeroed)\n", id, num, ssize, rsize);
        }
        for (u32 i = 0; i < rsize; i++) ee_wr8(c, recv + i, 0);
    }
    if (endf) {
        /* Completion callback must run AFTER sceSifCallRpc has returned (the real IOP answers later, from an
         * interrupt).  The game sets its "busy" flag right after the call returns, and the callback clears it:
         * running the callback inside the call left the flag set forever. Queue it for the next hw tick. */
        if (npend < 32) { pend[npend].f = endf; pend[npend].p = endp; npend++; }
    }
    c->r[2].sd[0] = rc < 0 ? rc : 0;
}

void ee_sif_run_pending(R5900Ctx *c) {
    if (!npend || in_pend) return;
    in_pend = 1;
    while (npend) {
        u32 f = pend[0].f, p = pend[0].p;
        for (int i = 1; i < npend; i++) pend[i - 1] = pend[i];
        npend--;
        R5900Ctx saved = *c;
        c->r[4].ud[0] = p;
        ee_call(c, f);
        *c = saved;
    }
    in_pend = 0;
}

/* int sceSifCheckStatRpc(cd): 0 = finished (always) */
void hle_sif_check_stat_rpc(R5900Ctx *c) { c->r[2].ud[0] = 0; }
