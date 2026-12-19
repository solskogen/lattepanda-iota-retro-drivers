/*
 * osal.h - Minimal OS abstraction layer shared by portable hardware cores.
 *
 * Hardware "cores" (xHCI, SDHCI/eMMC, HDA, ...) are written once against this
 * interface and linked into two environments:
 *   - tests/qemu/      : bare-metal i386 multiboot harness run under QEMU
 *                        (osal_harness.c, paging off, phys == virt, polling only)
 *   - Windows 98 driver: osal_win98.c (WDM/NTKERN) or a driver-specific variant
 *
 * Rules for core code:
 *   - No OS headers. Only this file, <stdint.h>, <stddef.h>.
 *   - No floating point, no 64-bit division (no libgcc on the Win98 side).
 *   - No locking inside cores; the OS wrapper serialises calls into a core.
 */
#ifndef HWCORE_OSAL_H
#define HWCORE_OSAL_H

#include <stdint.h>
#include <stddef.h>

/* ---- memory ------------------------------------------------------------- */

/* Physically contiguous, zeroed, below 4 GB, aligned to 'align' (power of 2,
 * at least 64). Returns virtual address; *phys receives the bus address. */
void    *osal_dma_alloc(size_t size, size_t align, uint64_t *phys);
void     osal_dma_free(void *va, size_t size);

/* General non-paged, zeroed allocation. */
void    *osal_alloc(size_t size);
void     osal_free(void *p);

/* Physical address of an arbitrary non-paged kernel virtual address.
 * Callers must split buffers at 4 KB page boundaries themselves. */
uint64_t osal_virt_to_phys(const void *va);

/* ---- time --------------------------------------------------------------- */

void     osal_udelay(uint32_t us);
void     osal_mdelay(uint32_t ms);

/* ---- diagnostics -------------------------------------------------------- */

void     osal_log(const char *fmt, ...);

/* ---- MMIO --------------------------------------------------------------- */

#ifdef OSAL_MOCK_MMIO
uint8_t  osal_r8 (volatile void *b, uint32_t o);
uint16_t osal_r16(volatile void *b, uint32_t o);
uint32_t osal_r32(volatile void *b, uint32_t o);
void     osal_w8 (volatile void *b, uint32_t o, uint8_t  v);
void     osal_w16(volatile void *b, uint32_t o, uint16_t v);
void     osal_w32(volatile void *b, uint32_t o, uint32_t v);
#else
static inline uint8_t  osal_r8 (volatile void *b, uint32_t o) { return *(volatile uint8_t  *)((volatile uint8_t *)b + o); }
static inline uint16_t osal_r16(volatile void *b, uint32_t o) { return *(volatile uint16_t *)((volatile uint8_t *)b + o); }
static inline uint32_t osal_r32(volatile void *b, uint32_t o) { return *(volatile uint32_t *)((volatile uint8_t *)b + o); }
static inline void osal_w8 (volatile void *b, uint32_t o, uint8_t  v) { *(volatile uint8_t  *)((volatile uint8_t *)b + o) = v; }
static inline void osal_w16(volatile void *b, uint32_t o, uint16_t v) { *(volatile uint16_t *)((volatile uint8_t *)b + o) = v; }
static inline void osal_w32(volatile void *b, uint32_t o, uint32_t v) { *(volatile uint32_t *)((volatile uint8_t *)b + o) = v; }
#endif

/* 64-bit register write as two 32-bit writes, low dword first (xHCI 5.1). */
static inline void osal_w64(volatile void *b, uint32_t o, uint64_t v) {
    osal_w32(b, o, (uint32_t)v);
    osal_w32(b, o + 4, (uint32_t)(v >> 32));
}

/* Full memory barrier (orders descriptor writes vs. doorbells). */
#if defined(_WIN64) || defined(__x86_64__)
static inline void osal_mb(void) { __asm__ __volatile__("mfence" ::: "memory"); }
#else
static inline void osal_mb(void) { __asm__ __volatile__("lock; addl $0,0(%%esp)" ::: "memory"); }
#endif

/* ---- x86 Port I/O ------------------------------------------------------- */

static inline uint8_t osal_in8(uint16_t port) {
    uint8_t val;
    __asm__ __volatile__("inb %1, %0" : "=a"(val) : "Nd"(port));
    return val;
}

static inline void osal_out8(uint16_t port, uint8_t val) {
    __asm__ __volatile__("outb %0, %1" : : "a"(val), "Nd"(port));
}

/* ---- string helpers (provided by libk / win98_crt) ---------------------- */
#ifndef OSAL_NO_STRING_PROTOS
void *memset(void *d, int c, size_t n);
void *memcpy(void *d, const void *s, size_t n);
void *memmove(void *d, const void *s, size_t n);
int   memcmp(const void *a, const void *b, size_t n);
#endif

#endif /* HWCORE_OSAL_H */
