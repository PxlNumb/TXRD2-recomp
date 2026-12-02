/* GS register file + statistics.  Rendering is not implemented yet: this records state so
 * the Vulkan backend can be driven from it later, and counts what the game draws. */
#include <stdio.h>
#include <string.h>
#include "ee_gs.h"

static u64 regs[0x80];
static u64 n_writes, n_prims, n_vertices, n_image_bytes, n_kicks[8];
static int logged;

void gs_write_reg(u8 reg, u64 data) {
    reg &= 0x7F;
    regs[reg] = data;
    n_writes++;
    if (reg == 0x00) n_prims++;
    if (reg == 0x04 || reg == 0x05) { n_vertices++; n_kicks[regs[0] & 7]++; }
    if (logged < 60 && reg >= 0x40) { logged++; fprintf(stderr, "gs reg %02x = %016llx\n", reg, (unsigned long long)data); }
}

void gs_write_image(const u8 *data, u32 bytes) { (void)data; n_image_bytes += bytes; }

void gs_print_stats(void) {
    fprintf(stderr, "gs: %llu reg writes, %llu PRIM, %llu vertices, %llu image bytes\n",
            (unsigned long long)n_writes, (unsigned long long)n_prims, (unsigned long long)n_vertices,
            (unsigned long long)n_image_bytes);
}
