/* libk.c - freestanding runtime for the bare-metal QEMU harness */
#include "libk.h"

/* ------------------------------------------------------------------ serial */
#define COM1 0x3F8
static int serial_ready;

static void serial_init(void) {
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x80);
    outb(COM1 + 0, 0x01);   /* 115200 */
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03);   /* 8N1 */
    outb(COM1 + 2, 0xC7);
    outb(COM1 + 4, 0x0B);
    serial_ready = 1;
}

void kputc(char c) {
    if (!serial_ready) serial_init();
    if (c == '\n') kputc('\r');
    while (!(inb(COM1 + 5) & 0x20)) { }
    outb(COM1, (uint8_t)c);
}

void kputs(const char *s) { while (*s) kputc(*s++); }

static uint64_t udivmod64_32(uint64_t n, uint32_t d, uint32_t *rem) {
    uint64_t q = 0;
    uint32_t r = 0;
    int i;
    for (i = 63; i >= 0; i--) {
        uint32_t carry = (uint32_t)((n >> i) & 1u);
        uint32_t hi = (r >> 31) & 1u;
        r = (r << 1) | carry;
        if (hi || r >= d) {
            r -= d;
            q |= (1ULL << i);
        }
    }
    if (rem) *rem = r;
    return q;
}

static void put_num(unsigned long long v, int base, int width, int zero, int upper, int neg) {
    char buf[32];
    const char *dig = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    int i = 0;
    if (v == 0) buf[i++] = '0';
    while (v) {
        uint32_t rem = 0;
        v = udivmod64_32(v, (uint32_t)base, &rem);
        buf[i++] = dig[rem];
    }
    if (neg) width--;
    if (neg && zero) kputc('-');
    while (i < width--) kputc(zero ? '0' : ' ');
    if (neg && !zero) kputc('-');
    while (i) kputc(buf[--i]);
}

int kvprintf(const char *fmt, va_list ap) {
    for (; *fmt; fmt++) {
        int zero = 0, width = 0, lng = 0;
        if (*fmt != '%') { kputc(*fmt); continue; }
        fmt++;
        if (*fmt == '0') { zero = 1; fmt++; }
        while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
        while (*fmt == 'l') { lng++; fmt++; }
        switch (*fmt) {
        case 'd': case 'i': {
            long long v = lng >= 2 ? va_arg(ap, long long) : (long long)va_arg(ap, int);
            put_num(v < 0 ? (unsigned long long)(-v) : (unsigned long long)v, 10, width, zero, 0, v < 0);
            break;
        }
        case 'u':
            put_num(lng >= 2 ? va_arg(ap, unsigned long long) : va_arg(ap, unsigned), 10, width, zero, 0, 0);
            break;
        case 'x': case 'X':
            put_num(lng >= 2 ? va_arg(ap, unsigned long long) : va_arg(ap, unsigned), 16, width, zero, *fmt == 'X', 0);
            break;
        case 'p':
            kputs("0x");
            put_num((uintptr_t)va_arg(ap, void *), 16, 8, 1, 0, 0);
            break;
        case 's': {
            const char *s = va_arg(ap, const char *);
            int n = 0;
            if (!s) s = "(null)";
            while (s[n]) n++;
            while (n < width--) kputc(' ');
            kputs(s);
            break;
        }
        case 'c': kputc((char)va_arg(ap, int)); break;
        case '%': kputc('%'); break;
        default: kputc('%'); kputc(*fmt); break;
        }
    }
    return 0;
}

int kprintf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    kvprintf(fmt, ap);
    va_end(ap);
    return 0;
}

