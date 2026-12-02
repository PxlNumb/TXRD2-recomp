/* HLE of the IOP-side RPC servers the game talks to.  Each one answers the way the real
 * IRX module would, as far as the game's own checks show (see docs/NOTES.md). */
#include <stdio.h>
#include "ee_sif.h"

/* Logitech wheel driver (lgDev.irx), id 0x046D046D.
 * cmd 12 = init: reply buffer word[1] must be the driver version 0x010B2400
 * (liblgdev checks for exactly that, mask 0xFFFF0000 == 0x010B0000 gives a warning only). */
static s32 lgdev(R5900Ctx *c, u32 num, u32 send, u32 ssize, u32 recv, u32 rsize) {
    (void)send; (void)ssize;
    for (u32 i = 0; i < rsize; i++) ee_wr8(c, recv + i, 0);
    if (num == 12 && rsize >= 8) ee_wr32(c, recv + 4, 0x010B2400u);
    else fprintf(stderr, "lgdev: cmd %u (zero reply)\n", num);
    return 0;
}

void ee_iop_services_init(void) {
    ee_sif_register(0x046D046Du, lgdev);
}
