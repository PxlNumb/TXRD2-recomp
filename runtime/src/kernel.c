/* PS2 EE kernel HLE: threads, semaphores, heap and the syscall dispatcher.
 *
 * Execution model: every guest thread is a host fiber with its own R5900Ctx
 * (generated code keeps all guest registers in the context it was called with,
 * so a thread switch needs no register save/restore).  Scheduling is
 * cooperative and priority based (lower number = higher priority); switches
 * happen at syscalls that block, wake or exit a thread.
 *
 * Syscall numbers follow the PS2 BIOS.  A negative number in $v1 selects the
 * interrupt-safe "i" variant of syscall |n| (the game's own stubs confirm this
 * pairing, e.g. -0x26 / -0x2a / -0x2c next to their positive neighbours).
 *
 * ASSUMPTIONS to verify against PCSX2 (marked ASSUME): SetupThread's return value,
 * what Poll/WaitSema return on success, main thread priority.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ee_kernel.h"
#include "r5900.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <ucontext.h>
#endif

#define MAX_THREADS 128
#define MAX_SEMAS 128
#define MAX_INTC 32
#define FIBER_STACK (512 * 1024)

enum { T_FREE = 0, T_DORMANT, T_READY, T_RUNNING, T_WAIT_SEMA, T_SLEEP };

/* EE kernel error codes (negative) */
#define KE_ERROR (-1)
#define KE_ILLEGAL_CONTEXT (-4)
#define KE_UNKNOWN_THID (-406)
#define KE_UNKNOWN_SEMID (-407)
#define KE_SEMA_ZERO (-419)
#define KE_SEMA_OVF (-420)
#define KE_DORMANT (-413)
#define KE_NOT_DORMANT (-412)

/* ---- fibers --------------------------------------------------------------------- */
typedef struct {
#ifdef _WIN32
    void *h;
#else
    ucontext_t uc;
    void *stack;
#endif
    void (*fn)(void *);
    void *arg;
    int is_main;
} Fiber;

static Fiber *g_starting;

#ifdef _WIN32
static VOID CALLBACK fiber_tramp(PVOID p) {
    Fiber *f = (Fiber *)p;
    f->fn(f->arg);
}
static void fiber_init_main(Fiber *f) {
    f->h = ConvertThreadToFiber(0);
    f->is_main = 1;
}
static void fiber_create(Fiber *f, void (*fn)(void *), void *arg) {
    f->fn = fn;
    f->arg = arg;
    f->is_main = 0;
    f->h = CreateFiber(FIBER_STACK, fiber_tramp, f);
}
static void fiber_switch(Fiber *from, Fiber *to) {
    (void)from;
    SwitchToFiber(to->h);
}
static void fiber_destroy(Fiber *f) {
    if (f->h && !f->is_main) DeleteFiber(f->h);
    f->h = 0;
}
#else
static void fiber_tramp(void) {
    Fiber *f = g_starting;
    f->fn(f->arg);
}
static void fiber_init_main(Fiber *f) {
    memset(f, 0, sizeof *f);
    f->is_main = 1;
}
static void fiber_create(Fiber *f, void (*fn)(void *), void *arg) {
    memset(f, 0, sizeof *f);
    f->fn = fn;
    f->arg = arg;
    f->stack = malloc(FIBER_STACK);
    getcontext(&f->uc);
    f->uc.uc_stack.ss_sp = f->stack;
    f->uc.uc_stack.ss_size = FIBER_STACK;
    f->uc.uc_link = 0;
    makecontext(&f->uc, fiber_tramp, 0);
}
static void fiber_switch(Fiber *from, Fiber *to) {
    g_starting = to;           /* used only the first time `to` runs */
    swapcontext(&from->uc, &to->uc);
}
static void fiber_destroy(Fiber *f) {
    free(f->stack);
    f->stack = 0;
}
#endif

/* ---- kernel objects --------------------------------------------------------------- */
typedef struct {
    int state;
    int prio, init_prio;
    u32 entry, stack, stack_size, gp, arg, attr, option;
    int wakeup_count;
    int wait_sema;
    u32 wait_ra;             /* guest return address of the blocking call (diagnostics) */
    int suspended;
    u64 seq;                 /* FIFO order among equal priorities */
    R5900Ctx *ctx;
    R5900Ctx own;
    Fiber fiber;
    int has_fiber;
} Thread;

