/*
 * libk.h - tiny freestanding runtime for the bare-metal QEMU harness.
 * Environment: i386 protected mode, paging OFF (phys == virt), interrupts OFF.
 */
#ifndef LIBK_H
#define LIBK_H

#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>

/* port I/O */
static inline void outb(uint16_t p, uint8_t v)  { __asm__ __volatile__("outb %0,%1" :: "a"(v), "Nd"(p)); }
static inline void outw(uint16_t p, uint16_t v) { __asm__ __volatile__("outw %0,%1" :: "a"(v), "Nd"(p)); }
static inline void outl(uint16_t p, uint32_t v) { __asm__ __volatile__("outl %0,%1" :: "a"(v), "Nd"(p)); }
static inline uint8_t  inb(uint16_t p) { uint8_t v;  __asm__ __volatile__("inb %1,%0" : "=a"(v) : "Nd"(p)); return v; }
static inline uint16_t inw(uint16_t p) { uint16_t v; __asm__ __volatile__("inw %1,%0" : "=a"(v) : "Nd"(p)); return v; }
static inline uint32_t inl(uint16_t p) { uint32_t v; __asm__ __volatile__("inl %1,%0" : "=a"(v) : "Nd"(p)); return v; }

/* console (COM1 serial, mirrored nowhere else) */
void kputc(char c);
void kputs(const char *s);
int  kvprintf(const char *fmt, va_list ap);
int  kprintf(const char *fmt, ...);

/* string */
void  *memset(void *d, int c, size_t n);
void  *memcpy(void *d, const void *s, size_t n);
void  *memmove(void *d, const void *s, size_t n);
int    memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);

/* timing (TSC calibrated against PIT at startup) */
void     timer_init(void);
void     udelay(uint32_t us);
void     mdelay(uint32_t ms);
uint64_t rdtsc(void);
uint64_t tsc_per_ms(void);

/* PCI configuration mechanism #1 */
uint32_t pci_read32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off);
void     pci_write32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off, uint32_t v);
uint16_t pci_read16(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off);
uint8_t  pci_read8(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off);
void     pci_write16(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off, uint16_t v);
void     pci_write8(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off, uint8_t v);

typedef struct pci_dev {
    uint8_t  bus, dev, fn;
    uint16_t vendor, device;
    uint32_t class_rev;      /* class<<8 | revision */
    uint64_t bar[6];         /* decoded base addresses (MMIO or I/O) */
    uint8_t  bar_is_io[6];
    uint8_t  irq_line;
} pci_dev_t;

/* Find by vendor/device (0xFFFF = wildcard) or by class (base<<16|sub<<8|progif,
 * pass 0xFFFFFFFF to ignore). Enables memory, I/O and bus mastering. Returns 0 on success. */
int pci_find(uint16_t vendor, uint16_t device, uint32_t class_code, int index, pci_dev_t *out);

/* DMA bump allocator in [16 MB, 120 MB) */
void *dma_alloc(size_t size, size_t align);

/* test control */
void qemu_exit(int code) __attribute__((noreturn));   /* via isa-debug-exit @ 0xF4 */
void test_pass(const char *name) __attribute__((noreturn));
void test_fail(const char *fmt, ...) __attribute__((noreturn));
#define TEST_ASSERT(c, ...) do { if (!(c)) test_fail(__VA_ARGS__); } while (0)

/* Each test provides this */
void test_main(void);

#endif
