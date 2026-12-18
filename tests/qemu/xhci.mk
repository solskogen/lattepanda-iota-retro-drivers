# tests/qemu/xhci.mk - QEMU bare-metal xHCI test (root + hub + hub-behind-hub)

TEST_xhci_SRCS := ../../common/hwcore/xhci_core.c

TEST_xhci_QEMU := \
	-device qemu-xhci,id=xhci,p2=4,p3=4 \
	-drive if=none,id=rootdisk,format=raw,file=build/xhci_root.img \
	-drive if=none,id=hubdisk,format=raw,file=build/xhci_hub.img \
	-device usb-kbd,bus=xhci.0,port=1 \
	-device usb-mouse,bus=xhci.0,port=2 \
	-device usb-storage,bus=xhci.0,port=3,drive=rootdisk \
	-device usb-hub,bus=xhci.0,port=4,port-power=on \
	-device usb-kbd,bus=xhci.0,port=4.1 \
	-device usb-mouse,bus=xhci.0,port=4.2 \
	-device usb-hub,bus=xhci.0,port=4.3,port-power=on \
	-device usb-kbd,bus=xhci.0,port=4.3.1 \
	-device usb-mouse,bus=xhci.0,port=4.3.2 \
	-device usb-storage,bus=xhci.0,port=4.3.3,drive=hubdisk

.PHONY: xhci-imgs
xhci-imgs:
	@mkdir -p build
	@python3 -c 'import sys; [open(p, "wb").write(bytes((s*37+o*13+d*97)&0xFF for s in range(256) for o in range(512))) for p,d in (("build/xhci_root.img",1),("build/xhci_hub.img",2))]'

run-xhci: xhci-imgs
