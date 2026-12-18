# tests/qemu/hda_alc269.mk - Mock HDA controller + Realtek ALC269VC codec graph test
TEST_hda_alc269_SRCS   := ../../common/hwcore/hda_core.c
TEST_hda_alc269_CFLAGS := -DOSAL_MOCK_MMIO
TEST_hda_alc269_QEMU   :=
