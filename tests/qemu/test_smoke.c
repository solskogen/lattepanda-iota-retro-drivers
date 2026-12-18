/* test_smoke.c - proves the harness boots, times, and finds PCI devices */
#include "libk.h"

void test_main(void) {
    pci_dev_t d;
    uint64_t t0;
    TEST_ASSERT(pci_find(0x8086, 0xFFFF, 0xFFFFFFFFu, 0, &d) == 0, "no Intel PCI device found");
    kprintf("found %04x:%04x at %02x:%02x.%x class %06x\n",
            d.vendor, d.device, d.bus, d.dev, d.fn, d.class_rev >> 8);
    TEST_ASSERT(pci_find(0x1b36, 0x000d, 0xFFFFFFFFu, 0, &d) == 0, "qemu-xhci not found");
    kprintf("qemu-xhci BAR0=%llx\n", d.bar[0]);
    TEST_ASSERT(d.bar[0] != 0, "xhci BAR0 unassigned");
    t0 = rdtsc();
    mdelay(50);
    kprintf("50 ms = %llu TSC ticks\n", rdtsc() - t0);
    test_pass("smoke");
}
