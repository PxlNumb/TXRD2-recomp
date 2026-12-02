/* Hand-written replacements for SDK / libkernel routines (see config/hle.toml). */
#include "r5900.h"

/* 0x0011de08: kernel memory probe; no-op. Returns 0. */
void hle_kernel_probe(R5900Ctx *c) { c->r[2].ud[0] = 0; }
