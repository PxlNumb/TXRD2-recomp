#ifndef EE_SIF_H
#define EE_SIF_H
#include "r5900.h"
/* RPC server handler: returns <0 on error, else 0. send/recv are guest addresses. */
typedef s32 (*SifRpcHandler)(R5900Ctx *c, u32 number, u32 send, u32 ssize, u32 recv, u32 rsize);
void ee_sif_register(u32 id, SifRpcHandler fn);
void ee_cdvd_set_dir(const char *dir);
void ee_cdvd_init(void);
void ee_iop_services_init(void);   /* registers all HLE IOP services */
#endif
