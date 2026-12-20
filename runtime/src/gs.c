/* Graphics Synthesizer, software reference implementation.
 *
 * Purpose: a correct-by-construction model of the GS (4 MB local memory with the real page/block/column
 * swizzling, host->local and local->local transfers, CLUT, textured Gouraud triangles/sprites with alpha,
 * Z and scissor) that can be looked at as PNG files on any machine.  The Vulkan backend for the Windows
 * build is checked against this one.  Not fast, not cycle exact: it is a reference.
 *
 *   EE_PNG=f1,f2,..   write the displayed frame at those frame numbers to frame_<n>.png
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "ee_gs.h"

#define VRAM_BYTES (4u << 20)
static u8 vram[VRAM_BYTES];

/* ---------------------------------------------------------------- local memory addressing */
static const u8 bt32[4][8]  = {{0,1,4,5,16,17,20,21},{2,3,6,7,18,19,22,23},{8,9,12,13,24,25,28,29},{10,11,14,15,26,27,30,31}};
static const u8 bt32z[4][8] = {{24,25,28,29,8,9,12,13},{26,27,30,31,10,11,14,15},{16,17,20,21,0,1,4,5},{18,19,22,23,2,3,6,7}};
static const u8 bt16[8][4]  = {{0,2,8,10},{1,3,9,11},{4,6,12,14},{5,7,13,15},{16,18,24,26},{17,19,25,27},{20,22,28,30},{21,23,29,31}};
static const u8 bt16s[8][4] = {{0,2,16,18},{1,3,17,19},{8,10,24,26},{9,11,25,27},{4,6,20,22},{5,7,21,23},{12,14,28,30},{13,15,29,31}};
static const u8 bt16z[8][4] = {{24,26,16,18},{25,27,17,19},{28,30,20,22},{29,31,21,23},{8,10,0,2},{9,11,1,3},{12,14,4,6},{13,15,5,7}};
static const u8 bt16sz[8][4]= {{24,26,8,10},{25,27,9,11},{28,30,12,14},{29,31,13,15},{16,18,0,2},{17,19,1,3},{20,22,4,6},{21,23,5,7}};
static const u8 bt8[4][8]   = {{0,1,4,5,16,17,20,21},{2,3,6,7,18,19,22,23},{8,9,12,13,24,25,28,29},{10,11,14,15,26,27,30,31}};
static const u8 bt4[8][4]   = {{0,2,8,10},{1,3,9,11},{4,6,12,14},{5,7,13,15},{16,18,24,26},{17,19,25,27},{20,22,28,30},{21,23,29,31}};

static u8 ct8[16][16];
static int tables_ready;
static void build_tables(void) {
    static const u8 r8[4][16] = {
        {0,4,16,20,32,36,48,52, 2,6,18,22,34,38,50,54},
        {8,12,24,28,40,44,56,60, 10,14,26,30,42,46,58,62},
        {33,37,49,53,1,5,17,21, 35,39,51,55,3,7,19,23},
        {41,45,57,61,9,13,25,29, 43,47,59,63,11,15,27,31}};
    for (int r = 0; r < 16; r++) {
        int col = r >> 2, rr = r & 3;
        for (int x = 0; x < 16; x++) {
            int v = r8[rr][x];
            if (col & 1) v ^= 32;
            ct8[r][x] = (u8)(v + col * 64);
        }
    }
}
/* ct4 needs 9 bits: recompute as u16 on the fly */
static inline u32 col4(u32 y, u32 x) {
    static u16 t[16][32]; static int init;
    if (!init) {
        static const u8 r4[4][32] = {
            {0,8,32,40,64,72,96,104, 2,10,34,42,66,74,98,106, 4,12,36,44,68,76,100,108, 6,14,38,46,70,78,102,110},
            {16,24,48,56,80,88,112,120, 18,26,50,58,82,90,114,122, 20,28,52,60,84,92,116,124, 22,30,54,62,86,94,118,126},
            {65,73,97,105,1,9,33,41, 67,75,99,107,3,11,35,43, 69,77,101,109,5,13,37,45, 71,79,103,111,7,15,39,47},
            {81,89,113,121,17,25,49,57, 83,91,115,123,19,27,51,59, 85,93,117,125,21,29,53,61, 87,95,119,127,23,31,55,63}};
        for (int r = 0; r < 16; r++) for (int xx = 0; xx < 32; xx++) {
            int c = r >> 2, v = r4[r & 3][xx];
            if (c & 1) v ^= 64;
            t[r][xx] = (u16)(v + c * 128);
        }
        init = 1;
    }
    return t[y][x];
}

enum { CT32 = 0, CT24 = 1, CT16 = 2, CT16S = 10, T8 = 19, T4 = 20, T8H = 27, T4HL = 36, T4HH = 44,
       Z32 = 48, Z24 = 49, Z16 = 50, Z16S = 58 };

/* word index (32-bit units) of pixel x,y in a CT32/CT24/Z32/Z24 surface; base in 64-word blocks, bw in 64-pixel units */
static inline u32 w32(u32 base, u32 bw, u32 x, u32 y, int z) {
    u32 page = (y >> 5) * (bw ? bw : 1) + (x >> 6);
    u32 blk = (z ? bt32z : bt32)[(y >> 3) & 3][(x >> 3) & 7];
    u32 r = y & 7;
    u32 w = (r >> 1) * 16 + (r & 1) * 2 + (x & 1) + ((x & 7) >> 1) * 4;
    return ((base + page * 32 + blk) * 64 + w) & (VRAM_BYTES / 4 - 1);
}
static inline u32 h16(u32 base, u32 bw, u32 x, u32 y, int s, int z) {
    u32 page = (y >> 6) * (bw ? bw : 1) + (x >> 6);
    const u8 (*t)[4] = z ? (s ? bt16sz : bt16z) : (s ? bt16s : bt16);
    u32 blk = t[(y >> 3) & 7][(x >> 4) & 3];
    u32 r = y & 7;
    u32 h = (r >> 1) * 32 + (x & 15) * 2 + (r & 1);
    return ((base + page * 32 + blk) * 128 + h) & (VRAM_BYTES / 2 - 1);
}
static inline u32 b8(u32 base, u32 bw, u32 x, u32 y) {
    u32 pr = (bw + 1) >> 1; if (!pr) pr = 1;
    u32 page = (y >> 6) * pr + (x >> 7);
    u32 blk = bt8[(y >> 4) & 3][(x >> 4) & 7];
    if (!tables_ready) { build_tables(); tables_ready = 1; }
    return ((base + page * 32 + blk) * 256 + ct8[y & 15][x & 15]) & (VRAM_BYTES - 1);
}
static inline u32 n4(u32 base, u32 bw, u32 x, u32 y) {      /* nibble index */
    u32 pr = (bw + 1) >> 1; if (!pr) pr = 1;
    u32 page = (y >> 7) * pr + (x >> 7);
    u32 blk = bt4[(y >> 4) & 7][(x >> 5) & 3];
    return ((base + page * 32 + blk) * 512 + col4(y & 15, x & 31)) & (VRAM_BYTES * 2 - 1);
}