typedef struct {
    int used;
    int count, max_count, init_count, attr;
    u32 option;
} Sema;

typedef struct {
    int used, cause;
    u32 handler, arg;
} IntcHandler;

static Thread th[MAX_THREADS];
static Sema sem[MAX_SEMAS];
static IntcHandler intc[MAX_INTC];
static int cur = 1;
static u64 g_seq;
static u32 g_root_func;
static u32 g_heap_end;
static u32 g_vsync_flag[2];
static R5900Ctx *g_main_ctx;
static int g_int_depth;
static int g_unknown_logged[256];

#define TID_OK(i) ((i) >= 1 && (i) < MAX_THREADS && th[i].state != T_FREE)
#define SID_OK(i) ((i) >= 1 && (i) < MAX_SEMAS && sem[i].used)

int ee_kernel_current_thread_id(void) { return cur; }
u32 ee_kernel_heap_end(void) { return g_heap_end; }

void ee_kernel_deadlock(void) {
    fprintf(stderr, "kernel: deadlock (thread %d blocked, no runnable thread)\n", cur);
    for (int i = 1; i < MAX_THREADS; i++) {
        if (th[i].state == T_FREE) continue;
        static const char *nm[] = { "free", "dormant", "ready", "running", "wait-sema", "sleep" };
        fprintf(stderr, "  thread %d: %s%s entry=%08x prio=%d%s", i, nm[th[i].state], th[i].suspended ? "+suspended" : "",
                th[i].entry, th[i].prio, th[i].state == T_WAIT_SEMA ? " sema=" : "");
        if (th[i].state == T_WAIT_SEMA) fprintf(stderr, "%d", th[i].wait_sema);
        fprintf(stderr, "\n");
    }
    exit(3);
}

void ee_kernel_unknown_syscall(R5900Ctx *c, int call, int from_int) {
    (void)c;
    if (call >= 0 && call < 256 && !g_unknown_logged[call]) {
        g_unknown_logged[call] = 1;
        fprintf(stderr, "kernel: unimplemented syscall 0x%02x%s\n", call, from_int ? " (i-variant)" : "");
    }
}

/* ---- scheduler ------------------------------------------------------------------------- */
static int pick_best(void) {
    int best = 0;
    for (int i = 1; i < MAX_THREADS; i++) {
        if (th[i].state != T_READY && th[i].state != T_RUNNING) continue;
        if (th[i].suspended) continue;
        if (!best || th[i].prio < th[best].prio ||
            (th[i].prio == th[best].prio && th[i].seq < th[best].seq && th[best].state != T_RUNNING))
            best = i;
    }
    return best;
}

static void thread_main(void *p);

static void switch_to(int next) {
    if (next == cur) return;
    int prev = cur;
    cur = next;
    if (th[prev].state == T_RUNNING) th[prev].state = T_READY;
    th[next].state = T_RUNNING;
    if (!th[next].has_fiber) {      /* first run of a started thread */
        fiber_create(&th[next].fiber, thread_main, &th[next]);
        th[next].has_fiber = 1;
    }
    fiber_switch(&th[prev].fiber, &th[next].fiber);
}

/* Re-evaluate who should run. The current thread keeps the CPU unless a strictly
 * higher-priority thread is ready (or it is no longer runnable). */
static void reschedule(void) {
    int best = pick_best();
    for (unsigned spins = 0; !best; spins++) {       /* nobody can run: let devices make progress */
        if (spins > 200000 || !ee_hw_idle(th[cur].ctx)) ee_kernel_deadlock();
        best = pick_best();
    }
    if (th[cur].state == T_RUNNING && !th[cur].suspended && th[best].prio >= th[cur].prio) return;
    switch_to(best);
}

static void make_ready(int id) {
    th[id].state = T_READY;
    th[id].seq = ++g_seq;
}

static void thread_cleanup_dormant(int id) {
    th[id].state = T_DORMANT;
    th[id].wakeup_count = 0;
    th[id].suspended = 0;
}

static void thread_main(void *p) {
    Thread *t = (Thread *)p;
    ee_call(t->ctx, t->entry);
    /* entry function returned: same as ExitThread */
    int id = (int)(t - th);
    thread_cleanup_dormant(id);
    reschedule();
    ee_kernel_deadlock();            /* must not come back */
}

