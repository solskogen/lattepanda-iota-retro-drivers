# tests/qemu/i801.mk - Q35 ICH9 SMBus + i2c-ddc (0x50) + i2c-echo (0x52) test
TEST_i801_SRCS := ../../common/hwcore/i801_core.c
TEST_i801_QEMU := -device i2c-ddc,address=0x50 -device i2c-echo,address=0x52