static inline u32 *vw(void) { return (u32 *)vram; }
static inline u16 *vh(void) { return (u16 *)vram; }

/* read / write one pixel as a 32-bit "value" in the format's native packing */
static u32 pix_read(u32 psm, u32 base, u32 bw, u32 x, u32 y) {
    switch (psm) {
    case CT32: case Z32: return vw()[w32(base, bw, x, y, psm == Z32)];
    case CT24: case Z24: return vw()[w32(base, bw, x, y, psm == Z24)] & 0xFFFFFF;
    case CT16: case CT16S: return vh()[h16(base, bw, x, y, psm == CT16S, 0)];
    case Z16: case Z16S: return vh()[h16(base, bw, x, y, psm == Z16S, 1)];
    case T8: return vram[b8(base, bw, x, y)];
    case T8H: return vw()[w32(base, bw, x, y, 0)] >> 24;
    case T4: { u32 n = n4(base, bw, x, y); return (vram[n >> 1] >> ((n & 1) * 4)) & 15; }
    case T4HL: return (vw()[w32(base, bw, x, y, 0)] >> 24) & 15;
    case T4HH: return vw()[w32(base, bw, x, y, 0)] >> 28;
    default: return 0;
    }
}
static void pix_write(u32 psm, u32 base, u32 bw, u32 x, u32 y, u32 v, u32 mask) {
    switch (psm) {
    case CT32: case Z32: { u32 *p = &vw()[w32(base, bw, x, y, psm == Z32)]; *p = (*p & mask) | (v & ~mask); break; }
    case CT24: case Z24: { u32 *p = &vw()[w32(base, bw, x, y, psm == Z24)]; u32 m = mask | 0xFF000000u; *p = (*p & m) | (v & ~m); break; }
    case CT16: case CT16S: { u16 *p = &vh()[h16(base, bw, x, y, psm == CT16S, 0)]; u16 m = (u16)mask; *p = (u16)((*p & m) | (v & ~m)); break; }
    case Z16: case Z16S: { u16 *p = &vh()[h16(base, bw, x, y, psm == Z16S, 1)]; u16 m = (u16)mask; *p = (u16)((*p & m) | (v & ~m)); break; }
    case T8: vram[b8(base, bw, x, y)] = (u8)v; break;
    case T8H: { u32 *p = &vw()[w32(base, bw, x, y, 0)]; *p = (*p & 0x00FFFFFFu) | (v << 24); break; }
    case T4: { u32 n = n4(base, bw, x, y); u8 *p = &vram[n >> 1]; int s = (n & 1) * 4; *p = (u8)((*p & ~(15 << s)) | ((v & 15) << s)); break; }
    case T4HL: { u32 *p = &vw()[w32(base, bw, x, y, 0)]; *p = (*p & 0xF0FFFFFFu) | ((v & 15) << 24); break; }
    case T4HH: { u32 *p = &vw()[w32(base, bw, x, y, 0)]; *p = (*p & 0x0FFFFFFFu) | ((v & 15) << 28); break; }
    default: break;
    }
}
static int psm_bits(u32 psm) {
    switch (psm) { case CT32: case Z32: return 32; case CT24: case Z24: return 24; case CT16: case CT16S: case Z16: case Z16S: return 16;
                   case T8: case T8H: return 8; default: return 4; }
}

/* ---------------------------------------------------------------- registers */
typedef struct { float x, y; u32 z; float r, g, b, a, s, t, q, u, v; } Vtx;

static u64 reg[0x80];
static u64 n_writes, n_prims, n_vertices, n_image_bytes;
static u64 n_tri, n_sprite, n_line, n_point, n_pix;
static Vtx vq[3];
static struct { u64 tex0; u64 draws, pixels; } texuse[64]; static int ntexuse;
static u64 cur_tex_idx = (u64)-1;
static int log_left, log_ntex;
static u32 logged_tex[64]; static int nlogged;
void gs_log_start(int n) { log_left = n; }

static void dump_tex_png(u32 ctx, const char *path);
static u32 clut_entry(u64 tex0, u64 texclut_unused, u32 idx);
static void texel(u32 ctx, int tx, int ty, int *r, int *g, int *b, int *a);
static void note_tex(u32 ctx) {
    u64 k = reg[0x06 + ctx] & 0x00FFFFFFFFFFFFFFull; int i;
    for (i = 0; i < ntexuse; i++) if (texuse[i].tex0 == k) break;
    if (i == ntexuse) { if (ntexuse == 64) return; texuse[ntexuse].tex0 = k; texuse[ntexuse].draws = 0; texuse[ntexuse].pixels = 0; ntexuse++; }
    texuse[i].draws++; cur_tex_idx = (u64)i;
    if (log_left > 0 && log_ntex < 24) {
        int seen = 0; for (int j = 0; j < nlogged; j++) if (logged_tex[j] == (u32)i) seen = 1;
        if (!seen && nlogged < 64) { logged_tex[nlogged++] = (u32)i; char nm[64]; snprintf(nm, sizeof nm, "tex_%02d.png", log_ntex++); dump_tex_png(ctx, nm); fprintf(stderr, "texdump %s: tex0=%016llx clamp=%016llx tex1=%016llx texa=%016llx\n", nm, (unsigned long long)reg[0x06 + ctx], (unsigned long long)reg[0x08 + ctx], (unsigned long long)reg[0x14 + ctx], (unsigned long long)reg[0x3B]);
            { u64 t0 = reg[0x06 + ctx]; u32 psm = (t0 >> 20) & 63;
              if (psm == T4 || psm == T8 || psm == T4HL || psm == T4HH || psm == T8H) { fprintf(stderr, "  clut:"); for (u32 k = 0; k < 16; k++) fprintf(stderr, " %08x", clut_entry(t0, 0, k) & 0x7FFFFFFFu); fprintf(stderr, "\n"); }
              u32 w = 1u << ((t0 >> 26) & 15), h = 1u << ((t0 >> 30) & 15); if (w > 512) w = 512; if (h > 512) h = 512;
              u32 hist[4] = {0, 0, 0, 0}; for (u32 y = 0; y < h; y += 2) for (u32 x = 0; x < w; x += 2) { int r, g, b, a; texel(ctx, (int)x, (int)y, &r, &g, &b, &a); hist[a == 0 ? 0 : (a < 0x80 ? 1 : (a == 0x80 ? 2 : 3))]++; }
              fprintf(stderr, "  alpha hist (0, <80, ==80, >80): %u %u %u %u\n", hist[0], hist[1], hist[2], hist[3]); } }
    }
}
static int vcount;
static u64 prim, rgbaq_lo; static float q_cur = 1.0f;
static float cur_s, cur_t; static float cur_u, cur_v;
static u64 st_reg;