/* ---- init ----------------------------------------------------------------------------------- */
void ee_kernel_init(R5900Ctx *main_ctx) {
    { extern void ee_watch_init(void); ee_watch_init(); }
    memset(th, 0, sizeof th);
    memset(sem, 0, sizeof sem);
    memset(intc, 0, sizeof intc);
    g_main_ctx = main_ctx;
    cur = 1;
    th[1].state = T_RUNNING;
    th[1].prio = th[1].init_prio = 1;   /* ASSUME: main thread runs at priority 1 */
    th[1].ctx = main_ctx;
    fiber_init_main(&th[1].fiber);
    th[1].has_fiber = 1;
    g_heap_end = EE_RAM_SIZE;
}

/* ---- semaphores ---------------------------------------------------------------------------------- */
static int sema_wake_one(int sid) {
    int best = 0;
    for (int i = 1; i < MAX_THREADS; i++) {
        if (th[i].state == T_WAIT_SEMA && th[i].wait_sema == sid &&
            (!best || th[i].prio < th[best].prio || (th[i].prio == th[best].prio && th[i].seq < th[best].seq)))
            best = i;
    }
    if (best) {
        th[best].wait_sema = 0;
        make_ready(best);
    }
    return best;
}

static int sema_waiters(int sid) {
    int n = 0;
    for (int i = 1; i < MAX_THREADS; i++)
        if (th[i].state == T_WAIT_SEMA && th[i].wait_sema == sid) n++;
    return n;
}

/* SIF registers: 0x80000000|n are software regs (shared with the IOP), others hardware regs.
 * SMFLAG (4) reports "IOP booted and SIF/CMD initialised" so the SDK's init handshake finishes. */
static u32 g_sif_dma_id;
static u32 g_sif_sreg[32];
static u32 g_sif_reg[8] = { [4] = 0x10000u | 0x20000u | 0x40000u };
static void sif_reg_set(u32 r, u32 v) {
    if (r & 0x80000000u) g_sif_sreg[r & 31] = v;
    else if (r < 8) g_sif_reg[r] = v;
}
static u32 sif_reg_get(u32 r) {
    if (r & 0x80000000u) return g_sif_sreg[r & 31];
    return r < 8 ? g_sif_reg[r] : 0;
}

/* ---- the syscall dispatcher ------------------------------------------------------------------------ */
static int thread_of(R5900Ctx *c) {
    for (int i = 1; i < MAX_THREADS; i++)
        if (th[i].state != T_FREE && th[i].ctx == c) return i;
    return cur;
}

