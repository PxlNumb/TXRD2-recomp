/* EE hardware register simulation: INTC, timers (storage only), DMAC (storage only),
 * GS privileged registers.  Time source: host monotonic clock, 59.94 Hz frames.
 *
 * Anything not understood is stored/returned as plain memory and logged once, so the
 * log shows what the game touches (see docs/NOTES.md).
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <time.h>
#endif
#include "ee_gs.h"
void ee_dma_print_stats(void);
#include "ee_kernel.h"
#include "r5900.h"

int ee_dma_handles(u32 a);
u32 ee_dma_read(R5900Ctx *c, u32 a);
void ee_dma_write(R5900Ctx *c, u32 a, u32 v);

#define INTC_STAT 0x1000F000u
#define INTC_MASK 0x1000F010u
#define GS_CSR    0x12001000u

static u32 intc_stat, intc_mask;
static u64 gs_csr;
static u8 regs[0x10000];       /* 0x10000000..0x1000FFFF backing store   */
static u8 gsreg[0x2000];
const u8 *ee_gs_priv(void) { return gsreg; }       /* 0x12000000..0x12001FFF                  */
static u8 seen[0x4000];        /* log-once bitmap (by 16-byte slot)       */
static u64 frames_done, last_stat;
static int in_raise;

static u64 g_skew_ns;      /* virtual time jumped forward while every thread was idle */
static u64 now_ns(void) {
#ifdef _WIN32
    static LARGE_INTEGER freq;
    LARGE_INTEGER n;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&n);
    return (u64)((double)n.QuadPart * 1e9 / (double)freq.QuadPart) + g_skew_ns;
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (u64)t.tv_sec * 1000000000ull + (u64)t.tv_nsec + g_skew_ns;
#endif
}

/* EE timers T0..T3 at 0x10000000 + 0x800*n: COUNT +0, MODE +0x10, COMP +0x20.
 * MODE: CLKS b0-1 (0=bus 147.456MHz, 1=/16, 2=/256, 3=HBLANK), ZRET b6? no: ZRET b6 is
 * "zero return" = bit 6, CUE b7, CMPE b8, OVFE b9, EQUF b10, OVFF b11. */
typedef struct { u32 count, mode, comp; u64 last_ns; } Timer;
static Timer tm[4];

static u32 timer_div(const Timer *t) { static const u32 d[4] = { 1, 16, 256, 1 }; return d[t->mode & 3]; }

static void timers_update(R5900Ctx *c, int raise) {
    u64 now = now_ns();
    for (int i = 0; i < 4; i++) {
        Timer *t = &tm[i];
        if (!(t->mode & 0x80)) { t->last_ns = now; continue; }                /* CUE: counting? */
        u64 ticks = (now - t->last_ns) * 147456ull / 1000000ull / timer_div(t);
        if (!ticks) continue;
        t->last_ns += ticks * timer_div(t) * 1000000ull / 147456ull;
        u32 old = t->count & 0xFFFF;
        u64 nw = old + ticks;
        if (t->comp != 0 || 1) {
            u64 dist = t->comp >= old ? (u64)(t->comp - old) : (u64)(t->comp + 0x10000u - old);
            if (dist == 0) dist = 0x10000;
            if (ticks >= dist) {                          /* reached COMP */
                t->mode |= 0x400;                         /* EQUF */
                if (t->mode & 0x40) nw = (ticks - dist) % (t->comp + 1u);   /* ZRET: restart at 0 */
                if ((t->mode & 0x100) && raise) {
                    intc_stat |= 1u << (9 + i);
                    if (intc_mask & (1u << (9 + i))) ee_kernel_raise_intc(c, 9 + i);
                }
            }
        }
        if (nw > 0xFFFF && !(t->mode & 0x40)) t->mode |= 0x800;                 /* OVFF */
        t->count = (u32)(nw & 0xFFFF);
    }
}

static void log_once(const char *what, u32 a, u64 v) {
    u32 slot = (a >> 4) & 0x3FFF;
    if (seen[slot]) return;
    seen[slot] = 1;
    fprintf(stderr, "hw %s %08x (first access, value %llx)\n", what, a, (unsigned long long)v);
}

