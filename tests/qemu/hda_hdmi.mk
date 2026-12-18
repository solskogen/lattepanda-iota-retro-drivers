# tests/qemu/hda_hdmi.mk - Mock HDA controller + dual Realtek ALC269VC + Intel HDMI codec test
TEST_hda_hdmi_SRCS   := ../../common/hwcore/hda_core.c
TEST_hda_hdmi_CFLAGS := -DOSAL_MOCK_MMIO
TEST_hda_hdmi_QEMU   :=