/* ------------------------------------------------------------------ string */
void *memset(void *d, int c, size_t n) { uint8_t *p = d; while (n--) *p++ = (uint8_t)c; return d; }
void *memcpy(void *d, const void *s, size_t n) { uint8_t *p = d; const uint8_t *q = s; while (n--) *p++ = *q++; return d; }
void *memmove(void *d, const void *s, size_t n) {
    uint8_t *p = d; const uint8_t *q = s;
    if (p < q) { while (n--) *p++ = *q++; }
    else if (p > q) { p += n; q += n; while (n--) *--p = *--q; }
    return d;
}
int memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *p = a, *q = b;
    for (; n; n--, p++, q++) if (*p != *q) return *p - *q;
    return 0;
}
size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }

/* ------------------------------------------------------------------- timer */
static uint64_t g_tsc_per_ms = 1000000;   /* fallback 1 GHz */

uint64_t rdtsc(void) { uint32_t lo, hi; __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi)); return ((uint64_t)hi << 32) | lo; }
uint64_t tsc_per_ms(void) { return g_tsc_per_ms; }

void timer_init(void) {
    /* PIT channel 2, mode 0, 10 ms one-shot; measure TSC delta */
    const uint16_t count = 11932;
    uint64_t t0, t1;
    outb(0x61, (uint8_t)((inb(0x61) & ~0x02) | 0x01));
    outb(0x43, 0xB0);
    outb(0x42, (uint8_t)(count & 0xFF));
    outb(0x42, (uint8_t)(count >> 8));
    t0 = rdtsc();
    while (!(inb(0x61) & 0x20)) { }
    t1 = rdtsc();
    if (t1 > t0) g_tsc_per_ms = udivmod64_32(t1 - t0, 10u, NULL);
    if (g_tsc_per_ms == 0) g_tsc_per_ms = 1;
}

void udelay(uint32_t us) {
    uint64_t end = rdtsc() + udivmod64_32(g_tsc_per_ms * us, 1000u, NULL) + 1;
    while (rdtsc() < end) __asm__ __volatile__("pause");
}

void mdelay(uint32_t ms) { while (ms--) udelay(1000); }

/* --------------------------------------------------------------------- PCI */
static uint32_t pci_addr(uint8_t b, uint8_t d, uint8_t f, uint8_t o) {
    return 0x80000000u | ((uint32_t)b << 16) | ((uint32_t)d << 11) | ((uint32_t)f << 8) | (o & 0xFC);
}
uint32_t pci_read32(uint8_t b, uint8_t d, uint8_t f, uint8_t o) { outl(0xCF8, pci_addr(b, d, f, o)); return inl(0xCFC); }
void pci_write32(uint8_t b, uint8_t d, uint8_t f, uint8_t o, uint32_t v) { outl(0xCF8, pci_addr(b, d, f, o)); outl(0xCFC, v); }
uint16_t pci_read16(uint8_t b, uint8_t d, uint8_t f, uint8_t o) { return (uint16_t)(pci_read32(b, d, f, o) >> ((o & 2) * 8)); }
uint8_t  pci_read8(uint8_t b, uint8_t d, uint8_t f, uint8_t o)  { return (uint8_t)(pci_read32(b, d, f, o) >> ((o & 3) * 8)); }
void pci_write16(uint8_t b, uint8_t d, uint8_t f, uint8_t o, uint16_t v) {
    uint32_t sh = (o & 2) * 8, x = pci_read32(b, d, f, o);
    x = (x & ~(0xFFFFu << sh)) | ((uint32_t)v << sh);
    pci_write32(b, d, f, o, x);
}
void pci_write8(uint8_t b, uint8_t d, uint8_t f, uint8_t o, uint8_t v) {
    uint32_t sh = (o & 3) * 8, x = pci_read32(b, d, f, o);
    x = (x & ~(0xFFu << sh)) | ((uint32_t)v << sh);
    pci_write32(b, d, f, o, x);
}