/* transfer state */
static struct { int active, dir; u32 dbp, dbw, dpsm, sbp, sbw, spsm, x, y, sx, sy, dx, dy, w, h; u64 cnt; u32 acc, accbits; } xf;

void gs_set_q(u32 bits) { memcpy(&q_cur, &bits, 4); }

static void xfer_put(u32 v) {            /* one pixel into the destination */
    u32 bw = xf.dbw, psm = xf.dpsm;
    u32 x = xf.dx + xf.x, y = xf.dy + xf.y;
    pix_write(psm, xf.dbp, bw, x & 0x7FF, y & 0x7FF, v, 0);
    if (++xf.x >= xf.w) { xf.x = 0; xf.y++; }
}

void gs_write_image(const u8 *data, u32 bytes) {
    n_image_bytes += bytes;
    if (!xf.active || xf.dir != 0) return;
    u32 bits = (u32)psm_bits(xf.dpsm);
    if (!xf.w || !xf.h) return;
    u64 total = (u64)xf.w * xf.h;
    if (bits == 32) { for (u32 i = 0; i + 4 <= bytes && xf.cnt < total; i += 4, xf.cnt++) { u32 v; memcpy(&v, data + i, 4); xfer_put(v); } }
    else if (bits == 24) { for (u32 i = 0; i + 3 <= bytes && xf.cnt < total; i += 3, xf.cnt++) xfer_put(data[i] | (data[i + 1] << 8) | (data[i + 2] << 16)); }
    else if (bits == 16) { for (u32 i = 0; i + 2 <= bytes && xf.cnt < total; i += 2, xf.cnt++) xfer_put(data[i] | (data[i + 1] << 8)); }
    else if (bits == 8) { for (u32 i = 0; i < bytes && xf.cnt < total; i++, xf.cnt++) xfer_put(data[i]); }
    else { for (u32 i = 0; i < bytes && xf.cnt < total; i++) { xfer_put(data[i] & 15); xf.cnt++; if (xf.cnt < total) { xfer_put(data[i] >> 4); xf.cnt++; } } }
    if (xf.cnt >= total) xf.active = 0;
}

static void start_transfer(void) {
    u64 b = reg[0x50], p = reg[0x51], r = reg[0x52];
    xf.sbp = b & 0x3FFF; xf.sbw = (b >> 16) & 0x3F; xf.spsm = (b >> 24) & 0x3F;
    xf.dbp = (b >> 32) & 0x3FFF; xf.dbw = (b >> 48) & 0x3F; xf.dpsm = (b >> 56) & 0x3F;
    xf.sx = p & 0x7FF; xf.sy = (p >> 16) & 0x7FF; xf.dx = (p >> 32) & 0x7FF; xf.dy = (p >> 48) & 0x7FF;
    xf.w = r & 0xFFF; xf.h = (r >> 32) & 0xFFF;
    xf.dir = (int)(reg[0x53] & 3);
    xf.x = xf.y = 0; xf.cnt = 0; xf.active = 1;
    if (xf.dir == 2) {                              /* local -> local, immediate */
        u32 sbits = (u32)psm_bits(xf.spsm); (void)sbits;
        for (u32 y = 0; y < xf.h; y++) for (u32 x = 0; x < xf.w; x++) {
            u32 v = pix_read(xf.spsm, xf.sbp, xf.sbw, (xf.sx + x) & 0x7FF, (xf.sy + y) & 0x7FF);
            pix_write(xf.dpsm, xf.dbp, xf.dbw, (xf.dx + x) & 0x7FF, (xf.dy + y) & 0x7FF, v, 0);
        }
        xf.active = 0;
    }
}

/* ---------------------------------------------------------------- texture sampling */
static u32 clut_entry(u64 tex0, u64 texclut_unused, u32 idx) {
    (void)texclut_unused;
    u32 cbp = (tex0 >> 37) & 0x3FFF, cpsm = (tex0 >> 51) & 15, csa = (tex0 >> 56) & 31;
    u32 psm = (tex0 >> 20) & 63;
    u32 i = idx;
    if (psm == T4 || psm == T4HL || psm == T4HH) i = csa * 16 + (idx & 15);
    /* CSM1: swap bits 3 and 4 */
    u32 j = (i & ~0x18u) | ((i & 8) << 1) | ((i & 16) >> 1);
    if (cpsm >= 2) { j = (i & 0xFF) ; j = (j & ~0x18u) | ((j & 8) << 1) | ((j & 16) >> 1); }
    if (cpsm == 0 || cpsm == 1) return pix_read(CT32, cbp, 1, j & 15, (j >> 4) & 15);
    return 0x80000000u | pix_read(CT16, cbp, 1, j & 15, (j >> 4) & 15);   /* bit 31 marks a 16-bit entry */
}

static void unpack16(u32 v, int *r, int *g, int *b, int *a, int ta0, int ta1, int aem) {
    *r = (v & 31) << 3; *g = ((v >> 5) & 31) << 3; *b = ((v >> 10) & 31) << 3;
    *a = (v & 0x8000) ? ta1 : ta0;
    if (aem && !(v & 0x7FFF)) *a = 0;
}