int g_ee_budget = 4096;
static struct { u32 fn; u32 n; } g_prof[512];
static unsigned g_raised[16], g_delivered[16], g_dropped[16];
extern u32 g_sys_count[256];
u32 g_ee_calls[16384];
static void dump_calls(void) {
    FILE *f = fopen("calls.txt", "w");
    if (!f) return;
    for (u32 i = 0; i < ee_func_count && i < 16384; i++)
        if (g_ee_calls[i]) fprintf(f, "%08x %u\n", ee_func_table[i].addr, g_ee_calls[i]);
    fclose(f);
}
void ee_profile_dump(void) {
    dump_calls();
    fprintf(stderr, "  syscalls:");
    for (int i = 0; i < 256; i++) if (g_sys_count[i]) fprintf(stderr, " %02x:%u", i, g_sys_count[i]);
    fprintf(stderr, "\n");
    if (th[1].ctx)
        fprintf(stderr, "  vsync: counter=%u target=%u wake-thread-var=%u\n", ee_rd32(th[1].ctx, 0x3f3f20u), ee_rd32(th[1].ctx, 0x3f3ee0u),
                ee_rd32(th[1].ctx, 0x3f3f68u));
    for (int k = 0; k < 16; k++)
        if (g_raised[k]) fprintf(stderr, "  intc cause %d: raised %u, delivered %u, dropped(busy) %u\n", k, g_raised[k], g_delivered[k], g_dropped[k]);
    for (int i = 1; i < MAX_INTC; i++)
        if (intc[i].used) fprintf(stderr, "  intc handler id=%d cause=%d fn=%08x\n", i, intc[i].cause, intc[i].handler);
    static const char *nm[] = { "free", "dormant", "ready", "running", "wait-sema", "sleep" };
    for (int i = 1; i < MAX_THREADS; i++) {
        if (th[i].state == T_FREE) continue;
        fprintf(stderr, "  thread %d%s: %s%s entry=%08x prio=%d wakeups=%d", i, i == cur ? "(current)" : "", nm[th[i].state],
                th[i].suspended ? "+SUSPENDED" : "", th[i].entry, th[i].prio, th[i].wakeup_count);
        if (th[i].state == T_WAIT_SEMA) fprintf(stderr, " sema=%d(count %d)", th[i].wait_sema, sem[th[i].wait_sema].count);
        if (th[i].state == T_WAIT_SEMA || th[i].state == T_SLEEP) fprintf(stderr, " blocked-at-ra=%08x", th[i].wait_ra);
        fprintf(stderr, "\n");
    }
    int idx[8] = {0}, cnt = 0;
    for (int k = 0; k < 8; k++) {
        int b = -1;
        for (int i = 0; i < 512; i++) {
            int used = 0;
            for (int j = 0; j < cnt; j++) if (idx[j] == i) used = 1;
            if (!used && g_prof[i].n && (b < 0 || g_prof[i].n > g_prof[b].n)) b = i;
        }
        if (b < 0) break;
        idx[cnt++] = b;
        fprintf(stderr, "  hot loop in func_%08x: %u samples\n", g_prof[b].fn, g_prof[b].n);
    }
    memset(g_prof, 0, sizeof g_prof);
}

void ee_preempt(R5900Ctx *c, u32 fn) {
    g_ee_budget = 4096;
    for (u32 h = (fn >> 2) & 511, k = 0; k < 512; k++, h = (h + 1) & 511)
        if (g_prof[h].fn == fn || !g_prof[h].n) { g_prof[h].fn = fn; g_prof[h].n++; break; }
    {   static int w = -1, n; if (w < 0) w = getenv("EE_WATCH") != 0;
        if (w && (++n % 50) == 0) { u32 t = ee_rd32(c, 0x3fb070u);
            fprintf(stderr, "watch: vsync cnt [3f3f20]=%u target [3f3ee0]=%u; ", ee_rd32(c, 0x3f3f20u), ee_rd32(c, 0x3f3ee0u));
            fprintf(stderr, "watch: [3fb070]=%08x [3fb060]=%08x first=%08x %08x %08x %08x\n", t, ee_rd32(c, 0x3fb060u),
                    t ? ee_rd32(c, t) : 0, t ? ee_rd32(c, t + 4) : 0, t ? ee_rd32(c, t + 8) : 0, t ? ee_rd32(c, t + 12) : 0); } }
    ee_hw_poll(c);
    if (g_int_depth == 0) reschedule();
}

