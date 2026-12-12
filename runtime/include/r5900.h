/* R5900 (PS2 Emotion Engine) execution context used by recompiled code.
 *
 * Generated code only touches this header.  All guest memory accesses go
 * through the ee_rdNN / ee_wrNN inline helpers so the hardware register window
 * (DMA, GIF, VIF, ...) and the scratchpad can be intercepted by the runtime.
 *
 * Known approximations (documented, to be revisited per game):
 *   - FPU uses IEEE single precision; the real EE FPU has no NaN/Inf and
 *     rounds towards zero.
 *   - add/sub/addi do not trap on overflow.
 */
#ifndef R5900_H
#define R5900_H

#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t s8;
typedef int16_t s16;
typedef int32_t s32;
typedef int64_t s64;

typedef union {
    u64 ud[2];
    s64 sd[2];
    u32 uw[4];
    s32 sw[4];
    u16 uh[8];
    s16 sh[8];
    u8 ub[16];
    s8 sb[16];
    float f[4];
} Reg128;

typedef union {
    float f;
    u32 u;
    s32 s;
} FReg;

#define EE_RAM_SIZE 0x02000000u /* 32 MB */
#define EE_SPAD_SIZE 0x4000u    /* 16 KB scratchpad at 0x70000000 */
#define FCR31_C (1u << 23)

typedef struct R5900Ctx {
    Reg128 r[32];
    u64 hi, lo, hi1, lo1;
    u32 sa;
    FReg fpr[32];
    float facc;
    u32 fcr31;
    /* VU0 macro-mode state (layout owned by the runtime's VU code) */
    Reg128 vf[32];
    u32 vi[16];
    Reg128 vacc;
    float vq, vi_i, vp, vr;
    u32 vu_status, vu_mac, vu_clip;
    /* memory */
    u8 *ram;
    u8 *spad;
    void *user;
} R5900Ctx;

/* ---- runtime services (implemented outside generated code) -------------- */
u32 ee_hw_read(R5900Ctx *c, u32 addr, int size);
void ee_hw_write(R5900Ctx *c, u32 addr, u64 value, int size);
void ee_syscall(R5900Ctx *c);                 /* number in $v1 */
void ee_break(R5900Ctx *c, u32 pc);
void ee_unimplemented(R5900Ctx *c, u32 word, u32 pc);

/* Preemption point on backward branches: lets devices/interrupts/higher-priority threads run
 * while the guest busy-waits (the real EE is preempted by interrupts at any time). */
extern int g_ee_budget;
extern u32 g_ee_calls[];                       /* per-function entry counters (EE_STATS dumps calls.txt) */
#define EE_ENTER(i) (g_ee_calls[i]++)
void ee_preempt(R5900Ctx *c, u32 fn);
void ee_profile_dump(void);                    /* top sampled guest functions (EE_STATS) */
#define EE_TICK(c, fn) do { if (--g_ee_budget < 0) ee_preempt(c, fn); } while (0)
u32 ee_cop0_read(R5900Ctx *c, int reg);
void ee_cop0_write(R5900Ctx *c, int reg, u32 value);
int ee_cop0_cond(R5900Ctx *c);
void ee_cop0_op(R5900Ctx *c, u32 word);       /* eret, ei, di, tlb* */
void ee_mmi(R5900Ctx *c, u32 word);           /* parallel (MMI) instructions */
void ee_cop2(R5900Ctx *c, u32 word);          /* VU0 macro mode */
u32 ee_cfc2(R5900Ctx *c, int reg);
void ee_ctc2(R5900Ctx *c, int reg, u32 value);
int ee_cop2_cond(R5900Ctx *c);

/* Call the recompiled function at guest address `addr` (indirect call). */
void ee_call(R5900Ctx *c, u32 addr);

typedef void (*EEFunc)(R5900Ctx *);
typedef struct {
    u32 addr;
    EEFunc fn;
} EEFuncEntry;
extern const EEFuncEntry ee_func_table[]; /* sorted by addr; generated */
extern const u32 ee_func_count;

/* ---- guest memory --------------------------------------------------------- */
static inline u8 *ee_ptr(R5900Ctx *c, u32 a) {
    u32 p = a & 0x1FFFFFFFu;
    if (p < EE_RAM_SIZE) return c->ram + p;
    if ((a >> 14) == 0x1C000u) return c->spad + (a & (EE_SPAD_SIZE - 1));
    return 0;
}

#define EE_DEF_RD(NAME, T, SZ)                                   \
    static inline T NAME(R5900Ctx *c, u32 a) {                   \
        u8 *p = ee_ptr(c, a);                                    \
        if (p) {                                                 \
            T v;                                                 \
            memcpy(&v, p, sizeof v);                             \
            return v;                                            \
        }                                                        \
        return (T)ee_hw_read(c, a, SZ);                          \
    }