static void texel(u32 ctx, int tx, int ty, int *r, int *g, int *b, int *a) {
    u64 t0 = reg[0x06 + ctx];
    u32 tbp = t0 & 0x3FFF, tbw = (t0 >> 14) & 0x3F, psm = (t0 >> 20) & 63, tcc = (t0 >> 34) & 1;
    u64 texa = reg[0x3B];
    int ta0 = texa & 0xFF, aem = (texa >> 15) & 1, ta1 = (texa >> 32) & 0xFF;
    u32 v = pix_read(psm, tbp, tbw, tx & 0x7FF, ty & 0x7FF);
    (void)tcc;
    switch (psm) {
    case CT32: *r = v & 255; *g = (v >> 8) & 255; *b = (v >> 16) & 255; *a = v >> 24; return;
    case CT24: *r = v & 255; *g = (v >> 8) & 255; *b = (v >> 16) & 255; *a = (aem && !v) ? 0 : ta0; return;
    case CT16: case CT16S: unpack16(v, r, g, b, a, ta0, ta1, aem); return;
    default: {
        u32 e = clut_entry(t0, 0, v);
        if (e & 0x80000000u) { unpack16(e & 0xFFFF, r, g, b, a, ta0, ta1, aem); return; }
        *r = e & 255; *g = (e >> 8) & 255; *b = (e >> 16) & 255; *a = e >> 24; return;
    }
    }
}

static int wrap_coord(int c, u32 mode, u32 mn, u32 mx, int size) {
    switch (mode) {
    case 0: return c & (size - 1);
    case 1: return c < 0 ? 0 : (c > size - 1 ? size - 1 : c);
    case 2: return c < (int)mn ? (int)mn : (c > (int)mx ? (int)mx : c);
    default: return (int)(((u32)c & mn) | mx);
    }
}

static void tex_sample(u32 ctx, float u, float v, int *r, int *g, int *b, int *a) {
    u64 t0 = reg[0x06 + ctx], cl = reg[0x08 + ctx], t1 = reg[0x14 + ctx];
    int tw = 1 << ((t0 >> 26) & 15), th = 1 << ((t0 >> 30) & 15);
    u32 wms = cl & 3, wmt = (cl >> 2) & 3, minu = (cl >> 4) & 0x3FF, maxu = (cl >> 14) & 0x3FF, minv = (cl >> 24) & 0x3FF, maxv = (cl >> 34) & 0x3FF;
    int lin = (t1 >> 5) & 1;
    if (!lin) {
        int x = wrap_coord((int)floorf(u), wms, minu, maxu, tw), y = wrap_coord((int)floorf(v), wmt, minv, maxv, th);
        texel(ctx, x, y, r, g, b, a);
        return;
    }
    u -= 0.5f; v -= 0.5f;
    int x0 = (int)floorf(u), y0 = (int)floorf(v);
    float fx = u - x0, fy = v - y0;
    int c[4][4];
    for (int k = 0; k < 4; k++) {
        int x = wrap_coord(x0 + (k & 1), wms, minu, maxu, tw), y = wrap_coord(y0 + (k >> 1), wmt, minv, maxv, th);
        texel(ctx, x, y, &c[k][0], &c[k][1], &c[k][2], &c[k][3]);
    }
    int *o[4] = { r, g, b, a };
    for (int i = 0; i < 4; i++)
        *o[i] = (int)((c[0][i] * (1 - fx) + c[1][i] * fx) * (1 - fy) + (c[2][i] * (1 - fx) + c[3][i] * fx) * fy + 0.5f);
}

/* ---------------------------------------------------------------- fragment pipeline */
static inline int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