/* Advance the virtual display: one VBLANK-start per frame. */
static void tick(R5900Ctx *c) {
    static u64 t0;
    static int busy;
    if (busy) return;
    busy = 1;
    { extern void ee_sif_run_pending(R5900Ctx *); ee_sif_run_pending(c); }
    /* libdbc port table: dbcman's IOP side DMAs a 16-entry word table to 0x4c8680 (1 = device connected).
     * Report port 0 as connected so the game proceeds to query it (RPC 0x80001303). */
    if (!getenv("EE_NO_DBC_PORT")) ee_wr32(c, 0x4c8680u, 1u);
    if (!t0) t0 = now_ns();
    u64 f = (now_ns() - t0) * 5994ull / 100ull / 1000000000ull;   /* frames elapsed */
    while (frames_done < f) {
        frames_done++;
        intc_stat |= 1u << 2;                      /* VBLANK start */
        gs_csr ^= 1ull << 13;                      /* FIELD toggles */
        gs_csr |= 1ull << 3;                       /* VSINT */
        if (!in_raise) {
            in_raise = 1;
            if (intc_mask & (1u << 2)) ee_kernel_raise_intc(c, 2);
            in_raise = 0;
        }
    }
    timers_update(c, 1);
    static int stats = -1;
    if (stats < 0) stats = getenv("EE_STATS") != 0;
    if (stats && frames_done && frames_done % 600 == 0 && frames_done != last_stat) {
        last_stat = frames_done;
        fprintf(stderr, "[%llu frames] ", (unsigned long long)frames_done);
        gs_print_stats();
        ee_dma_print_stats();
        ee_profile_dump();
    }
    {   /* EE_DUMP=f1,f2,...: save the game's global data (no assets) at those frames, for offline debugging.
         * EE_EXIT=<frame>: write the final reports and quit (unattended diagnostic runs). */
        static unsigned long long dumps[8]; static int ndump = -1, next;
        static unsigned long long exit_at = 0;
        if (ndump < 0) {
            ndump = 0;
            const char *e = getenv("EE_DUMP");
            while (e && *e && ndump < 8) { dumps[ndump++] = strtoull(e, (char **)&e, 10); if (*e == ',') e++; else break; }
            const char *x = getenv("EE_EXIT"); exit_at = x ? strtoull(x, 0, 10) : 0;
        }
        {   /* EE_GSLOG=frame: from that frame on log the first 400 draw calls and dump the textures they use */
            static int gl = -1; static unsigned long long glf; static int gld;
            if (gl < 0) { const char *e = getenv("EE_GSLOG"); gl = e ? 1 : 0; glf = e ? strtoull(e, 0, 10) : 0; }
            if (gl && !gld && frames_done >= glf) { gld = 1; gs_log_start(1500); }
        }
        {   /* EE_PNG=f1,f2,..: write the displayed frame as frame_<n>.png (software GS reference) */
            static int npng = -1, nextpng; static unsigned long long pngs[16];
            if (npng < 0) { npng = 0; const char *e = getenv("EE_PNG"); while (e && *e && npng < 16) { pngs[npng++] = strtoull(e, (char **)&e, 10); if (*e == ',') e++; else break; } }
            if (nextpng < npng && frames_done >= pngs[nextpng]) { char nm[64]; snprintf(nm, sizeof nm, "frame_%llu.png", pngs[nextpng]); gs_dump_png(nm); { char nv[64]; snprintf(nv, sizeof nv, "vram_%llu.png", pngs[nextpng]); gs_dump_vram_all(nv); gs_print_texuse(); } nextpng++; }
        }
        {   /* EE_POKE=frame:addr:value[,..]  (addr may be "ui+0x1c" = relative to the object at [0x501498]) -- experiments only */
            static int np = -1; static unsigned long long pf[8]; static char pa[8][24]; static u32 pv[8]; static int done[8];
            if (np < 0) {
                np = 0; const char *e = getenv("EE_POKE");
                while (e && *e && np < 8) {
                    char a[24]; unsigned long long fr; unsigned v;
                    if (sscanf(e, "%llu:%23[^:]:%i", &fr, a, &v) != 3) break;
                    pf[np] = fr; snprintf(pa[np], 24, "%s", a); pv[np] = v; np++;
                    e = strchr(e, ','); if (!e) break; e++;
                }
            }
            for (int i = 0; i < np; i++) if (!done[i] && frames_done >= pf[i]) {
                u32 ad = (u32)strtoul(pa[i][0] == 'u' ? pa[i] + 3 : pa[i], 0, 0);
                if (pa[i][0] == 'u') ad += ee_rd32(c, 0x501498);
                ee_wr32(c, ad, pv[i]); done[i] = 1;
                fprintf(stderr, "poke: [%08x] = %08x at frame %llu\n", ad, pv[i], frames_done);
            }
        }
        if (next < ndump && frames_done >= dumps[next]) {
            static const u32 rng[][2] = { {0x390000, 0x3a0000}, {0x3e0000, 0x400000}, {0x400000, 0x520000}, {0x520000, 0x1000000}, {0x1000000, 0x2000000} };
            char name[64]; snprintf(name, sizeof name, "mem_dump_%llu.bin", dumps[next]);
            FILE *f = fopen(name, "wb");
            if (f) {
                for (int i = 0; i < (getenv("EE_DUMP_ALL") ? 5 : 4); i++) {
                    u32 hdr[2] = { rng[i][0], rng[i][1] - rng[i][0] };
                    fwrite(hdr, 4, 2, f);
                    fwrite(c->ram + rng[i][0], 1, hdr[1], f);
                }
                {   /* print the task tree of the current mode (see func 0x1a0aa0 / 0x1432f0) */
                    #define RD(a) ee_rd32(c, (u32)(a))
                    u32 mode = RD(0x3fb008), list = RD(RD(0x3fb028) + 4 * mode);
                    fprintf(stderr, "TREE mode=%u list=%08x state=%u\n", mode, list, (unsigned)ee_rd8(c, 0x3b31f0));
                    for (u32 p = list; p && (s32)RD(p) > 0; p += 8) {
                        u32 root = RD(RD(p));
                        fprintf(stderr, " root %08x (via %08x)\n", root, RD(p));
                        int n = 0;
                        for (u32 ch = RD(root + 0xc); ch && n < 64; ch = RD(ch + 4), n++) {
                            fprintf(stderr, "  child %08x vt=%08x flags=%08x fn=%08x\n", ch, RD(ch), RD(ch + 0x10), RD(ch + 0x1c));
                            int m = 0;
                            for (u32 g = RD(ch + 0xc); g && m < 32; g = RD(g + 4), m++)
                                fprintf(stderr, "    grandchild %08x vt=%08x flags=%08x fn=%08x\n", g, RD(g), RD(g + 0x10), RD(g + 0x1c));
                        }
                    }
                    {   u32 o = RD(0x501498);
                        fprintf(stderr, "UIOBJ %08x:", o);
                        for (u32 i = 0; i < 0x98; i += 4) fprintf(stderr, " %08x", RD(o + i));
                        fprintf(stderr, "\n");
                    }
                    { fprintf(stderr, "SPAD:"); for (u32 o = 0; o < 0x60; o += 4) fprintf(stderr, " %02x=%08x", o, (unsigned)ee_rd32(c, 0x70000000u + o)); fprintf(stderr, "\n"); }
                    fprintf(stderr, "FLAGS 3fb084=%08x 3f3ec0=%08x 3f3ee0=%08x 3f3f20=%08x\n", RD(0x3fb084), RD(0x3f3ec0), RD(0x3f3ee0), RD(0x3f3f20));
                    fprintf(stderr, "BOOTVARS 3b3524=%02x 3b3518=%08x 3b352c=%08x 5014b0=%08x\n", (unsigned)ee_rd8(c, 0x3b3524), RD(0x3b3518), RD(0x3b352c), RD(0x5014b0));
                    {   /* request queue processed by the vsync callback 0x14da50 (list head [0x3f3bf4]) */
                        static const u32 heads[] = { 0x3f3bd4, 0x3f3be0, 0x3f3be8, 0x3f3bf4 };
                        for (unsigned h = 0; h < 4; h++) {
                            u32 hd = heads[h];
                            fprintf(stderr, "QLIST %08x: head=%08x tail=%08x\n", hd, RD(hd + 4), RD(hd + 8));
                            u32 nd = (h == 3) ? RD(hd) : RD(hd + 4);
                            for (int k = 0; nd && k < 6; k++) {
                                fprintf(stderr, "  node %08x:", nd);
                                for (u32 i = 0; i < 0x30; i += 4) fprintf(stderr, " %08x", RD(nd + i));
                                u32 rq = RD(nd + 8);
                                fprintf(stderr, "\n    req %08x:", rq);
                                for (u32 i = 0; i < 0x50; i += 4) fprintf(stderr, " %08x", RD(rq + i));
                                fprintf(stderr, "\n");
                                nd = RD(nd + 4);
                            }
                        }
                    }
                    #undef RD
                }
                fclose(f);
                fprintf(stderr, "dumped game globals to %s\n", name);
            }
            next++;
        }
        if (exit_at && frames_done >= exit_at) {
            fprintf(stderr, "[exit after %llu frames]\n", (unsigned long long)frames_done);
            gs_print_stats(); ee_dma_print_stats(); ee_profile_dump();
            {   static const u32 pr[] = { 0x00, 0x20, 0x40, 0x50, 0x60, 0x70, 0x80, 0x90, 0xa0, 0xe0, 0x1000 };
                fprintf(stderr, "gs priv regs:");
                for (unsigned i = 0; i < sizeof pr / 4; i++) { u64 v; memcpy(&v, gsreg + pr[i], 8); fprintf(stderr, " %x=%llx", pr[i], (unsigned long long)v); }
                fprintf(stderr, "\n");
            }
            fflush(stderr);
            exit(0);
        }
    }
    busy = 0;
}

