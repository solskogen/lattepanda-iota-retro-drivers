/*
 * osal_scsiport.c - Driver-local OSAL for Windows 98 SCSIPORT miniport (emmc98.mpd)
 *
 * Imports ONLY scsiport.sys (ScsiPortStallExecution). Never imports ntoskrnl.exe
 * or hal.dll, as Windows 98 IOS SCSIPORT.PDR only resolves scsiport.sys exports.
 *
 * DMA descriptor memory is supplied by emmc98.c via ScsiPortGetUncachedExtension
 * and scatter/gather physical addresses via ScsiPortGetPhysicalAddress, so the
 * generic allocation / virt-to-phys OSAL hooks are intentionally unimplemented.
 */
#if !defined(_AMD64_) && !defined(_X86_)
#define _X86_ 1
#endif

#include <ntdef.h>
#include <miniport.h>
#include <srb.h>
#include <scsi.h>

#include "osal.h"

void *osal_dma_alloc(size_t size, size_t align, uint64_t *phys) {
    (void)size;
    (void)align;
    if (phys) *phys = 0u;
    return NULL;
}

void osal_dma_free(void *va, size_t size) {
    (void)va;
    (void)size;
}

void *osal_alloc(size_t size) {
    (void)size;
    return NULL;
}

void osal_free(void *p) {
    (void)p;
}

uint64_t osal_virt_to_phys(const void *va) {
    (void)va;
    return 0u;
}

void osal_udelay(uint32_t us) {
    /* Chunk stalls to <= 50 us as recommended for Win98 ScsiPortStallExecution */
    while (us > 50u) {
        ScsiPortStallExecution(50u);
        us -= 50u;
    }
    if (us > 0u) {
        ScsiPortStallExecution(us);
    }
}

void osal_mdelay(uint32_t ms) {
    while (ms-- > 0u) {
        osal_udelay(1000u);
    }
}

void osal_log(const char *fmt, ...) {
    (void)fmt;
}