u32 g_sys_count[256];
void ee_syscall(R5900Ctx *c) {
    s32 n = (s32)c->r[3].uw[0];
    int from_int = n < 0;
    int call = from_int ? -n : n;
    u32 a0 = c->r[4].uw[0], a1 = c->r[5].uw[0], a2 = c->r[6].uw[0], a3 = c->r[7].uw[0], a4 = c->r[8].uw[0];
    s32 ret = 0;
    int self = thread_of(c);
    ee_hw_poll(c);
    if (call >= 0 && call < 256) g_sys_count[call]++;
    static int trace = -1, traced;
    if (trace < 0) trace = getenv("EE_TRACE_SYSCALLS") != 0;
    if (trace && traced++ < 200000)
        fprintf(stderr, "syscall %s%02x a0=%08x a1=%08x a2=%08x a3=%08x ra=%08x\n", from_int ? "i" : "", call, a0, a1, a2, a3,
                c->r[31].uw[0]);

    switch (call) {
    /* ---- startup ------------------------------------------------------------------------------ */
    case 0x3C: { /* SetupThread(gp, stack, stack_size, args, root_func) */
        u32 stack = a1, size = a2;
        if (stack == 0xFFFFFFFFu) stack = EE_RAM_SIZE - size;       /* default: top of RAM */
        th[1].gp = a0;
        th[1].stack = stack;
        th[1].stack_size = size;
        g_root_func = a4;
        c->r[28].ud[0] = (u64)(s64)(s32)a0;                          /* $gp */
        ret = (s32)(stack + size - 0x2A0);                           /* ASSUME: kernel reserves 0x2A0 */
        break;
    }
    case 0x3D: /* SetupHeap(heap_start, size) */
        g_heap_end = a1 == 0xFFFFFFFFu ? th[1].stack : a0 + a1;      /* -1: up to the main stack */
        ret = (s32)g_heap_end;
        break;
    case 0x3E: /* EndOfHeap */
        ret = (s32)g_heap_end;
        break;
    /* ---- threads --------------------------------------------------------------------------------- */
    case 0x20: { /* CreateThread(ThreadParam*) */
        int id = 0;
        for (int i = 2; i < MAX_THREADS; i++)
            if (th[i].state == T_FREE) { id = i; break; }
        if (!id) { ret = KE_ERROR; break; }
        memset(&th[id], 0, sizeof th[id]);
        th[id].entry = ee_rd32(c, a0 + 0x04);
        th[id].stack = ee_rd32(c, a0 + 0x08);
        th[id].stack_size = (int)ee_rd32(c, a0 + 0x0C);
        th[id].gp = ee_rd32(c, a0 + 0x10);
        th[id].init_prio = th[id].prio = (int)ee_rd32(c, a0 + 0x14);
        th[id].attr = ee_rd32(c, a0 + 0x1C);
        th[id].option = ee_rd32(c, a0 + 0x20);
        th[id].state = T_DORMANT;
        ret = id;
        break;
    }
    case 0x21: /* DeleteThread */
        if (!TID_OK((int)a0)) { ret = KE_UNKNOWN_THID; break; }
        if (th[a0].state != T_DORMANT) { ret = KE_NOT_DORMANT; break; }
        if (th[a0].has_fiber) fiber_destroy(&th[a0].fiber);
        memset(&th[a0], 0, sizeof th[a0]);
        break;
    case 0x22: { /* StartThread(id, arg) */
        int id = (int)a0;
        if (!TID_OK(id)) { ret = KE_UNKNOWN_THID; break; }
        if (th[id].state != T_DORMANT) { ret = KE_NOT_DORMANT; break; }
        if (th[id].has_fiber) { fiber_destroy(&th[id].fiber); th[id].has_fiber = 0; }
        th[id].ctx = &th[id].own;
        memset(th[id].ctx, 0, sizeof *th[id].ctx);
        th[id].ctx->ram = c->ram;
        th[id].ctx->spad = c->spad;
        th[id].ctx->user = c->user;
        th[id].ctx->r[4].ud[0] = (u64)(s64)(s32)a1;                    /* a0 = arg */
        th[id].ctx->r[28].ud[0] = (u64)(s64)(s32)th[id].gp;            /* gp */
        th[id].ctx->r[29].ud[0] = th[id].stack + th[id].stack_size - 0x10; /* sp */
        th[id].ctx->r[31].ud[0] = g_root_func;                         /* ra = ExitThread stub */
        th[id].arg = a1;
        make_ready(id);
        reschedule();
        ret = 0;
        break;
    }
    case 0x23: /* ExitThread */
    case 0x24: /* ExitDeleteThread */
        thread_cleanup_dormant(self);
        if (call == 0x24) { th[self].state = T_DORMANT; }
        reschedule();
        ee_kernel_deadlock();
        break;
    case 0x25:
    case 0x26: { /* TerminateThread / iTerminateThread */
        int id = (int)a0;
        if (!TID_OK(id)) { ret = KE_UNKNOWN_THID; break; }
        if (th[id].state == T_DORMANT) { ret = KE_DORMANT; break; }
        if (id == self) { ret = KE_ILLEGAL_CONTEXT; break; }
        if (th[id].has_fiber) { fiber_destroy(&th[id].fiber); th[id].has_fiber = 0; }
        thread_cleanup_dormant(id);
        break;
    }
    case 0x29:
    case 0x2A: { /* ChangeThreadPriority(id, prio) */
        int id = a0 ? (int)a0 : self;
        if (!TID_OK(id)) { ret = KE_UNKNOWN_THID; break; }
        ret = th[id].prio;
        th[id].prio = (int)a1;
        if (!from_int && call == 0x29) reschedule();
        break;
    }
    case 0x2B:
    case 0x2C: { /* RotateThreadReadyQueue(prio): move running/ready threads of that priority to the back */
        int prio = (int)a0;
        for (int i = 1; i < MAX_THREADS; i++)
            if ((th[i].state == T_READY || th[i].state == T_RUNNING) && th[i].prio == prio) th[i].seq = ++g_seq;
        if (call == 0x2B) {
            if (th[self].state == T_RUNNING) make_ready(self);
            reschedule();
            if (th[cur].state != T_RUNNING) th[cur].state = T_RUNNING;
        }
        break;
    }
    case 0x2F: /* GetThreadId */
        /* In an interrupt this is the *interrupted* thread.  While every thread is blocked the real kernel
         * is idling (in its own idle thread), so no guest thread is "current": report a non-thread id. */
        ret = (from_int && th[self].state != T_RUNNING) ? 0xFF : self;
        break;
    case 0x30:
    case 0x31: { /* ReferThreadStatus(id, ThreadParam*) - minimal */
        int id = a0 ? (int)a0 : self;
        if (!TID_OK(id)) { ret = KE_UNKNOWN_THID; break; }
        if (a1) {
            static const int kst[] = { 0, 16, 2, 1, 4, 4 };       /* PS2 THS_*: DORMANT 0x10, READY 2, RUN 1, WAIT 4 */
            int st = kst[th[id].state];
            if (th[id].suspended) st = st == 4 ? 12 : 8;
            ee_wr32(c, a1 + 0x00, (u32)st);
            ee_wr32(c, a1 + 0x04, th[id].entry);
            ee_wr32(c, a1 + 0x08, th[id].stack);
            ee_wr32(c, a1 + 0x0C, (u32)th[id].stack_size);
            ee_wr32(c, a1 + 0x10, th[id].gp);
            ee_wr32(c, a1 + 0x14, (u32)th[id].init_prio);
            ee_wr32(c, a1 + 0x18, (u32)th[id].prio);
            ee_wr32(c, a1 + 0x1C, th[id].attr);
            ee_wr32(c, a1 + 0x20, th[id].option);
            ee_wr32(c, a1 + 0x24, th[id].state == T_WAIT_SEMA ? 3u : th[id].state == T_SLEEP ? 1u : 0u);
            ee_wr32(c, a1 + 0x28, th[id].state == T_WAIT_SEMA ? (u32)th[id].wait_sema : 0u);
            ee_wr32(c, a1 + 0x2C, (u32)th[id].wakeup_count);
        }
        break;
    }
    case 0x32: /* SleepThread */
        if (th[self].wakeup_count > 0) {
            th[self].wakeup_count--;
        } else {
            th[self].wait_ra = c->r[31].uw[0];
            th[self].state = T_SLEEP;
            reschedule();
        }
        break;
    case 0x33:
    case 0x34: { /* WakeupThread / iWakeupThread */
        int id = (int)a0;
        if (!TID_OK(id)) { ret = KE_UNKNOWN_THID; break; }
        if (th[id].state == T_SLEEP) {
            make_ready(id);
            if (call == 0x33) reschedule();
        } else if (th[id].state != T_DORMANT) {
            th[id].wakeup_count++;
        } else {
            ret = KE_DORMANT;
        }
        break;
    }
    case 0x35:
    case 0x36: { /* CancelWakeupThread */
        int id = a0 ? (int)a0 : self;
        if (!TID_OK(id)) { ret = KE_UNKNOWN_THID; break; }
        ret = th[id].wakeup_count;
        th[id].wakeup_count = 0;
        break;
    }
    case 0x37:
    case 0x38: /* SuspendThread */
        if (!TID_OK((int)a0)) { ret = KE_UNKNOWN_THID; break; }
        th[a0].suspended = 1;
        if (!from_int && (int)a0 == self) reschedule();
        break;
    case 0x39:
    case 0x3A: /* ResumeThread */
        if (!TID_OK((int)a0)) { ret = KE_UNKNOWN_THID; break; }
        th[a0].suspended = 0;
        if (!from_int) reschedule();
        break;
    /* ---- semaphores --------------------------------------------------------------------------------- */
    case 0x40: { /* CreateSema(SemaParam*): count, max_count, init_count, wait_threads, attr, option */
        int id = 0;
        for (int i = 1; i < MAX_SEMAS; i++)
            if (!sem[i].used) { id = i; break; }
        if (!id) { ret = KE_ERROR; break; }
        sem[id].used = 1;
        if (trace > 0) fprintf(stderr, "  CreateSema -> %d params %d %d %d %d\n", id, (int)ee_rd32(c, a0), (int)ee_rd32(c, a0 + 4), (int)ee_rd32(c, a0 + 8), (int)ee_rd32(c, a0 + 12));
        sem[id].max_count = (int)ee_rd32(c, a0 + 0x04);
        sem[id].init_count = (int)ee_rd32(c, a0 + 0x08);
        sem[id].count = sem[id].init_count;
        sem[id].attr = (int)ee_rd32(c, a0 + 0x10);
        sem[id].option = ee_rd32(c, a0 + 0x14);
        ret = id;
        break;
    }
    case 0x41: /* DeleteSema */
        if (!SID_OK((int)a0)) { ret = KE_UNKNOWN_SEMID; break; }
        while (sema_wake_one((int)a0)) {}
        sem[a0].used = 0;
        ret = (s32)a0;
        reschedule();
        break;
    case 0x42:
    case 0x43: { /* SignalSema / iSignalSema */
        int id = (int)a0;
        if (!SID_OK(id)) { ret = KE_UNKNOWN_SEMID; break; }
        if (sema_wake_one(id)) {
            /* count handed straight to the waiter */
        } else if (sem[id].count >= sem[id].max_count) {
            ret = KE_SEMA_OVF;
            break;
        } else {
            sem[id].count++;
        }
        ret = id;
        if (call == 0x42) reschedule();
        break;
    }
    case 0x44: { /* WaitSema */
        int id = (int)a0;
        if (!SID_OK(id)) { ret = KE_UNKNOWN_SEMID; break; }
        if (sem[id].count > 0) {
            sem[id].count--;
        } else {
            th[self].state = T_WAIT_SEMA;
            th[self].wait_sema = id;
            th[self].wait_ra = c->r[31].uw[0];
            th[self].seq = ++g_seq;
            reschedule();
        }
        ret = id;                                                   /* ASSUME: returns the sema id */
        break;
    }
    case 0x45:
    case 0x46: { /* PollSema / iPollSema */
        int id = (int)a0;
        if (!SID_OK(id)) { ret = KE_UNKNOWN_SEMID; break; }
        if (sem[id].count > 0) { sem[id].count--; ret = id; }       /* ASSUME: returns the sema id */
        else ret = KE_SEMA_ZERO;
        break;
    }
    case 0x47:
    case 0x48: { /* ReferSemaStatus(id, SemaParam*) */
        int id = (int)a0;
        if (!SID_OK(id)) { ret = KE_UNKNOWN_SEMID; break; }
        if (a1) {
            ee_wr32(c, a1 + 0x00, (u32)sem[id].count);
            ee_wr32(c, a1 + 0x04, (u32)sem[id].max_count);
            ee_wr32(c, a1 + 0x08, (u32)sem[id].init_count);
            ee_wr32(c, a1 + 0x0C, (u32)sema_waiters(id));
        }
        ret = id;
        break;
    }
    /* ---- interrupts, cache, misc ----------------------------------------------------------------------- */
    case 0x10: { /* AddIntcHandler(cause, handler, next, arg) */
        int id = 0;
        for (int i = 1; i < MAX_INTC; i++)
            if (!intc[i].used) { id = i; break; }
        if (!id) { ret = KE_ERROR; break; }
        intc[id].used = 1;
        intc[id].cause = (int)a0;
        intc[id].handler = a1;
        intc[id].arg = a3;
        ret = id;
        break;
    }
    case 0x11: /* RemoveIntcHandler(cause, id) */
        if (a1 < MAX_INTC) intc[a1].used = 0;
        break;
    case 0x14: case 0x15: /* EnableIntc / DisableIntc */
        ee_hw_intc_enable((int)a0, call == 0x14);
        ret = 1;
        break;
    case 0x16: case 0x17: /* Enable/DisableDmac */
        ret = 1;
        break;
    case 0x12: { /* AddDmacHandler(channel, handler, next, arg): stored beside INTC handlers */
        int id = 0;
        for (int i = 1; i < MAX_INTC; i++)
            if (!intc[i].used) { id = i; break; }
        if (!id) { ret = KE_ERROR; break; }
        intc[id].used = 1;
        intc[id].cause = 0x100 + (int)a0;
        intc[id].handler = a1;
        intc[id].arg = a3;
        ret = id;
        break;
    }
    case 0x13: /* RemoveDmacHandler(channel, id) */
        if (a1 < MAX_INTC) intc[a1].used = 0;
        break;
    case 0x5A: /* QueryBootMode */
    case 0x5B: /* GetThreadTLS */
        ret = 0;
        break;
    case 0x74: /* SetSyscall(num, addr): user overrides of kernel syscalls - recorded only */
        ret = 0;
        break;
    /* ---- SIF (the IOP link is simulated: see docs/NOTES.md) ----------------------------------- */
    case 0x76: /* SifDmaStat(id): -1 = finished */
        ret = -1;
        break;
    case 0x77: /* SifSetDma(list, count): transfer "completes" instantly; returns a non-zero id */
        ret = ++g_sif_dma_id;
        break;
    case 0x78: /* SifSetDChain */
        break;
    case 0x79: /* SifSetReg(reg, val) */
        sif_reg_set(a0, a1);
        ret = 0;
        break;
    case 0x7A: /* SifGetReg(reg) */
        ret = (s32)sif_reg_get(a0);
        break;
    case 0x64: case 0x68: /* FlushCache, SyncDCache */
        break;
    case 0x73: /* SetVSyncFlag(flag1*, flag2*) */
        g_vsync_flag[0] = a0;
        g_vsync_flag[1] = a1;
        break;
    case 0x7C: /* Deci2Call: debugger link, absent */
        ret = 0;
        break;
    case 0x7F: /* GetMemorySize */
        ret = (s32)EE_RAM_SIZE;
        break;
    default:
        ee_kernel_unknown_syscall(c, call, from_int);
        ret = 0;
        break;
    }
    c->r[2].sd[0] = (s64)ret;
}