void ee_hw_poll(R5900Ctx *c) { tick(c); }

void ee_hw_intc_enable(int cause, int on) {
    if (on) intc_mask |= 1u << cause; else intc_mask &= ~(1u << cause);
}

/* Every guest thread is blocked: jump virtual time to the next device event.
 * Returns 0 when nothing can ever wake anybody (caller reports a deadlock). */
int ee_hw_idle(R5900Ctx *c) {
    u64 now = now_ns(), best = ~0ull;
    u64 t0 = 1000000000ull * 100 / 5994;                     /* one frame in ns */
    u64 next_frame = ((now / t0) + 1) * t0;
    best = next_frame - now;
    for (int i = 0; i < 4; i++) {
        Timer *t = &tm[i];
        if (!(t->mode & 0x80) || !(t->mode & 0x100)) continue;
        u32 old = t->count & 0xFFFF;
        u64 dist = t->comp >= old ? (u64)(t->comp - old) : (u64)(t->comp + 0x10000u - old);
        if (!dist) dist = 0x10000;
        u64 ns = dist * timer_div(t) * 1000000ull / 147456ull + 1;
        if (ns < best) best = ns;
    }
    g_skew_ns += best;
    tick(c);
    return 1;
}

u32 ee_hw_read(R5900Ctx *c, u32 a, int size) {
    a &= 0x1FFFFFFFu;
    tick(c);
    if (ee_dma_handles(a)) return ee_dma_read(c, a);
    if (a == INTC_STAT) return intc_stat;
    if (a == INTC_MASK) return intc_mask;
    if (a == GS_CSR) return (u32)gs_csr;
    if (a == GS_CSR + 4) return (u32)(gs_csr >> 32);
    if (a < 0x10002000u && a >= 0x10000000u) {
        int n = (a >> 11) & 3;
        switch (a & 0x7FF) {
        case 0x00: timers_update(c, 0); return tm[n].count & 0xFFFF;
        case 0x10: return tm[n].mode;
        case 0x20: return tm[n].comp;
        }
    }
    if (a >= 0x10000000u && a < 0x10010000u) {
        log_once("read ", a, 0);
        u32 v = 0; memcpy(&v, regs + (a - 0x10000000u), size > 4 ? 4 : size); return v;
    }
    if (a >= 0x12000000u && a < 0x12002000u) {
        log_once("read ", a, 0);
        u32 v = 0; memcpy(&v, gsreg + (a - 0x12000000u), size > 4 ? 4 : size); return v;
    }
    log_once("read ", a, 0);
    return 0;
}

