/* Kernel tests: "guest functions" written in C against the real kernel.c. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "r5900.h"
#include "ee_kernel.h"

static u8 ram[EE_RAM_SIZE], spad[EE_SPAD_SIZE];
static int fails, checks;
#define CHECK(c, m) do { checks++; if (!(c)) { fails++; printf("FAIL: %s (line %d)\n", m, __LINE__); } } while (0)

u32 ee_hw_read(R5900Ctx *c, u32 a, int s) { (void)c; (void)a; (void)s; return 0; }
void ee_hw_write(R5900Ctx *c, u32 a, u64 v, int s) { (void)c; (void)a; (void)v; (void)s; }
void ee_break(R5900Ctx *c, u32 pc) { (void)c; (void)pc; exit(98); }
void ee_unimplemented(R5900Ctx *c, u32 w, u32 pc) { (void)c; fprintf(stderr, "unimpl %x %x\n", w, pc); exit(99); }

void ee_hw_poll(R5900Ctx *c) { (void)c; }
int ee_hw_idle(R5900Ctx *c) { (void)c; return 0; }
void ee_hw_intc_enable(int cause, int on) { (void)cause; (void)on; }

static s32 sc(R5900Ctx *c, int n, u32 a0, u32 a1, u32 a2, u32 a3, u32 a4) {
    c->r[3].sd[0] = n; c->r[4].ud[0] = a0; c->r[5].ud[0] = a1;
    c->r[6].ud[0] = a2; c->r[7].ud[0] = a3; c->r[8].ud[0] = a4;
    ee_syscall(c);
    return (s32)c->r[2].uw[0];
}

#define SEMA_DATA 0x10000
static int sema, sema_back, log_n;
static int order[16];
static int val;

static void worker(R5900Ctx *c) {            /* waits for main, computes, signals back */
    sc(c, 0x44, sema, 0, 0, 0, 0);
    val = 40 + 2;
    order[log_n++] = 2;
    sc(c, 0x42, sema_back, 0, 0, 0, 0);
}
static void hi_worker(R5900Ctx *c) { order[log_n++] = (int)c->r[4].uw[0]; }
static void sleeper(R5900Ctx *c) { sc(c, 0x32, 0, 0, 0, 0, 0); order[log_n++] = 7; }
static void nothing(R5900Ctx *c) { (void)c; }

const EEFuncEntry ee_func_table[] = {
    {0x1000, worker}, {0x1100, hi_worker}, {0x1200, sleeper}, {0x100220, nothing},
};
const u32 ee_func_count = 4;

static int mkthread(R5900Ctx *c, u32 fn, int prio, u32 stack) {
    u32 p = 0x11000;
    ee_wr32(c, p + 4, fn); ee_wr32(c, p + 8, stack); ee_wr32(c, p + 12, 0x4000);
    ee_wr32(c, p + 0x14, prio);
    return sc(c, 0x20, p, 0, 0, 0, 0);
}
static int mksema(R5900Ctx *c, int init, int max) {
    ee_wr32(c, SEMA_DATA + 4, max); ee_wr32(c, SEMA_DATA + 8, init);
    return sc(c, 0x40, SEMA_DATA, 0, 0, 0, 0);
}

int main(void) {
    R5900Ctx c;
    memset(&c, 0, sizeof c);
    c.ram = ram; c.spad = spad;
    ee_kernel_init(&c);

    /* startup syscalls */
    s32 sp = sc(&c, 0x3C, 0x300000, 0xFFFFFFFFu, 0x10000, 0, 0x100220);
    CHECK(sp == (s32)(EE_RAM_SIZE - 0x10000 + 0x10000 - 0x2A0), "SetupThread default stack");
    CHECK(c.r[28].uw[0] == 0x300000, "gp set");
    CHECK(sc(&c, 0x3D, 0x400000, 0xFFFFFFFFu, 0, 0, 0) == (s32)(EE_RAM_SIZE - 0x10000), "SetupHeap -1");
    CHECK(sc(&c, 0x7F, 0, 0, 0, 0, 0) == (s32)EE_RAM_SIZE, "GetMemorySize");
    CHECK(sc(&c, 0x2F, 0, 0, 0, 0, 0) == 1, "main thread id 1");

    /* semaphore ping-pong: main <-> worker, expected 42 */
    sema = mksema(&c, 0, 1); sema_back = mksema(&c, 0, 1);
    int t = mkthread(&c, 0x1000, 5, 0x200000);
    CHECK(t >= 2, "CreateThread");
    sc(&c, 0x22, t, 0, 0, 0, 0);             /* lower priority than main(1): does not preempt */
    CHECK(val == 0, "worker did not run yet");
    sc(&c, 0x42, sema, 0, 0, 0, 0);          /* signal: worker ready but main keeps CPU */
    CHECK(val == 0, "main keeps CPU (prio 1 < 5)");
    sc(&c, 0x44, sema_back, 0, 0, 0, 0);     /* block: worker runs, signals back */
    CHECK(val == 42, "ping-pong result 42");
    CHECK(ee_kernel_current_thread_id() == 1, "back on main");

    /* higher priority thread preempts on start; arg passed in a0 */
    log_n = 0;
    int h = mkthread(&c, 0x1100, 0, 0x210000);
    sc(&c, 0x22, h, 77, 0, 0, 0);
    CHECK(log_n == 1 && order[0] == 77, "high-prio ran immediately with arg");
    CHECK(sc(&c, 0x21, h, 0, 0, 0, 0) == 0, "DeleteThread of finished thread");

    /* sleep/wakeup */
    log_n = 0;
    int s = mkthread(&c, 0x1200, 0, 0x220000);
    sc(&c, 0x22, s, 0, 0, 0, 0);             /* runs, sleeps, back to main */
    CHECK(log_n == 0, "sleeper sleeping");
    sc(&c, 0x33, s, 0, 0, 0, 0);             /* wakeup: preempts main */
    CHECK(log_n == 1 && order[0] == 7, "sleeper woke");

    /* semaphore counts */
    int m = mksema(&c, 1, 2);
    CHECK(sc(&c, 0x45, m, 0, 0, 0, 0) == m, "poll ok");
    CHECK(sc(&c, 0x45, m, 0, 0, 0, 0) == -419, "poll zero");
    sc(&c, 0x42, m, 0, 0, 0, 0); sc(&c, 0x42, m, 0, 0, 0, 0);
    CHECK(sc(&c, 0x42, m, 0, 0, 0, 0) == -420, "overflow");
    sc(&c, 0x47, m, 0x12000, 0, 0, 0);
    CHECK(ee_rd32(&c, 0x12000) == 2, "refer count");
    CHECK(sc(&c, -0x43, m, 0, 0, 0, 0) == -420, "iSignalSema same as Signal");
    CHECK(sc(&c, 0x44, 99, 0, 0, 0, 0) == -407, "bad sema id");

    /* intc handler via raise */
    sc(&c, 0x73, 0x13000, 0x13004, 0, 0, 0);
    ee_kernel_raise_intc(&c, 2);
    CHECK(ee_rd32(&c, 0x13000) == 1, "vsync flag set");

    printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
