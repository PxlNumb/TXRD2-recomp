/* PS2 EE kernel services (threads, semaphores, heap) for recompiled code. */
#ifndef EE_KERNEL_H
#define EE_KERNEL_H

#include "r5900.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Call once before running guest code. `main_ctx` becomes the main thread (id 1). */
void ee_kernel_init(R5900Ctx *main_ctx);

/* Called with every syscall number the kernel does not implement (default: log once). */
void ee_kernel_unknown_syscall(R5900Ctx *c, int call, int from_interrupt);

/* Called when every thread is blocked and nothing can wake them (default: report + exit). */
void ee_kernel_deadlock(void);

/* Interrupt-style events driven by the host (e.g. a 60 Hz timer): run INTC handlers for
 * `cause` (0 = GS, 2 = VBLANK start, 3 = VBLANK end, ...) and set the VSync flags. */
void ee_kernel_raise_intc(R5900Ctx *c, int cause);

/* Introspection for tests. */
int ee_kernel_current_thread_id(void);
u32 ee_kernel_heap_end(void);

#ifdef __cplusplus
}
#endif
#endif