void ee_hw_write(R5900Ctx *c, u32 a, u64 v, int size) {
    a &= 0x1FFFFFFFu;
    if (a >= 0x10000000u && a < 0x10002000u) {
        int n = (a >> 11) & 3;
        timers_update(c, 0);
        switch (a & 0x7FF) {
        case 0x00: tm[n].count = (u32)v & 0xFFFF; tm[n].last_ns = now_ns(); return;
        case 0x10: tm[n].mode = (tm[n].mode & ~0xFFFu & 0xFFFu) | ((u32)v & 0x3FF) | (tm[n].mode & ~(u32)v & 0xC00u);
                   tm[n].last_ns = now_ns(); return;                /* EQUF/OVFF: write 1 clears */
        case 0x20: tm[n].comp = (u32)v & 0xFFFF; return;
        }
    }
    if (ee_dma_handles(a)) { ee_dma_write(c, a, (u32)v); return; }
    if (a == INTC_STAT) { intc_stat &= ~(u32)v; return; }                 /* write 1 = clear */
    if (a == INTC_MASK) { intc_mask ^= (u32)v; return; }                  /* write 1 = toggle */
    if (a == GS_CSR) { gs_csr &= ~(v & 0x1F); if (v & 0x100) gs_csr = 0; return; }   /* clear-on-write bits */
    if (a >= 0x10000000u && a < 0x10010000u) {
        log_once("write", a, v);
        memcpy(regs + (a - 0x10000000u), &v, size > 8 ? 8 : size);
        return;
    }
    if (a >= 0x12000000u && a < 0x12002000u) {
        log_once("write", a, v);
        memcpy(gsreg + (a - 0x12000000u), &v, size > 8 ? 8 : size);
        return;
    }
    log_once("write", a, v);
}
