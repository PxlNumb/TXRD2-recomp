/* Host driver (development): loads the user's own ELF into guest RAM and runs the
 * recompiled entry point on top of the kernel HLE.   usage: txrd2 SLUS_213.94 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ee_kernel.h"
#include "r5900.h"

static u8 *g_ram, *g_spad;

static int load_elf(const char *path, u8 *ram, u32 *entry) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return 0; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    u8 *d = malloc((size_t)n);
    if (fread(d, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(d); return 0; }
    fclose(f);
    if (n < 0x34 || memcmp(d, "\x7f""ELF", 4)) { fprintf(stderr, "not an ELF\n"); return 0; }
    u32 e_entry, e_phoff; u16 e_phentsize, e_phnum;
    memcpy(&e_entry, d + 0x18, 4); memcpy(&e_phoff, d + 0x1C, 4);
    memcpy(&e_phentsize, d + 0x2A, 2); memcpy(&e_phnum, d + 0x2C, 2);
    for (unsigned i = 0; i < e_phnum; i++) {
        const u8 *ph = d + e_phoff + (size_t)i * e_phentsize;
        u32 type, off, vaddr, filesz, memsz;
        memcpy(&type, ph, 4); memcpy(&off, ph + 4, 4); memcpy(&vaddr, ph + 8, 4);
        memcpy(&filesz, ph + 16, 4); memcpy(&memsz, ph + 20, 4);
        if (type != 1) continue;
        if ((u64)vaddr + memsz > EE_RAM_SIZE || (u64)off + filesz > (u64)n) { fprintf(stderr, "bad segment\n"); return 0; }
        memcpy(ram + vaddr, d + off, filesz);
        memset(ram + vaddr + filesz, 0, memsz - filesz);
    }
    *entry = e_entry;
    free(d);
    return 1;
}

/* Hardware access: log (first N) and return 0 so we can see what the game touches. */
static int hw_log;
u32 ee_hw_read(R5900Ctx *c, u32 a, int s) {
    (void)c;
    if (hw_log++ < 200) fprintf(stderr, "hw read%d  %08x\n", s * 8, a);
    return 0;
}
void ee_hw_write(R5900Ctx *c, u32 a, u64 v, int s) {
    (void)c;
    if (hw_log++ < 200) fprintf(stderr, "hw write%d %08x = %llx\n", s * 8, a, (unsigned long long)v);
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s SLUS_213.94\n", argv[0]); return 2; }
    g_ram = calloc(1, EE_RAM_SIZE);
    g_spad = calloc(1, EE_SPAD_SIZE);
    u32 entry;
    if (!load_elf(argv[1], g_ram, &entry)) return 1;
    R5900Ctx *c = calloc(1, sizeof *c);
    c->ram = g_ram;
    c->spad = g_spad;
    ee_kernel_init(c);
    c->r[29].ud[0] = EE_RAM_SIZE - 0x10;
    fprintf(stderr, "entry %08x\n", entry);
    ee_call(c, entry);
    fprintf(stderr, "guest returned from entry\n");
    return 0;
}
