/* COP0 / VU0-macro / break services.  COP0 is a plain register file for now; the
 * VU0 macro instructions are still TODO and abort loudly so they cannot be missed. */
#include <stdio.h>
#include <stdlib.h>
#include "r5900.h"

static u32 cop0[32] = { [12] = 0x70010000u /* Status: CU0-2 on */, [15] = 0x00002E20u /* PRId */ };

u32 ee_cop0_read(R5900Ctx *c, int r) { (void)c; return cop0[r & 31]; }
void ee_cop0_write(R5900Ctx *c, int r, u32 v) { (void)c; cop0[r & 31] = v; }
int ee_cop0_cond(R5900Ctx *c) { (void)c; return 1; }   /* BC0x: bus/cache conditions assumed ok */
void ee_cop0_op(R5900Ctx *c, u32 w) {   /* EI/DI toggle Status.EIE (bit 16); eret/tlb ops: no-ops */
    (void)c;
    if (w == 0x42000038u) cop0[12] |= 1u << 16;
    else if (w == 0x42000039u) cop0[12] &= ~(1u << 16);
}

void ee_break(R5900Ctx *c, u32 pc) { (void)c; fprintf(stderr, "guest BREAK at %08x\n", pc); exit(98); }
void ee_unimplemented(R5900Ctx *c, u32 w, u32 pc) {
    (void)c;
    fprintf(stderr, "unimplemented: word %08x / call target %08x\n", w, pc);
    exit(99);
}

#define TODO(name, a) do { fprintf(stderr, "TODO %s %08x (VU0 macro)\n", name, (unsigned)(a)); exit(97); } while (0)
void ee_cop2(R5900Ctx *c, u32 w) { (void)c; TODO("cop2", w); }
u32 ee_cfc2(R5900Ctx *c, int r) { (void)c; TODO("cfc2", r); return 0; }
void ee_ctc2(R5900Ctx *c, int r, u32 v) { (void)c; (void)v; TODO("ctc2", r); }
int ee_cop2_cond(R5900Ctx *c) { (void)c; TODO("cop2_cond", 0); return 0; }