static void fragment(u32 ctx, int x, int y, u32 z, float fr, float fg, float fb, float fa, float s, float t, float q, float u, float v, int textured, int fst, int abe) {
    u64 sc = reg[0x40 + ctx];
    int sx0 = sc & 0x7FF, sx1 = (sc >> 16) & 0x7FF, sy0 = (sc >> 32) & 0x7FF, sy1 = (sc >> 48) & 0x7FF;
    if (x < sx0 || x > sx1 || y < sy0 || y > sy1 || x < 0 || y < 0) return;
    u64 fr_reg = reg[0x4C + ctx], zb = reg[0x4E + ctx], test = reg[0x47 + ctx];
    u32 fbp = (fr_reg & 0x1FF) * 32, fbw = (fr_reg >> 16) & 0x3F, fpsm = (fr_reg >> 24) & 0x3F; u32 fbmsk = (u32)(fr_reg >> 32);
    u32 zbp = (zb & 0x1FF) * 32, zpsm = ((zb >> 24) & 15) | 0x30; u32 zmsk = (zb >> 32) & 1;
    if (zpsm == 0x3A - 0 || zpsm == 0x3A) zpsm = Z16S; else if (zpsm == 0x32) zpsm = Z16; else if (zpsm == 0x31) zpsm = Z24; else zpsm = Z32;
    n_pix++; if (textured && cur_tex_idx < 64) texuse[cur_tex_idx].pixels++;

    int r = clampi((int)(fr + 0.5f), 0, 255), g = clampi((int)(fg + 0.5f), 0, 255), b = clampi((int)(fb + 0.5f), 0, 255), a = clampi((int)(fa + 0.5f), 0, 255);
    if (textured) {
        float uu = u, vv = v;
        if (fst) {                              /* S,T,Q -> texel coordinates */
            u64 t0 = reg[0x06 + ctx];
            float w = (float)(1 << ((t0 >> 26) & 15)), h = (float)(1 << ((t0 >> 30) & 15));
            float iq = q != 0.0f ? 1.0f / q : 0.0f;
            uu = s * iq * w; vv = t * iq * h;
        }
        int tr, tg, tb, ta;
        tex_sample(ctx, uu, vv, &tr, &tg, &tb, &ta);
        u64 t0 = reg[0x06 + ctx];
        u32 tcc = (t0 >> 34) & 1, tfun = (t0 >> 35) & 3;
        switch (tfun) {
        case 0: r = clampi(tr * r >> 7, 0, 255); g = clampi(tg * g >> 7, 0, 255); b = clampi(tb * b >> 7, 0, 255); if (tcc) a = clampi(ta * a >> 7, 0, 255); break;
        case 1: r = tr; g = tg; b = tb; if (tcc) a = ta; break;
        case 2: r = clampi((tr * r >> 7) + a, 0, 255); g = clampi((tg * g >> 7) + a, 0, 255); b = clampi((tb * b >> 7) + a, 0, 255); a = tcc ? clampi(ta + a, 0, 255) : a; break;
        default: r = clampi((tr * r >> 7) + a, 0, 255); g = clampi((tg * g >> 7) + a, 0, 255); b = clampi((tb * b >> 7) + a, 0, 255); if (tcc) a = ta; break;
        }
    }

    /* alpha test */
    int write_fb = 1, write_z = 1, rgb_only = 0;
    if (test & 1) {
        int aref = (test >> 4) & 255, pass = 1;
        switch ((test >> 1) & 7) {
        case 0: pass = 0; break; case 1: pass = 1; break; case 2: pass = a < aref; break; case 3: pass = a <= aref; break;
        case 4: pass = a == aref; break; case 5: pass = a >= aref; break; case 6: pass = a > aref; break; default: pass = a != aref; break;
        }
        if (!pass) {
            switch ((test >> 12) & 3) { case 0: return; case 1: write_z = 0; break; case 2: write_fb = 0; break; default: write_z = 0; rgb_only = 1; break; }
        }
    }
    /* destination alpha test */
    u32 dst = pix_read(fpsm, fbp, fbw, (u32)x, (u32)y);
    int dr, dg, db, da;
    if (fpsm == CT16 || fpsm == CT16S) { dr = (dst & 31) << 3; dg = ((dst >> 5) & 31) << 3; db = ((dst >> 10) & 31) << 3; da = (dst & 0x8000) ? 0x80 : 0; }
    else { dr = dst & 255; dg = (dst >> 8) & 255; db = (dst >> 16) & 255; da = (fpsm == CT24) ? 0x80 : (int)(dst >> 24); }
    if ((test >> 14) & 1) { int datm = (test >> 15) & 1; if (((da >> 7) & 1) != datm) return; }
    /* depth test */
    if (zmsk == 0 || ((test >> 16) & 1)) {
        u32 zold = pix_read(zpsm, zbp, fbw, (u32)x, (u32)y);
        int zt = (int)((test >> 17) & 3);
        u32 zn = z; if (zpsm == Z24) zn &= 0xFFFFFF; else if (zpsm == Z16 || zpsm == Z16S) zn &= 0xFFFF;
        if ((test >> 16) & 1) {
            if (zt == 0) return;
            if (zt == 2 && zn < zold) return;
            if (zt == 3 && zn <= zold) return;
        }
        if (write_z && !zmsk) pix_write(zpsm, zbp, fbw, (u32)x, (u32)y, zn, 0);
    }
    if (!write_fb) return;
    /* alpha blend */
    if (abe) {
        u64 al = reg[0x42 + ctx];
        int A = al & 3, B = (al >> 2) & 3, C = (al >> 4) & 3, D = (al >> 6) & 3, fix = (al >> 32) & 255;
        int cs[3] = { r, g, b }, cd[3] = { dr, dg, db }, out[3];
        int cc = C == 0 ? a : (C == 1 ? da : fix);
        for (int i = 0; i < 3; i++) {
            int va = A == 0 ? cs[i] : (A == 1 ? cd[i] : 0), vb = B == 0 ? cs[i] : (B == 1 ? cd[i] : 0), vd = D == 0 ? cs[i] : (D == 1 ? cd[i] : 0);
            out[i] = clampi((((va - vb) * cc) >> 7) + vd, 0, 255);
        }
        r = out[0]; g = out[1]; b = out[2];
    }
    u32 pv;
    if (fpsm == CT16 || fpsm == CT16S) pv = (u32)((r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10) | ((a & 0x80) ? 0x8000 : 0));
    else pv = (u32)(r | (g << 8) | (b << 16)) | ((u32)a << 24);
    if (rgb_only) fbmsk |= (fpsm == CT32 ? 0xFF000000u : 0);
    if (fpsm == CT32 || fpsm == CT24) pix_write(fpsm, fbp, fbw, (u32)x, (u32)y, pv, fbmsk);
    else pix_write(fpsm, fbp, fbw, (u32)x, (u32)y, pv, fbmsk & 0xFFFF);
}

/* ---------------------------------------------------------------- primitives */
static void draw_sprite(u32 ctx, const Vtx *a, const Vtx *b, int textured, int fst, int abe) {
    if (textured) note_tex(ctx);
    int x0 = (int)ceilf(fminf(a->x, b->x) - 0.5f), x1 = (int)ceilf(fmaxf(a->x, b->x) - 0.5f);
    int y0 = (int)ceilf(fminf(a->y, b->y) - 0.5f), y1 = (int)ceilf(fmaxf(a->y, b->y) - 0.5f);
    float dx = b->x - a->x, dy = b->y - a->y;
    u64 sc = reg[0x40 + ctx];
    int sx0 = sc & 0x7FF, sx1 = (sc >> 16) & 0x7FF, sy0 = (sc >> 32) & 0x7FF, sy1 = (sc >> 48) & 0x7FF;
    if (x0 < sx0) x0 = sx0; if (y0 < sy0) y0 = sy0; if (x1 > sx1 + 1) x1 = sx1 + 1; if (y1 > sy1 + 1) y1 = sy1 + 1;
    for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) {
        float fx = dx != 0 ? ((x + 0.5f) - a->x) / dx : 0, fy = dy != 0 ? ((y + 0.5f) - a->y) / dy : 0;
        fx = fx < 0 ? 0 : (fx > 1 ? 1 : fx); fy = fy < 0 ? 0 : (fy > 1 ? 1 : fy);
        float s = a->s + (b->s - a->s) * fx, t = a->t + (b->t - a->t) * fy, q = b->q;
        float u = a->u + (b->u - a->u) * fx, v = a->v + (b->v - a->v) * fy;
        if (fst) { s = a->s + (b->s - a->s) * fx; t = a->t + (b->t - a->t) * fy; q = a->q + (b->q - a->q) * fx; }
        fragment(ctx, x, y, b->z, b->r, b->g, b->b, b->a, s, t, q, u, v, textured, fst, abe);
    }
    n_sprite++;
}

