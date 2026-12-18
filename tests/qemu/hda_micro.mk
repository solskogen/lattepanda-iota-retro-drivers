TEST_hda_micro_SRCS := ../../common/hwcore/hda_core.c
TEST_hda_micro_QEMU := -audiodev none,id=snd0 -device ich9-intel-hda -device hda-micro,audiodev=snd0

build/hda_micro.elf: test_hda.c
