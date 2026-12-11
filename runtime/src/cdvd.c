/* CDVD simulation (libcdvd RPC servers of the IOP): files come from a host directory.
 *
 * The game addresses data by LSN.  Files are given synthetic LSNs the first time they are looked
 * up with sceCdSearchFile; reads by LSN are mapped back to (file, offset).
 * Disc directory: --disc DIR on the command line, or env TXRD2_DISC (default: the ELF's folder).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "ee_sif.h"

#define MAX_FILES 512
#define SECTOR 2048u
typedef struct { char name[256]; char path[512]; u32 lsn, sectors; u64 size; } DiscFile;
static DiscFile files[MAX_FILES];
static int nfiles;
static u32 next_lsn = 1000;
static char disc_dir[400] = ".";
static int tracing = -1;

void ee_cdvd_set_dir(const char *d) { snprintf(disc_dir, sizeof disc_dir, "%s", d); }

/* "\\MOV\\MV0\\00_OP.PSS;1" -> "MOV/MV0/00_OP.PSS" (full relative path, upper case, '/' separators) */
static void norm(char *dst, const char *src, size_t n) {
    size_t j = 0;
    while (*src == '\\' || *src == '/') src++;
    for (; *src && j + 1 < n; src++) {
        if (*src == ';') break;
        dst[j++] = (*src == '\\') ? '/' : (char)toupper((unsigned char)*src);
    }
    dst[j] = 0;
}

static int try_open(const char *rel, char *path, size_t pn) {
    char low[256];
    size_t k = 0;
    for (; rel[k] && k < 255; k++) low[k] = (char)tolower((unsigned char)rel[k]);
    low[k] = 0;
    const char *cands[2] = { rel, low };
    for (int i = 0; i < 2; i++) {
        snprintf(path, pn, "%s/%s", disc_dir, cands[i]);
        FILE *f = fopen(path, "rb");
        if (f) { fclose(f); return 1; }
    }
    /* last resort: same file name directly in the disc folder (flat layout) */
    const char *base = strrchr(rel, '/');
    base = base ? base + 1 : rel;
    for (int i = 0; i < 2; i++) {
        char b[128]; size_t m = 0;
        for (; base[m] && m < 127; m++) b[m] = i ? (char)tolower((unsigned char)base[m]) : base[m];
        b[m] = 0;
        snprintf(path, pn, "%s/%s", disc_dir, b);
        FILE *f = fopen(path, "rb");
        if (f) { fclose(f); return 1; }
    }
    return 0;
}

static DiscFile *lookup(const char *name) {
    char n[256];
    norm(n, name, sizeof n);
    for (int i = 0; i < nfiles; i++) if (!strcmp(files[i].name, n)) return &files[i];
    if (nfiles >= MAX_FILES) return 0;
    char path[512];
    if (!try_open(n, path, sizeof path)) return 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long long sz = (long long)ftell(f);
    fclose(f);
    DiscFile *d = &files[nfiles++];
    snprintf(d->name, sizeof d->name, "%s", n);
    snprintf(d->path, sizeof d->path, "%s", path);
    d->size = (u64)sz;
    d->sectors = (u32)((sz + SECTOR - 1) / SECTOR);
    d->lsn = next_lsn;
    next_lsn += d->sectors + 16;
    return d;
}

/* read `sectors` sectors starting at lsn into guest memory; returns 1 on success */
static int read_sectors(R5900Ctx *c, u32 lsn, u32 sectors, u32 dst) {
    for (u32 s = 0; s < sectors; s++) {
        DiscFile *d = 0;
        for (int i = 0; i < nfiles; i++)
            if (lsn + s >= files[i].lsn && lsn + s < files[i].lsn + files[i].sectors) d = &files[i];
        u8 buf[SECTOR];
        memset(buf, 0, sizeof buf);
        if (d) {
            FILE *f = fopen(d->path, "rb");
            if (f) {
#ifdef _WIN32
                _fseeki64(f, (long long)(lsn + s - d->lsn) * SECTOR, SEEK_SET);
#else
                fseeko(f, (long long)(lsn + s - d->lsn) * SECTOR, SEEK_SET);
#endif
                size_t got = fread(buf, 1, SECTOR, f);
                (void)got;
                fclose(f);
            }
        } else {
            fprintf(stderr, "cdvd: read of unmapped LSN %u\n", lsn + s);
            return 0;
        }
        for (u32 i = 0; i < SECTOR; i++) ee_wr8(c, dst + s * SECTOR + i, buf[i]);
    }
    return 1;
}