static void draw_tri(u32 ctx, const Vtx *v0, const Vtx *v1, const Vtx *v2, int textured, int fst, int gouraud, int abe) {
    if (textured) note_tex(ctx);
    float area = (v1->x - v0->x) * (v2->y - v0->y) - (v2->x - v0->x) * (v1->y - v0->y);
    if (area == 0) return;
    u64 sc = reg[0x40 + ctx];
    int sx0 = sc & 0x7FF, sx1 = (sc >> 16) & 0x7FF, sy0 = (sc >> 32) & 0x7FF, sy1 = (sc >> 48) & 0x7FF;
    float minx = fminf(v0->x, fminf(v1->x, v2->x)), maxx = fmaxf(v0->x, fmaxf(v1->x, v2->x));
    float miny = fminf(v0->y, fminf(v1->y, v2->y)), maxy = fmaxf(v0->y, fmaxf(v1->y, v2->y));
    int x0 = (int)floorf(minx), x1 = (int)ceilf(maxx), y0 = (int)floorf(miny), y1 = (int)ceilf(maxy);
    if (x0 < sx0) x0 = sx0; if (y0 < sy0) y0 = sy0; if (x1 > sx1) x1 = sx1; if (y1 > sy1) y1 = sy1;
    float inv = 1.0f / area;
    for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++) {
        float px = x + 0.5f, py = y + 0.5f;
        float w0 = ((v1->x - px) * (v2->y - py) - (v2->x - px) * (v1->y - py)) * inv;
        float w1 = ((v2->x - px) * (v0->y - py) - (v0->x - px) * (v2->y - py)) * inv;
        float w2 = 1.0f - w0 - w1;
        const float e = -1e-5f;
        if (w0 < e || w1 < e || w2 < e) continue;
        /* top-left-ish: skip pixels exactly on the far edges to avoid double blending */
        if ((w0 == 0 && area < 0) || (w1 == 0 && area < 0) || (w2 == 0 && area < 0)) continue;
        float r, g, b, a;
        if (gouraud) { r = w0 * v0->r + w1 * v1->r + w2 * v2->r; g = w0 * v0->g + w1 * v1->g + w2 * v2->g; b = w0 * v0->b + w1 * v1->b + w2 * v2->b; a = w0 * v0->a + w1 * v1->a + w2 * v2->a; }
        else { r = v2->r; g = v2->g; b = v2->b; a = v2->a; }
        float s = w0 * v0->s + w1 * v1->s + w2 * v2->s, t = w0 * v0->t + w1 * v1->t + w2 * v2->t, q = w0 * v0->q + w1 * v1->q + w2 * v2->q;
        float u = w0 * v0->u + w1 * v1->u + w2 * v2->u, v = w0 * v0->v + w1 * v1->v + w2 * v2->v;
        float zf = w0 * (float)v0->z + w1 * (float)v1->z + w2 * (float)v2->z;
        fragment(ctx, x, y, (u32)(zf < 0 ? 0 : zf), r, g, b, a, s, t, q, u, v, textured, fst, abe);
    }
    n_tri++;
}

static void draw_line(u32 ctx, const Vtx *a, const Vtx *b, int textured, int fst, int abe) {
    float dx = b->x - a->x, dy = b->y - a->y;
    int n = (int)ceilf(fmaxf(fabsf(dx), fabsf(dy))); if (n < 1) n = 1;
    for (int i = 0; i <= n; i++) {
        float f = (float)i / n;
        fragment(ctx, (int)floorf(a->x + dx * f), (int)floorf(a->y + dy * f), b->z, a->r + (b->r - a->r) * f, a->g + (b->g - a->g) * f,
                 a->b + (b->b - a->b) * f, a->a + (b->a - a->a) * f, a->s + (b->s - a->s) * f, a->t + (b->t - a->t) * f, a->q + (b->q - a->q) * f,
                 a->u + (b->u - a->u) * f, a->v + (b->v - a->v) * f, textured, fst, abe);
    }
    n_line++;
}

static u64 last_xyz;
static void vertex(u64 data, int is_draw, int is_xyzf) {
    u32 ctx = (u32)((prim >> 9) & 1);
    u64 off = reg[0x18 + ctx];
    float ox = (float)(off & 0xFFFF) / 16.0f, oy = (float)((off >> 32) & 0xFFFF) / 16.0f;
    Vtx v;
    v.x = (float)(data & 0xFFFF) / 16.0f - ox;
    v.y = (float)((data >> 16) & 0xFFFF) / 16.0f - oy;
    v.z = is_xyzf ? (u32)((data >> 32) & 0xFFFFFF) : (u32)(data >> 32);
    v.r = (float)(rgbaq_lo & 255); v.g = (float)((rgbaq_lo >> 8) & 255); v.b = (float)((rgbaq_lo >> 16) & 255); v.a = (float)((rgbaq_lo >> 24) & 255);
    v.s = cur_s; v.t = cur_t; v.q = q_cur; v.u = cur_u; v.v = cur_v;
    last_xyz = data;
    n_vertices++;
    u32 type = (u32)(prim & 7);
    if (log_left > 0 && is_draw) {
        log_left--;
        fprintf(stderr, "draw prim=%03llx ctx=%u v=(%.1f,%.1f z=%x) rgba=%02x%02x%02x%02x st=(%g,%g,%g) uv=(%g,%g) frame=%016llx alpha=%016llx test=%016llx zbuf=%016llx tex0=%016llx\n",
                (unsigned long long)prim, ctx, v.x, v.y, v.z, (u32)v.r, (u32)v.g, (u32)v.b, (u32)v.a, v.s, v.t, v.q, v.u, v.v,
                (unsigned long long)reg[0x4C + ctx], (unsigned long long)reg[0x42 + ctx], (unsigned long long)reg[0x47 + ctx], (unsigned long long)reg[0x4E + ctx], (unsigned long long)reg[0x06 + ctx]);
    }
    int tme = (prim >> 4) & 1, fst = (prim >> 8) & 1, iip = (prim >> 3) & 1, abe = (prim >> 6) & 1;
    switch (type) {
    case 0: vq[0] = v; vcount = 1; if (is_draw) { fragment(ctx, (int)floorf(v.x), (int)floorf(v.y), v.z, v.r, v.g, v.b, v.a, v.s, v.t, v.q, v.u, v.v, tme, fst, abe); n_point++; } vcount = 0; break;
    case 1: vq[vcount++] = v; if (vcount == 2) { if (is_draw) draw_line(ctx, &vq[0], &vq[1], tme, fst, abe); vcount = 0; } break;
    case 2: if (vcount < 2) vq[vcount++] = v; else { vq[0] = vq[1]; vq[1] = v; }
            if (vcount == 2 && is_draw) draw_line(ctx, &vq[0], &vq[1], tme, fst, abe); break;
    case 3: vq[vcount++] = v; if (vcount == 3) { if (is_draw) draw_tri(ctx, &vq[0], &vq[1], &vq[2], tme, fst, iip, abe); vcount = 0; } break;
    case 4: if (vcount < 3) vq[vcount++] = v; else { vq[0] = vq[1]; vq[1] = vq[2]; vq[2] = v; }
            if (vcount == 3 && is_draw) draw_tri(ctx, &vq[0], &vq[1], &vq[2], tme, fst, iip, abe); break;
    case 5: if (vcount < 3) vq[vcount++] = v; else { vq[1] = vq[2]; vq[2] = v; }
            if (vcount == 3 && is_draw) draw_tri(ctx, &vq[0], &vq[1], &vq[2], tme, fst, iip, abe); break;
    case 6: vq[vcount++] = v; if (vcount == 2) { if (is_draw) draw_sprite(ctx, &vq[0], &vq[1], tme, fst, abe); vcount = 0; } break;
    default: break;
    }
}