int pci_find(uint16_t vendor, uint16_t device, uint32_t class_code, int index, pci_dev_t *out) {
    int b, d, f, found = 0;
    for (b = 0; b < 256; b++) for (d = 0; d < 32; d++) for (f = 0; f < 8; f++) {
        uint32_t id = pci_read32((uint8_t)b, (uint8_t)d, (uint8_t)f, 0);
        uint32_t cr;
        int i;
        if ((id & 0xFFFF) == 0xFFFF) { if (f == 0) break; continue; }
        cr = pci_read32((uint8_t)b, (uint8_t)d, (uint8_t)f, 8);
        if (vendor != 0xFFFF && (id & 0xFFFF) != vendor) goto next;
        if (device != 0xFFFF && (id >> 16) != device) goto next;
        if (class_code != 0xFFFFFFFFu && (cr >> 8) != class_code) goto next;
        if (found++ != index) goto next;

        memset(out, 0, sizeof(*out));
        out->bus = (uint8_t)b; out->dev = (uint8_t)d; out->fn = (uint8_t)f;
        out->vendor = (uint16_t)id; out->device = (uint16_t)(id >> 16);
        out->class_rev = cr;
        out->irq_line = pci_read8((uint8_t)b, (uint8_t)d, (uint8_t)f, 0x3C);
        for (i = 0; i < 6; i++) {
            uint32_t bar = pci_read32((uint8_t)b, (uint8_t)d, (uint8_t)f, (uint8_t)(0x10 + i * 4));
            if (bar & 1) { out->bar_is_io[i] = 1; out->bar[i] = bar & ~3u; }
            else {
                out->bar[i] = bar & ~0xFu;
                if (((bar >> 1) & 3) == 2 && i < 5) {
                    out->bar[i] |= (uint64_t)pci_read32((uint8_t)b, (uint8_t)d, (uint8_t)f, (uint8_t)(0x14 + i * 4)) << 32;
                    i++;
                }
            }
        }
        /* enable I/O, memory, bus master */
        pci_write16((uint8_t)b, (uint8_t)d, (uint8_t)f, 4,
                    (uint16_t)(pci_read16((uint8_t)b, (uint8_t)d, (uint8_t)f, 4) | 0x7));
        return 0;
    next:
        if (f == 0 && !(pci_read8((uint8_t)b, (uint8_t)d, 0, 0x0E) & 0x80)) break;
    }
    return -1;
}

/* --------------------------------------------------------------------- DMA */
static uintptr_t g_dma_next = 0x01000000;          /* 16 MB */
#define DMA_LIMIT 0x07800000u                       /* 120 MB */

void *dma_alloc(size_t size, size_t align) {
    uintptr_t p;
    if (align < 64) align = 64;
    p = (g_dma_next + align - 1) & ~(uintptr_t)(align - 1);
    if (p + size > DMA_LIMIT) test_fail("dma_alloc: out of memory (%u bytes)", (unsigned)size);
    g_dma_next = p + size;
    memset((void *)p, 0, size);
    return (void *)p;
}

/* -------------------------------------------------------------------- exit */
void qemu_exit(int code) {
    outb(0xF4, (uint8_t)code);          /* QEMU exit status = (code << 1) | 1 */
    for (;;) __asm__ __volatile__("cli; hlt");
}

void test_pass(const char *name) {
    kprintf("\nTEST PASS: %s\n", name);
    qemu_exit(0x10);                    /* -> exit status (0x10<<1)|1 = 33 */
}

void test_fail(const char *fmt, ...) {
    va_list ap;
    kputs("\nTEST FAIL: ");
    va_start(ap, fmt);
    kvprintf(fmt, ap);
    va_end(ap);
    kputs("\n");
    qemu_exit(0x11);                    /* -> exit status (0x11<<1)|1 = 35 */
}

/* -------------------------------------------------------------------- main */
void kmain(uint32_t magic, uint32_t mbi) {
    (void)mbi;
    serial_init();
    kprintf("[harness] multiboot magic=%08x\n", magic);
    timer_init();
    kprintf("[harness] TSC %u kHz\n", (unsigned)g_tsc_per_ms);
    test_main();
    test_fail("test_main returned without verdict");
}
