/* EE hardware register simulation: INTC, timers (storage only), DMAC (storage only),
 * GS privileged registers.  Time source: host monotonic clock, 59.94 Hz frames.
 *
 * Anything not understood is stored/returned as plain memory and logged once, so the
 * log shows what the game touches (see docs/NOTES.md).
 */
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "ee_kernel.h"
#include "r5900.h"

#define INTC_STAT 0x1000F000u
#define INTC_MASK 0x1000F010u
#define GS_CSR    0x12001000u

static u32 intc_stat, intc_mask;
static u64 gs_csr;
static u8 regs[0x10000];       /* 0x10000000..0x1000FFFF backing store   */
static u8 gsreg[0x2000];       /* 0x12000000..0x12001FFF                  */
static u8 seen[0x4000];        /* log-once bitmap (by 16-byte slot)       */
static u64 frames_done;
static int in_raise;

static u64 now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (u64)t.tv_sec * 1000000000ull + (u64)t.tv_nsec;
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
    if (!t0) t0 = now_ns();
    u64 f = (now_ns() - t0) * 5994ull / 100ull / 1000000000ull;   /* frames elapsed */
    while (frames_done < f) {
        frames_done++;
        intc_stat |= 1u << 2;                      /* VBLANK start */
        gs_csr ^= 1ull << 13;                      /* FIELD toggles */
        gs_csr |= 1ull << 3;                       /* VSINT */
        if (!in_raise) {
            in_raise = 1;
            ee_kernel_raise_intc(c, 2);
            in_raise = 0;
        }
    }
}

u32 ee_hw_read(R5900Ctx *c, u32 a, int size) {
    a &= 0x1FFFFFFFu;
    tick(c);
    if (a == INTC_STAT) return intc_stat;
    if (a == INTC_MASK) return intc_mask;
    if (a == GS_CSR) return (u32)gs_csr;
    if (a == GS_CSR + 4) return (u32)(gs_csr >> 32);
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
    (void)c;
    a &= 0x1FFFFFFFu;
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