/* ---------------------------------------------------------------- register interface */
void gs_write_reg(u8 r, u64 data) {
    r &= 0x7F;
    n_writes++;
    switch (r) {
    case 0x00: prim = data & 0x7FF; vcount = 0; n_prims++; reg[0] = data; return;
    case 0x01: rgbaq_lo = data & 0xFFFFFFFFull; { u32 qb = (u32)(data >> 32); if (qb) gs_set_q(qb); } return;
    case 0x02: { u32 sb = (u32)data, tb = (u32)(data >> 32); memcpy(&cur_s, &sb, 4); memcpy(&cur_t, &tb, 4); return; }
    case 0x03: cur_u = (float)(data & 0x3FFF) / 16.0f; cur_v = (float)((data >> 16) & 0x3FFF) / 16.0f; return;
    case 0x04: vertex(data, 1, 1); return;
    case 0x05: vertex(data, 1, 0); return;
    case 0x0C: vertex(data, 0, 1); return;
    case 0x0D: vertex(data, 0, 0); return;
    case 0x53: reg[r] = data; start_transfer(); return;
    case 0x54: { u8 b[8]; memcpy(b, &data, 8); gs_write_image(b, 8); return; }
    default: reg[r] = data; return;
    }
}

/* ---------------------------------------------------------------- output */
extern const u8 *ee_gs_priv(void);

static u32 crc_tab[256]; static int crc_init;
static u32 crc32_upd(u32 c, const u8 *p, size_t n) {
    if (!crc_init) { for (u32 i = 0; i < 256; i++) { u32 x = i; for (int k = 0; k < 8; k++) x = (x & 1) ? 0xEDB88320u ^ (x >> 1) : x >> 1; crc_tab[i] = x; } crc_init = 1; }
    for (size_t i = 0; i < n; i++) c = crc_tab[(c ^ p[i]) & 255] ^ (c >> 8);
    return c;
}
static void put32be(u8 *p, u32 v) { p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v; }
static void chunk(FILE *f, const char *type, const u8 *d, u32 n) {
    u8 h[8]; put32be(h, n); memcpy(h + 4, type, 4); fwrite(h, 1, 8, f);
    if (n) fwrite(d, 1, n, f);
    u32 c = crc32_upd(0xFFFFFFFFu, (const u8 *)type, 4); c = crc32_upd(c, d, n) ^ 0xFFFFFFFFu;
    u8 t[4]; put32be(t, c); fwrite(t, 1, 4, f);
}
static int write_png(const char *path, const u8 *rgb, u32 w, u32 h) {
    FILE *f = fopen(path, "wb"); if (!f) return 0;
    static const u8 sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    fwrite(sig, 1, 8, f);
    u8 ih[13]; put32be(ih, w); put32be(ih + 4, h); ih[8] = 8; ih[9] = 2; ih[10] = ih[11] = ih[12] = 0;
    chunk(f, "IHDR", ih, 13);
    size_t raw = (size_t)h * (1 + (size_t)w * 3);
    u8 *buf = malloc(raw + raw / 65535 * 5 + 64), *o = buf;
    *o++ = 0x78; *o++ = 0x01;
    u32 a1 = 1, a2 = 0;
    u8 *rawbuf = malloc(raw);
    for (u32 y = 0; y < h; y++) { rawbuf[y * (1 + w * 3)] = 0; memcpy(rawbuf + y * (1 + w * 3) + 1, rgb + (size_t)y * w * 3, (size_t)w * 3); }
    for (size_t i = 0; i < raw; i++) { a1 = (a1 + rawbuf[i]) % 65521; a2 = (a2 + a1) % 65521; }
    for (size_t pos = 0; pos < raw;) {
        size_t n = raw - pos > 65535 ? 65535 : raw - pos;
        *o++ = (pos + n >= raw) ? 1 : 0; *o++ = (u8)n; *o++ = (u8)(n >> 8); *o++ = (u8)~n; *o++ = (u8)(~n >> 8);
        memcpy(o, rawbuf + pos, n); o += n; pos += n;
    }
    put32be(o, (a2 << 16) | a1); o += 4;
    chunk(f, "IDAT", buf, (u32)(o - buf));
    chunk(f, "IEND", NULL, 0);
    fclose(f); free(buf); free(rawbuf);
    return 1;
}

