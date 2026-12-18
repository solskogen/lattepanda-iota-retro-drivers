TEST_hda_SRCS := ../../common/hwcore/hda_core.c
TEST_hda_QEMU := -audiodev none,id=snd0 -device ich9-intel-hda -device hda-duplex,audiodev=snd0
