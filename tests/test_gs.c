/* Synthetic test of the software GS: texture upload (CT32 and CT8+CLUT), textured sprite, Gouraud triangle,
 * alpha blend.  Writes test_gs.png.   cc -Iruntime/include tests/test_gs.c runtime/src/gs.c runtime/src/gif.c -lm */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "ee_gs.h"

static unsigned char priv[0x2000];
const unsigned char *ee_gs_priv(void) { return priv; }

typedef unsigned long long u64_;
static void tag(int nloop, int eop, int flg, int nreg, u64_ regs) {
    u64_ q[2] = { (u64_)nloop | ((u64_)eop << 15) | ((u64_)flg << 58) | ((u64_)nreg << 60), regs };
    gif_process((unsigned char *)q, 16, 3);
}
static void ad(u64_ d, int r) { u64_ q[2] = { d, (u64_)r }; gif_process((unsigned char *)q, 16, 3); }
static void upload(int dbp, int dbw, int psm, int x, int y, int w, int h, const unsigned char *data, int bytes) {
    tag(4, 0, 0, 1, 0xE);
    ad(((u64_)dbp << 32) | ((u64_)dbw << 48) | ((u64_)psm << 56), 0x50);
    ad(((u64_)x << 32) | ((u64_)y << 48), 0x51);
    ad((u64_)w | ((u64_)h << 32), 0x52);
    ad(0, 0x53);
    tag((bytes + 15) / 16, 1, 2, 0, 0);
    unsigned char *b = calloc(1, (bytes + 15) / 16 * 16); memcpy(b, data, bytes);
    gif_process(b, (bytes + 15) / 16 * 16, 3); free(b);
}
int main(void) {
    int bad = gs_selftest();
    /* display: PMODE EN1, DISPFB1 fbp 0 fbw 10 psm 0, DISPLAY1 640x448 (MAGH 3) */
    u64_ pm = 1; memcpy(priv + 0x00, &pm, 8);
    u64_ fb = 0 | (10ull << 9); memcpy(priv + 0x70, &fb, 8);
    u64_ dp = (3ull << 23) | (2559ull << 32) | (447ull << 44); memcpy(priv + 0x80, &dp, 8);

    tag(8, 0, 0, 1, 0xE);
    ad(0 | (10ull << 16) | (0ull << 24), 0x4C);                         /* FRAME_1 */
    ad(0 | (639ull << 16) | (0ull << 32) | (447ull << 48), 0x40);       /* SCISSOR_1 -- bits: x0,x1,y0,y1 */
    ad(0x80ull << 0, 0x4E);                                              /* ZBUF_1: zbp 0x80 psm 32, ZMSK=0 */
    ad(0, 0x18);                                                         /* XYOFFSET_1 = 0 */
    ad(0, 0x47);                                                         /* TEST_1: all off */
    ad(0x44, 0x42);                                                      /* ALPHA_1: (Cs-Cd)*As+Cd */
    ad(1, 0x46);                                                         /* COLCLAMP */
    ad(0, 0x45);

    /* clear: sprite 0..640 x 0..448 dark blue */
    tag(4, 0, 0, 1, 0xE);
    ad(6, 0x00); ad(0xFF602010ull, 0x01);
    ad((0ull) | (0ull << 16), 0x05); ad((640ull * 16) | ((448ull * 16) << 16), 0x05);

    /* 64x64 CT32 texture: checker + gradient, at block 0x2000 */
    static unsigned char tex[64 * 64 * 4];
    for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++) {
        unsigned char *p = tex + (y * 64 + x) * 4;
        int c = ((x >> 3) ^ (y >> 3)) & 1;
        p[0] = (unsigned char)(c ? 255 : x * 4); p[1] = (unsigned char)(c ? 255 : y * 4); p[2] = (unsigned char)(c ? 0 : 128); p[3] = 0x80;
    }
    upload(0x2000, 1, 0, 0, 0, 64, 64, tex, sizeof tex);
    /* 32x32 T8 texture with a 256 entry CT32 CLUT */
    static unsigned char idx[32 * 32], clut[256 * 4];
    for (int i = 0; i < 256; i++) { clut[i * 4] = (unsigned char)i; clut[i * 4 + 1] = (unsigned char)(255 - i); clut[i * 4 + 2] = 64; clut[i * 4 + 3] = 0x80; }
    for (int y = 0; y < 32; y++) for (int x = 0; x < 32; x++) idx[y * 32 + x] = (unsigned char)((x + y) * 4);
    /* CLUT at block 0x2100: 16x16 CT32 stored with CSM1 layout, entry i at swapped index */
    static unsigned char cl_img[256 * 4];
    for (int i = 0; i < 256; i++) { int j = (i & ~0x18) | ((i & 8) << 1) | ((i & 16) >> 1); memcpy(cl_img + j * 4, clut + i * 4, 4); }
    upload(0x2100, 1, 0, 0, 0, 16, 16, cl_img, sizeof cl_img);
    upload(0x2200, 1, 19, 0, 0, 32, 32, idx, sizeof idx);

    /* textured sprite, CT32 texture, UV mode, at (50,50)-(306,306) 4x zoom */
    tag(9, 1, 0, 1, 0xE);
    ad(0x2000ull | (1ull << 14) | (0ull << 20) | (6ull << 26) | (6ull << 30) | (1ull << 34) | (1ull << 35), 0x06);   /* TEX0_1: TCC=1 DECAL */
    ad(0, 0x08); ad(0, 0x14);
    ad(6 | (1ull << 4), 0x00);
    ad(0x80808080ull, 0x01);
    ad(0, 0x03); ad((50ull * 16) | ((50ull * 16) << 16), 0x05);
    ad((64ull * 16) | ((64ull * 16) << 16), 0x03); ad((306ull * 16) | ((306ull * 16) << 16), 0x05);

    /* T8 + CLUT sprite at (330,50)-(458,178) */
    tag(7, 1, 0, 1, 0xE);
    ad(0x2200ull | (1ull << 14) | (19ull << 20) | (5ull << 26) | (5ull << 30) | (1ull << 34) | (1ull << 35) | (0x2100ull << 37), 0x06);
    ad(6 | (1ull << 4), 0x00);
    ad(0, 0x03); ad((330ull * 16) | ((50ull * 16) << 16), 0x05);
    ad((32ull * 16) | ((32ull * 16) << 16), 0x03); ad((458ull * 16) | ((178ull * 16) << 16), 0x05);
    ad(0, 0x00);

    /* Gouraud triangle with alpha */
    tag(8, 1, 0, 1, 0xE);
    ad(3 | (1ull << 3) | (1ull << 6), 0x00);
    ad(0xFF0000FFull, 0x01); ad((100ull * 16) | ((400ull * 16) << 16), 0x05);
    ad(0xFF00FF00ull, 0x01); ad((300ull * 16) | ((330ull * 16) << 16), 0x05);
    ad(0x4000FF00ull | 0xFF0000ull, 0x01); ad((500ull * 16) | ((420ull * 16) << 16), 0x05);
    ad(0, 0x00);
    gs_dump_png("test_gs.png");
    gs_print_stats();
    return bad != 0;
}