/* ---- host-driven interrupts --------------------------------------------------------------------------- */
void ee_kernel_raise_intc(R5900Ctx *c, int cause) {
    if (cause >= 0 && cause < 16) g_raised[cause]++;
    if (cause == 2 && g_vsync_flag[0]) {
        ee_wr32(c, g_vsync_flag[0], 1);
        if (g_vsync_flag[1]) ee_wr32(c, g_vsync_flag[1], 1);
    }
    if (g_int_depth) { if (cause >= 0 && cause < 16) g_dropped[cause]++; return; }
    g_int_depth++;
    for (int i = 1; i < MAX_INTC; i++) {
        if (!intc[i].used || intc[i].cause != cause) continue;
        if (cause >= 0 && cause < 16) g_delivered[cause]++;
        R5900Ctx ic = *c;                                  /* handlers get their own registers */
        ic.r[4].ud[0] = (u64)cause;
        ic.r[5].ud[0] = 0;
        ic.r[28].ud[0] = th[1].gp;
        ic.r[29].ud[0] = 0x01FF0000u;                      /* interrupt stack */
        ee_call(&ic, intc[i].handler);
    }
    g_int_depth--;
}

/* debug write watch: EE_WATCHW=lo[-hi]  (hex ok). Prints guest ra/function of each write. */
u32 g_ee_watch[4];
void ee_watch_hit(R5900Ctx *c, u32 a, u64 v, int size) {
    static int n;
    if (n++ > 400) return;
    fprintf(stderr, "watchw: [%08x] <= %llx (size %d) ra=%08x sp=%08x\n", a, (unsigned long long)v, size, c->r[31].uw[0], c->r[29].uw[0]);
}
void ee_watch_init(void) {
    const char *e = getenv("EE_WATCHW");
    if (!e) return;
    char *end; u32 lo = (u32)strtoul(e, &end, 16), hi = lo;
    if (*end == '-') hi = (u32)strtoul(end + 1, 0, 16);
    g_ee_watch[1] = lo & ~3u; g_ee_watch[2] = hi; g_ee_watch[0] = 1;
}
