/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * hda98.c - Windows 98 / 98SE WDM PortCls Audio Driver for Intel Alder Lake-N HDA
 *
 * Hardware:
 *   - PCI\VEN_8086&DEV_54C8 (SUBSYS_1C6C1249) HDA Controller
 *   - Codec Address 0: Realtek ALC269VC (0x10EC0269)
 *   - Codec Address 2: Intel AlderLake-P HDMI/DP (0x8086281C) paired with GPU 00:02.0 (8086:46D4)
 *
 * Built on portable common/hwcore/hda_core.c + common/hwcore/osal_win98.c (ported from Linux v6.12
 * sound/hda/hdac_controller.c, hdac_stream.c, sound/pci/hda/hda_intel.c, hda_codec.c,
 * hda_auto_parser.c, patch_realtek.c, patch_hdmi.c) and Linux v6.12 Intel i915 display audio
 * setup (drivers/gpu/drm/i915/display/intel_audio.c, intel_audio_regs.h).
 *
 * Features:
 *   - 256-entry CORB/RIRB DMA verb engine (with Immediate Command fallback)
 *   - Dynamic widget graph parser (works on ALC269VC + generic HDA codecs)
 *   - ALC269VC EAPD, VREF80 mic bias, unsolicited-response headphone jack auto-mute via DPC
 *   - Intel PCH HDA PCI TCSEL (0x44) TC0 reset + refcounted hardware lifecycle
 *   - Pure C COM WaveCyclic + Topology miniports physically connected via PortCls
 *   - Real Topology mixer nodes: Master Output Volume/Mute + Capture Volume/Mute
 *     with KSPROPERTY_AUDIO_VOLUMELEVEL (including BASICSUPPORT stepping) & KSPROPERTY_AUDIO_MUTE
 *   - Multi-rate PCM DataRangeIntersection (8..16-bit, 1..2ch, 8k..192kHz)
 */

#if !defined(_AMD64_) && !defined(_X86_)
#define _X86_ 1
#endif
#define COBJMACROS 1
#define CINTERFACE 1

#include "../../common/win98_wdm.h"
typedef UCHAR  BYTE;
typedef USHORT WORD;
typedef ULONG  DWORD;
typedef ULONG  COLORREF;
typedef CHAR   TCHAR;
typedef float  FLOAT;
#ifndef MAX_PATH
#define MAX_PATH 260
#endif
typedef struct tagRECT { LONG left, top, right, bottom; } RECT, *PRECT, *LPRECT;
typedef struct tagSIZE { LONG cx, cy; } SIZE, *PSIZE, *LPSIZE;
#include <ks.h>
#include <ksmedia.h>
typedef struct { ULONG FifoSize; ULONG ChipsetDelay; ULONG CodecDelay; } KSRTAUDIO_HWLATENCY;
typedef struct { PVOID Register; ULONG Width; ULONGLONG Numerator; ULONGLONG Denominator; ULONG Accuracy; } KSRTAUDIO_HWREGISTER;
#include <portcls.h>

#define OSAL_NO_STRING_PROTOS 1
#include "hda_core.h"

#define HDA_BDL_FRAGS       8u
#define HDA_DMA_BUF_SIZE    32768u /* 8 x 4096 B (~21.3 ms/frag @ 48k/16/2ch) */

/* =========================================================================
 * GUIDs required by PortCls / KS / Topology Mixer
 * ========================================================================= */
static const GUID MY_GUID_NULL =
    { 0x00000000, 0x0000, 0x0000, { 0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00 } };
static const GUID MY_IID_IUnknown =
    { 0x00000000, 0x0000, 0x0000, { 0xC0,0x00,0x00,0x00,0x00,0x00,0x00,0x46 } };
static const GUID MY_CLSID_PortWaveCyclic =
    { 0xB4C90A2A, 0x5791, 0x11D0, { 0x86,0xF9,0x00,0xA0,0xC9,0x11,0xB5,0x44 } };
static const GUID MY_CLSID_PortTopology =
    { 0xB4C90A32, 0x5791, 0x11D0, { 0x86,0xF9,0x00,0xA0,0xC9,0x11,0xB5,0x44 } };
static const GUID MY_IID_IMiniport =
    { 0xB4C90A24, 0x5791, 0x11D0, { 0x86,0xF9,0x00,0xA0,0xC9,0x11,0xB5,0x44 } };
static const GUID MY_IID_IMiniportWaveCyclic =
    { 0xB4C90A27, 0x5791, 0x11D0, { 0x86,0xF9,0x00,0xA0,0xC9,0x11,0xB5,0x44 } };
static const GUID MY_IID_IMiniportWaveCyclicStream =
    { 0xB4C90A28, 0x5791, 0x11D0, { 0x86,0xF9,0x00,0xA0,0xC9,0x11,0xB5,0x44 } };
static const GUID MY_IID_IMiniportTopology =
    { 0xB4C90A31, 0x5791, 0x11D0, { 0x86,0xF9,0x00,0xA0,0xC9,0x11,0xB5,0x44 } };
static const GUID MY_IID_IDmaChannel =
    { 0x22C6AC61, 0x851B, 0x11D0, { 0x9A,0x7F,0x00,0xAA,0x00,0x38,0xAC,0xFE } };

static const GUID MY_KSCATEGORY_AUDIO =
    { 0x6994AD04, 0x93EF, 0x11D0, { 0xA3,0xCC,0x00,0xA0,0xC9,0x22,0x31,0x96 } };
static const GUID MY_KSDATAFORMAT_TYPE_AUDIO =
    { 0x73647561, 0x0000, 0x0010, { 0x80,0x00,0x00,0xAA,0x00,0x38,0x9B,0x71 } };
static const GUID MY_KSDATAFORMAT_SUBTYPE_PCM =
    { 0x00000001, 0x0000, 0x0010, { 0x80,0x00,0x00,0xAA,0x00,0x38,0x9B,0x71 } };
static const GUID MY_KSDATAFORMAT_SPECIFIER_WAVEFORMATEX =
    { 0x05589F81, 0xC356, 0x11CE, { 0xBF,0x01,0x00,0xAA,0x00,0x55,0x59,0x5A } };

static const GUID MY_KSNODETYPE_SPEAKER =
    { 0xDFF21CE1, 0xF70F, 0x11D0, { 0xB9,0x17,0x00,0xA0,0xC9,0x22,0x31,0x96 } };
static const GUID MY_KSNODETYPE_MICROPHONE =
    { 0xDFF21BE1, 0xF70F, 0x11D0, { 0xB9,0x17,0x00,0xA0,0xC9,0x22,0x31,0x96 } };
static const GUID MY_KSNODETYPE_DAC =
    { 0x507AE360, 0xC554, 0x11D0, { 0x8A,0x2B,0x00,0xA0,0xC9,0x25,0x5A,0xC1 } };
static const GUID MY_KSNODETYPE_ADC =
    { 0x4D837FE0, 0xC555, 0x11D0, { 0x8A,0x2B,0x00,0xA0,0xC9,0x25,0x5A,0xC1 } };
static const GUID MY_KSNODETYPE_VOLUME =
    { 0x3A5ACC00, 0xC557, 0x11D0, { 0x8A,0x2B,0x00,0xA0,0xC9,0x25,0x5A,0xC1 } };
static const GUID MY_KSNODETYPE_MUTE =
    { 0x02B223C0, 0xC557, 0x11D0, { 0x8A,0x2B,0x00,0xA0,0xC9,0x25,0x5A,0xC1 } };

static const GUID MY_KSPROPSETID_Audio =
    { 0x45FFAAA0, 0x6E1B, 0x11D0, { 0xBC,0xF2,0x44,0x45,0x53,0x54,0x00,0x00 } };
static const GUID MY_KSPROPTYPESETID_General =
    { 0x97E99BA0, 0xBDEA, 0x11CF, { 0xA5,0xD6,0x28,0xDB,0x04,0xC1,0x00,0x00 } };

static BOOLEAN GuidEq(const GUID *a, const GUID *b) {
    return RtlCompareMemory(a, b, sizeof(GUID)) == sizeof(GUID);
}

static BOOLEAN GuidMatchOrWildcard(const GUID *client, const GUID *ours) {
    return GuidEq(client, &MY_GUID_NULL) || GuidEq(client, ours);
}

/* =========================================================================
 * Shared Hardware Context (Refcounted across Wave, Topology, Streams)
 * ========================================================================= */
typedef struct _HDA_HW {
    LONG             RefCount;
    PVOID            MmioBase;
    ULONG            MmioLength;
    PVOID            GpuMmioBase;
    ULONG            GpuMmioLength;
    BOOLEAN          HdmiEnabled;
    BOOLEAN          SoftVolActive;
    volatile LONG    SoftGainL;
    volatile LONG    SoftGainR;
    volatile LONG    SoftMute;
    LONG             GpuIgfxInitState; /* 0 = uninitialized, 1 = initializing, 2 = ready */
    ULONG            GpuPipeCount;
    LONG             GpuPipes[4];
    ULONG            GpuPipeModes[4];
    ULONG            GpuHdmiClkRegs[4];
    ULONG            GpuPixelClocksKhz[4];
    hda_dev_t        Core;
    KSPIN_LOCK       VerbLock;   /* Serializes all calls into hda_core */
    KDPC             UnsolDpc;   /* Handles jack-sense unsolicited responses */
    volatile LONG    UnsolStopping;
    volatile LONG    UnsolDpcActive;
    PDEVICE_OBJECT   Pdo;
    PINTERRUPTSYNC   IntSync;
    PPORTWAVECYCLIC  WavePort;
    PSERVICEGROUP    ServiceGroup;
} HDA_HW, *PHDA_HW;

/* Intel Display Engine (i915 / XE_LPD) Audio MMIO offsets (0x45000..0x66FFF) */
#define IGFX_MMIO_WIN_BASE          0x45000u
#define IGFX_MMIO_WIN_SIZE          0x22000u
#define IGFX_REG(off)               ((ULONG)(off) - IGFX_MMIO_WIN_BASE)

#define IGFX_HSW_PWR_WELL_CTL2      0x45404u
#define IGFX_PW_CTL_REQ_PW2         (2u << 2)   /* ICL_PW_CTL_IDX_PW_2 = 1 */
#define IGFX_PW_CTL_STATE_PW2       (1u << 2)
#define IGFX_DC_STATE_EN            0x45504u
#define IGFX_DC_STATE_EN_MASK       0x03u
#define IGFX_AUD_PIN_BUF_CTL        0x48414u
#define IGFX_AUD_PIN_BUF_ENABLE     (1u << 31)

#define IGFX_TRANS_HTOTAL(p)        (0x60000u + (ULONG)(p) * 0x1000u)
#define IGFX_TRANS_DDI_FUNC_CTL(p)  (0x60400u + (ULONG)(p) * 0x1000u)
#define IGFX_TRANS_DDI_ENABLE       (1u << 31)
#define IGFX_TGL_TRANS_DDI_PORT_MASK (0xFu << 27)
#define IGFX_PORT_A                 1u
#define IGFX_TRANS_DDI_MODE_MASK    (7u << 24)
#define IGFX_TRANS_DDI_MODE_HDMI    0u
#define IGFX_TRANS_DDI_MODE_DVI     1u
#define IGFX_TRANS_DDI_MODE_DP_SST  2u
#define IGFX_TRANS_DDI_MODE_DP_MST  3u

#define IGFX_HSW_AUD_CFG(p)         (0x65000u + (ULONG)(p) * 0x100u)
#define IGFX_HSW_AUD_MISC_CTRL(p)   (0x65010u + (ULONG)(p) * 0x100u)
#define IGFX_HSW_AUD_M_CTS_EN(p)    (0x65028u + (ULONG)(p) * 0x100u)
#define IGFX_HSW_AUD_EDID_DATA(p)   (0x65050u + (ULONG)(p) * 0x100u)
#define IGFX_HSW_AUD_DIP_ELD(p)     (0x650B4u + (ULONG)(p) * 0x100u)
#define IGFX_HSW_AUD_PIN_ELD_CP_VLD 0x650C0u
#define IGFX_AUD_FREQ_CNTRL         0x65900u
#define IGFX_AUD_CONFIG_BE          0x65EF0u
#define IGFX_HSW_AUD_CHICKENBIT     0x65F10u

#define IGFX_AUD_ELD_VALID(p)       ((1u << 0) << ((ULONG)(p) * 4u))
#define IGFX_AUD_CP_READY(p)        ((1u << 1) << ((ULONG)(p) * 4u))
#define IGFX_AUD_OUT_ENABLE(p)      ((1u << 2) << ((ULONG)(p) * 4u))
#define IGFX_AUD_INACTIVE(p)        ((1u << 3) << ((ULONG)(p) * 4u))

#define IGFX_AUD_CFG_N_INDEX_DP     (1u << 29)
#define IGFX_AUD_CFG_N_PROG_EN      (1u << 28)
#define IGFX_AUD_CFG_N_MASK         ((0xFFu << 20) | (0xFFFu << 4))
#define IGFX_AUD_CFG_N_VAL(n)       ((((ULONG)(n) >> 12) << 20) | (((ULONG)(n) & 0xFFFu) << 4))
#define IGFX_AUD_CFG_CLK_MASK       (0xFu << 16)
#define IGFX_AUD_CFG_DISABLE_NCTS   (1u << 3)
#define IGFX_AUD_M_PROG_EN          (1u << 20)
#define IGFX_AUD_M_INDEX            (1u << 21)
#define IGFX_AUD_FREQ_GEN12         ((2u << 14) | (1u << 4)) /* 8T | BCLK_96M */
#define IGFX_AUD_FREQ_TGL_BROKEN    0x10u
#define IGFX_SKL_CODEC_WAKE         (1u << 15)

#ifdef WIN2K
__declspec(dllimport) ULONG NTAPI HalGetBusDataByOffset(
    ULONG BusDataType,
    ULONG BusNumber,
    ULONG SlotNumber,
    PVOID Buffer,
    ULONG Offset,
    ULONG Length);
#endif