extern u32 g_ee_watch[4];                 /* EE_WATCHW=addr,...: debug write watch (0 = off) */
void ee_watch_hit(R5900Ctx *c, u32 a, u64 v, int size);
#define EE_DEF_WR(NAME, T, SZ)                                   \
    static inline void NAME(R5900Ctx *c, u32 a, T v) {           \
        if (__builtin_expect(g_ee_watch[0] != 0, 0) && (a & ~3u) >= g_ee_watch[1] && (a & ~3u) <= g_ee_watch[2]) ee_watch_hit(c, a, (u64)v, SZ); \
        u8 *p = ee_ptr(c, a);                                    \
        if (p) {                                                 \
            memcpy(p, &v, sizeof v);                             \
            return;                                              \
        }                                                        \
        ee_hw_write(c, a, (u64)v, SZ);                           \
    }
EE_DEF_RD(ee_rd8, u8, 1)
EE_DEF_RD(ee_rd16, u16, 2)
EE_DEF_RD(ee_rd32, u32, 4)
EE_DEF_WR(ee_wr8, u8, 1)
EE_DEF_WR(ee_wr16, u16, 2)
EE_DEF_WR(ee_wr32, u32, 4)

static inline u64 ee_rd64(R5900Ctx *c, u32 a) {
    u8 *p = ee_ptr(c, a);
    if (p) {
        u64 v;
        memcpy(&v, p, 8);
        return v;
    }
    return (u64)ee_hw_read(c, a, 4) | ((u64)ee_hw_read(c, a + 4, 4) << 32);
}
static inline void ee_wr64(R5900Ctx *c, u32 a, u64 v) {
    if (__builtin_expect(g_ee_watch[0] != 0, 0) && (a & ~3u) <= g_ee_watch[2] && (a & ~3u) + 4 >= g_ee_watch[1]) ee_watch_hit(c, a, v, 8);
    u8 *p = ee_ptr(c, a);
    if (p) {
        memcpy(p, &v, 8);
        return;
    }
    ee_hw_write(c, a, v, 8);
}
static inline Reg128 ee_rd128(R5900Ctx *c, u32 a) {
    Reg128 v;
    a &= ~15u;
    v.ud[0] = ee_rd64(c, a);
    v.ud[1] = ee_rd64(c, a + 8);
    return v;
}
static inline void ee_wr128(R5900Ctx *c, u32 a, Reg128 v) {
    a &= ~15u;
    ee_wr64(c, a, v.ud[0]);
    ee_wr64(c, a + 8, v.ud[1]);
}

/* ---- unaligned load/store halves (little endian) --------------------------- */
static inline u32 ee_lwl(u32 reg, u32 a, u32 w) {
    u32 s = (a & 3) * 8;
    return (w << (24 - s)) | (reg & (0x00FFFFFFu >> s));
}
static inline u32 ee_lwr(u32 reg, u32 a, u32 w) {
    u32 s = (a & 3) * 8;
    return (w >> s) | (reg & (s == 0 ? 0u : (0xFFFFFF00u << (24 - s))));
}
static inline u64 ee_ldl(u64 reg, u32 a, u64 w) {
    u32 s = (a & 7) * 8;
    return (w << (56 - s)) | (s == 56 ? 0 : (reg & (~0ull >> (s + 8))));
}
static inline u64 ee_ldr(u64 reg, u32 a, u64 w) {
    u32 s = (a & 7) * 8;
    return (w >> s) | (s == 0 ? 0 : (reg & (~0ull << (64 - s))));
}
static inline u32 ee_swl(u32 mem, u32 a, u32 reg) {
    u32 s = (a & 3) * 8;
    return (reg >> (24 - s)) | (mem & (0xFFFFFF00u << s));
}
static inline u32 ee_swr(u32 mem, u32 a, u32 reg) {
    u32 s = (a & 3) * 8;
    return (reg << s) | (mem & (0x00FFFFFFu >> (24 - s)));
}
static inline u64 ee_sdl(u64 mem, u32 a, u64 reg) {
    u32 s = (a & 7) * 8;
    return (reg >> (56 - s)) | (s == 56 ? 0 : (mem & (~0ull << (s + 8))));
}
static inline u64 ee_sdr(u64 mem, u32 a, u64 reg) {
    u32 s = (a & 7) * 8;
    return (reg << s) | (s == 0 ? 0 : (mem & (~0ull >> (64 - s))));
}

/* ---- multiply / divide helpers ---------------------------------------------- */
static inline void ee_div(u64 *hi, u64 *lo, s32 a, s32 b) {
    if (b == 0) {
        *lo = (s64)(a < 0 ? 1 : -1);
        *hi = (s64)a;
    } else if (a == INT32_MIN && b == -1) {
        *lo = (s64)INT32_MIN;
        *hi = 0;
    } else {
        *lo = (s64)(s32)(a / b);
        *hi = (s64)(s32)(a % b);
    }
}
static inline void ee_divu(u64 *hi, u64 *lo, u32 a, u32 b) {
    if (b == 0) {
        *lo = (s64)-1;
        *hi = (s64)(s32)a;
    } else {
        *lo = (s64)(s32)(a / b);
        *hi = (s64)(s32)(a % b);
    }
}

/* ---- FPU helpers -------------------------------------------------------------- */
static inline s32 ee_f2i(float f) {
    if (f >= 2147483648.0f) return INT32_MAX;
    if (f <= -2147483648.0f) return INT32_MIN;
    return (s32)f; /* truncation, like the EE */
}

#ifdef __cplusplus
}
#endif
#endif /* R5900_H */
