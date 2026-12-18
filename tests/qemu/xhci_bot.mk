# tests/qemu/xhci_bot.mk - Bare-metal QEMU test combining xhci_core.c + usb_bot.c

TEST_xhci_bot_SRCS := ../../common/hwcore/xhci_core.c ../../common/hwcore/usb_bot.c

TEST_xhci_bot_QEMU := \
	-device qemu-xhci,id=xhci,p2=4,p3=4 \
	-drive if=none,id=ssdisk,format=raw,file=build/xhci_bot_ss.img \
	-drive if=none,id=fsdisk,format=raw,file=build/xhci_bot_fs.img \
	-device usb-storage,bus=xhci.0,port=3,drive=ssdisk \
	-device usb-hub,bus=xhci.0,port=1,port-power=on \
	-device usb-storage,bus=xhci.0,port=1.1,drive=fsdisk \
	-device usb-kbd,bus=xhci.0,port=2

.PHONY: xhci_bot-imgs
xhci_bot-imgs:
	@mkdir -p build
	@python3 -c 'import struct; [((f:=open(p,"wb")), f.truncate(8192*512), mbr:=bytearray(512), mbr.__setitem__(slice(446,462), struct.pack("<B3sB3sII",0x80,b"\x01\x01\x00",0x0C,b"\xfe\xff\xff",2048,6144)), mbr.__setitem__(slice(510,512), b"\x55\xaa"), f.seek(0), f.write(mbr), vbr:=bytearray(512), vbr.__setitem__(slice(0,11), b"\xeb\x58\x90MSDOS5.0"), vbr.__setitem__(slice(82,90), b"FAT32   "), vbr.__setitem__(slice(510,512), b"\x55\xaa"), f.seek(2048*512), f.write(vbr), f.close()) for p in ("build/xhci_bot_ss.img","build/xhci_bot_fs.img")]'

run-xhci_bot: xhci_bot-imgs