static ULONG HdaPciReadConfig32(UCHAR bus, UCHAR dev, UCHAR func, UCHAR reg) {
#ifdef WIN2K
    ULONG val = 0xFFFFFFFFu;
    ULONG slot = ((ULONG)(dev & 0x1Fu)) | ((ULONG)(func & 0x07u) << 5);
    if (HalGetBusDataByOffset(4u /* PCIConfiguration */, (ULONG)bus, slot, &val,
                              (ULONG)(reg & 0xFCu), sizeof(val)) != sizeof(val)) {
        return 0xFFFFFFFFu;
    }
    return val;
#else
    ULONG addr = 0x80000000u | ((ULONG)bus << 16) |
                 ((ULONG)(dev & 0x1Fu) << 11) |
                 ((ULONG)(func & 0x07u) << 8) |
                 ((ULONG)(reg & 0xFCu));
    ULONG val, flags;
    __asm__ __volatile__(
        "pushfl\n\t"
        "popl %0\n\t"
        "cli"
        : "=r"(flags)
        :
        : "memory");
    w98_out32(0x0CF8u, addr);
    val = w98_in32(0x0CFCu);
    if (flags & 0x0200u) {
        __asm__ __volatile__("sti" ::: "memory");
    }
    return val;
#endif
}

static ULONG HdaIgfxHdmiGetN(ULONG pixClockKhz, ULONG rateHz) {
    if (pixClockKhz == 297000u) {
        switch (rateHz) {
        case 32000u:  return 3072u;
        case 44100u:  return 4704u;
        case 48000u:  return 5120u;
        case 88200u:  return 9408u;
        case 96000u:  return 10240u;
        case 176400u: return 18816u;
        case 192000u: return 20480u;
        default:      return 0u;
        }
    }
    if (pixClockKhz == 594000u) {
        switch (rateHz) {
        case 32000u:  return 3072u;
        case 44100u:  return 9408u;
        case 48000u:  return 6144u;
        case 88200u:  return 18816u;
        case 96000u:  return 12288u;
        case 176400u: return 37632u;
        case 192000u: return 24576u;
        default:      return 0u;
        }
    }
    return 0u; /* Automatic N for <= 148.5 MHz modes (matches Linux i915) */
}

static VOID HdaIgfxSetAudioRate(PHDA_HW hw, ULONG rateHz) {
    ULONG idx;
    if (!hw || !hw->GpuMmioBase || hw->GpuPipeCount == 0u)
        return;

    for (idx = 0; idx < hw->GpuPipeCount && idx < 4u; idx++) {
        LONG pipe = hw->GpuPipes[idx];
        ULONG cfg, mcts;
        if (pipe < 0)
            continue;

        cfg = w98_read32(hw->GpuMmioBase, IGFX_REG(IGFX_HSW_AUD_CFG(pipe)));
        if (cfg == 0xFFFFFFFFu)
            continue;

        if (hw->GpuPipeModes[idx] == IGFX_TRANS_DDI_MODE_DP_SST ||
            hw->GpuPipeModes[idx] == IGFX_TRANS_DDI_MODE_DP_MST) {
            cfg &= ~(IGFX_AUD_CFG_N_INDEX_DP | IGFX_AUD_CFG_CLK_MASK |
                     IGFX_AUD_CFG_N_MASK | IGFX_AUD_CFG_N_PROG_EN | IGFX_AUD_CFG_DISABLE_NCTS);
            cfg |= IGFX_AUD_CFG_N_INDEX_DP;
            w98_write32(hw->GpuMmioBase, IGFX_REG(IGFX_HSW_AUD_CFG(pipe)), cfg);
        } else {
            ULONG n = HdaIgfxHdmiGetN(hw->GpuPixelClocksKhz[idx], rateHz);
            cfg &= ~(IGFX_AUD_CFG_N_INDEX_DP | IGFX_AUD_CFG_CLK_MASK |
                     IGFX_AUD_CFG_N_PROG_EN | IGFX_AUD_CFG_DISABLE_NCTS);
            cfg |= hw->GpuHdmiClkRegs[idx];
            if (n != 0) {
                cfg &= ~IGFX_AUD_CFG_N_MASK;
                cfg |= IGFX_AUD_CFG_N_VAL(n) | IGFX_AUD_CFG_N_PROG_EN;
            }
            w98_write32(hw->GpuMmioBase, IGFX_REG(IGFX_HSW_AUD_CFG(pipe)), cfg);

            mcts = w98_read32(hw->GpuMmioBase, IGFX_REG(IGFX_HSW_AUD_M_CTS_EN(pipe)));
            if (mcts != 0xFFFFFFFFu) {
                mcts &= ~(IGFX_AUD_M_PROG_EN | IGFX_AUD_M_INDEX);
                w98_write32(hw->GpuMmioBase, IGFX_REG(IGFX_HSW_AUD_M_CTS_EN(pipe)), mcts);
            }
        }
    }
}

static VOID HdaIgfxCodecWakeOverride(PHDA_HW hw, BOOLEAN enable) {
    ULONG ck;
    if (!hw || !hw->GpuMmioBase)
        return;

    ck = w98_read32(hw->GpuMmioBase, IGFX_REG(IGFX_HSW_AUD_CHICKENBIT));
    if (ck == 0xFFFFFFFFu)
        return;

    w98_write32(hw->GpuMmioBase, IGFX_REG(IGFX_HSW_AUD_CHICKENBIT), ck & ~IGFX_SKL_CODEC_WAKE);
    osal_mdelay(1);
    if (enable) {
        w98_write32(hw->GpuMmioBase, IGFX_REG(IGFX_HSW_AUD_CHICKENBIT), ck | IGFX_SKL_CODEC_WAKE);
        osal_mdelay(1);
    }
}

static VOID HdaIgfxPowerUp(PHDA_HW hw, PDEVICE_OBJECT Pdo) {
    ULONG id, cmd, rawBar0, bar0, bar0Hi;
    USHORT vid, did;
    PHYSICAL_ADDRESS phys;
    ULONG pw, dc, pinctl, freq;
    ULONG i;
    int timeout;

    hw->GpuPipeCount = 0u;
    for (i = 0; i < 4u; i++) {
        hw->GpuPipes[i] = -1;
        hw->GpuPipeModes[i] = IGFX_TRANS_DDI_MODE_HDMI;
        hw->GpuHdmiClkRegs[i] = (9u << 16);
        hw->GpuPixelClocksKhz[i] = 148500u;
    }

    if (Pdo && W98ReadDriverFlag(Pdo, L"DisableHdmiAudio"))
        return;

    /* Probe integrated Intel Gen12+ GPU at 00:02.0 */
    id = HdaPciReadConfig32(0, 2, 0, 0x00u);
    vid = (USHORT)(id & 0xFFFFu);
    did = (USHORT)(id >> 16);
    if (vid != 0x8086u)
        return;
    if ((did & 0xFF00u) != 0x4600u && (did & 0xFF00u) != 0x9A00u && (did & 0xFF00u) != 0xA700u)
        return;

    cmd = HdaPciReadConfig32(0, 2, 0, 0x04u);
    if (!(cmd & 0x0002u))
        return; /* Memory space not decoded */

    rawBar0 = HdaPciReadConfig32(0, 2, 0, 0x10u);
    bar0 = rawBar0 & ~0x0Fu;
    if (bar0 == 0 || bar0 == 0xFFFFFFF0u)
        return;
    if ((rawBar0 & 0x06u) == 0x04u) {
        bar0Hi = HdaPciReadConfig32(0, 2, 0, 0x14u);
        if (bar0Hi != 0u)
            return; /* 64-bit BAR placed above 4 GiB */
    }

    phys.QuadPart = (LONGLONG)(bar0 + IGFX_MMIO_WIN_BASE);
    hw->GpuMmioLength = IGFX_MMIO_WIN_SIZE;
    hw->GpuMmioBase = MmMapIoSpace(phys, hw->GpuMmioLength, MmNonCached);
    if (!hw->GpuMmioBase)
        return;

    /* Guard against inaccessible BAR before touching display power wells */
    pw = w98_read32(hw->GpuMmioBase, IGFX_REG(IGFX_HSW_PWR_WELL_CTL2));
    if (pw == 0xFFFFFFFFu) {
        MmUnmapIoSpace(hw->GpuMmioBase, hw->GpuMmioLength);
        hw->GpuMmioBase = NULL;
        hw->GpuMmioLength = 0u;
        return;
    }

    /* Exit DC5/DC6 if firmware left dynamic DC state enabled before audio access */
    dc = w98_read32(hw->GpuMmioBase, IGFX_REG(IGFX_DC_STATE_EN));
    if (dc != 0xFFFFFFFFu && (dc & IGFX_DC_STATE_EN_MASK) != 0u) {
        w98_write32(hw->GpuMmioBase, IGFX_REG(IGFX_DC_STATE_EN), dc & ~IGFX_DC_STATE_EN_MASK);
        osal_udelay(100);
    }

    /* Enable XE_LPD / Gen12 Display Power Well 2 (owns POWER_DOMAIN_AUDIO_PLAYBACK) */
    if (!(pw & IGFX_PW_CTL_STATE_PW2)) {
        w98_write32(hw->GpuMmioBase, IGFX_REG(IGFX_HSW_PWR_WELL_CTL2), pw | IGFX_PW_CTL_REQ_PW2);
        timeout = 100;
        while (!(w98_read32(hw->GpuMmioBase, IGFX_REG(IGFX_HSW_PWR_WELL_CTL2)) & IGFX_PW_CTL_STATE_PW2) &&
               timeout-- > 0) {
            osal_udelay(100);
        }
    }

    /* Enable audio pin buffer if disabled; preserve valid BIOS AUD_FREQ_CNTRL */
    pinctl = w98_read32(hw->GpuMmioBase, IGFX_REG(IGFX_AUD_PIN_BUF_CTL));
    if (pinctl != 0xFFFFFFFFu && !(pinctl & IGFX_AUD_PIN_BUF_ENABLE)) {
        w98_write32(hw->GpuMmioBase, IGFX_REG(IGFX_AUD_PIN_BUF_CTL), pinctl | IGFX_AUD_PIN_BUF_ENABLE);
    }
    freq = w98_read32(hw->GpuMmioBase, IGFX_REG(IGFX_AUD_FREQ_CNTRL));
    if (freq == 0u || freq == IGFX_AUD_FREQ_TGL_BROKEN) {
        w98_write32(hw->GpuMmioBase, IGFX_REG(IGFX_AUD_FREQ_CNTRL), IGFX_AUD_FREQ_GEN12);
    }
}

static VOID HdaIgfxConfigurePipes(PHDA_HW hw) {
    ULONG vld;
    LONG pipe;
    ULONG nonEdpCount = 0u;
    ULONG candCount = 0u;
    LONG candPipes[4];
    ULONG candModes[4];
    ULONG candClkRegs[4];
    ULONG candPixClks[4];
    ULONG candPorts[4];
    ULONG i;

    if (!hw || !hw->GpuMmioBase)
        return;

    hw->GpuPipeCount = 0u;

    /* Scan all active transcoder pipes (A..D) without modifying live TRANS_DDI_FUNC_CTL */
    for (pipe = 0; pipe < 4; pipe++) {
        ULONG ctl = w98_read32(hw->GpuMmioBase, IGFX_REG(IGFX_TRANS_DDI_FUNC_CTL(pipe)));
        if (ctl == 0xFFFFFFFFu)
            continue;
        if (ctl & IGFX_TRANS_DDI_ENABLE) {
            ULONG mode = (ctl & IGFX_TRANS_DDI_MODE_MASK) >> 24;
            ULONG port = (ctl & IGFX_TGL_TRANS_DDI_PORT_MASK) >> 27;
            ULONG ht = w98_read32(hw->GpuMmioBase, IGFX_REG(IGFX_TRANS_HTOTAL(pipe)));
            ULONG htotal = ((ht >> 16) & 0x1FFFu) + 1u;
            ULONG hact   = (ht & 0xFFFFu) + 1u;
            ULONG clkReg, pixClk;

            if (mode == IGFX_TRANS_DDI_MODE_DVI)
                continue; /* Do not disturb DVI-only transcoders */

            if (htotal == 4400u || hact >= 3840u) {
                clkReg = (13u << 16);
                pixClk = 594000u; /* Uses 594 MHz N/CTS table with N_PROG_EN */
            } else if (htotal == 1650u || hact == 1280u) {
                clkReg = (7u << 16);
                pixClk = 74250u;
            } else if (htotal == 800u || hact == 640u) {
                clkReg = (1u << 16);
                pixClk = 25200u;
            } else {
                clkReg = (9u << 16);
                pixClk = 148500u;
            }

            if (port != IGFX_PORT_A) {
                nonEdpCount++;
            }
            candPipes[candCount]   = pipe;
            candModes[candCount]   = mode;
            candClkRegs[candCount] = clkReg;
            candPixClks[candCount] = pixClk;
            candPorts[candCount]   = port;
            candCount++;
        }
    }

    /* Prefer external HDMI/DP pipes over Port A eDP whenever external audio-capable pipes are active */
    for (i = 0; i < candCount; i++) {
        if (nonEdpCount > 0u && candPorts[i] == IGFX_PORT_A &&
            (candModes[i] == IGFX_TRANS_DDI_MODE_DP_SST || candModes[i] == IGFX_TRANS_DDI_MODE_DP_MST)) {
            continue;
        }
        hw->GpuPipes[hw->GpuPipeCount]          = candPipes[i];
        hw->GpuPipeModes[hw->GpuPipeCount]      = candModes[i];
        hw->GpuHdmiClkRegs[hw->GpuPipeCount]    = candClkRegs[i];
        hw->GpuPixelClocksKhz[hw->GpuPipeCount] = candPixClks[i];
        hw->GpuPipeCount++;
    }

    if (hw->GpuPipeCount == 0u)
        return;

    vld = w98_read32(hw->GpuMmioBase, IGFX_REG(IGFX_HSW_AUD_PIN_ELD_CP_VLD));
    if (vld == 0xFFFFFFFFu)
        return;

    for (i = 0; i < hw->GpuPipeCount; i++) {
        pipe = hw->GpuPipes[i];

        /* Linux i915 only enables AUD_CONFIG_BE HBlank early timing for DisplayPort transcoders */
        if (hw->GpuPipeModes[i] == IGFX_TRANS_DDI_MODE_DP_SST ||
            hw->GpuPipeModes[i] == IGFX_TRANS_DDI_MODE_DP_MST) {
            ULONG be = w98_read32(hw->GpuMmioBase, IGFX_REG(IGFX_AUD_CONFIG_BE));
            if (be != 0xFFFFFFFFu) {
                be |= (1u << (24 + (ULONG)pipe));
                w98_write32(hw->GpuMmioBase, IGFX_REG(IGFX_AUD_CONFIG_BE), be);
            }
        }

        /* Match Linux i915 hsw_audio_codec_enable(): set AUDIO_OUTPUT_ENABLE and clear
         * AUDIO_ELD_VALID / INACTIVE / CP_READY without writing synthetic ELD data. */
        vld &= ~(IGFX_AUD_INACTIVE(pipe) | IGFX_AUD_CP_READY(pipe) | IGFX_AUD_ELD_VALID(pipe));
        vld |= IGFX_AUD_OUT_ENABLE(pipe);
        w98_write32(hw->GpuMmioBase, IGFX_REG(IGFX_HSW_AUD_PIN_ELD_CP_VLD), vld);
        osal_mdelay(17); /* Wait one ~60Hz vblank per Linux i915 hsw_audio_codec_enable */
    }

    HdaIgfxSetAudioRate(hw, 48000u);
}

