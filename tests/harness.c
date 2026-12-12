/* Test harness: runs one recompiled guest function and dumps state.
 *
 *   harness ENTRY_HEX [rN=HEX64]... [m32@ADDR=HEX]... [dump@ADDR]...
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "r5900.h"

static void die(const char *what, u32 a, u32 b) {
    fprintf(stderr, "%s a=%08x b=%08x\n", what, a, b);
    exit(99);
}
u32 ee_hw_read(R5900Ctx *c, u32 a, int s) { (void)c; (void)s; die("hw_read", a, 0); return 0; }
void ee_hw_write(R5900Ctx *c, u32 a, u64 v, int s) { (void)c; (void)v; (void)s; die("hw_write", a, 0); }
void ee_syscall(R5900Ctx *c) { die("syscall", c->r[3].uw[0], 0); }
void ee_break(R5900Ctx *c, u32 pc) { (void)c; die("break", pc, 0); }
int g_ee_budget = 1 << 30;
u32 g_ee_calls[16384];
u32 g_ee_watch[4];
void ee_watch_hit(R5900Ctx *c, u32 a, u64 v, int size) { (void)c; (void)a; (void)v; (void)size; }
void ee_preempt(R5900Ctx *c, u32 fn) { (void)c; (void)fn; g_ee_budget = 1 << 30; }
void ee_unimplemented(R5900Ctx *c, u32 w, u32 pc) { (void)c; die("unimplemented", w, pc); }
u32 ee_cop0_read(R5900Ctx *c, int r) { (void)c; die("cop0_read", r, 0); return 0; }
void ee_cop0_write(R5900Ctx *c, int r, u32 v) { (void)c; die("cop0_write", r, v); }
int ee_cop0_cond(R5900Ctx *c) { (void)c; return 0; }
void ee_cop0_op(R5900Ctx *c, u32 w) { (void)c; die("cop0_op", w, 0); }
void ee_cop2(R5900Ctx *c, u32 w) { (void)c; die("cop2", w, 0); }
u32 ee_cfc2(R5900Ctx *c, int r) { (void)c; die("cfc2", r, 0); return 0; }
void ee_ctc2(R5900Ctx *c, int r, u32 v) { (void)c; die("ctc2", r, v); }
int ee_cop2_cond(R5900Ctx *c) { (void)c; return 0; }

static u8 ram[EE_RAM_SIZE];
static u8 spad[EE_SPAD_SIZE];

int main(int argc, char **argv) {
    R5900Ctx c;
    u32 dumps[64];
    int nd = 0;
    memset(&c, 0, sizeof c);
    c.ram = ram;
    c.spad = spad;
    c.r[29].ud[0] = 0x1FF000; /* sp */
    if (argc < 2) return 2;
    u32 entry = (u32)strtoul(argv[1], 0, 16);
    for (int i = 2; i < argc; i++) {
        unsigned n;
        unsigned long long v;
        unsigned a;
        if (sscanf(argv[i], "r%u=%llx", &n, &v) == 2 && n < 32) {
            c.r[n].ud[0] = v;
        } else if (sscanf(argv[i], "m32@%x=%llx", &a, &v) == 2) {
            ee_wr32(&c, a, (u32)v);
        } else if (sscanf(argv[i], "dump@%x", &a) == 1 && nd < 64) {
            dumps[nd++] = a;
        } else {
            fprintf(stderr, "bad arg %s\n", argv[i]);
            return 2;
        }
    }
    ee_call(&c, entry);
    for (int i = 0; i < 32; i++) printf("r%d=%016llx\n", i, (unsigned long long)c.r[i].ud[0]);
    printf("hi=%016llx\nlo=%016llx\n", (unsigned long long)c.hi, (unsigned long long)c.lo);
    for (int i = 0; i < nd; i++) printf("m32@%x=%08x\n", dumps[i], ee_rd32(&c, dumps[i]));
    return 0;
}
