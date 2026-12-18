/* osal_harness.c - OSAL implementation for the bare-metal QEMU harness */
#include "libk.h"
#include "../../common/hwcore/osal.h"

void *osal_dma_alloc(size_t size, size_t align, uint64_t *phys) {
    void *p = dma_alloc(size, align);
    if (phys) *phys = (uint64_t)(uintptr_t)p;
    return p;
}

void osal_dma_free(void *va, size_t size) { (void)va; (void)size; /* bump allocator */ }

void *osal_alloc(size_t size) { return dma_alloc(size, 16); }
void  osal_free(void *p) { (void)p; }

uint64_t osal_virt_to_phys(const void *va) { return (uint64_t)(uintptr_t)va; }

void osal_udelay(uint32_t us) { udelay(us); }
void osal_mdelay(uint32_t ms) { mdelay(ms); }

void osal_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    kvprintf(fmt, ap);
    va_end(ap);
}
