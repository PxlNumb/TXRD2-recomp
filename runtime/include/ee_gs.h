/* Interface from the DMA/GIF layer to the Graphics Synthesizer backend. */
#ifndef EE_GS_H
#define EE_GS_H
#include "r5900.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A GS register write (address = GS register number, e.g. 0x00 PRIM, 0x18 XYOFFSET_1, 0x50 BITBLTBUF). */
void gs_write_reg(u8 reg, u64 data);
/* IMAGE-format GIF data (host->local transfers): `bytes` of raw data. */
void gs_write_image(const u8 *data, u32 bytes);
/* Feed a GIF packet stream (path 1/2/3). `data` is host memory, `bytes` multiple of 16. */
void gif_process(const u8 *data, u32 bytes, int path);
/* Print counters (frames, packets, primitives, ...). */
void gs_print_stats(void);
void gs_dump_png(const char *path);
void gs_dump_vram_png(const char *path, u32 base_blocks, u32 bw, u32 w, u32 h);
int gs_selftest(void);
void gs_print_texuse(void);
void gs_log_start(int n);
void gs_dump_vram_all(const char *path);

#ifdef __cplusplus
}
#endif
#endif