static void dump(R5900Ctx *c, const char *what, u32 num, u32 send, u32 ssize) {
    fprintf(stderr, "cdvd: %s #%u send:", what, num);
    for (u32 i = 0; i < ssize && i < 48; i += 4) fprintf(stderr, " %08x", ee_rd32(c, send + i));
    fprintf(stderr, "\n");
}

static void clear(R5900Ctx *c, u32 recv, u32 rsize) { for (u32 i = 0; i < rsize; i++) ee_wr8(c, recv + i, 0); }

/* 0x80000595: N commands.  1 = read.  14 = sync/status (0 = not busy). */
static s32 cd_ncmd(R5900Ctx *c, u32 num, u32 send, u32 ssize, u32 recv, u32 rsize) {
    clear(c, recv, rsize);
    switch (num) {
    case 1: {
        u32 lsn = ee_rd32(c, send), n = ee_rd32(c, send + 4), buf = ee_rd32(c, send + 8);
        if (tracing) fprintf(stderr, "cdvd: read lsn=%u sectors=%u -> %08x\n", lsn, n, buf);
        int ok = read_sectors(c, lsn, n, buf);
        if (tracing && n) fprintf(stderr, "cdvd:   -> ok=%d first words %08x %08x %08x\n", ok, ee_rd32(c, buf), ee_rd32(c, buf + 4), ee_rd32(c, buf + 8));
        if (rsize >= 4) ee_wr32(c, recv, ok ? 1 : 0);
        break;
    }
    case 6: break;                                                /* sceCdSync: result 0 = not busy (all commands complete instantly) */
    case 14: break;                                               /* not busy */
    default: dump(c, "ncmd", num, send, ssize); if (rsize >= 4) ee_wr32(c, recv, 1);
    }
    return 0;
}

/* 0x80000593: S commands (status/config).  Success = 1. */
static s32 cd_scmd(R5900Ctx *c, u32 num, u32 send, u32 ssize, u32 recv, u32 rsize) {
    clear(c, recv, rsize);
    if (tracing) dump(c, "scmd", num, send, ssize);
    u32 v = getenv("CDD") ? (u32)strtoul(getenv("CDD"), 0, 0) : 0;
    if (num == 3) v = 0x14;                                       /* sceCdGetDiskType: SCECdPS2DVD */
    if (rsize >= 4) ee_wr32(c, recv, v);
    return 0;
}

/* 0x80000597: search file.  send: sceCdlFILE (0x24 bytes?) + name; layout verified by log. */
static s32 cd_search(R5900Ctx *c, u32 num, u32 send, u32 ssize, u32 recv, u32 rsize) {
    (void)num; (void)ssize;
    /* ps2sdk layout: file (lsn,size,name[16],date[8]) at +0, then name[256] at +0x24 ... (see log) */
    char name[256];
    u32 i = 0;
    for (; i < 255; i++) { name[i] = (char)ee_rd8(c, send + 0x24 + i); if (!name[i]) break; }
    name[i] = 0;
    DiscFile *d = lookup(name);
    if (tracing) fprintf(stderr, "cdvd: search \"%s\" -> %s lsn=%u\n", name, d ? "found" : "NOT FOUND", d ? d->lsn : 0);
    /* The game copies the sceCdlFILE back out of the SEND buffer (IOP writes in place);
       the recv word (rsize==4) is the found flag. */
    if (rsize >= 4) ee_wr32(c, recv, d ? 1 : 0);
    if (!d) return 0;
    ee_wr32(c, send, d->lsn);
    ee_wr32(c, send + 4, (u32)d->size);
    return 0;
}

/* 0x8000059a: disc ready -> 2 (SCECdComplete) */
static s32 cd_diskready(R5900Ctx *c, u32 num, u32 send, u32 ssize, u32 recv, u32 rsize) {
    (void)num; (void)send; (void)ssize;
    clear(c, recv, rsize);
    if (rsize >= 4) ee_wr32(c, recv, 2);
    return 0;
}

static s32 cd_init(R5900Ctx *c, u32 num, u32 send, u32 ssize, u32 recv, u32 rsize) {
    (void)num; (void)send; (void)ssize;
    clear(c, recv, rsize);
    if (rsize >= 4) ee_wr32(c, recv, 1);
    return 0;
}

void ee_cdvd_init(void) {
    tracing = getenv("EE_TRACE_CD") != 0;
    ee_sif_register(0x80000592u, cd_init);
    ee_sif_register(0x80000593u, cd_scmd);
    ee_sif_register(0x80000595u, cd_ncmd);
    ee_sif_register(0x80000597u, cd_search);
    ee_sif_register(0x8000059Au, cd_diskready);
    ee_sif_register(0x8000059Cu, cd_diskready);              /* sceCdDiskReady (RPC id seen in the game) */
}