void gs_dump_png(const char *path) {
    const u8 *pr = ee_gs_priv();
    u64 pmode, fb, disp;
    memcpy(&pmode, pr + 0x00, 8);
    int use2 = !(pmode & 1) && (pmode & 2);
    memcpy(&fb, pr + (use2 ? 0x90 : 0x70), 8);
    memcpy(&disp, pr + (use2 ? 0xA0 : 0x80), 8);
    u32 fbp = (fb & 0x1FF) * 32, fbw = (fb >> 9) & 0x3F, psm = (fb >> 15) & 0x1F;
    u32 dbx = (fb >> 32) & 0x7FF, dby = (fb >> 43) & 0x7FF;
    u32 magh = (disp >> 23) & 15, magv = (disp >> 27) & 3, dw = (disp >> 32) & 0xFFF, dh = (disp >> 44) & 0x7FF;
    u32 w = (dw + 1) / (magh + 1), h = (dh + 1) / (magv + 1);
    if (!w || w > 1024) w = fbw * 64; if (!h || h > 1024) h = 448;
    u8 *rgb = malloc((size_t)w * h * 3);
    for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) {
        u32 v = pix_read(psm == 0 ? CT32 : (psm == 1 ? CT24 : (psm == 2 ? CT16 : CT16S)), fbp, fbw, dbx + x, dby + y);
        u8 *o = rgb + ((size_t)y * w + x) * 3;
        if (psm >= 2) { o[0] = (u8)((v & 31) << 3); o[1] = (u8)(((v >> 5) & 31) << 3); o[2] = (u8)(((v >> 10) & 31) << 3); }
        else { o[0] = (u8)v; o[1] = (u8)(v >> 8); o[2] = (u8)(v >> 16); }
    }
    write_png(path, rgb, w, h);
    free(rgb);
    fprintf(stderr, "png: %s (%ux%u fb=%x fbw=%u psm=%u)\n", path, w, h, fbp, fbw, psm);
}

/* debug: dump a texture-memory region as a CT32 image */
void gs_dump_vram_png(const char *path, u32 base_blocks, u32 bw, u32 w, u32 h) {
    u8 *rgb = malloc((size_t)w * h * 3);
    for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) {
        u32 v = pix_read(CT32, base_blocks, bw, x, y); u8 *o = rgb + ((size_t)y * w + x) * 3;
        o[0] = (u8)v; o[1] = (u8)(v >> 8); o[2] = (u8)(v >> 16);
    }
    write_png(path, rgb, w, h); free(rgb);
}

static void dump_tex_png(u32 ctx, const char *path) {
    u64 t0 = reg[0x06 + ctx];
    u32 w = 1u << ((t0 >> 26) & 15), h = 1u << ((t0 >> 30) & 15);
    if (w > 512) w = 512; if (h > 512) h = 512;
    u32 ow = w + 40;                                   /* texture + a 16x16 CLUT strip to the right */
    u8 *rgb = calloc((size_t)ow * h * 3, 1);
    for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) {
        int r, g, b, a; texel(ctx, (int)x, (int)y, &r, &g, &b, &a);
        u8 *o = rgb + ((size_t)y * ow + x) * 3; o[0] = (u8)r; o[1] = (u8)g; o[2] = (u8)b;
    }
    u32 psm = (t0 >> 20) & 63;
    if (psm == T8 || psm == T4 || psm == T8H || psm == T4HL || psm == T4HH) {
        u32 n = (psm == T8 || psm == T8H) ? 256 : 16;
        for (u32 i = 0; i < n && i < 256; i++) {
            u32 e = clut_entry(t0, 0, i); int r, g, b;
            if (e & 0x80000000u) { r = (e & 31) << 3; g = ((e >> 5) & 31) << 3; b = ((e >> 10) & 31) << 3; } else { r = e & 255; g = (e >> 8) & 255; b = (e >> 16) & 255; }
            for (u32 dy = 0; dy < 2; dy++) for (u32 dx = 0; dx < 2; dx++) {
                u32 xx = w + 4 + (i & 15) * 2 + dx, yy = (i >> 4) * 2 + dy; if (yy >= h) continue;
                u8 *o = rgb + ((size_t)yy * ow + xx) * 3; o[0] = (u8)r; o[1] = (u8)g; o[2] = (u8)b;
            }
        }
    }
    write_png(path, rgb, ow, h); free(rgb);
}

void gs_print_stats(void) {
    fprintf(stderr, "gs: %llu reg writes, %llu PRIM, %llu vertices, %llu image bytes\n",
            (unsigned long long)n_writes, (unsigned long long)n_prims, (unsigned long long)n_vertices, (unsigned long long)n_image_bytes);
    fprintf(stderr, "gs raster: %llu tri, %llu sprite, %llu line, %llu point, %llu pixels\n",
            (unsigned long long)n_tri, (unsigned long long)n_sprite, (unsigned long long)n_line, (unsigned long long)n_point, (unsigned long long)n_pix);
}

void gs_print_texuse(void) {
    for (int i = 0; i < ntexuse; i++) {
        u64 t = texuse[i].tex0;
        fprintf(stderr, "tex tbp=%04x tbw=%u psm=%u %ux%u tcc=%u tfun=%u cbp=%04x cpsm=%u csa=%u draws=%llu px=%llu\n", (u32)(t & 0x3FFF), (u32)((t >> 14) & 63), (u32)((t >> 20) & 63),
                1 << ((t >> 26) & 15), 1 << ((t >> 30) & 15), (u32)((t >> 34) & 1), (u32)((t >> 35) & 3), (u32)((t >> 37) & 0x3FFF), (u32)((t >> 51) & 15), (u32)((t >> 56) & 31),
                (unsigned long long)texuse[i].draws, (unsigned long long)texuse[i].pixels);
    }
}

/* whole local memory as a 1024-wide CT32 picture (what was uploaded, regardless of format) */
void gs_dump_vram_all(const char *path) { gs_dump_vram_png(path, 0, 16, 1024, 1024); }

/* self test of the addressing: every pixel of a page maps to a distinct word/halfword/byte/nibble */
int gs_selftest(void) {
    int bad = 0;
    static u8 seen[1 << 20];
    memset(seen, 0, sizeof seen);
    for (u32 y = 0; y < 32; y++) for (u32 x = 0; x < 64; x++) { u32 w = w32(0, 1, x, y, 0); if (w >= 2048 || seen[w]++) bad++; }
    memset(seen, 0, sizeof seen);
    for (u32 y = 0; y < 64; y++) for (u32 x = 0; x < 64; x++) { u32 w = h16(0, 1, x, y, 0, 0); if (w >= 4096 || seen[w]++) bad++; }
    memset(seen, 0, sizeof seen);
    for (u32 y = 0; y < 64; y++) for (u32 x = 0; x < 128; x++) { u32 w = b8(0, 2, x, y); if (w >= 8192 || seen[w]++) bad++; }
    memset(seen, 0, sizeof seen);
    for (u32 y = 0; y < 128; y++) for (u32 x = 0; x < 128; x++) { u32 w = n4(0, 2, x, y); if (w >= 16384 || seen[w & 0xFFFF]++) bad++; }
    fprintf(stderr, "gs selftest: %d collisions\n", bad);
    return bad;
}
