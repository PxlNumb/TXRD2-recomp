/* Unit tests for runtime/src/mmi.c. Expected values were worked out by hand
 * from the EE Core manual semantics.
 * Build: gcc -Iruntime/include tests/test_mmi.c runtime/src/mmi.c -o test_mmi
 * (tests/test_recomp.py builds and runs it too) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "r5900.h"

int g_ee_budget = 1 << 30;
u32 g_ee_calls[16384];
u32 g_ee_watch[4];
void ee_watch_hit(R5900Ctx *c, u32 a, u64 v, int size) { (void)c; (void)a; (void)v; (void)size; }
void ee_preempt(R5900Ctx *c, u32 fn) { (void)c; (void)fn; g_ee_budget = 1 << 30; }
void ee_unimplemented(R5900Ctx *c, u32 w, u32 pc) {
    (void)c; (void)pc;
    fprintf(stderr, "UNIMPLEMENTED word=%08x\n", w);
    exit(99);
}

static int fails, checks;
static R5900Ctx C;

static u32 mmi(int fn, int sa, int rd, int rs, int rt) {
    return (0x1Cu << 26) | ((u32)rs << 21) | ((u32)rt << 16) | ((u32)rd << 11) | ((u32)sa << 6) | (u32)fn;
}
static void setw(int r, u32 a, u32 b, u32 c_, u32 d) { C.r[r].uw[0] = a; C.r[r].uw[1] = b; C.r[r].uw[2] = c_; C.r[r].uw[3] = d; }
static void seth(int r, const u16 *h) { memcpy(C.r[r].uh, h, 16); }
static void setb_seq(int r, int base) { for (int i = 0; i < 16; i++) C.r[r].ub[i] = (u8)(base + i); }

static void want_w(const char *n, int r, u32 a, u32 b, u32 c_, u32 d) {
    checks++;
    if (C.r[r].uw[0] != a || C.r[r].uw[1] != b || C.r[r].uw[2] != c_ || C.r[r].uw[3] != d) {
        fails++;
        printf("FAIL %-8s got %08x %08x %08x %08x want %08x %08x %08x %08x\n", n,
               C.r[r].uw[0], C.r[r].uw[1], C.r[r].uw[2], C.r[r].uw[3], a, b, c_, d);
    } else printf("ok   %s\n", n);
}
static void want_h(const char *n, int r, const u16 *h) {
    checks++;
    if (memcmp(C.r[r].uh, h, 16)) {
        fails++;
        printf("FAIL %-8s got", n);
        for (int i = 0; i < 8; i++) printf(" %04x", C.r[r].uh[i]);
        printf(" want");
        for (int i = 0; i < 8; i++) printf(" %04x", h[i]);
        printf("\n");
    } else printf("ok   %s\n", n);
}
static void want_b(const char *n, int r, const u8 *b) {
    checks++;
    if (memcmp(C.r[r].ub, b, 16)) {
        fails++;
        printf("FAIL %-8s got", n);
        for (int i = 0; i < 16; i++) printf(" %02x", C.r[r].ub[i]);
        printf("\n");
    } else printf("ok   %s\n", n);
}

int main(void) {
    memset(&C, 0, sizeof C);
    /* registers: 1 = rs, 2 = rt, 3 = rd */
    setw(1, 0xFFFFFFFFu, 1, 2, 3); setw(2, 1, 1, 1, 1);
    ee_mmi(&C, mmi(0x28, 0x10, 3, 1, 2)); want_w("PADDUW (saturates)", 3, 0xFFFFFFFFu, 2, 3, 4);
    ee_mmi(&C, mmi(0x08, 0x00, 3, 1, 2)); want_w("PADDW (wraps)", 3, 0, 2, 3, 4);
    setw(1, 5, 0, 0x80000000u, 7); setw(2, 6, 1, 1, 7);
    ee_mmi(&C, mmi(0x28, 0x11, 3, 1, 2)); want_w("PSUBUW (floors at 0)", 3, 0, 0, 0x7FFFFFFFu, 0);
    ee_mmi(&C, mmi(0x08, 0x10, 3, 1, 2)); want_w("PADDSW (sat)", 3, 11, 1, 0x80000001u, 14);

    setb_seq(1, 0x10); setb_seq(2, 0x20);
    { u8 e[16] = {0x20,0x10,0x21,0x11,0x22,0x12,0x23,0x13,0x24,0x14,0x25,0x15,0x26,0x16,0x27,0x17};
      ee_mmi(&C, mmi(0x08, 0x1A, 3, 1, 2)); want_b("PEXTLB", 3, e); }
    { u8 e[16] = {0x28,0x18,0x29,0x19,0x2A,0x1A,0x2B,0x1B,0x2C,0x1C,0x2D,0x1D,0x2E,0x1E,0x2F,0x1F};
      ee_mmi(&C, mmi(0x28, 0x1A, 3, 1, 2)); want_b("PEXTUB", 3, e); }
    { u8 e[16] = {0x20,0x22,0x24,0x26,0x28,0x2A,0x2C,0x2E,0x10,0x12,0x14,0x16,0x18,0x1A,0x1C,0x1E};
      ee_mmi(&C, mmi(0x08, 0x1B, 3, 1, 2)); want_b("PPACB", 3, e); }
    setw(1, 0xA0, 0xA1, 0xA2, 0xA3); setw(2, 0xB0, 0xB1, 0xB2, 0xB3);
    ee_mmi(&C, mmi(0x08, 0x12, 3, 1, 2)); want_w("PEXTLW", 3, 0xB0, 0xA0, 0xB1, 0xA1);
    ee_mmi(&C, mmi(0x28, 0x12, 3, 1, 2)); want_w("PEXTUW", 3, 0xB2, 0xA2, 0xB3, 0xA3);

    /* 64-bit lane copies */
    C.r[1].ud[0] = 0x1111111111111111ull; C.r[1].ud[1] = 0x2222222222222222ull;
    C.r[2].ud[0] = 0x3333333333333333ull; C.r[2].ud[1] = 0x4444444444444444ull;
    ee_mmi(&C, mmi(0x09, 0x0E, 3, 1, 2));
    checks++; if (C.r[3].ud[0] == 0x3333333333333333ull && C.r[3].ud[1] == 0x1111111111111111ull) puts("ok   PCPYLD"); else { fails++; puts("FAIL PCPYLD"); }
    ee_mmi(&C, mmi(0x29, 0x0E, 3, 1, 2));
    checks++; if (C.r[3].ud[0] == 0x2222222222222222ull && C.r[3].ud[1] == 0x4444444444444444ull) puts("ok   PCPYUD"); else { fails++; puts("FAIL PCPYUD"); }
    ee_mmi(&C, mmi(0x29, 0x13, 3, 1, 2));
    checks++; if (C.r[3].ud[0] == ~(0x1111111111111111ull | 0x3333333333333333ull) && C.r[3].ud[1] == ~(0x2222222222222222ull | 0x4444444444444444ull)) puts("ok   PNOR"); else { fails++; puts("FAIL PNOR"); }

    /* halfword ops */
    { u16 a[8] = {1, 0xFFFF, 0x7FFF, 0x8000, 5, 6, 7, 8}, b[8] = {2, 1, 1, 0x8000, 5, 0xFFFF, 0, 1};
      seth(1, a); seth(2, b);
      { u16 e[8] = {3, 0, 0x8000, 0, 10, 5, 7, 9}; ee_mmi(&C, mmi(0x08, 0x04, 3, 1, 2)); want_h("PADDH (wraps)", 3, e); }
      { u16 e[8] = {0, 0, 0xFFFF, 0, 0, 0xFFFF, 0xFFFF, 0xFFFF}; ee_mmi(&C, mmi(0x08, 0x06, 3, 1, 2)); want_h("PCGTH (signed)", 3, e); }
      { u16 e[8] = {1, 0xFFFF, 1, 0x8000, 5, 0xFFFF, 0, 1}; ee_mmi(&C, mmi(0x28, 0x07, 3, 1, 2)); want_h("PMINH (signed)", 3, e); }
      { u16 e[8] = {2, 1, 0x7FFF, 0x8000, 5, 6, 7, 8}; ee_mmi(&C, mmi(0x08, 0x07, 3, 1, 2)); want_h("PMAXH (signed)", 3, e); }
    }
    { u16 a[8] = {0x8000, 0xFFFF, 4, 8, 0x1234, 1, 2, 3}; seth(2, a);
      { u16 e[8] = {0x4000, 0x7FFF, 2, 4, 0x091A, 0, 1, 1}; ee_mmi(&C, mmi(0x36, 1, 3, 0, 2)); want_h("PSRLH", 3, e); }
      { u16 e[8] = {0xC000, 0xFFFF, 2, 4, 0x091A, 0, 1, 1}; ee_mmi(&C, mmi(0x37, 1, 3, 0, 2)); want_h("PSRAH", 3, e); }
      { u16 e[8] = {0, 0xFFFE, 8, 16, 0x2468, 2, 4, 6}; ee_mmi(&C, mmi(0x34, 1, 3, 0, 2)); want_h("PSLLH", 3, e); }
    }
    setw(2, 0x80000000u, 0xFFFFFFF0u, 16, 0x7FFFFFFFu);
    ee_mmi(&C, mmi(0x3F, 4, 3, 0, 2)); want_w("PSRAW", 3, 0xF8000000u, 0xFFFFFFFFu, 1, 0x07FFFFFFu);
    ee_mmi(&C, mmi(0x3E, 4, 3, 0, 2)); want_w("PSRLW", 3, 0x08000000u, 0x0FFFFFFFu, 1, 0x07FFFFFFu);

    /* byte add/sub, saturating unsigned */
    setb_seq(1, 0xF8); setb_seq(2, 0x08);
    { u8 e[16]; for (int i = 0; i < 16; i++) { int v = (u8)(0xF8 + i) + (u8)(0x08 + i); e[i] = v > 255 ? 255 : v; }
      ee_mmi(&C, mmi(0x28, 0x18, 3, 1, 2)); want_b("PADDUB (sat)", 3, e); }
    { u8 e[16]; for (int i = 0; i < 16; i++) e[i] = (u8)((u8)(0xF8 + i) - (u8)(0x08 + i));
      ee_mmi(&C, mmi(0x08, 0x09, 3, 1, 2)); want_b("PSUBB (wraps)", 3, e); }

    /* QFSRV: (rs:rt) >> SA, SA in bits */
    setb_seq(2, 0x00); setb_seq(1, 0x10);
    C.sa = 8;
    { u8 e[16]; for (int i = 0; i < 16; i++) e[i] = (u8)(i + 1); ee_mmi(&C, mmi(0x28, 0x1B, 3, 1, 2)); want_b("QFSRV sa=8", 3, e); }
    C.sa = 72;
    { u8 e[16]; for (int i = 0; i < 16; i++) e[i] = (u8)(i + 9); ee_mmi(&C, mmi(0x28, 0x1B, 3, 1, 2)); want_b("QFSRV sa=72", 3, e); }
    C.sa = 0;
    { u8 e[16]; for (int i = 0; i < 16; i++) e[i] = (u8)i; ee_mmi(&C, mmi(0x28, 0x1B, 3, 1, 2)); want_b("QFSRV sa=0 (=rt)", 3, e); }

    /* PLZCW, PCPYH, rd=$zero stays zero, PMFHL.LW */
    setw(1, 0x00000001u, 0xFFFFFFFFu, 0, 0);
    ee_mmi(&C, mmi(0x04, 0, 3, 1, 0));
    checks++; if (C.r[3].uw[0] == 30 && C.r[3].uw[1] == 31) puts("ok   PLZCW"); else { fails++; printf("FAIL PLZCW %u %u\n", C.r[3].uw[0], C.r[3].uw[1]); }
    { u16 a[8] = {0x1111, 0x2222, 0x3333, 0x4444, 0x5555, 0x6666, 0x7777, 0x8888}; seth(2, a);
      u16 e[8] = {0x1111,0x1111,0x1111,0x1111,0x5555,0x5555,0x5555,0x5555};
      ee_mmi(&C, mmi(0x29, 0x1B, 3, 0, 2)); want_h("PCPYH", 3, e); }
    ee_mmi(&C, mmi(0x29, 0x12, 0, 1, 2));
    checks++; if (C.r[0].ud[0] == 0 && C.r[0].ud[1] == 0) puts("ok   rd=$zero ignored"); else { fails++; puts("FAIL rd=$zero written"); }
    C.lo = 0x11; C.hi = 0x22; C.lo1 = 0x33; C.hi1 = 0x44;
    ee_mmi(&C, mmi(0x30, 0, 3, 0, 0)); want_w("PMFHL.LW", 3, 0x11, 0x22, 0x33, 0x44);

    printf("\n%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
