/* Indirect calls into recompiled code: binary search of the generated table. */
#include "r5900.h"

void ee_call(R5900Ctx *c, u32 addr) {
    u32 lo = 0, hi = ee_func_count;
    while (lo < hi) {
        u32 mid = (lo + hi) >> 1;
        u32 a = ee_func_table[mid].addr;
        if (a == addr) {
            ee_func_table[mid].fn(c);
            return;
        }
        if (a < addr) lo = mid + 1;
        else hi = mid;
    }
    /* Not a recompiled entry point: the runtime decides what to do
     * (log + abort for now; an interpreter fallback could go here). */
    ee_unimplemented(c, 0, addr);
}