static VOID HdaHwAddRef(PHDA_HW hw) {
    InterlockedIncrement(&hw->RefCount);
}

static VOID HdaHwRelease(PHDA_HW hw) {
    if (InterlockedDecrement(&hw->RefCount) == 0) {
        if (hw->MmioBase) {
            w98_write32(hw->MmioBase, HDA_REG_INTCTL, 0);
        }
        if (hw->IntSync) {
            hw->IntSync->lpVtbl->Disconnect(hw->IntSync);
            hw->IntSync->lpVtbl->Release(hw->IntSync);
            hw->IntSync = NULL;
        }
        InterlockedExchange(&hw->UnsolStopping, 1);
        KeRemoveQueueDpc(&hw->UnsolDpc);
        while (hw->UnsolDpcActive != 0) {
            KeStallExecutionProcessor(50u);
        }
        hda_shutdown(&hw->Core);
        if (hw->MmioBase) {
            MmUnmapIoSpace(hw->MmioBase, hw->MmioLength);
            hw->MmioBase = NULL;
        }
        if (hw->GpuMmioBase) {
            MmUnmapIoSpace(hw->GpuMmioBase, hw->GpuMmioLength);
            hw->GpuMmioBase = NULL;
        }
        W98Free(hw);
    }
}

static PDEVICE_OBJECT g_HdaPdo = NULL;

#define HDA_REBIOS_ICA_OFFSET 0x4F0u
#define HDA_REBIOS_ICA_SIG0   0x58464749u /* "IGFX" */
#define HDA_REBIOS_ICA_SIG1   0x52494452u /* "RDIR" */

static BOOLEAN HdaIsRebiosPresent(VOID) {
    PHYSICAL_ADDRESS phys;
    PUCHAR rom;
    ULONG i;
    BOOLEAN found = FALSE;

    phys.QuadPart = 0x000C0000LL;
    rom = (PUCHAR)MmMapIoSpace(phys, 0x4000u, MmNonCached);
    if (!rom)
        return FALSE;

    for (i = 0; i <= (0x4000u - 6u); i++) {
        if (rom[i] == 'R' && rom[i + 1u] == 'e' && rom[i + 2u] == 'B' &&
            rom[i + 3u] == 'I' && rom[i + 4u] == 'O' && rom[i + 5u] == 'S') {
            found = TRUE;
            break;
        }
    }

    MmUnmapIoSpace(rom, 0x4000u);
    return found;
}

static BOOLEAN HdaIsRebiosDirectReady(VOID) {
    PHYSICAL_ADDRESS phys;
    PVOID p0;
    ULONG sig0, sig1;

    phys.QuadPart = 0;
#ifdef WIN2K
    p0 = MmMapIoSpace(phys, 0x1000u, MmCached);
#else
    p0 = MmMapIoSpace(phys, 0x1000u, MmNonCached);
#endif
    if (!p0)
        return FALSE;

    sig0 = w98_read32(p0, HDA_REBIOS_ICA_OFFSET);
    sig1 = w98_read32(p0, HDA_REBIOS_ICA_OFFSET + 4u);
    MmUnmapIoSpace(p0, 0x1000u);

    return (sig0 == HDA_REBIOS_ICA_SIG0 && sig1 == HDA_REBIOS_ICA_SIG1) ? TRUE : FALSE;
}

static VOID HdaEnsureIgfxReady(PHDA_HW hw) {
    KIRQL oldIrql;

    PDEVICE_OBJECT pdo;

    if (!hw || !hw->HdmiEnabled || (*(volatile LONG *)&hw->GpuIgfxInitState) == 2)
        return;

    if (InterlockedExchange(&hw->GpuIgfxInitState, 1) != 0)
        return;

    pdo = hw->Pdo ? hw->Pdo : g_HdaPdo;

    if (pdo && W98ReadDriverFlag(pdo, L"DisableHdmiAudio")) {
        InterlockedExchange(&hw->GpuIgfxInitState, 2);
        return;
    }

    if (HdaIsRebiosPresent() &&
        !(pdo && W98ReadDriverFlag(pdo, L"ForceIgfxMmio")) &&
        !HdaIsRebiosDirectReady()) {
        /* Under ReBIOS, touching 00:02.0 BAR0 trips pci_virt_watch() and halts
         * emulated VGA/VBE redraws. Wait until igfx enters ReBIOS direct GOP
         * framebuffer mode (signaled in volatile BIOS ICA 0x4F0). */
        InterlockedExchange(&hw->GpuIgfxInitState, 0);
        return;
    }

    HdaIgfxPowerUp(hw, pdo);
    if (hw->GpuMmioBase) {
        if (!hw->Core.hdmi.found) {
            HdaIgfxCodecWakeOverride(hw, TRUE);
            osal_mdelay(2);
            HdaIgfxCodecWakeOverride(hw, FALSE);
            osal_mdelay(2);

            KeAcquireSpinLock(&hw->VerbLock, &oldIrql);
            hda_probe_hdmi_late(&hw->Core);
            KeReleaseSpinLock(&hw->VerbLock, oldIrql);
        }

        HdaIgfxConfigurePipes(hw);

        if (hw->Core.hdmi.found && hw->GpuPipeCount > 0u) {
            uint8_t isDp = (hw->GpuPipeModes[0] == IGFX_TRANS_DDI_MODE_DP_SST ||
                            hw->GpuPipeModes[0] == IGFX_TRANS_DDI_MODE_DP_MST) ? 1u : 0u;
            uint8_t p;
            KeAcquireSpinLock(&hw->VerbLock, &oldIrql);
            for (p = 0; p < hw->Core.hdmi.num_paths; p++) {
                hw->Core.hdmi.paths[p].is_dp = isDp;
            }
            KeReleaseSpinLock(&hw->VerbLock, oldIrql);
        }
    }

    InterlockedExchange(&hw->GpuIgfxInitState, 2);
}

/* =========================================================================
 * Interrupt Service Routine (DIRQL) & Unsolicited Response DPC (DISPATCH)
 * ========================================================================= */
static VOID NTAPI HdaUnsolDpcRoutine(
    PKDPC Dpc,
    PVOID DeferredContext,
    PVOID SystemArgument1,
    PVOID SystemArgument2)
{
    PHDA_HW hw = (PHDA_HW)DeferredContext;
    KIRQL oldIrql;
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    if (!hw || !hw->MmioBase || hw->UnsolStopping)
        return;

    InterlockedIncrement(&hw->UnsolDpcActive);
    if (!hw->UnsolStopping && hw->MmioBase) {
        KeAcquireSpinLock(&hw->VerbLock, &oldIrql);
        hda_process_unsol(&hw->Core);
        KeReleaseSpinLock(&hw->VerbLock, oldIrql);
    }
    InterlockedDecrement(&hw->UnsolDpcActive);
}

static BOOLEAN HdaIsrHandleStream(PHDA_HW hw, hda_stream_t *stream) {
    uint8_t sts = hda_stream_read_sts(&hw->Core, stream);
    hda_stream_ack_sts(&hw->Core, stream, HDA_SD_STS_INT_MASK);
    if (!stream->running || (sts & HDA_SD_STS_DESE)) {
        ULONG intctl;
        w98_write8(hw->MmioBase, stream->sd_offset + HDA_SD_CTL, 0u);
        intctl = w98_read32(hw->MmioBase, HDA_REG_INTCTL);
        w98_write32(hw->MmioBase, HDA_REG_INTCTL, intctl & ~(1u << stream->index));
        hda_stream_ack_sts(&hw->Core, stream, HDA_SD_STS_INT_MASK);
        stream->running = 0;
        return FALSE;
    }
    return (sts & HDA_SD_STS_BCIS) ? TRUE : FALSE;
}

