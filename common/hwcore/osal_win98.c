/* osal_win98.c - OSAL implementation for Windows 98 WDM drivers (NTKERN exports only) */
#include "../win98_wdm.h"
#include "osal.h"
#include <stdarg.h>

/* Track contiguous allocations' sizes is unnecessary: MmFreeContiguousMemory takes VA only. */

void *osal_dma_alloc(size_t size, size_t align, uint64_t *phys) {
    PHYSICAL_ADDRESS high;
    PVOID va;
    if (size == 0 || align > PAGE_SIZE || size > (SIZE_T)-PAGE_SIZE) {
        return NULL;
    }
    high.QuadPart = 0xFFFFFFFFLL;
    va = MmAllocateContiguousMemory((size + PAGE_SIZE - 1) & ~(SIZE_T)(PAGE_SIZE - 1), high);
    if (!va) return NULL;
    RtlZeroMemory(va, size);
    if (phys) *phys = (uint64_t)MmGetPhysicalAddress(va).QuadPart;
    return va;
}

void osal_dma_free(void *va, size_t size) {
    (void)size;
    if (va) MmFreeContiguousMemory(va);
}

void *osal_alloc(size_t size) { return W98AllocNonPaged(size); }
void  osal_free(void *p) { W98Free(p); }

uint64_t osal_virt_to_phys(const void *va) {
    return (uint64_t)MmGetPhysicalAddress((PVOID)va).QuadPart;
}

void osal_udelay(uint32_t us) {
    /* KeStallExecutionProcessor is only accurate for short stalls; chunk it */
    while (us > 50) { KeStallExecutionProcessor(50); us -= 50; }
    if (us) KeStallExecutionProcessor(us);
}

void osal_mdelay(uint32_t ms) { while (ms--) osal_udelay(1000); }

void osal_log(const char *fmt, ...) {
#if DBG
    /* DbgPrint is variadic; forward a fixed number of arguments (Win98 has no vDbgPrintEx) */
    va_list ap;
    ULONG a[6];
    int i;
    va_start(ap, fmt);
    for (i = 0; i < 6; i++) a[i] = va_arg(ap, ULONG);
    va_end(ap);
    DbgPrint((PCH)fmt, a[0], a[1], a[2], a[3], a[4], a[5]);
#else
    (void)fmt;
#endif
}