static NTSTATUS NTAPI HdaIsr(PINTERRUPTSYNC IntSync, PVOID Context) {
    PHDA_HW hw = (PHDA_HW)Context;
    ULONG intsts;
    ULONG outMask, inMask;
    BOOLEAN notifyWave = FALSE;
    UNREFERENCED_PARAMETER(IntSync);

    if (!hw || !hw->MmioBase)
        return STATUS_UNSUCCESSFUL;

    intsts = w98_read32(hw->MmioBase, HDA_REG_INTSTS);
    if (intsts == 0xFFFFFFFFu || !(intsts & HDA_INTSTS_GIS))
        return STATUS_UNSUCCESSFUL;

    outMask = (1u << hw->Core.out_stream.index);
    inMask  = (1u << hw->Core.in_stream.index);

    if (intsts & outMask) {
        if (HdaIsrHandleStream(hw, &hw->Core.out_stream)) {
            notifyWave = TRUE;
        }
    }

    if (intsts & inMask) {
        if (HdaIsrHandleStream(hw, &hw->Core.in_stream)) {
            notifyWave = TRUE;
        }
    }

    {
        ULONG extraStreams = (intsts & 0x3FFFFFFFu) & ~(outMask | inMask);
        if (extraStreams) {
            ULONG totalStreams = (ULONG)hw->Core.num_iss + (ULONG)hw->Core.num_oss + (ULONG)hw->Core.num_bss;
            ULONG s;
            if (totalStreams > 30u) totalStreams = 30u;
            for (s = 0; s < totalStreams; s++) {
                if (extraStreams & (1u << s)) {
                    ULONG sdOff = 0x80u + s * 0x20u;
                    w98_write8(hw->MmioBase, sdOff + HDA_SD_STS, HDA_SD_STS_INT_MASK);
                }
            }
        }
    }

    if (intsts & HDA_INTSTS_CIS) {
        uint8_t rsts = w98_read8(hw->MmioBase, HDA_REG_RIRBSTS);
        uint8_t csts = w98_read8(hw->MmioBase, HDA_REG_CORBSTS);
        USHORT ssts  = w98_read16(hw->MmioBase, HDA_REG_STATESTS);
        if (rsts & HDA_RIRBSTS_MASK) {
            w98_write8(hw->MmioBase, HDA_REG_RIRBSTS, HDA_RIRBSTS_MASK);
            if (hw->Core.rirb_irq_en) {
                KeInsertQueueDpc(&hw->UnsolDpc, NULL, NULL);
            }
        }
        if (csts & 0x01u) {
            w98_write8(hw->MmioBase, HDA_REG_CORBSTS, 0x01u);
        }
        if (ssts & 0x7FFFu) {
            w98_write16(hw->MmioBase, HDA_REG_WAKEEN, 0u);
            w98_write16(hw->MmioBase, HDA_REG_STATESTS, (USHORT)(ssts & 0x7FFFu));
        }
    }

    (void)w98_read32(hw->MmioBase, HDA_REG_INTSTS);

    if (notifyWave) {
        PPORTWAVECYCLIC wavePort = hw->WavePort;
        PSERVICEGROUP svcGroup = hw->ServiceGroup;
        if (wavePort && svcGroup) {
            wavePort->lpVtbl->Notify(wavePort, svcGroup);
        }
    }

    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI HdaClearWaveSync(PINTERRUPTSYNC InterruptSync, PVOID DynamicContext) {
    PHDA_HW hw = (PHDA_HW)DynamicContext;
    UNREFERENCED_PARAMETER(InterruptSync);
    if (hw) {
        hw->WavePort = NULL;
        hw->ServiceGroup = NULL;
    }
    return STATUS_SUCCESS;
}

typedef struct _HDA_STREAM_SYNC_CTX {
    PHDA_HW       Hw;
    hda_stream_t *Stream;
} HDA_STREAM_SYNC_CTX;

static NTSTATUS NTAPI HdaStreamStartSync(PINTERRUPTSYNC InterruptSync, PVOID DynamicContext) {
    HDA_STREAM_SYNC_CTX *ctx = (HDA_STREAM_SYNC_CTX *)DynamicContext;
    UNREFERENCED_PARAMETER(InterruptSync);
    if (ctx && ctx->Hw && ctx->Stream) {
        hda_stream_start(&ctx->Hw->Core, ctx->Stream);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI HdaStreamStopDirqlSync(PINTERRUPTSYNC InterruptSync, PVOID DynamicContext) {
    HDA_STREAM_SYNC_CTX *ctx = (HDA_STREAM_SYNC_CTX *)DynamicContext;
    UNREFERENCED_PARAMETER(InterruptSync);
    if (ctx && ctx->Hw && ctx->Hw->MmioBase && ctx->Stream) {
        hda_stream_t *s = ctx->Stream;
        ULONG intctl;
        s->running = 0;
        intctl = w98_read32(ctx->Hw->MmioBase, HDA_REG_INTCTL);
        w98_write32(ctx->Hw->MmioBase, HDA_REG_INTCTL, intctl & ~(1u << s->index));
        w98_write8(ctx->Hw->MmioBase, s->sd_offset + HDA_SD_CTL, 0u);
        w98_write8(ctx->Hw->MmioBase, s->sd_offset + HDA_SD_STS, HDA_SD_STS_INT_MASK);
        (void)w98_read32(ctx->Hw->MmioBase, HDA_REG_INTSTS);
    }
    return STATUS_SUCCESS;
}

static VOID HdaSyncStreamStart(PHDA_HW hw, hda_stream_t *stream) {
    if (!hw || !hw->MmioBase || !stream)
        return;
    if (hw->IntSync) {
        HDA_STREAM_SYNC_CTX ctx;
        ctx.Hw = hw;
        ctx.Stream = stream;
        hw->IntSync->lpVtbl->CallSynchronizedRoutine(hw->IntSync, HdaStreamStartSync, &ctx);
    } else {
        hda_stream_start(&hw->Core, stream);
    }
}

static VOID HdaSyncStreamStop(PHDA_HW hw, hda_stream_t *stream) {
    if (!hw || !hw->MmioBase || !stream)
        return;
    if (hw->IntSync) {
        HDA_STREAM_SYNC_CTX ctx;
        ULONG timeout = 100u;
        ctx.Hw = hw;
        ctx.Stream = stream;
        hw->IntSync->lpVtbl->CallSynchronizedRoutine(hw->IntSync, HdaStreamStopDirqlSync, &ctx);
        while ((w98_read8(hw->MmioBase, stream->sd_offset + HDA_SD_CTL) & HDA_SD_CTL_RUN) && timeout--) {
            osal_udelay(10);
        }
        w98_write8(hw->MmioBase, stream->sd_offset + HDA_SD_STS, HDA_SD_STS_INT_MASK);
        (void)w98_read32(hw->MmioBase, HDA_REG_INTSTS);
    } else {
        hda_stream_stop(&hw->Core, stream);
    }
}

/* =========================================================================
 * IDmaChannel Wrapper (Software Master Volume / Mute for HDMI + Analog)
 * ========================================================================= */
typedef VOID (NTAPI *PFN_IDMA_PHYSICAL_ADDRESS)(IDmaChannel *This, PHYSICAL_ADDRESS *OutPhys);

static VOID HdaRefreshSoftGain(PHDA_HW hw) {
    int32_t lo = 0, hi = 0;
    uint32_t step = 0;
    LONG gl, gr;

    hda_get_output_vol_range(&hw->Core, &lo, &hi, &step);
    gl = (hw->Core.out_vol_l <= lo) ? 0L : (LONG)hda_ks_db_to_q15(hw->Core.out_vol_l);
    gr = (hw->Core.out_vol_r <= lo) ? 0L : (LONG)hda_ks_db_to_q15(hw->Core.out_vol_r);
    hw->SoftGainL = gl;
    hw->SoftGainR = gr;
    hw->SoftMute  = hw->Core.out_mute ? 1L : 0L;
}

typedef struct _HDA_DMA_WRAPPER {
    const IDmaChannelVtbl *lpVtbl;
    LONG                   RefCount;
    PDMACHANNEL            Inner;
    PHDA_HW                Hw;
    volatile LONG          Channels;
    volatile LONG          BitsPerSample;
} HDA_DMA_WRAPPER, *PHDA_DMA_WRAPPER;

static NTSTATUS NTAPI DmaWrap_QueryInterface(IDmaChannel *This, REFIID iid, PVOID *ppv) {
    if (GuidEq(iid, &MY_IID_IUnknown) || GuidEq(iid, &MY_IID_IDmaChannel)) {
        *ppv = This;
        This->lpVtbl->AddRef(This);
        return STATUS_SUCCESS;
    }
    *ppv = NULL;
    return STATUS_INVALID_PARAMETER;
}

static ULONG NTAPI DmaWrap_AddRef(IDmaChannel *This) {
    return (ULONG)InterlockedIncrement(&((PHDA_DMA_WRAPPER)This)->RefCount);
}

static ULONG NTAPI DmaWrap_Release(IDmaChannel *This) {
    PHDA_DMA_WRAPPER w = (PHDA_DMA_WRAPPER)This;
    LONG r = InterlockedDecrement(&w->RefCount);
    if (r == 0) {
        if (w->Inner) w->Inner->lpVtbl->Release(w->Inner);
        if (w->Hw) HdaHwRelease(w->Hw);
        W98Free(w);
    }
    return (ULONG)r;
}

static NTSTATUS NTAPI DmaWrap_AllocateBuffer(
    IDmaChannel *This, ULONG BufferSize, PPHYSICAL_ADDRESS PhysicalAddressConstraint)
{
    PHDA_DMA_WRAPPER w = (PHDA_DMA_WRAPPER)This;
    return w->Inner->lpVtbl->AllocateBuffer(w->Inner, BufferSize, PhysicalAddressConstraint);
}

static void NTAPI DmaWrap_FreeBuffer(IDmaChannel *This) {
    PHDA_DMA_WRAPPER w = (PHDA_DMA_WRAPPER)This;
    w->Inner->lpVtbl->FreeBuffer(w->Inner);
}

static ULONG NTAPI DmaWrap_TransferCount(IDmaChannel *This) {
    PHDA_DMA_WRAPPER w = (PHDA_DMA_WRAPPER)This;
    return w->Inner->lpVtbl->TransferCount(w->Inner);
}

static ULONG NTAPI DmaWrap_MaximumBufferSize(IDmaChannel *This) {
    PHDA_DMA_WRAPPER w = (PHDA_DMA_WRAPPER)This;
    return w->Inner->lpVtbl->MaximumBufferSize(w->Inner);
}

static ULONG NTAPI DmaWrap_AllocatedBufferSize(IDmaChannel *This) {
    PHDA_DMA_WRAPPER w = (PHDA_DMA_WRAPPER)This;
    return w->Inner->lpVtbl->AllocatedBufferSize(w->Inner);
}

static ULONG NTAPI DmaWrap_BufferSize(IDmaChannel *This) {
    PHDA_DMA_WRAPPER w = (PHDA_DMA_WRAPPER)This;
    return w->Inner->lpVtbl->BufferSize(w->Inner);
}

static void NTAPI DmaWrap_SetBufferSize(IDmaChannel *This, ULONG BufferSize) {
    PHDA_DMA_WRAPPER w = (PHDA_DMA_WRAPPER)This;
    w->Inner->lpVtbl->SetBufferSize(w->Inner, BufferSize);
}

static PVOID NTAPI DmaWrap_SystemAddress(IDmaChannel *This) {
    PHDA_DMA_WRAPPER w = (PHDA_DMA_WRAPPER)This;
    return w->Inner->lpVtbl->SystemAddress(w->Inner);
}

static PPHYSICAL_ADDRESS NTAPI DmaWrap_PhysicalAddress(IDmaChannel *This, PPHYSICAL_ADDRESS OutPhys) {
    PHDA_DMA_WRAPPER w = (PHDA_DMA_WRAPPER)This;
    ((PFN_IDMA_PHYSICAL_ADDRESS)(PVOID)w->Inner->lpVtbl->PhysicalAddress)(w->Inner, OutPhys);
    return OutPhys;
}

static PADAPTER_OBJECT NTAPI DmaWrap_GetAdapterObject(IDmaChannel *This) {
    PHDA_DMA_WRAPPER w = (PHDA_DMA_WRAPPER)This;
    return w->Inner->lpVtbl->GetAdapterObject(w->Inner);
}

static void NTAPI DmaWrap_CopyTo(IDmaChannel *This, PVOID Destination, PVOID Source, ULONG ByteCount) {
    PHDA_DMA_WRAPPER w = (PHDA_DMA_WRAPPER)This;
    LONG mute, gl, gr, ch, bits;

    if (!Destination || !Source || ByteCount == 0u)
        return;

    mute = w->Hw->SoftMute;
    gl   = w->Hw->SoftGainL;
    gr   = w->Hw->SoftGainR;
    if (mute != 0 || (gl <= 0 && gr <= 0)) {
        RtlZeroMemory(Destination, ByteCount);
        return;
    }
    if (gl >= 32768L && gr >= 32768L) {
        w->Inner->lpVtbl->CopyTo(w->Inner, Destination, Source, ByteCount);
        return;
    }

    ch   = w->Channels;
    bits = w->BitsPerSample;
    if (bits == 16 && (ByteCount & 1u) == 0u) {
        ULONG samples = ByteCount >> 1;
        const SHORT *src = (const SHORT *)Source;
        SHORT *dst = (SHORT *)Destination;
        ULONG k;

        if (ch == 2) {
            PVOID dmaBase = w->Inner->lpVtbl->SystemAddress(w->Inner);
            ULONG bufSize = w->Inner->lpVtbl->BufferSize(w->Inner);
            ULONG phase = 0u;

            if (dmaBase != NULL && bufSize > 0u) {
                ULONG_PTR baseAddr = (ULONG_PTR)dmaBase;
                ULONG_PTR dstAddr  = (ULONG_PTR)Destination;
                if (dstAddr >= baseAddr && (dstAddr - baseAddr) < (ULONG_PTR)bufSize) {
                    phase = (ULONG)(((dstAddr - baseAddr) >> 1) & 1u);
                }
            }
            if (phase == 0u && (samples & 1u) == 0u) {
                for (k = 0; k < samples; k += 2u) {
                    dst[k]      = (SHORT)(((LONG)src[k]      * gl) >> 15);
                    dst[k + 1u] = (SHORT)(((LONG)src[k + 1u] * gr) >> 15);
                }
            } else {
                for (k = 0; k < samples; k++) {
                    LONG g = ((phase + k) & 1u) ? gr : gl;
                    dst[k] = (SHORT)(((LONG)src[k] * g) >> 15);
                }
            }
            return;
        }
        if (ch == 1) {
            LONG gm = (gl + gr) >> 1;
            for (k = 0; k < samples; k++) {
                dst[k] = (SHORT)(((LONG)src[k] * gm) >> 15);
            }
            return;
        }
    }

    w->Inner->lpVtbl->CopyTo(w->Inner, Destination, Source, ByteCount);
}

static void NTAPI DmaWrap_CopyFrom(IDmaChannel *This, PVOID Destination, PVOID Source, ULONG ByteCount) {
    PHDA_DMA_WRAPPER w = (PHDA_DMA_WRAPPER)This;
    w->Inner->lpVtbl->CopyFrom(w->Inner, Destination, Source, ByteCount);
}

static const IDmaChannelVtbl g_DmaWrapVtbl = {
    DmaWrap_QueryInterface,
    DmaWrap_AddRef,
    DmaWrap_Release,
    DmaWrap_AllocateBuffer,
    DmaWrap_FreeBuffer,
    DmaWrap_TransferCount,
    DmaWrap_MaximumBufferSize,
    DmaWrap_AllocatedBufferSize,
    DmaWrap_BufferSize,
    DmaWrap_SetBufferSize,
    DmaWrap_SystemAddress,
    (PHYSICAL_ADDRESS (NTAPI *)(IDmaChannel *))(PVOID)DmaWrap_PhysicalAddress,
    DmaWrap_GetAdapterObject,
    DmaWrap_CopyTo,
    DmaWrap_CopyFrom
};

/* =========================================================================
 * WaveCyclic Stream COM Object (Pure C VTable)
 * ========================================================================= */
typedef struct _HDA_STREAM {
    const IMiniportWaveCyclicStreamVtbl *lpVtbl;
    LONG                RefCount;
    PHDA_HW             Hw;
    PDMACHANNEL         DmaChannel;
    PHDA_DMA_WRAPPER    DmaWrapper;
    hda_stream_t       *CoreStream;
    BOOLEAN             Capture;
    BOOLEAN             Armed;
    USHORT              HdaFmt;
    USHORT              BitsPerSample;
    USHORT              Channels;
    USHORT              BlockAlign;
    ULONG               SampleRate;
    ULONG               AvgBytesPerSec;
    KSSTATE             State;
} HDA_STREAM, *PHDA_STREAM;

static NTSTATUS NTAPI Stream_QueryInterface(IMiniportWaveCyclicStream *This, REFIID iid, PVOID *ppv) {
    if (GuidEq(iid, &MY_IID_IUnknown) || GuidEq(iid, &MY_IID_IMiniportWaveCyclicStream)) {
        *ppv = This;
        This->lpVtbl->AddRef(This);
        return STATUS_SUCCESS;
    }
    *ppv = NULL;
    return STATUS_INVALID_PARAMETER;
}

static ULONG NTAPI Stream_AddRef(IMiniportWaveCyclicStream *This) {
    return (ULONG)InterlockedIncrement(&((PHDA_STREAM)This)->RefCount);
}

static ULONG NTAPI Stream_Release(IMiniportWaveCyclicStream *This) {
    PHDA_STREAM s = (PHDA_STREAM)This;
    LONG r = InterlockedDecrement(&s->RefCount);
    if (r == 0) {
        if (s->Hw && s->Hw->MmioBase && s->CoreStream) {
            HdaSyncStreamStop(s->Hw, s->CoreStream);
        }
        if (s->DmaWrapper) {
            s->DmaWrapper->lpVtbl->Release((IDmaChannel *)s->DmaWrapper);
            s->DmaWrapper = NULL;
        }
        if (s->DmaChannel) s->DmaChannel->lpVtbl->Release(s->DmaChannel);
        if (s->Hw) HdaHwRelease(s->Hw);
        W98Free(s);
    }
    return (ULONG)r;
}

static uint64_t HdaGetDmaPhysicalAddress(PDMACHANNEL DmaChannel, PVOID DmaVirt) {
    PHYSICAL_ADDRESS phys;
    phys.QuadPart = 0;
    /* Win98/Win2k PORTCLS.SYS IDmaChannel::PhysicalAddress takes (This, OutPhys) via hidden out-ptr ABI */
    if (DmaChannel && DmaChannel->lpVtbl && DmaChannel->lpVtbl->PhysicalAddress) {
        ((PFN_IDMA_PHYSICAL_ADDRESS)(PVOID)DmaChannel->lpVtbl->PhysicalAddress)(DmaChannel, &phys);
    }
    if (phys.QuadPart == 0 && DmaVirt != NULL) {
        phys = MmGetPhysicalAddress(DmaVirt);
    }
    return (uint64_t)phys.QuadPart;
}

static NTSTATUS HdaProgramStream(PHDA_STREAM s) {
    ULONG bufSize = s->DmaChannel->lpVtbl->BufferSize(s->DmaChannel);
    PVOID dmaVirt = s->DmaChannel->lpVtbl->SystemAddress(s->DmaChannel);
    uint64_t dmaPhys = HdaGetDmaPhysicalAddress(s->DmaChannel, dmaVirt);
    KIRQL oldIrql;
    int rc;

    if (!dmaVirt || bufSize < HDA_BDL_FRAGS * 128u || dmaPhys == 0u || (dmaPhys & 0x7Fu) != 0u) {
        s->Armed = FALSE;
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    /* Allocate BDL at PASSIVE_LEVEL before acquiring VerbLock (DISPATCH_LEVEL) */
    if (hda_stream_alloc_bdl(s->CoreStream) != 0) {
        s->Armed = FALSE;
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    if (!s->Capture && s->Hw->HdmiEnabled && (*(volatile LONG *)&s->Hw->GpuIgfxInitState) == 0) {
        HdaEnsureIgfxReady(s->Hw);
    }

    KeAcquireSpinLock(&s->Hw->VerbLock, &oldIrql);
    if (!s->Capture && (*(volatile LONG *)&s->Hw->GpuIgfxInitState) == 2) {
        HdaIgfxSetAudioRate(s->Hw, s->SampleRate);
    }
    rc = hda_stream_setup(&s->Hw->Core, s->CoreStream,
                          dmaPhys, bufSize,
                          HDA_BDL_FRAGS, s->HdaFmt);
    KeReleaseSpinLock(&s->Hw->VerbLock, oldIrql);
    s->Armed = (rc == 0) ? TRUE : FALSE;
    return (rc == 0) ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

#pragma pack(push, 1)
typedef struct _HDA_WAVEFORMATEX {
    USHORT wFormatTag;
    USHORT nChannels;
    ULONG  nSamplesPerSec;
    ULONG  nAvgBytesPerSec;
    USHORT nBlockAlign;
    USHORT wBitsPerSample;
    USHORT cbSize;
} HDA_WAVEFORMATEX;

typedef struct _HDA_KSDATAFORMAT_WFX {
    KSDATAFORMAT     DataFormat;
    HDA_WAVEFORMATEX WaveFormatEx;
} HDA_KSDATAFORMAT_WFX;
#pragma pack(pop)

_Static_assert(sizeof(HDA_KSDATAFORMAT_WFX) == 82, "KSDATAFORMAT_WAVEFORMATEX must be 82 bytes");

static NTSTATUS NTAPI Stream_SetFormat(IMiniportWaveCyclicStream *This, PKSDATAFORMAT DataFormat) {
    PHDA_STREAM s = (PHDA_STREAM)This;
    HDA_KSDATAFORMAT_WFX *wf = (HDA_KSDATAFORMAT_WFX *)DataFormat;
    USHORT fmt;
    ULONG bps;

    if (!wf || DataFormat->FormatSize < sizeof(HDA_KSDATAFORMAT_WFX))
        return STATUS_INVALID_PARAMETER;

    if (wf->WaveFormatEx.wFormatTag != 1 /* WAVE_FORMAT_PCM */)
        return STATUS_INVALID_PARAMETER;

    if (wf->WaveFormatEx.nChannels < 1 || wf->WaveFormatEx.nChannels > 2)
        return STATUS_INVALID_PARAMETER;

    if (wf->WaveFormatEx.wBitsPerSample != 16)
        return STATUS_INVALID_PARAMETER;

    fmt = hda_encode_format(wf->WaveFormatEx.nSamplesPerSec,
                            wf->WaveFormatEx.wBitsPerSample,
                            wf->WaveFormatEx.nChannels);
    if (fmt == 0)
        return STATUS_INVALID_PARAMETER;

    s->HdaFmt         = fmt;
    s->SampleRate     = wf->WaveFormatEx.nSamplesPerSec;
    s->BitsPerSample  = wf->WaveFormatEx.wBitsPerSample;
    s->Channels       = wf->WaveFormatEx.nChannels;
    s->BlockAlign     = (USHORT)((s->Channels * s->BitsPerSample) / 8u);
    bps               = s->SampleRate * (ULONG)s->BlockAlign;
    s->AvgBytesPerSec = bps ? bps : 192000u;

    if (s->DmaWrapper) {
        s->DmaWrapper->Channels      = (LONG)s->Channels;
        s->DmaWrapper->BitsPerSample = (LONG)s->BitsPerSample;
    }

    return HdaProgramStream(s);
}

static ULONG NTAPI Stream_SetNotificationFreq(IMiniportWaveCyclicStream *This, ULONG Interval, PULONG FramingSize) {
    PHDA_STREAM s = (PHDA_STREAM)This;
    ULONG bufSize = s->DmaChannel->lpVtbl->BufferSize(s->DmaChannel);
    ULONG fragSize;

    if (bufSize < HDA_BDL_FRAGS * 4u)
        bufSize = HDA_DMA_BUF_SIZE;
    fragSize = bufSize / HDA_BDL_FRAGS;

    if (FramingSize)
        *FramingSize = fragSize;

    if (s->AvgBytesPerSec > 0) {
        ULONG ms = (fragSize * 1000u) / s->AvgBytesPerSec;
        return ms ? ms : 1u;
    }
    return Interval ? Interval : 10u;
}

static NTSTATUS NTAPI Stream_SetState(IMiniportWaveCyclicStream *This, KSSTATE NewState) {
    PHDA_STREAM s = (PHDA_STREAM)This;

    s->State = NewState;

    if (NewState == KSSTATE_RUN) {
        if (!s->Armed) {
            NTSTATUS st = HdaProgramStream(s);
            if (!NT_SUCCESS(st))
                return st;
        }
        HdaSyncStreamStart(s->Hw, s->CoreStream);
    } else if (NewState == KSSTATE_PAUSE) {
        HdaSyncStreamStop(s->Hw, s->CoreStream);
    } else if (NewState == KSSTATE_ACQUIRE) {
        if (!s->Armed) {
            NTSTATUS st = HdaProgramStream(s);
            if (!NT_SUCCESS(st))
                return st;
        }
    } else {
        /* KSSTATE_STOP */
        HdaSyncStreamStop(s->Hw, s->CoreStream);
        s->Armed = FALSE;
    }

    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI Stream_GetPosition(IMiniportWaveCyclicStream *This, PULONG Position) {
    PHDA_STREAM s = (PHDA_STREAM)This;
    ULONG bufSize;
    ULONG lpib;

    if (!Position)
        return STATUS_INVALID_PARAMETER;

    bufSize = s->DmaChannel->lpVtbl->BufferSize(s->DmaChannel);
    lpib = hda_stream_get_lpib(&s->Hw->Core, s->CoreStream);
    if (lpib == 0xFFFFFFFFu)
        lpib = 0u;

    if (bufSize > 0 && lpib >= bufSize)
        lpib %= bufSize;
    *Position = lpib;
    return STATUS_SUCCESS;
}

static ULONGLONG HdaUdivMod64(ULONGLONG n, ULONG d, PULONG remOut) {
    ULONGLONG q = 0;
    ULONG r = 0;
    int i;
    for (i = 63; i >= 0; i--) {
        ULONG carry = (ULONG)((n >> i) & 1u);
        ULONG hi = (r >> 31) & 1u;
        r = (r << 1) | carry;
        if (hi || r >= d) {
            r -= d;
            q |= (1ULL << i);
        }
    }
    if (remOut) *remOut = r;
    return q;
}

static NTSTATUS NTAPI Stream_NormalizePhysicalPosition(IMiniportWaveCyclicStream *This, PLONGLONG PhysicalPosition) {
    PHDA_STREAM s = (PHDA_STREAM)This;
    ULONG bps = s->AvgBytesPerSec ? s->AvgBytesPerSec : 192000u;
    ULONGLONG pos64;
    ULONG rem = 0, ms, r1, t10us, r2, t100ns;
    ULONGLONG sec;

    if (!PhysicalPosition)
        return STATUS_INVALID_PARAMETER;
    if (*PhysicalPosition < 0)
        *PhysicalPosition = 0;

    pos64 = (ULONGLONG)(*PhysicalPosition);

    /* Full 64-bit byte-to-100ns conversion without libgcc __udivdi3 */
    sec    = HdaUdivMod64(pos64, bps, &rem);
    ms     = (rem * 1000u) / bps;
    r1     = (rem * 1000u) % bps;
    t10us  = (r1 * 100u) / bps;
    r2     = (r1 * 100u) % bps;
    t100ns = (r2 * 100u) / bps;

    *PhysicalPosition = (LONGLONG)sec * 10000000LL +
                        (LONGLONG)ms * 10000LL +
                        (LONGLONG)t10us * 100LL +
                        (LONGLONG)t100ns;
    return STATUS_SUCCESS;
}

static VOID NTAPI Stream_Silence(IMiniportWaveCyclicStream *This, PVOID Buffer, ULONG ByteCount) {
    UNREFERENCED_PARAMETER(This);
    RtlZeroMemory(Buffer, ByteCount);
}

static const IMiniportWaveCyclicStreamVtbl g_StreamVtbl = {
    Stream_QueryInterface,
    Stream_AddRef,
    Stream_Release,
    Stream_SetFormat,
    Stream_SetNotificationFreq,
    Stream_SetState,
    Stream_GetPosition,
    Stream_NormalizePhysicalPosition,
    Stream_Silence
};

/* =========================================================================
 * WaveCyclic Miniport Descriptor & COM Object
 * ========================================================================= */
static KSDATARANGE_AUDIO g_PinDataRangeAudio = {
    .DataRange = {
        .FormatSize  = sizeof(KSDATARANGE_AUDIO),
        .MajorFormat = { 0x73647561, 0x0000, 0x0010, { 0x80,0x00,0x00,0xAA,0x00,0x38,0x9B,0x71 } },
        .SubFormat   = { 0x00000001, 0x0000, 0x0010, { 0x80,0x00,0x00,0xAA,0x00,0x38,0x9B,0x71 } },
        .Specifier   = { 0x05589F81, 0xC356, 0x11CE, { 0xBF,0x01,0x00,0xAA,0x00,0x55,0x59,0x5A } }
    },
    .MaximumChannels        = 2,
    .MinimumBitsPerSample   = 16,
    .MaximumBitsPerSample   = 16,
    .MinimumSampleFrequency = 8000,
    .MaximumSampleFrequency = 192000
};
static PKSDATARANGE g_PinDataRanges[] = { (PKSDATARANGE)&g_PinDataRangeAudio };

static KSDATARANGE g_AnalogDataRange = {
    .FormatSize  = sizeof(KSDATARANGE),
    .MajorFormat = { 0x73647561, 0x0000, 0x0010, { 0x80,0x00,0x00,0xAA,0x00,0x38,0x9B,0x71 } },
    .SubFormat   = { 0x6DBA3190, 0x67BD, 0x11CF, { 0xA0,0xF7,0x00,0x20,0xAF,0xD1,0x56,0xE4 } },
    .Specifier   = { 0x0F6417D6, 0xC318, 0x11D0, { 0xA4,0x3F,0x00,0xA0,0xC9,0x22,0x31,0x96 } }
};
static PKSDATARANGE g_AnalogDataRanges[] = { &g_AnalogDataRange };

static PCPIN_DESCRIPTOR g_WavePins[] = {
    /* Pin 0: Wave Render Sink */
    { .MaxGlobalInstanceCount = 1, .MaxFilterInstanceCount = 1,
      .KsPinDescriptor = { .DataRangesCount = 1, .DataRanges = g_PinDataRanges,
        .DataFlow = KSPIN_DATAFLOW_IN, .Communication = KSPIN_COMMUNICATION_SINK, .Category = &MY_KSCATEGORY_AUDIO } },
    /* Pin 1: Bridge Render Out -> connects to Topology Pin 0 */
    { .KsPinDescriptor = { .DataRangesCount = 1, .DataRanges = g_AnalogDataRanges,
        .DataFlow = KSPIN_DATAFLOW_OUT, .Communication = KSPIN_COMMUNICATION_NONE, .Category = &MY_KSCATEGORY_AUDIO } },
    /* Pin 2: Wave Capture Source */
    { .MaxGlobalInstanceCount = 1, .MaxFilterInstanceCount = 1,
      .KsPinDescriptor = { .DataRangesCount = 1, .DataRanges = g_PinDataRanges,
        .DataFlow = KSPIN_DATAFLOW_OUT, .Communication = KSPIN_COMMUNICATION_SINK, .Category = &MY_KSCATEGORY_AUDIO } },
    /* Pin 3: Bridge Capture In <- connects from Topology Pin 3 */
    { .KsPinDescriptor = { .DataRangesCount = 1, .DataRanges = g_AnalogDataRanges,
        .DataFlow = KSPIN_DATAFLOW_IN, .Communication = KSPIN_COMMUNICATION_NONE, .Category = &MY_KSCATEGORY_AUDIO } },
};

enum {
    HDA_WAVE_NODE_DAC   = 0,
    HDA_WAVE_NODE_ADC   = 1,
    HDA_WAVE_NODE_COUNT = 2
};

static const PCNODE_DESCRIPTOR g_WaveNodes[HDA_WAVE_NODE_COUNT] = {
    { .Flags = 0, .AutomationTable = NULL, .Type = &MY_KSNODETYPE_DAC, .Name = &MY_KSNODETYPE_DAC },
    { .Flags = 0, .AutomationTable = NULL, .Type = &MY_KSNODETYPE_ADC, .Name = &MY_KSNODETYPE_ADC },
};

static PCCONNECTION_DESCRIPTOR g_WaveConns[] = {
    { PCFILTER_NODE,      0,                     HDA_WAVE_NODE_DAC, KSNODEPIN_STANDARD_IN  },
    { HDA_WAVE_NODE_DAC,  KSNODEPIN_STANDARD_OUT, PCFILTER_NODE,    1                      },
    { PCFILTER_NODE,      3,                     HDA_WAVE_NODE_ADC, KSNODEPIN_STANDARD_IN  },
    { HDA_WAVE_NODE_ADC,  KSNODEPIN_STANDARD_OUT, PCFILTER_NODE,    2                      },
};

static PCFILTER_DESCRIPTOR g_WaveFilterDesc = {
    0, NULL, sizeof(PCPIN_DESCRIPTOR), 4, g_WavePins,
    sizeof(PCNODE_DESCRIPTOR), HDA_WAVE_NODE_COUNT, g_WaveNodes,
    sizeof(g_WaveConns) / sizeof(g_WaveConns[0]), g_WaveConns, 0, NULL
};

typedef struct _HDA_MINIPORT {
    const IMiniportWaveCyclicVtbl *lpVtbl;
    LONG            RefCount;
    PHDA_HW         Hw;
    PPORTWAVECYCLIC Port;
    PSERVICEGROUP   ServiceGroup;
} HDA_MINIPORT, *PHDA_MINIPORT;

static NTSTATUS NTAPI Mini_QueryInterface(IMiniportWaveCyclic *This, REFIID iid, PVOID *ppv) {
    if (GuidEq(iid, &MY_IID_IUnknown) || GuidEq(iid, &MY_IID_IMiniport) ||
        GuidEq(iid, &MY_IID_IMiniportWaveCyclic)) {
        *ppv = This;
        This->lpVtbl->AddRef(This);
        return STATUS_SUCCESS;
    }
    *ppv = NULL;
    return STATUS_INVALID_PARAMETER;
}

static ULONG NTAPI Mini_AddRef(IMiniportWaveCyclic *This) {
    return (ULONG)InterlockedIncrement(&((PHDA_MINIPORT)This)->RefCount);
}

static ULONG NTAPI Mini_Release(IMiniportWaveCyclic *This) {
    PHDA_MINIPORT m = (PHDA_MINIPORT)This;
    LONG r = InterlockedDecrement(&m->RefCount);
    if (r == 0) {
        if (m->Hw) {
            if (m->Hw->IntSync) {
                m->Hw->IntSync->lpVtbl->CallSynchronizedRoutine(m->Hw->IntSync, HdaClearWaveSync, m->Hw);
            } else {
                m->Hw->WavePort = NULL;
                m->Hw->ServiceGroup = NULL;
            }
        }
        if (m->ServiceGroup) m->ServiceGroup->lpVtbl->Release(m->ServiceGroup);
        if (m->Port) m->Port->lpVtbl->Release(m->Port);
        if (m->Hw) HdaHwRelease(m->Hw);
        W98Free(m);
    }
    return (ULONG)r;
}

static NTSTATUS NTAPI Mini_GetDescription(IMiniportWaveCyclic *This, PPCFILTER_DESCRIPTOR *Description) {
    UNREFERENCED_PARAMETER(This);
    *Description = &g_WaveFilterDesc;
    return STATUS_SUCCESS;
}

/* Discrete HDA PCM sample rates in preference order for range intersection */
static const ULONG g_HdaIntersectRates[] = {
    48000, 44100, 96000, 88200, 192000, 176400, 32000, 24000, 22050, 16000, 11025, 8000
};

static NTSTATUS NTAPI Mini_DataRangeIntersection(
    IMiniportWaveCyclic *This, ULONG PinId, PKSDATARANGE DataRange,
    PKSDATARANGE MatchingDataRange, ULONG OutputBufferLength,
    PVOID ResultantFormat, PULONG ResultantFormatLength)
{
    PKSDATARANGE_AUDIO clientRange;
    PKSDATARANGE_AUDIO myRange;
    HDA_KSDATAFORMAT_WFX *outFmt;
    ULONG minRate, maxRate, chosenRate = 0;
    ULONG maxCh, minBits, maxBits, chosenBits;
    ULONG i;
    UNREFERENCED_PARAMETER(This);

    /* Bridge pins (1, 3): defer to PortCls default analog matching */
    if (PinId != 0 && PinId != 2)
        return STATUS_NOT_IMPLEMENTED;

    if (!DataRange || !MatchingDataRange || !ResultantFormatLength)
        return STATUS_INVALID_PARAMETER;

    if (!GuidMatchOrWildcard(&DataRange->MajorFormat, &MY_KSDATAFORMAT_TYPE_AUDIO) ||
        !GuidMatchOrWildcard(&DataRange->SubFormat, &MY_KSDATAFORMAT_SUBTYPE_PCM) ||
        !GuidMatchOrWildcard(&DataRange->Specifier, &MY_KSDATAFORMAT_SPECIFIER_WAVEFORMATEX)) {
        return STATUS_NO_MATCH;
    }

    if (DataRange->FormatSize < sizeof(KSDATARANGE_AUDIO))
        return STATUS_NO_MATCH;

    clientRange = (PKSDATARANGE_AUDIO)DataRange;
    myRange     = (PKSDATARANGE_AUDIO)MatchingDataRange;

    maxCh = clientRange->MaximumChannels;
    if (maxCh > myRange->MaximumChannels)
        maxCh = myRange->MaximumChannels;
    if (maxCh == 0)
        return STATUS_NO_MATCH;

    minBits = (clientRange->MinimumBitsPerSample > myRange->MinimumBitsPerSample)
              ? clientRange->MinimumBitsPerSample : myRange->MinimumBitsPerSample;
    maxBits = (clientRange->MaximumBitsPerSample < myRange->MaximumBitsPerSample)
              ? clientRange->MaximumBitsPerSample : myRange->MaximumBitsPerSample;
    if (minBits > maxBits)
        return STATUS_NO_MATCH;

    if (maxBits >= 16 && minBits <= 16)
        chosenBits = 16;
    else
        return STATUS_NO_MATCH;

    minRate = (clientRange->MinimumSampleFrequency > myRange->MinimumSampleFrequency)
              ? clientRange->MinimumSampleFrequency : myRange->MinimumSampleFrequency;
    maxRate = (clientRange->MaximumSampleFrequency < myRange->MaximumSampleFrequency)
              ? clientRange->MaximumSampleFrequency : myRange->MaximumSampleFrequency;
    if (minRate > maxRate)
        return STATUS_NO_MATCH;

    for (i = 0; i < sizeof(g_HdaIntersectRates) / sizeof(g_HdaIntersectRates[0]); i++) {
        ULONG r = g_HdaIntersectRates[i];
        if (r >= minRate && r <= maxRate) {
            chosenRate = r;
            break;
        }
    }
    if (chosenRate == 0)
        return STATUS_NO_MATCH;

    *ResultantFormatLength = sizeof(HDA_KSDATAFORMAT_WFX);
    if (OutputBufferLength == 0)
        return STATUS_BUFFER_OVERFLOW;
    if (OutputBufferLength < sizeof(HDA_KSDATAFORMAT_WFX) || !ResultantFormat)
        return STATUS_BUFFER_TOO_SMALL;

    outFmt = (HDA_KSDATAFORMAT_WFX *)ResultantFormat;
    RtlZeroMemory(outFmt, sizeof(*outFmt));
    outFmt->DataFormat.FormatSize  = sizeof(HDA_KSDATAFORMAT_WFX);
    outFmt->DataFormat.SampleSize  = (chosenBits / 8u) * maxCh;
    outFmt->DataFormat.MajorFormat = MY_KSDATAFORMAT_TYPE_AUDIO;
    outFmt->DataFormat.SubFormat   = MY_KSDATAFORMAT_SUBTYPE_PCM;
    outFmt->DataFormat.Specifier   = MY_KSDATAFORMAT_SPECIFIER_WAVEFORMATEX;

    outFmt->WaveFormatEx.wFormatTag      = 1; /* WAVE_FORMAT_PCM */
    outFmt->WaveFormatEx.nChannels       = (USHORT)maxCh;
    outFmt->WaveFormatEx.nSamplesPerSec  = chosenRate;
    outFmt->WaveFormatEx.wBitsPerSample  = (USHORT)chosenBits;
    outFmt->WaveFormatEx.nBlockAlign     = (USHORT)((maxCh * chosenBits) / 8u);
    outFmt->WaveFormatEx.nAvgBytesPerSec = chosenRate * (ULONG)outFmt->WaveFormatEx.nBlockAlign;
    outFmt->WaveFormatEx.cbSize          = 0;

    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI Mini_Init(
    IMiniportWaveCyclic *This, PUNKNOWN UnknownAdapter,
    PRESOURCELIST ResourceList, PPORTWAVECYCLIC Port)
{
    PHDA_MINIPORT m = (PHDA_MINIPORT)This;
    NTSTATUS status;
    UNREFERENCED_PARAMETER(UnknownAdapter);

    m->Port = Port;
    Port->lpVtbl->AddRef(Port);
    m->Hw->WavePort = Port;

    status = PcNewServiceGroup(&m->ServiceGroup, NULL);
    if (!NT_SUCCESS(status)) return status;
    m->Hw->ServiceGroup = m->ServiceGroup;

    if (!ResourceList || ResourceList->lpVtbl->NumberOfEntriesOfType(ResourceList, CmResourceTypeInterrupt) == 0) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    status = PcNewInterruptSync(&m->Hw->IntSync, NULL, ResourceList, 0, InterruptSyncModeNormal);
    if (!NT_SUCCESS(status) || !m->Hw->IntSync) {
        return NT_SUCCESS(status) ? STATUS_INSUFFICIENT_RESOURCES : status;
    }

    status = m->Hw->IntSync->lpVtbl->RegisterServiceRoutine(m->Hw->IntSync, HdaIsr, m->Hw, FALSE);
    if (!NT_SUCCESS(status)) {
        m->Hw->IntSync->lpVtbl->Release(m->Hw->IntSync);
        m->Hw->IntSync = NULL;
        return status;
    }

    status = m->Hw->IntSync->lpVtbl->Connect(m->Hw->IntSync);
    if (!NT_SUCCESS(status)) {
        m->Hw->IntSync->lpVtbl->Release(m->Hw->IntSync);
        m->Hw->IntSync = NULL;
        return status;
    }

    /* Clear sticky controller status bits and enable stream interrupts (GIE only; no CIE) */
    w98_write16(m->Hw->MmioBase, HDA_REG_WAKEEN, 0u);
    w98_write16(m->Hw->MmioBase, HDA_REG_STATESTS, 0x7FFFu);
    w98_write8(m->Hw->MmioBase, HDA_REG_CORBSTS, 0x01u);
    w98_write8(m->Hw->MmioBase, HDA_REG_RIRBSTS, HDA_RIRBSTS_MASK);
    (void)w98_read32(m->Hw->MmioBase, HDA_REG_INTSTS);
    w98_write32(m->Hw->MmioBase, HDA_REG_INTCTL, HDA_INTCTL_GIE);
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI Mini_NewStream(
    IMiniportWaveCyclic *This, PMINIPORTWAVECYCLICSTREAM *Stream,
    PUNKNOWN OuterUnknown, POOL_TYPE PoolType, ULONG Pin, BOOLEAN Capture,
    PKSDATAFORMAT DataFormat, PDMACHANNEL *DmaChannel, PSERVICEGROUP *ServiceGroup)
{
    PHDA_MINIPORT m = (PHDA_MINIPORT)This;
    PHDA_STREAM s;
    NTSTATUS status;
    UNREFERENCED_PARAMETER(OuterUnknown); UNREFERENCED_PARAMETER(PoolType); UNREFERENCED_PARAMETER(Pin);

    s = (PHDA_STREAM)W98AllocNonPaged(sizeof(HDA_STREAM));
    if (!s) return STATUS_INSUFFICIENT_RESOURCES;

    s->lpVtbl         = &g_StreamVtbl;
    s->RefCount       = 1;
    s->Hw             = m->Hw;
    HdaHwAddRef(s->Hw);
    s->Capture        = Capture;
    s->Armed          = FALSE;
    s->CoreStream     = Capture ? &m->Hw->Core.in_stream : &m->Hw->Core.out_stream;
    s->HdaFmt         = 0x0011;
    s->SampleRate     = 48000;
    s->BitsPerSample  = 16;
    s->Channels       = 2;
    s->BlockAlign     = 4;
    s->AvgBytesPerSec = 192000;
    s->State          = KSSTATE_STOP;

    status = m->Port->lpVtbl->NewMasterDmaChannel(
        m->Port, &s->DmaChannel, NULL, NULL, HDA_DMA_BUF_SIZE, TRUE, FALSE,
        (DMA_WIDTH)0, (DMA_SPEED)0);
    if (!NT_SUCCESS(status)) {
        HdaHwRelease(s->Hw);
        W98Free(s);
        return status;
    }

    status = s->DmaChannel->lpVtbl->AllocateBuffer(s->DmaChannel, HDA_DMA_BUF_SIZE, NULL);
    if (!NT_SUCCESS(status)) {
        s->DmaChannel->lpVtbl->Release(s->DmaChannel);
        HdaHwRelease(s->Hw);
        W98Free(s);
        return status;
    }

    if (!Capture && m->Hw->SoftVolActive) {
        PHDA_DMA_WRAPPER wrap = (PHDA_DMA_WRAPPER)W98AllocNonPaged(sizeof(HDA_DMA_WRAPPER));
        if (!wrap) {
            s->DmaChannel->lpVtbl->Release(s->DmaChannel);
            HdaHwRelease(s->Hw);
            W98Free(s);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        wrap->lpVtbl        = &g_DmaWrapVtbl;
        wrap->RefCount      = 1;
        wrap->Inner         = s->DmaChannel;
        s->DmaChannel->lpVtbl->AddRef(s->DmaChannel);
        wrap->Hw            = s->Hw;
        HdaHwAddRef(s->Hw);
        wrap->Channels      = (LONG)s->Channels;
        wrap->BitsPerSample = (LONG)s->BitsPerSample;
        s->DmaWrapper       = wrap;
    }

    status = Stream_SetFormat((IMiniportWaveCyclicStream *)s, DataFormat);
    if (!NT_SUCCESS(status)) {
        if (s->DmaWrapper) {
            s->DmaWrapper->lpVtbl->Release((IDmaChannel *)s->DmaWrapper);
            s->DmaWrapper = NULL;
        }
        s->DmaChannel->lpVtbl->Release(s->DmaChannel);
        HdaHwRelease(s->Hw);
        W98Free(s);
        return status;
    }

    *Stream = (PMINIPORTWAVECYCLICSTREAM)s;
    if (s->DmaWrapper) {
        *DmaChannel = (PDMACHANNEL)s->DmaWrapper;
        s->DmaWrapper->lpVtbl->AddRef((IDmaChannel *)s->DmaWrapper);
    } else {
        *DmaChannel = s->DmaChannel;
        s->DmaChannel->lpVtbl->AddRef(s->DmaChannel);
    }
    *ServiceGroup = m->ServiceGroup;
    m->ServiceGroup->lpVtbl->AddRef(m->ServiceGroup);
    return STATUS_SUCCESS;
}

static const IMiniportWaveCyclicVtbl g_MiniVtbl = {
    Mini_QueryInterface,
    Mini_AddRef,
    Mini_Release,
    Mini_GetDescription,
    Mini_DataRangeIntersection,
    Mini_Init,
    Mini_NewStream
};

/* =========================================================================
 * Topology Miniport with Real Volume & Mute Nodes + Property Handlers
 * ========================================================================= */
enum {
    HDA_TOPO_NODE_OUT_VOL  = 0,
    HDA_TOPO_NODE_OUT_MUTE = 1,
    HDA_TOPO_NODE_IN_VOL   = 2,
    HDA_TOPO_NODE_IN_MUTE  = 3,
    HDA_TOPO_NODE_COUNT    = 4
};

typedef struct _HDA_TOPO {
    const IMiniportTopologyVtbl *lpVtbl;
    LONG            RefCount;
    PHDA_HW         Hw;
    PPORTTOPOLOGY   Port;
} HDA_TOPO, *PHDA_TOPO;

static NTSTATUS NTAPI Topo_PropertyVolume(PPCPROPERTY_REQUEST PropertyRequest) {
    PHDA_TOPO topo = (PHDA_TOPO)PropertyRequest->MajorTarget;
    PHDA_HW hw;
    BOOLEAN isCapture;
    KIRQL oldIrql;

    if (!topo || !topo->Hw)
        return STATUS_INVALID_PARAMETER;

    hw = topo->Hw;
    isCapture = (PropertyRequest->Node == HDA_TOPO_NODE_IN_VOL) ? TRUE : FALSE;

    if (PropertyRequest->Verb & KSPROPERTY_TYPE_BASICSUPPORT) {
        ULONG totalSize = sizeof(KSPROPERTY_DESCRIPTION) +
                          sizeof(KSPROPERTY_MEMBERSHEADER) +
                          sizeof(KSPROPERTY_STEPPING_LONG);
        int32_t minDb = 0, maxDb = 0;
        uint32_t stepDb = 65536u;

        if (isCapture)
            hda_get_input_vol_range(&hw->Core, &minDb, &maxDb, &stepDb);
        else
            hda_get_output_vol_range(&hw->Core, &minDb, &maxDb, &stepDb);

        if (PropertyRequest->ValueSize == 0) {
            PropertyRequest->ValueSize = totalSize;
            return STATUS_BUFFER_OVERFLOW;
        }
        if (PropertyRequest->ValueSize >= totalSize) {
            PKSPROPERTY_DESCRIPTION desc = (PKSPROPERTY_DESCRIPTION)PropertyRequest->Value;
            PKSPROPERTY_MEMBERSHEADER hdr = (PKSPROPERTY_MEMBERSHEADER)(desc + 1);
            PKSPROPERTY_STEPPING_LONG step = (PKSPROPERTY_STEPPING_LONG)(hdr + 1);

            RtlZeroMemory(desc, totalSize);
            desc->AccessFlags        = KSPROPERTY_TYPE_BASICSUPPORT | KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_SET;
            desc->DescriptionSize    = totalSize;
            desc->PropTypeSet.Set    = MY_KSPROPTYPESETID_General;
            desc->PropTypeSet.Id     = VT_I4;
            desc->PropTypeSet.Flags  = 0;
            desc->MembersListCount   = 1;
            desc->Reserved           = 0;

            hdr->MembersFlags        = KSPROPERTY_MEMBER_STEPPEDRANGES;
            hdr->MembersSize         = sizeof(KSPROPERTY_STEPPING_LONG);
            hdr->MembersCount        = 1;
            hdr->Flags               = KSPROPERTY_MEMBER_FLAG_BASICSUPPORT_MULTICHANNEL |
                                       KSPROPERTY_MEMBER_FLAG_BASICSUPPORT_UNIFORM;

            step->SteppingDelta      = stepDb;
            step->Reserved           = 0;
            step->Bounds.SignedMinimum = minDb;
            step->Bounds.SignedMaximum = maxDb;

            PropertyRequest->ValueSize = totalSize;
            return STATUS_SUCCESS;
        }
        if (PropertyRequest->ValueSize >= sizeof(KSPROPERTY_DESCRIPTION)) {
            PKSPROPERTY_DESCRIPTION desc = (PKSPROPERTY_DESCRIPTION)PropertyRequest->Value;
            RtlZeroMemory(desc, sizeof(*desc));
            desc->AccessFlags        = KSPROPERTY_TYPE_BASICSUPPORT | KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_SET;
            desc->DescriptionSize    = totalSize;
            desc->PropTypeSet.Set    = MY_KSPROPTYPESETID_General;
            desc->PropTypeSet.Id     = VT_I4;
            desc->PropTypeSet.Flags  = 0;
            desc->MembersListCount   = 1;
            PropertyRequest->ValueSize = sizeof(KSPROPERTY_DESCRIPTION);
            return STATUS_SUCCESS;
        }
        if (PropertyRequest->ValueSize >= sizeof(ULONG)) {
            *(PULONG)PropertyRequest->Value = KSPROPERTY_TYPE_BASICSUPPORT | KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_SET;
            PropertyRequest->ValueSize = sizeof(ULONG);
            return STATUS_SUCCESS;
        }
        return STATUS_BUFFER_TOO_SMALL;
    }

    /* GET / SET volume level (1/65536 dB) */
    if (PropertyRequest->ValueSize < sizeof(LONG) || !PropertyRequest->Value)
        return STATUS_BUFFER_TOO_SMALL;

    {
        LONG channel = -1;
        PLONG val = (PLONG)PropertyRequest->Value;

        if (PropertyRequest->InstanceSize >= sizeof(LONG) && PropertyRequest->Instance) {
            channel = *(PLONG)PropertyRequest->Instance;
        }

        if (PropertyRequest->Verb & KSPROPERTY_TYPE_GET) {
            int ch = (channel == 1) ? 1 : 0;
            KeAcquireSpinLock(&hw->VerbLock, &oldIrql);
            *val = isCapture ? hda_get_input_volume(&hw->Core, ch)
                             : hda_get_output_volume(&hw->Core, ch);
            KeReleaseSpinLock(&hw->VerbLock, oldIrql);
            PropertyRequest->ValueSize = sizeof(LONG);
            return STATUS_SUCCESS;
        }

        if (PropertyRequest->Verb & KSPROPERTY_TYPE_SET) {
            int ch = (channel == 0) ? 0 : ((channel == 1) ? 1 : -1);
            KeAcquireSpinLock(&hw->VerbLock, &oldIrql);
            if (isCapture) {
                hda_set_input_volume(&hw->Core, ch, (int32_t)(*val));
            } else {
                hda_set_output_volume(&hw->Core, ch, (int32_t)(*val));
                HdaRefreshSoftGain(hw);
            }
            KeReleaseSpinLock(&hw->VerbLock, oldIrql);
            PropertyRequest->ValueSize = sizeof(LONG);
            return STATUS_SUCCESS;
        }
    }

    return STATUS_INVALID_PARAMETER;
}

static NTSTATUS NTAPI Topo_PropertyMute(PPCPROPERTY_REQUEST PropertyRequest) {
    PHDA_TOPO topo = (PHDA_TOPO)PropertyRequest->MajorTarget;
    PHDA_HW hw;
    BOOLEAN isCapture;
    KIRQL oldIrql;

    if (!topo || !topo->Hw)
        return STATUS_INVALID_PARAMETER;

    hw = topo->Hw;
    isCapture = (PropertyRequest->Node == HDA_TOPO_NODE_IN_MUTE) ? TRUE : FALSE;

    if (PropertyRequest->Verb & KSPROPERTY_TYPE_BASICSUPPORT) {
        if (PropertyRequest->ValueSize == 0) {
            PropertyRequest->ValueSize = sizeof(KSPROPERTY_DESCRIPTION);
            return STATUS_BUFFER_OVERFLOW;
        }
        if (PropertyRequest->ValueSize >= sizeof(KSPROPERTY_DESCRIPTION)) {
            PKSPROPERTY_DESCRIPTION desc = (PKSPROPERTY_DESCRIPTION)PropertyRequest->Value;
            RtlZeroMemory(desc, sizeof(*desc));
            desc->AccessFlags        = KSPROPERTY_TYPE_BASICSUPPORT | KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_SET;
            desc->DescriptionSize    = sizeof(KSPROPERTY_DESCRIPTION);
            desc->PropTypeSet.Set    = MY_KSPROPTYPESETID_General;
            desc->PropTypeSet.Id     = VT_BOOL;
            desc->PropTypeSet.Flags  = 0;
            desc->MembersListCount   = 0;
            PropertyRequest->ValueSize = sizeof(KSPROPERTY_DESCRIPTION);
            return STATUS_SUCCESS;
        }
        if (PropertyRequest->ValueSize >= sizeof(ULONG)) {
            *(PULONG)PropertyRequest->Value = KSPROPERTY_TYPE_BASICSUPPORT | KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_SET;
            PropertyRequest->ValueSize = sizeof(ULONG);
            return STATUS_SUCCESS;
        }
        return STATUS_BUFFER_TOO_SMALL;
    }

    if (PropertyRequest->ValueSize < sizeof(LONG) || !PropertyRequest->Value)
        return STATUS_BUFFER_TOO_SMALL;

    if (PropertyRequest->Verb & KSPROPERTY_TYPE_GET) {
        PLONG val = (PLONG)PropertyRequest->Value;
        KeAcquireSpinLock(&hw->VerbLock, &oldIrql);
        *val = isCapture ? (LONG)hda_get_input_mute(&hw->Core)
                         : (LONG)hda_get_output_mute(&hw->Core);
        KeReleaseSpinLock(&hw->VerbLock, oldIrql);
        PropertyRequest->ValueSize = sizeof(LONG);
        return STATUS_SUCCESS;
    }

    if (PropertyRequest->Verb & KSPROPERTY_TYPE_SET) {
        uint8_t mute = (*(PLONG)PropertyRequest->Value != 0) ? 1u : 0u;
        KeAcquireSpinLock(&hw->VerbLock, &oldIrql);
        if (isCapture) {
            hda_set_input_mute(&hw->Core, mute);
        } else {
            hda_set_output_mute(&hw->Core, mute);
            HdaRefreshSoftGain(hw);
        }
        KeReleaseSpinLock(&hw->VerbLock, oldIrql);
        PropertyRequest->ValueSize = sizeof(LONG);
        return STATUS_SUCCESS;
    }

    return STATUS_INVALID_PARAMETER;
}

static const PCPROPERTY_ITEM g_PropVolume[] = {
    {
        .Set     = &MY_KSPROPSETID_Audio,
        .Id      = KSPROPERTY_AUDIO_VOLUMELEVEL,
        .Flags   = PCPROPERTY_ITEM_FLAG_GET | PCPROPERTY_ITEM_FLAG_SET | PCPROPERTY_ITEM_FLAG_BASICSUPPORT,
        .Handler = Topo_PropertyVolume
    }
};

static const PCPROPERTY_ITEM g_PropMute[] = {
    {
        .Set     = &MY_KSPROPSETID_Audio,
        .Id      = KSPROPERTY_AUDIO_MUTE,
        .Flags   = PCPROPERTY_ITEM_FLAG_GET | PCPROPERTY_ITEM_FLAG_SET | PCPROPERTY_ITEM_FLAG_BASICSUPPORT,
        .Handler = Topo_PropertyMute
    }
};

static const PCAUTOMATION_TABLE g_AutoVolume = {
    sizeof(PCPROPERTY_ITEM), 1, g_PropVolume,
    0, 0, NULL,
    0, 0, NULL,
    0
};

static const PCAUTOMATION_TABLE g_AutoMute = {
    sizeof(PCPROPERTY_ITEM), 1, g_PropMute,
    0, 0, NULL,
    0, 0, NULL,
    0
};

static const PCNODE_DESCRIPTOR g_TopoNodes[HDA_TOPO_NODE_COUNT] = {
    /* Node 0: Master Output Volume */
    { .Flags = 0, .AutomationTable = &g_AutoVolume, .Type = &MY_KSNODETYPE_VOLUME, .Name = &MY_KSNODETYPE_VOLUME },
    /* Node 1: Master Output Mute */
    { .Flags = 0, .AutomationTable = &g_AutoMute,   .Type = &MY_KSNODETYPE_MUTE,   .Name = &MY_KSNODETYPE_MUTE   },
    /* Node 2: Capture Volume */
    { .Flags = 0, .AutomationTable = &g_AutoVolume, .Type = &MY_KSNODETYPE_VOLUME, .Name = &MY_KSNODETYPE_VOLUME },
    /* Node 3: Capture Mute */
    { .Flags = 0, .AutomationTable = &g_AutoMute,   .Type = &MY_KSNODETYPE_MUTE,   .Name = &MY_KSNODETYPE_MUTE   },
};

static PCPIN_DESCRIPTOR g_TopoPins[] = {
    /* Pin 0: Wave Render In (from Wave Pin 1) */
    { .KsPinDescriptor = { .DataRangesCount = 1, .DataRanges = g_AnalogDataRanges,
        .DataFlow = KSPIN_DATAFLOW_IN, .Communication = KSPIN_COMMUNICATION_NONE, .Category = &MY_KSCATEGORY_AUDIO } },
    /* Pin 1: Speaker / Headphone Out */
    { .KsPinDescriptor = { .DataRangesCount = 1, .DataRanges = g_AnalogDataRanges,
        .DataFlow = KSPIN_DATAFLOW_OUT, .Communication = KSPIN_COMMUNICATION_NONE, .Category = &MY_KSNODETYPE_SPEAKER } },
    /* Pin 2: Rear Microphone In */
    { .KsPinDescriptor = { .DataRangesCount = 1, .DataRanges = g_AnalogDataRanges,
        .DataFlow = KSPIN_DATAFLOW_IN, .Communication = KSPIN_COMMUNICATION_NONE, .Category = &MY_KSNODETYPE_MICROPHONE } },
    /* Pin 3: Wave Capture Out (to Wave Pin 3) */
    { .KsPinDescriptor = { .DataRangesCount = 1, .DataRanges = g_AnalogDataRanges,
        .DataFlow = KSPIN_DATAFLOW_OUT, .Communication = KSPIN_COMMUNICATION_NONE, .Category = &MY_KSCATEGORY_AUDIO } },
};

static PCCONNECTION_DESCRIPTOR g_TopoConns[] = {
    /* Render: Pin 0 -> Out Volume (0) -> Out Mute (1) -> Pin 1 (Speaker/HP) */
    { PCFILTER_NODE,          0,                      HDA_TOPO_NODE_OUT_VOL,  KSNODEPIN_STANDARD_IN  },
    { HDA_TOPO_NODE_OUT_VOL,  KSNODEPIN_STANDARD_OUT, HDA_TOPO_NODE_OUT_MUTE, KSNODEPIN_STANDARD_IN  },
    { HDA_TOPO_NODE_OUT_MUTE, KSNODEPIN_STANDARD_OUT, PCFILTER_NODE,          1                      },
    /* Capture: Pin 2 (Mic) -> In Volume (2) -> In Mute (3) -> Pin 3 */
    { PCFILTER_NODE,          2,                      HDA_TOPO_NODE_IN_VOL,   KSNODEPIN_STANDARD_IN  },
    { HDA_TOPO_NODE_IN_VOL,   KSNODEPIN_STANDARD_OUT, HDA_TOPO_NODE_IN_MUTE,  KSNODEPIN_STANDARD_IN  },
    { HDA_TOPO_NODE_IN_MUTE,  KSNODEPIN_STANDARD_OUT, PCFILTER_NODE,          3                      },
};

static PCFILTER_DESCRIPTOR g_TopoFilterDesc = {
    0,
    NULL,
    sizeof(PCPIN_DESCRIPTOR),
    4,
    g_TopoPins,
    sizeof(PCNODE_DESCRIPTOR),
    HDA_TOPO_NODE_COUNT,
    g_TopoNodes,
    sizeof(g_TopoConns) / sizeof(g_TopoConns[0]),
    g_TopoConns,
    0,
    NULL
};

static NTSTATUS NTAPI Topo_QueryInterface(IMiniportTopology *This, REFIID iid, PVOID *ppv) {
    if (GuidEq(iid, &MY_IID_IUnknown) || GuidEq(iid, &MY_IID_IMiniport) ||
        GuidEq(iid, &MY_IID_IMiniportTopology)) {
        *ppv = This;
        This->lpVtbl->AddRef(This);
        return STATUS_SUCCESS;
    }
    *ppv = NULL;
    return STATUS_INVALID_PARAMETER;
}

static ULONG NTAPI Topo_AddRef(IMiniportTopology *This) {
    return (ULONG)InterlockedIncrement(&((PHDA_TOPO)This)->RefCount);
}

static ULONG NTAPI Topo_Release(IMiniportTopology *This) {
    PHDA_TOPO t = (PHDA_TOPO)This;
    LONG r = InterlockedDecrement(&t->RefCount);
    if (r == 0) {
        if (t->Port) t->Port->lpVtbl->Release(t->Port);
        if (t->Hw) HdaHwRelease(t->Hw);
        W98Free(t);
    }
    return (ULONG)r;
}

static NTSTATUS NTAPI Topo_GetDescription(IMiniportTopology *This, PPCFILTER_DESCRIPTOR *Description) {
    UNREFERENCED_PARAMETER(This);
    *Description = &g_TopoFilterDesc;
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI Topo_DataRangeIntersection(
    IMiniportTopology *This, ULONG PinId, PKSDATARANGE DataRange,
    PKSDATARANGE MatchingDataRange, ULONG OutputBufferLength,
    PVOID ResultantFormat, PULONG ResultantFormatLength)
{
    UNREFERENCED_PARAMETER(This); UNREFERENCED_PARAMETER(PinId);
    UNREFERENCED_PARAMETER(DataRange); UNREFERENCED_PARAMETER(MatchingDataRange);
    UNREFERENCED_PARAMETER(OutputBufferLength); UNREFERENCED_PARAMETER(ResultantFormat);
    UNREFERENCED_PARAMETER(ResultantFormatLength);
    /* PortCls handles analog bridge pin intersection directly for Topology filters */
    return STATUS_NOT_IMPLEMENTED;
}

static NTSTATUS NTAPI Topo_Init(
    IMiniportTopology *This, PUNKNOWN UnknownAdapter,
    PRESOURCELIST ResourceList, PPORTTOPOLOGY Port)
{
    PHDA_TOPO t = (PHDA_TOPO)This;
    UNREFERENCED_PARAMETER(UnknownAdapter); UNREFERENCED_PARAMETER(ResourceList);
    t->Port = Port;
    Port->lpVtbl->AddRef(Port);
    return STATUS_SUCCESS;
}

static const IMiniportTopologyVtbl g_TopoVtbl = {
    Topo_QueryInterface,
    Topo_AddRef,
    Topo_Release,
    Topo_GetDescription,
    Topo_DataRangeIntersection,
    Topo_Init
};

/* =========================================================================
 * PortCls Adapter StartDevice / AddDevice / DriverEntry
 * ========================================================================= */

static VOID HdaSetMiscbdcge(PDEVICE_OBJECT Pdo, BOOLEAN enable) {
    UCHAR cgctl = 0;
    if (!Pdo)
        return;
    if (NT_SUCCESS(W98ReadPciConfig(Pdo, &cgctl, HDA_PCI_CGCTL, sizeof(cgctl)))) {
        if (enable)
            cgctl |= (UCHAR)HDA_PCI_CGCTL_MISCBDCGE;
        else
            cgctl &= (UCHAR)~HDA_PCI_CGCTL_MISCBDCGE;
        W98WritePciConfig(Pdo, &cgctl, HDA_PCI_CGCTL, sizeof(cgctl));
    }
}

static NTSTATUS NTAPI HdaStartDevice(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp,
    PRESOURCELIST ResourceList)
{
    PHDA_HW hw;
    PHDA_MINIPORT mini;
    PHDA_TOPO topo;
    PPORT wavePort = NULL, topoPort = NULL;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR memDesc;
    UCHAR tcsel = 0;
    NTSTATUS status;

    if (!ResourceList || ResourceList->lpVtbl->NumberOfEntriesOfType(ResourceList, CmResourceTypeMemory) < 1) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* Reset Intel PCH HDA TCSEL bits [2:0] to TC0, clear DEVC NSNPEN, and ensure PCI INTx */
    if (g_HdaPdo) {
        USHORT devc = 0;
        W98PciEnableAndDisableMsi(g_HdaPdo);
        if (NT_SUCCESS(W98ReadPciConfig(g_HdaPdo, &tcsel, HDA_PCI_TCSEL, sizeof(tcsel)))) {
            tcsel &= (UCHAR)~HDA_PCI_TCSEL_MASK;
            W98WritePciConfig(g_HdaPdo, &tcsel, HDA_PCI_TCSEL, sizeof(tcsel));
        }
        if (NT_SUCCESS(W98ReadPciConfig(g_HdaPdo, &devc, HDA_PCI_DEVC, sizeof(devc))) &&
            (devc & HDA_PCI_DEVC_NOSNOOP)) {
            devc &= (USHORT)~HDA_PCI_DEVC_NOSNOOP;
            W98WritePciConfig(g_HdaPdo, &devc, HDA_PCI_DEVC, sizeof(devc));
        }
    }

    hw = (PHDA_HW)W98AllocNonPaged(sizeof(HDA_HW));
    if (!hw) return STATUS_INSUFFICIENT_RESOURCES;
    hw->RefCount = 1;
    KeInitializeSpinLock(&hw->VerbLock);
    KeInitializeDpc(&hw->UnsolDpc, HdaUnsolDpcRoutine, hw);
    hw->Pdo = g_HdaPdo;

    memDesc = ResourceList->lpVtbl->FindTranslatedEntry(ResourceList, CmResourceTypeMemory, 0);
    if (!memDesc) { HdaHwRelease(hw); return STATUS_INSUFFICIENT_RESOURCES; }

    hw->MmioLength = memDesc->u.Memory.Length;
    hw->MmioBase = MmMapIoSpace(memDesc->u.Memory.Start, hw->MmioLength, MmNonCached);
    if (!hw->MmioBase) { HdaHwRelease(hw); return STATUS_INSUFFICIENT_RESOURCES; }

    /* Keep GPU 00:02.0 MMIO untouched at boot (pre-vga.drv); lazily enable HDMI on first playback */
    {
        BOOLEAN enableHdmi = (g_HdaPdo && W98ReadDriverFlag(g_HdaPdo, L"DisableHdmiAudio")) ? FALSE : TRUE;
        int attempt;
        BOOLEAN probed = FALSE;

        hw->HdmiEnabled = enableHdmi;
        hw->GpuIgfxInitState = 0;
        hw->Core.disable_hdmi = enableHdmi ? 0u : 1u;

        for (attempt = 0; attempt < 2; attempt++) {
            int init_rc;
            if (attempt > 0) {
                hda_shutdown(&hw->Core);
            }
            HdaSetMiscbdcge(g_HdaPdo, FALSE);
            init_rc = hda_init(&hw->Core, hw->MmioBase, 0);
            HdaSetMiscbdcge(g_HdaPdo, TRUE);
            if (init_rc == 0) {
                hw->Core.disable_hdmi = enableHdmi ? 0u : 1u;
                if (hda_probe_codecs(&hw->Core) == 0) {
                    probed = TRUE;
                    break;
                }
            }
        }
        if (!probed) {
            HdaHwRelease(hw);
            return STATUS_IO_DEVICE_ERROR;
        }
    }
    if ((!hw->Core.codec_found || (hw->Core.num_out_paths == 0 && !hw->Core.in_path.valid)) &&
        (!hw->Core.hdmi.found || hw->Core.hdmi.num_paths == 0)) {
        HdaHwRelease(hw);
        return STATUS_IO_DEVICE_ERROR;
    }

    if (hw->HdmiEnabled) {
        hda_set_soft_vol_mode(&hw->Core, 1u);
        hw->SoftVolActive = TRUE;
    }
    hda_set_output_volume(&hw->Core, -1, -12 * 65536);
    HdaRefreshSoftGain(hw);

    /* Create and register WaveCyclic subdevice */
    status = PcNewPort(&wavePort, &MY_CLSID_PortWaveCyclic);
    if (!NT_SUCCESS(status)) { HdaHwRelease(hw); return status; }

    mini = (PHDA_MINIPORT)W98AllocNonPaged(sizeof(HDA_MINIPORT));
    if (!mini) { wavePort->lpVtbl->Release(wavePort); HdaHwRelease(hw); return STATUS_INSUFFICIENT_RESOURCES; }
    mini->lpVtbl = &g_MiniVtbl;
    mini->RefCount = 1;
    mini->Hw = hw;
    HdaHwAddRef(hw);

    status = wavePort->lpVtbl->Init(wavePort, DeviceObject, Irp, (PUNKNOWN)mini, NULL, ResourceList);
    if (NT_SUCCESS(status)) {
        status = PcRegisterSubdevice(DeviceObject, L"Wave", (PUNKNOWN)wavePort);
    }
    mini->lpVtbl->Release((IMiniportWaveCyclic *)mini);

    /* Create and register Topology subdevice + physical connections */
    if (NT_SUCCESS(status)) {
        status = PcNewPort(&topoPort, &MY_CLSID_PortTopology);
        if (NT_SUCCESS(status)) {
            topo = (PHDA_TOPO)W98AllocNonPaged(sizeof(HDA_TOPO));
            if (topo) {
                topo->lpVtbl = &g_TopoVtbl;
                topo->RefCount = 1;
                topo->Hw = hw;
                HdaHwAddRef(hw);
                status = topoPort->lpVtbl->Init(topoPort, DeviceObject, Irp, (PUNKNOWN)topo, NULL, ResourceList);
                if (NT_SUCCESS(status)) {
                    status = PcRegisterSubdevice(DeviceObject, L"Topology", (PUNKNOWN)topoPort);
                }
                if (NT_SUCCESS(status)) {
                    PcRegisterPhysicalConnection(DeviceObject, (PUNKNOWN)wavePort, 1, (PUNKNOWN)topoPort, 0);
                    PcRegisterPhysicalConnection(DeviceObject, (PUNKNOWN)topoPort, 3, (PUNKNOWN)wavePort, 3);
                }
                topo->lpVtbl->Release((IMiniportTopology *)topo);
            } else {
                status = STATUS_INSUFFICIENT_RESOURCES;
            }
            topoPort->lpVtbl->Release(topoPort);
        }
    }

    wavePort->lpVtbl->Release(wavePort);
    HdaHwRelease(hw);
    return status;
}

static NTSTATUS NTAPI HdaAddDevice(PDRIVER_OBJECT DriverObject, PDEVICE_OBJECT PhysicalDeviceObject) {
    g_HdaPdo = PhysicalDeviceObject;
    return PcAddAdapterDevice(DriverObject, PhysicalDeviceObject, HdaStartDevice, 2, 0);
}

NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
    return PcInitializeAdapterDriver(DriverObject, RegistryPath, HdaAddDevice);
}
