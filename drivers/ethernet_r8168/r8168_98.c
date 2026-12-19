/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * r8168_98.c - Windows 98 / 98SE Pure NDIS 4.0 Miniport Driver for Realtek RTL8111/8168h
 * Hardware: PCI\VEN_10EC&DEV_8168&REV_15 (SUBSYS_012310EC) - RTL8168h (RTL_GIGA_MAC_VER_46)
 *
 * Ported line-by-line from Linux v6.12:
 *   - drivers/net/ethernet/realtek/r8169.h
 *   - drivers/net/ethernet/realtek/r8169_main.c
 *   - drivers/net/ethernet/realtek/r8169_phy_config.c
 *   - include/uapi/linux/mii.h
 *   - include/linux/crc32.h (ether_crc)
 *
 * Pure NDIS 4.0 serialized miniport: imports ONLY NDIS.SYS (zero HAL.dll / ntoskrnl.exe
 * imports) for native compatibility with Windows 98 Gold & Windows 98SE DevLoader=*ndis.
 */

#if !defined(_AMD64_) && !defined(_X86_)
#define _X86_ 1
#endif
#define NDIS_MINIPORT_DRIVER 1
#define NDIS50_MINIPORT 1
#define BINARY_COMPATIBLE 1

#include <ndis.h>

/*
 * Force real NDIS.SYS imports instead of mingw-w64's NT-kernel macro expansions,
 * so this pure NDIS miniport has zero HAL.dll / ntoskrnl.exe dependencies on Win98.
 */
#undef NdisAllocateSpinLock
#undef NdisFreeSpinLock
#undef NdisAcquireSpinLock
#undef NdisReleaseSpinLock
#undef NdisDprAcquireSpinLock
#undef NdisDprReleaseSpinLock
#undef NdisQueryBuffer
#undef NdisStallExecution
#undef NdisMIndicateStatus
#undef NdisMIndicateStatusComplete
#undef NdisMSendComplete
#undef NdisMSendResourcesAvailable

NDISAPI VOID NTAPI NdisAllocateSpinLock(IN PNDIS_SPIN_LOCK SpinLock);
NDISAPI VOID NTAPI NdisFreeSpinLock(IN PNDIS_SPIN_LOCK SpinLock);
NDISAPI VOID NTAPI NdisAcquireSpinLock(IN PNDIS_SPIN_LOCK SpinLock);
NDISAPI VOID NTAPI NdisReleaseSpinLock(IN PNDIS_SPIN_LOCK SpinLock);
NDISAPI VOID NTAPI NdisDprAcquireSpinLock(IN PNDIS_SPIN_LOCK SpinLock);
NDISAPI VOID NTAPI NdisDprReleaseSpinLock(IN PNDIS_SPIN_LOCK SpinLock);
NDISAPI VOID NTAPI NdisQueryBuffer(IN PNDIS_BUFFER Buffer, OUT PVOID *VirtualAddress OPTIONAL, OUT PUINT Length);
NDISAPI VOID NTAPI NdisMIndicateStatus(IN NDIS_HANDLE MiniportAdapterHandle, IN NDIS_STATUS GeneralStatus, IN PVOID StatusBuffer, IN UINT StatusBufferSize);
NDISAPI VOID NTAPI NdisMIndicateStatusComplete(IN NDIS_HANDLE MiniportAdapterHandle);
NDISAPI VOID NTAPI NdisMSendComplete(IN NDIS_HANDLE MiniportAdapterHandle, IN PNDIS_PACKET Packet, IN NDIS_STATUS Status);
NDISAPI VOID NTAPI NdisMSendResourcesAvailable(IN NDIS_HANDLE MiniportAdapterHandle);

#ifdef _WIN64
_Static_assert(__builtin_offsetof(NDIS_MINIPORT_BLOCK, EthDB) == 0x190, "EthDB offset (x64)");
_Static_assert(__builtin_offsetof(NDIS_MINIPORT_BLOCK, EthRxIndicateHandler) == 0x280, "EthRxIndicateHandler offset (x64)");
_Static_assert(__builtin_offsetof(NDIS_MINIPORT_BLOCK, EthRxCompleteHandler) == 0x298, "EthRxCompleteHandler offset (x64)");
#else
_Static_assert(__builtin_offsetof(NDIS_MINIPORT_BLOCK, EthDB) == 0xD8, "EthDB offset");
_Static_assert(__builtin_offsetof(NDIS_MINIPORT_BLOCK, EthRxIndicateHandler) == 0x164, "EthRxIndicateHandler offset");
_Static_assert(__builtin_offsetof(NDIS_MINIPORT_BLOCK, EthRxCompleteHandler) == 0x170, "EthRxCompleteHandler offset");
#endif

#define BIT(n)                  (1u << (n))
#define ARRAY_SIZE(x)           (sizeof(x) / sizeof((x)[0]))

/* =========================================================================
 * Realtek RTL8168/8169 MMIO Registers (from Linux v6.12 r8169_main.c)
 * ========================================================================= */
#define RTL_MAC0                0x00
#define RTL_MAC4                0x04
#define RTL_MAR0                0x08
#define RTL_EEE_LED             0x1B
#define RTL_TXDESC_ADDR_LO      0x20
#define RTL_TXDESC_ADDR_HI      0x24
#define RTL_CHIPCMD             0x37
#define RTL_TXPOLL              0x38
#define RTL_INTRMASK            0x3C
#define RTL_INTRSTATUS          0x3E
#define RTL_TXCONFIG            0x40
#define RTL_RXCONFIG            0x44
#define RTL_CFG9346             0x50
#define RTL_CONFIG1             0x52
#define RTL_CONFIG2             0x53
#define RTL_CONFIG3             0x54
#define RTL_CONFIG4             0x55
#define RTL_CONFIG5             0x56
#define RTL_PHYAR               0x60
#define RTL_CSIDR               0x64
#define RTL_CSIAR               0x68
#define RTL_PHYSTATUS           0x6C
#define RTL_ERIDR               0x70
#define RTL_ERIAR               0x74
#define RTL_EPHYAR              0x80
#define RTL_OCPDR               0xB0
#define RTL_OCPAR               0xB4
#define RTL_GPHY_OCP            0xB8
#define RTL_DLLPR               0xD0
#define RTL_MCU                 0xD3
#define RTL_RXMAXSIZE           0xDA
#define RTL_CPLUSCMD            0xE0
#define RTL_INTRMITIGATE        0xE2
#define RTL_RXDESC_ADDR_LO      0xE4
#define RTL_RXDESC_ADDR_HI      0xE8
#define RTL_MAXTXPKTSIZE        0xEC
#define RTL_MISC                0xF0
#define RTL_MISC_1              0xF2

/* ChipCmd bits */
#define CMD_STOP_REQ            0x80
#define CMD_RESET               0x10
#define CMD_RX_ENB              0x08
#define CMD_TX_ENB              0x04

/* TxPoll bits */
#define TXPOLL_HPQ              0x80
#define TXPOLL_NPQ              0x40

/* Cfg9346 bits */
#define CFG9346_LOCK            0x00
#define CFG9346_UNLOCK          0xC0

/* Config2 / Config3 / Config5 bits */
#define CFG2_CLKREQ_EN          BIT(7)
#define CFG3_RDY_TO_L23         BIT(1)
#define CFG5_ASPM_EN            BIT(0)

/* DLLPR / MISC / MISC_1 / MCU bits */
#define DLLPR_TX_10M_PS_EN      BIT(7)
#define DLLPR_PFM_EN            BIT(6)
#define MISC_RXDV_GATED_EN      BIT(19)
#define MISC_1_PFM_D3COLD_EN    BIT(6)

#define MCU_NOW_IS_OOB          BIT(7)
#define MCU_TX_EMPTY            BIT(5)
#define MCU_RX_EMPTY            BIT(4)
#define MCU_RXTX_EMPTY          (MCU_TX_EMPTY | MCU_RX_EMPTY)
#define MCU_LINK_LIST_RDY       BIT(1)

/* ERIAR bits */
#define ERIAR_FLAG              0x80000000u
#define ERIAR_WRITE_CMD         0x80000000u
#define ERIAR_READ_CMD          0x00000000u
#define ERIAR_TYPE_SHIFT        16
#define ERIAR_EXGMAC            (0x00u << ERIAR_TYPE_SHIFT)
#define ERIAR_MASK_SHIFT        12
#define ERIAR_MASK_0001         (0x1u << ERIAR_MASK_SHIFT)
#define ERIAR_MASK_0011         (0x3u << ERIAR_MASK_SHIFT)
#define ERIAR_MASK_1111         (0xFu << ERIAR_MASK_SHIFT)

/* EPHYAR bits */
#define EPHYAR_FLAG             0x80000000u
#define EPHYAR_WRITE_CMD        0x80000000u
#define EPHYAR_REG_MASK         0x1Fu
#define EPHYAR_REG_SHIFT        16
#define EPHYAR_DATA_MASK        0xFFFFu

/* CSIAR bits */
#define CSIAR_FLAG              0x80000000u
#define CSIAR_WRITE_CMD         0x80000000u
#define CSIAR_BYTE_ENABLE       0x0000F000u
#define CSIAR_ADDR_MASK         0x00000FFFu

/* OCPAR / GPHY_OCP / OCPDR bits */
#define OCPAR_FLAG              0x80000000u
#define OCP_STD_PHY_BASE        0xA400u

/* CPlusCmd bits */
#define CPCMD_RX_VLAN           BIT(6)
#define CPCMD_RX_CHKSUM         BIT(5)
#define CPCMD_INTT_MASK         0x0003u

/* MaxTxPacketSize values (unit: 128 bytes) */
#define EARLY_SIZE              0x27
#define TX_PACKET_MAX           (8064 >> 7) /* 0x3F */

/* Interrupt status/mask bits (Linux rtl_set_irq_mask for RTL8168h) */
#define INT_ROK                 0x0001u
#define INT_RER                 0x0002u
#define INT_TOK                 0x0004u
#define INT_TER                 0x0008u
#define INT_RXOVERFLOW          0x0010u
#define INT_LINKCHG             0x0020u
#define RTL_INTR_EVENTS         (INT_ROK | INT_RER | INT_TOK | INT_TER | INT_LINKCHG)

/* RxConfig bits */
#define RCR_ACCEPT_ALLPHYS      0x00000001u
#define RCR_ACCEPT_MYPHYS       0x00000002u
#define RCR_ACCEPT_MULTICAST    0x00000004u
#define RCR_ACCEPT_BROADCAST    0x00000008u
#define RCR_ACCEPT_OK_MASK      0x0000000Fu
#define RCR_ACCEPT_MASK         0x0000003Fu
#define RCR_RX128_INT_EN        (1u << 15)
#define RCR_RX_MULTI_EN         (1u << 14)
#define RCR_RX_EARLY_OFF        (1u << 11)
#define RCR_RX_DMA_BURST        (7u << 8)
#define RTL_RXCFG_8168H         (RCR_RX128_INT_EN | RCR_RX_MULTI_EN | RCR_RX_EARLY_OFF | RCR_RX_DMA_BURST)
#define RTL_RXCFG_GENERIC       (RCR_RX128_INT_EN | RCR_RX_MULTI_EN | RCR_RX_DMA_BURST)

/* TxConfig bits (Linux rtl_set_tx_config_registers) */
#define TCR_IFG_STD             (3u << 24)
#define TCR_EMPTY               (1u << 11)
#define TCR_MXDMA_UNLIMITED     (7u << 8)
#define TCR_AUTO_FIFO           (1u << 7)

/* PHYstatus bits (Linux rtl8169_PHYstatus) */
#define PHY_TX_FLOW_CTRL        0x40
#define PHY_RX_FLOW_CTRL        0x20
#define PHY_1000MF              0x10
#define PHY_100M                0x08
#define PHY_10M                 0x04
#define PHY_LINK_STATUS         0x02
#define PHY_FULL_DUP            0x01

/* Standard MII registers & bits (from Linux include/uapi/linux/mii.h) */
#define MII_BMCR                0x00
#define MII_BMSR                0x01
#define MII_ADVERTISE           0x04
#define MII_CTRL1000            0x09

#define BMCR_FULLDPLX           0x0100u
#define BMCR_ANRESTART          0x0200u
#define BMCR_ISOLATE            0x0400u
#define BMCR_PDOWN              0x0800u
#define BMCR_ANENABLE           0x1000u
#define BMCR_RESET              0x8000u

#define ADVERTISE_CSMA          0x0001u
#define ADVERTISE_10HALF        0x0020u
#define ADVERTISE_10FULL        0x0040u
#define ADVERTISE_100HALF       0x0080u
#define ADVERTISE_100FULL       0x0100u
#define ADVERTISE_PAUSE_CAP     0x0400u
#define ADVERTISE_PAUSE_ASYM    0x0800u
#define ADVERTISE_1000HALF      0x0100u
#define ADVERTISE_1000FULL      0x0200u

/* Descriptor flags (RTL8168 16-byte DMA descriptor) */
#define DESC_OWN                0x80000000u
#define DESC_EOR                0x40000000u
#define DESC_FS                 0x20000000u
#define DESC_LS                 0x10000000u
#define RX_RES                  (1u << 21)

#define NUM_TX_DESC             16
#define NUM_RX_CHUNKS           2
#define RX_CHUNK_DESCS          16
#define NUM_RX_DESC             (NUM_RX_CHUNKS * RX_CHUNK_DESCS)
#define PKT_BUF_SIZE            2048
#define MAX_FRAME_SIZE          1514
#define ETH_ADDR_LEN            6
#define ETH_ZLEN                60
#define MAX_MULTICAST_LIST      32
#define RING_ALIGN              256u

typedef enum _RTL_MAC_VER {
    RTL_MAC_GENERIC = 0,
    RTL_MAC_VER_40_44,          /* RTL8168g family */
    RTL_MAC_VER_46,             /* RTL8168h / RTL8168m (XID 0x541 / 0x6c0) */
} RTL_MAC_VER;

typedef struct _RTL_EPHY_INFO {
    ULONG  Offset;
    USHORT Mask;
    USHORT Bits;
} RTL_EPHY_INFO;

typedef struct _R8168_RX_CTX {
    PUCHAR Data;
    ULONG  Length;
} R8168_RX_CTX;

#pragma pack(push, 1)
typedef struct _RTL_DESC {
    ULONG Opts1;
    ULONG Opts2;
    ULONG AddrLow;
    ULONG AddrHigh;
} RTL_DESC, *PRTL_DESC;
#pragma pack(pop)

typedef struct _R8168_ADAPTER {
    NDIS_HANDLE             AdapterHandle;
    PVOID                   MmioBase;
    ULONG                   MmioLength;
    NDIS_MINIPORT_INTERRUPT Interrupt;
    BOOLEAN                 InterruptRegistered;
    NDIS_SPIN_LOCK          Lock;

    /* Chip identification & state */
    USHORT                  ChipXid;
    RTL_MAC_VER             MacVer;
    ULONG                   OcpBase;
    USHORT                  CpCmd;
    ULONG                   Cfg9346Count;

    /* Raw shared memory allocations (for freeing) and 256-byte aligned rings */
    PVOID                   TxRingRaw;
    NDIS_PHYSICAL_ADDRESS   TxRingRawPhys;
    PRTL_DESC               TxRing;
    ULONG                   TxRingPhysLo;

    PVOID                   RxRingRaw;
    NDIS_PHYSICAL_ADDRESS   RxRingRawPhys;
    PRTL_DESC               RxRing;
    ULONG                   RxRingPhysLo;

    PUCHAR                  TxBufs;
    NDIS_PHYSICAL_ADDRESS   TxBufsPhys;
    PUCHAR                  RxBufs[NUM_RX_CHUNKS];
    NDIS_PHYSICAL_ADDRESS   RxBufsPhys[NUM_RX_CHUNKS];

    ULONG                   TxHead;
    ULONG                   TxTail;
    ULONG                   RxIdx;

    UCHAR                   PermMac[ETH_ADDR_LEN];
    UCHAR                   CurrMac[ETH_ADDR_LEN];
    UCHAR                   MulticastList[MAX_MULTICAST_LIST][ETH_ADDR_LEN];
    ULONG                   MulticastCount;
    ULONG                   PacketFilter;
    ULONG                   LinkSpeedBps;
    BOOLEAN                 LinkUp;
    BOOLEAN                 FullDuplex;
    BOOLEAN                 MapRegsAllocated;
    BOOLEAN                 PollMode;
    BOOLEAN                 ShutdownRegistered;
    volatile BOOLEAN        InitComplete;
    volatile BOOLEAN        IntrEnabled;
    volatile LONG           PollTimerActive;
    NDIS_MINIPORT_TIMER     PollTimer;
    volatile USHORT         PendingIntr;
    ULONG                   LastTxTail;
    ULONG                   TxHangTicks;
    ULONG                   CurrentLookahead;

    ULONG                   TxOk;
    ULONG                   RxOk;
    ULONG                   TxErr;
    ULONG                   RxErr;
} R8168_ADAPTER, *PR8168_ADAPTER;

/* =========================================================================
 * Low-level MMIO & Delay Helpers (zero HAL dependency)
 * ========================================================================= */
static __inline UCHAR rtl_r8(PR8168_ADAPTER a, ULONG reg) {
    return *(volatile UCHAR *)((PUCHAR)a->MmioBase + reg);
}
static __inline USHORT rtl_r16(PR8168_ADAPTER a, ULONG reg) {
    return *(volatile USHORT *)((PUCHAR)a->MmioBase + reg);
}
static __inline ULONG rtl_r32(PR8168_ADAPTER a, ULONG reg) {
    return *(volatile ULONG *)((PUCHAR)a->MmioBase + reg);
}
static __inline VOID rtl_w8(PR8168_ADAPTER a, ULONG reg, UCHAR v) {
    *(volatile UCHAR *)((PUCHAR)a->MmioBase + reg) = v;
}
static __inline VOID rtl_w16(PR8168_ADAPTER a, ULONG reg, USHORT v) {
    *(volatile USHORT *)((PUCHAR)a->MmioBase + reg) = v;
}
static __inline VOID rtl_w32(PR8168_ADAPTER a, ULONG reg, ULONG v) {
    *(volatile ULONG *)((PUCHAR)a->MmioBase + reg) = v;
}

/* Linux rtl_pci_commit() */
static __inline VOID rtl_pci_commit(PR8168_ADAPTER a) {
    (VOID)rtl_r8(a, RTL_CHIPCMD);
}

static __inline VOID rtl_io_delay_us(ULONG us) {
#ifdef WIN2K
    while (us > 50u) {
        KeStallExecutionProcessor(50u);
        us -= 50u;
    }
    if (us) {
        KeStallExecutionProcessor(us);
    }
#else
    UCHAR dummy;
    while (us--) {
        /* Standard PC ~1us port 0x80 delay (safe at any IRQL, zero HAL import) */
        __asm__ __volatile__("inb $0x80, %0" : "=a"(dummy));
    }
#endif
}

static VOID rtl_delay_us(ULONG us, BOOLEAN canSleep) {
    if (canSleep && us >= 1000) {
        NdisMSleep(us);
    } else {
        rtl_io_delay_us(us);
    }
}

/* Linux rtl_unlock_config_regs() / rtl_lock_config_regs() */
static VOID rtl_unlock_config_regs(PR8168_ADAPTER a) {
    if (a->Cfg9346Count++ == 0) {
        rtl_w8(a, RTL_CFG9346, CFG9346_UNLOCK);
    }
}

static VOID rtl_lock_config_regs(PR8168_ADAPTER a) {
    if (a->Cfg9346Count > 0 && --a->Cfg9346Count == 0) {
        rtl_w8(a, RTL_CFG9346, CFG9346_LOCK);
    }
}

/* Linux rtl_mod_config2() / rtl_mod_config5() */
static VOID rtl_mod_config2(PR8168_ADAPTER a, UCHAR clearBits, UCHAR setBits) {
    UCHAR val = rtl_r8(a, RTL_CONFIG2);
    rtl_w8(a, RTL_CONFIG2, (UCHAR)((val & ~clearBits) | setBits));
}

static VOID rtl_mod_config5(PR8168_ADAPTER a, UCHAR clearBits, UCHAR setBits) {
    UCHAR val = rtl_r8(a, RTL_CONFIG5);
    rtl_w8(a, RTL_CONFIG5, (UCHAR)((val & ~clearBits) | setBits));
}

/* =========================================================================
 * MAC OCP, ERI, EPHY, CSI & PHY OCP Accessors (Linux v6.12 r8169_main.c)
 * ========================================================================= */

/* Linux r8168_mac_ocp_write / read / modify */
static VOID r8168_mac_ocp_write(PR8168_ADAPTER a, ULONG reg, USHORT data) {
    if (reg & 0xFFFF0001u) return;
    rtl_w32(a, RTL_OCPDR, OCPAR_FLAG | (reg << 15) | (ULONG)data);
}

static USHORT r8168_mac_ocp_read(PR8168_ADAPTER a, ULONG reg) {
    if (reg & 0xFFFF0001u) return 0;
    rtl_w32(a, RTL_OCPDR, reg << 15);
    return (USHORT)(rtl_r32(a, RTL_OCPDR) & 0xFFFFu);
}

static VOID r8168_mac_ocp_modify(PR8168_ADAPTER a, ULONG reg, USHORT mask, USHORT setVal) {
    USHORT data = r8168_mac_ocp_read(a, reg);
    r8168_mac_ocp_write(a, reg, (USHORT)((data & ~mask) | setVal));
}

/* Linux _rtl_eri_write / rtl_eri_write / _rtl_eri_read / rtl_eri_read */
static VOID rtl_eri_write(PR8168_ADAPTER a, ULONG addr, ULONG mask, ULONG val) {
    ULONG i;
    ULONG cmd = ERIAR_WRITE_CMD | ERIAR_EXGMAC | mask | (addr & 0x0FFFu);

    if ((addr & 3u) || !mask) return;
    rtl_w32(a, RTL_ERIDR, val);
    rtl_w32(a, RTL_ERIAR, cmd);
    for (i = 0; i < 100; i++) {
        if (!(rtl_r32(a, RTL_ERIAR) & ERIAR_FLAG)) break;
        rtl_io_delay_us(100);
    }
}

static ULONG rtl_eri_read(PR8168_ADAPTER a, ULONG addr) {
    ULONG i;
    ULONG cmd = ERIAR_READ_CMD | ERIAR_EXGMAC | ERIAR_MASK_1111 | (addr & 0x0FFFu);

    rtl_w32(a, RTL_ERIAR, cmd);
    for (i = 0; i < 100; i++) {
        if (rtl_r32(a, RTL_ERIAR) & ERIAR_FLAG) {
            return rtl_r32(a, RTL_ERIDR);
        }
        rtl_io_delay_us(100);
    }
    return 0xFFFFFFFFu;
}

static VOID rtl_w0w1_eri(PR8168_ADAPTER a, ULONG addr, ULONG p, ULONG m) {
    ULONG val = rtl_eri_read(a, addr);
    rtl_eri_write(a, addr, ERIAR_MASK_1111, (val & ~m) | p);
}

static VOID rtl_eri_set_bits(PR8168_ADAPTER a, ULONG addr, ULONG p) {
    rtl_w0w1_eri(a, addr, p, 0);
}

static VOID rtl_eri_clear_bits(PR8168_ADAPTER a, ULONG addr, ULONG m) {
    rtl_w0w1_eri(a, addr, 0, m);
}

/* Linux rtl_ephy_write / rtl_ephy_read / __rtl_ephy_init */
static VOID rtl_ephy_write(PR8168_ADAPTER a, ULONG regAddr, USHORT val) {
    ULONG i;
    rtl_w32(a, RTL_EPHYAR, EPHYAR_WRITE_CMD | ((ULONG)val & EPHYAR_DATA_MASK) |
            ((regAddr & EPHYAR_REG_MASK) << EPHYAR_REG_SHIFT));
    for (i = 0; i < 100; i++) {
        if (!(rtl_r32(a, RTL_EPHYAR) & EPHYAR_FLAG)) break;
        rtl_io_delay_us(10);
    }
    rtl_io_delay_us(10);
}

static USHORT rtl_ephy_read(PR8168_ADAPTER a, ULONG regAddr) {
    ULONG i;
    rtl_w32(a, RTL_EPHYAR, (regAddr & EPHYAR_REG_MASK) << EPHYAR_REG_SHIFT);
    for (i = 0; i < 100; i++) {
        if (rtl_r32(a, RTL_EPHYAR) & EPHYAR_FLAG) {
            return (USHORT)(rtl_r32(a, RTL_EPHYAR) & EPHYAR_DATA_MASK);
        }
        rtl_io_delay_us(10);
    }
    return 0xFFFFu;
}

static VOID rtl_ephy_init(PR8168_ADAPTER a, const RTL_EPHY_INFO *info, ULONG count) {
    ULONG i;
    for (i = 0; i < count; i++) {
        USHORT w = (USHORT)((rtl_ephy_read(a, info[i].Offset) & ~info[i].Mask) | info[i].Bits);
        rtl_ephy_write(a, info[i].Offset, w);
    }
}

/* Linux rtl_csi_write / rtl_csi_read / rtl_set_def_aspm_entry_latency */
static VOID rtl_csi_write(PR8168_ADAPTER a, ULONG addr, ULONG val) {
    ULONG i;
    rtl_w32(a, RTL_CSIDR, val);
    rtl_w32(a, RTL_CSIAR, CSIAR_WRITE_CMD | (addr & CSIAR_ADDR_MASK) | CSIAR_BYTE_ENABLE);
    for (i = 0; i < 100; i++) {
        if (!(rtl_r32(a, RTL_CSIAR) & CSIAR_FLAG)) break;
        rtl_io_delay_us(10);
    }
}

static ULONG rtl_csi_read(PR8168_ADAPTER a, ULONG addr) {
    ULONG i;
    rtl_w32(a, RTL_CSIAR, (addr & CSIAR_ADDR_MASK) | CSIAR_BYTE_ENABLE);
    for (i = 0; i < 100; i++) {
        if (rtl_r32(a, RTL_CSIAR) & CSIAR_FLAG) {
            return rtl_r32(a, RTL_CSIDR);
        }
        rtl_io_delay_us(10);
    }
    return 0xFFFFFFFFu;
}

static VOID rtl_set_def_aspm_entry_latency(PR8168_ADAPTER a) {
    /* L0 7us, L1 16us (value 0x27 at PCIe extended config 0x070f via CSI) */
    ULONG csi = rtl_csi_read(a, 0x070C) & 0x00FFFFFFu;
    rtl_csi_write(a, 0x070C, csi | (0x27u << 24));
}

/* Linux r8168_phy_ocp_write / r8168_phy_ocp_read */
static VOID r8168_phy_ocp_write(PR8168_ADAPTER a, ULONG reg, USHORT data) {
    ULONG i;
    if (reg & 0xFFFF0001u) return;
    rtl_w32(a, RTL_GPHY_OCP, OCPAR_FLAG | (reg << 15) | (ULONG)data);
    for (i = 0; i < 10; i++) {
        if (!(rtl_r32(a, RTL_GPHY_OCP) & OCPAR_FLAG)) break;
        rtl_io_delay_us(25);
    }
}

static LONG r8168_phy_ocp_read(PR8168_ADAPTER a, ULONG reg) {
    ULONG i;
    if (reg & 0xFFFF0001u) return 0;
    rtl_w32(a, RTL_GPHY_OCP, reg << 15);
    for (i = 0; i < 10; i++) {
        ULONG v = rtl_r32(a, RTL_GPHY_OCP);
        if (v & OCPAR_FLAG) {
            return (LONG)(v & 0xFFFFu);
        }
        rtl_io_delay_us(25);
    }
    return -1;
}

/* Linux r8169_mdio_write / read (fallback for pre-8168g steppings) */
static VOID r8169_mdio_write(PR8168_ADAPTER a, INT reg, USHORT val) {
    ULONG i;
    rtl_w32(a, RTL_PHYAR, 0x80000000u | (((ULONG)reg & 0x1Fu) << 16) | (ULONG)val);
    for (i = 0; i < 20; i++) {
        if (!(rtl_r32(a, RTL_PHYAR) & 0x80000000u)) break;
        rtl_io_delay_us(25);
    }
    rtl_io_delay_us(20);
}

static LONG r8169_mdio_read(PR8168_ADAPTER a, INT reg) {
    ULONG i;
    LONG val = -1;
    rtl_w32(a, RTL_PHYAR, ((ULONG)reg & 0x1Fu) << 16);
    for (i = 0; i < 20; i++) {
        ULONG r = rtl_r32(a, RTL_PHYAR);
        if (r & 0x80000000u) {
            val = (LONG)(r & 0xFFFFu);
            break;
        }
        rtl_io_delay_us(25);
    }
    rtl_io_delay_us(20);
    return val;
}

/* Linux r8168g_mdio_write / r8168g_mdio_read / rtl_writephy / rtl_readphy */
static VOID rtl_writephy(PR8168_ADAPTER a, INT reg, USHORT val) {
    if (a->MacVer >= RTL_MAC_VER_40_44) {
        if (reg == 0x1F) {
            a->OcpBase = val ? ((ULONG)val << 4) : OCP_STD_PHY_BASE;
            return;
        }
        if (a->OcpBase != OCP_STD_PHY_BASE) {
            reg -= 0x10;
        }
        r8168_phy_ocp_write(a, a->OcpBase + (ULONG)reg * 2u, val);
    } else {
        r8169_mdio_write(a, reg, val);
    }
}

static LONG rtl_readphy(PR8168_ADAPTER a, INT reg) {
    if (a->MacVer >= RTL_MAC_VER_40_44) {
        if (reg == 0x1F) {
            return (a->OcpBase == OCP_STD_PHY_BASE) ? 0 : (LONG)(a->OcpBase >> 4);
        }
        if (a->OcpBase != OCP_STD_PHY_BASE) {
            reg -= 0x10;
        }
        return r8168_phy_ocp_read(a, a->OcpBase + (ULONG)reg * 2u);
    }
    return r8169_mdio_read(a, reg);
}

static LONG rtl_phy_read_paged(PR8168_ADAPTER a, USHORT page, INT reg) {
    LONG oldpage = rtl_readphy(a, 0x1F);
    LONG ret;
    rtl_writephy(a, 0x1F, page);
    ret = rtl_readphy(a, reg);
    rtl_writephy(a, 0x1F, (USHORT)(oldpage >= 0 ? oldpage : 0));
    return ret;
}

static VOID rtl_phy_write_paged(PR8168_ADAPTER a, USHORT page, INT reg, USHORT val) {
    LONG oldpage = rtl_readphy(a, 0x1F);
    rtl_writephy(a, 0x1F, page);
    rtl_writephy(a, reg, val);
    rtl_writephy(a, 0x1F, (USHORT)(oldpage >= 0 ? oldpage : 0));
}

static VOID rtl_phy_modify_paged(PR8168_ADAPTER a, USHORT page, INT reg, USHORT mask, USHORT setVal) {
    LONG oldpage = rtl_readphy(a, 0x1F);
    LONG cur;
    rtl_writephy(a, 0x1F, page);
    cur = rtl_readphy(a, reg);
    if (cur >= 0) {
        rtl_writephy(a, reg, (USHORT)(((USHORT)cur & ~mask) | setVal));
    }
    rtl_writephy(a, 0x1F, (USHORT)(oldpage >= 0 ? oldpage : 0));
}

/* Linux r8168g_phy_param() from r8169_phy_config.c */
static VOID r8168g_phy_param(PR8168_ADAPTER a, USHORT parm, USHORT mask, USHORT val) {
    LONG oldpage = rtl_readphy(a, 0x1F);
    LONG cur;
    rtl_writephy(a, 0x1F, 0x0A43);
    rtl_writephy(a, 0x13, parm);
    cur = rtl_readphy(a, 0x14);
    if (cur >= 0) {
        rtl_writephy(a, 0x14, (USHORT)(((USHORT)cur & ~mask) | val));
    }
    rtl_writephy(a, 0x1F, (USHORT)(oldpage >= 0 ? oldpage : 0));
}

/* =========================================================================
 * Chip Identification (Linux v6.12 rtl8169_get_mac_version)
 * ========================================================================= */
static RTL_MAC_VER rtl8169_identify_chip(PR8168_ADAPTER a) {
    ULONG txconfig = rtl_r32(a, RTL_TXCONFIG);
    USHORT xid;

    if (txconfig == 0xFFFFFFFFu) {
        a->ChipXid = 0xFFFF;
        return RTL_MAC_GENERIC;
    }

    xid = (USHORT)((txconfig >> 20) & 0xFCFu);
    a->ChipXid = xid;

    /* 8168H / 8168M family -> RTL_GIGA_MAC_VER_46 */
    if ((xid & 0x7CFu) == 0x540u || (xid & 0x7CFu) == 0x541u ||
        (xid & 0x7CFu) == 0x548u || (xid & 0x7CFu) == 0x6C0u) {
        return RTL_MAC_VER_46;
    }
    /* 8168G family -> RTL_GIGA_MAC_VER_40 / 42 / 44 */
    if ((xid & 0x7CFu) == 0x4C0u || (xid & 0x7CFu) == 0x509u || (xid & 0x7CFu) == 0x5C8u) {
        return RTL_MAC_VER_40_44;
    }
    return RTL_MAC_GENERIC;
}

/* =========================================================================
 * Ethernet CRC32 & Multicast Hash Filter (Linux ether_crc + rtl_set_rx_mode)
 * ========================================================================= */
static ULONG rtl_bitrev32(ULONG x) {
    x = ((x & 0x55555555u) << 1) | ((x >> 1) & 0x55555555u);
    x = ((x & 0x33333333u) << 2) | ((x >> 2) & 0x33333333u);
    x = ((x & 0x0F0F0F0Fu) << 4) | ((x >> 4) & 0x0F0F0F0Fu);
    x = ((x & 0x00FF00FFu) << 8) | ((x >> 8) & 0x00FF00FFu);
    return (x << 16) | (x >> 16);
}

static ULONG rtl_swab32(ULONG x) {
    return ((x & 0x000000FFu) << 24) |
           ((x & 0x0000FF00u) << 8)  |
           ((x & 0x00FF0000u) >> 8)  |
           ((x & 0xFF000000u) >> 24);
}

/* Linux include/linux/crc32.h: ether_crc(len, data) = bitrev32(crc32_le(~0, data, len)) */
static ULONG rtl_ether_crc(const UCHAR *data, ULONG len) {
    ULONG crc = 0xFFFFFFFFu;
    ULONG i, b;

    for (i = 0; i < len; i++) {
        crc ^= (ULONG)data[i];
        for (b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
        }
    }
    return rtl_bitrev32(crc);
}

/* Linux rtl_init_rxcfg() */
static VOID rtl_init_rxcfg(PR8168_ADAPTER a) {
    ULONG base = (a->MacVer >= RTL_MAC_VER_40_44) ? RTL_RXCFG_8168H : RTL_RXCFG_GENERIC;
    rtl_w32(a, RTL_RXCONFIG, base);
}

/* Linux rtl_set_rx_mode() wired to NDIS PacketFilter + MulticastList */
static VOID rtl_set_rx_mode(PR8168_ADAPTER a) {
    ULONG f = a->PacketFilter;
    ULONG rxMode = 0;
    ULONG mcFilter[2] = { 0xFFFFFFFFu, 0xFFFFFFFFu };
    ULONG tmp;

    if (f & NDIS_PACKET_TYPE_PROMISCUOUS) {
        rxMode = RCR_ACCEPT_ALLPHYS | RCR_ACCEPT_MYPHYS |
                 RCR_ACCEPT_MULTICAST | RCR_ACCEPT_BROADCAST;
    } else {
        if (f & NDIS_PACKET_TYPE_DIRECTED)  rxMode |= RCR_ACCEPT_MYPHYS;
        if (f & NDIS_PACKET_TYPE_BROADCAST) rxMode |= RCR_ACCEPT_BROADCAST;

        if (f & NDIS_PACKET_TYPE_ALL_MULTICAST) {
            rxMode |= RCR_ACCEPT_MULTICAST;
            /* mcFilter remains all-1s */
        } else if ((f & NDIS_PACKET_TYPE_MULTICAST) && a->MulticastCount > 0) {
            ULONG i;
            rxMode |= RCR_ACCEPT_MULTICAST;
            mcFilter[0] = 0;
            mcFilter[1] = 0;
            for (i = 0; i < a->MulticastCount; i++) {
                ULONG bitNr = rtl_ether_crc(a->MulticastList[i], ETH_ADDR_LEN) >> 26;
                mcFilter[bitNr >> 5] |= (1u << (bitNr & 31u));
            }
            /* RTL8168 (mac_version > VER_06) expects byte-swapped & word-swapped MAR */
            tmp = mcFilter[0];
            mcFilter[0] = rtl_swab32(mcFilter[1]);
            mcFilter[1] = rtl_swab32(tmp);
        } else {
            mcFilter[0] = 0;
            mcFilter[1] = 0;
        }
    }

    rtl_w32(a, RTL_MAR0 + 4, mcFilter[1]);
    rtl_w32(a, RTL_MAR0 + 0, mcFilter[0]);

    tmp = rtl_r32(a, RTL_RXCONFIG);
    rtl_w32(a, RTL_RXCONFIG, (tmp & ~RCR_ACCEPT_OK_MASK) | rxMode);
}

/* =========================================================================
 * MAC Address Read / Program (Linux rtl_init_mac_address / rtl_rar_set)
 * ========================================================================= */
static BOOLEAN rtl_is_valid_ether_addr(const UCHAR *mac) {
    ULONG i;
    UCHAR orAll = 0, andAll = 0xFF;
    if (mac[0] & 0x01) return FALSE; /* multicast bit */
    for (i = 0; i < ETH_ADDR_LEN; i++) {
        orAll |= mac[i];
        andAll &= mac[i];
    }
    return (orAll != 0 && andAll != 0xFF) ? TRUE : FALSE;
}

static VOID rtl_rar_set(PR8168_ADAPTER a, const UCHAR *addr) {
    ULONG lo = (ULONG)addr[0] | ((ULONG)addr[1] << 8) |
               ((ULONG)addr[2] << 16) | ((ULONG)addr[3] << 24);
    ULONG hi = (ULONG)addr[4] | ((ULONG)addr[5] << 8);

    rtl_unlock_config_regs(a);
    rtl_w32(a, RTL_MAC4, hi);
    rtl_pci_commit(a);
    rtl_w32(a, RTL_MAC0, lo);
    rtl_pci_commit(a);
    rtl_lock_config_regs(a);
}

static VOID rtl_read_mac_address(PR8168_ADAPTER a) {
    UCHAR mac[ETH_ADDR_LEN];
    ULONG i;

    NdisZeroMemory(mac, sizeof(mac));
    if (a->MacVer >= RTL_MAC_VER_40_44) {
        ULONG lo = rtl_eri_read(a, 0xE0);
        ULONG hi = rtl_eri_read(a, 0xE4);
        if (lo != 0xFFFFFFFFu && hi != 0xFFFFFFFFu) {
            mac[0] = (UCHAR)(lo & 0xFF);
            mac[1] = (UCHAR)((lo >> 8) & 0xFF);
            mac[2] = (UCHAR)((lo >> 16) & 0xFF);
            mac[3] = (UCHAR)((lo >> 24) & 0xFF);
            mac[4] = (UCHAR)(hi & 0xFF);
            mac[5] = (UCHAR)((hi >> 8) & 0xFF);
        }
    }

    if (!rtl_is_valid_ether_addr(mac)) {
        for (i = 0; i < ETH_ADDR_LEN; i++) {
            mac[i] = rtl_r8(a, RTL_MAC0 + i);
        }
    }
    if (!rtl_is_valid_ether_addr(mac)) {
        /* Fallback locally-administered Realtek-OUI MAC if EEPROM/MAC0 is unprogrammed */
        mac[0] = 0x02; mac[1] = 0xE0; mac[2] = 0x4C;
        mac[3] = 0x81; mac[4] = 0x68; mac[5] = 0x01;
    }

    NdisMoveMemory(a->PermMac, mac, ETH_ADDR_LEN);
    NdisMoveMemory(a->CurrMac, mac, ETH_ADDR_LEN);
}

/* =========================================================================
 * Hardware Reset, FIFO Drain, OOB Exit & Link Helpers (Linux r8169_main.c)
 * ========================================================================= */
static VOID rtl8169_irq_mask_and_ack(PR8168_ADAPTER a) {
    rtl_w16(a, RTL_INTRMASK, 0);
    rtl_w16(a, RTL_INTRSTATUS, 0xFFFF);
    rtl_pci_commit(a);
    __atomic_store_n(&a->IntrEnabled, FALSE, __ATOMIC_SEQ_CST);
}

static VOID rtl8169_irq_enable(PR8168_ADAPTER a) {
    /* IntrEnabled MUST be visible to R8168Isr BEFORE unmasking hardware IMR */
    __atomic_store_n(&a->IntrEnabled, TRUE, __ATOMIC_SEQ_CST);
    rtl_w16(a, RTL_INTRMASK, RTL_INTR_EVENTS);
    rtl_pci_commit(a);
}

static VOID rtl_rx_close(PR8168_ADAPTER a) {
    rtl_w32(a, RTL_RXCONFIG, rtl_r32(a, RTL_RXCONFIG) & ~RCR_ACCEPT_MASK);
}

static VOID rtl_wait_txrx_fifo_empty(PR8168_ADAPTER a, BOOLEAN canSleep) {
    ULONG i;
    if (a->MacVer >= RTL_MAC_VER_40_44) {
        for (i = 0; i < 42; i++) {
            if (rtl_r32(a, RTL_TXCONFIG) & TCR_EMPTY) break;
            rtl_delay_us(100, canSleep);
        }
        for (i = 0; i < 42; i++) {
            if ((rtl_r8(a, RTL_MCU) & MCU_RXTX_EMPTY) == MCU_RXTX_EMPTY) break;
            rtl_delay_us(100, canSleep);
        }
    }
}

static VOID rtl_disable_rxdvgate(PR8168_ADAPTER a) {
    rtl_w32(a, RTL_MISC, rtl_r32(a, RTL_MISC) & ~MISC_RXDV_GATED_EN);
}

static VOID rtl_enable_rxdvgate(PR8168_ADAPTER a, BOOLEAN canSleep) {
    rtl_w32(a, RTL_MISC, rtl_r32(a, RTL_MISC) | MISC_RXDV_GATED_EN);
    rtl_delay_us(2000, canSleep);
    rtl_wait_txrx_fifo_empty(a, canSleep);
}

static VOID r8168g_wait_ll_share_fifo_ready(PR8168_ADAPTER a, BOOLEAN canSleep) {
    ULONG i;
    for (i = 0; i < 42; i++) {
        if (rtl_r8(a, RTL_MCU) & MCU_LINK_LIST_RDY) break;
        rtl_delay_us(100, canSleep);
    }
}

/* Linux rtl_hw_reset() */
static VOID rtl_hw_reset(PR8168_ADAPTER a, BOOLEAN canSleep) {
    ULONG i;
    rtl_w8(a, RTL_CHIPCMD, CMD_RESET);
    for (i = 0; i < 100; i++) {
        if (!(rtl_r8(a, RTL_CHIPCMD) & CMD_RESET)) break;
        rtl_delay_us(100, canSleep);
    }
}

/* Linux rtl_hw_init_8168g() (called for VER_40..VER_48, including VER_46) */
static VOID rtl_hw_init_8168g(PR8168_ADAPTER a, BOOLEAN canSleep) {
    rtl_enable_rxdvgate(a, canSleep);

    rtl_w8(a, RTL_CHIPCMD, (UCHAR)(rtl_r8(a, RTL_CHIPCMD) & ~(CMD_TX_ENB | CMD_RX_ENB)));
    rtl_delay_us(1000, canSleep);
    rtl_w8(a, RTL_MCU, (UCHAR)(rtl_r8(a, RTL_MCU) & ~MCU_NOW_IS_OOB));

    r8168_mac_ocp_modify(a, 0xE8DE, (USHORT)BIT(14), 0);
    r8168g_wait_ll_share_fifo_ready(a, canSleep);

    r8168_mac_ocp_modify(a, 0xE8DE, 0, (USHORT)BIT(15));
    r8168g_wait_ll_share_fifo_ready(a, canSleep);
}

static VOID rtl_reset_packet_filter(PR8168_ADAPTER a) {
    rtl_eri_clear_bits(a, 0xDC, BIT(0));
    rtl_eri_set_bits(a, 0xDC, BIT(0));
}

static VOID rtl_set_fifo_size(PR8168_ADAPTER a, USHORT rxStat, USHORT txStat, USHORT rxDyn, USHORT txDyn) {
    rtl_eri_write(a, 0xC8, ERIAR_MASK_1111, ((ULONG)rxStat << 16) | (ULONG)rxDyn);
    rtl_eri_write(a, 0xE8, ERIAR_MASK_1111, ((ULONG)txStat << 16) | (ULONG)txDyn);
}

static VOID rtl8168g_set_pause_thresholds(PR8168_ADAPTER a, UCHAR low, UCHAR high) {
    rtl_eri_write(a, 0xCC, ERIAR_MASK_0001, (ULONG)low);
    rtl_eri_write(a, 0xD0, ERIAR_MASK_0001, (ULONG)high);
}

static VOID rtl8168_config_eee_mac(PR8168_ADAPTER a) {
    rtl_w8(a, RTL_EEE_LED, (UCHAR)(rtl_r8(a, RTL_EEE_LED) & ~0x07u));
    rtl_eri_set_bits(a, 0x1B0, 0x0003u);
}

static VOID rtl_pcie_state_l2l3_disable(PR8168_ADAPTER a) {
    rtl_w8(a, RTL_CONFIG3, (UCHAR)(rtl_r8(a, RTL_CONFIG3) & ~CFG3_RDY_TO_L23));
}

static VOID rtl_enable_exit_l1(PR8168_ADAPTER a) {
    if (a->MacVer >= RTL_MAC_VER_40_44) {
        r8168_mac_ocp_modify(a, 0xC0AC, 0, 0x1F80);
    }
}

static VOID rtl_disable_exit_l1(PR8168_ADAPTER a) {
    if (a->MacVer >= RTL_MAC_VER_40_44) {
        r8168_mac_ocp_modify(a, 0xC0AC, 0x1F80, 0);
    }
}

/* Linux rtl_hw_aspm_clkreq_enable(tp, false) - Win98 does not manage PCIe ASPM */
static VOID rtl_hw_aspm_clkreq_disable(PR8168_ADAPTER a) {
    if (a->MacVer == RTL_MAC_VER_46) {
        r8168_mac_ocp_modify(a, 0xE092, 0x00FF, 0);
    }
    rtl_mod_config2(a, CFG2_CLKREQ_EN, 0);
    rtl_mod_config5(a, CFG5_ASPM_EN, 0);
}

static VOID rtl_set_eee_txidle_timer(PR8168_ADAPTER a) {
    if (a->MacVer == RTL_MAC_VER_46) {
        /* MTU(1500) + ETH_HLEN(14) + 0x20 = 0x060A */
        r8168_mac_ocp_write(a, 0xE048, (USHORT)(1500 + 14 + 0x20));
    }
}

/* =========================================================================
 * PHY Hardware Config & Autonegotiation (Linux r8169_phy_config.c)
 * ========================================================================= */

/* Linux rtl8168h_2_get_adc_bias_ioffset() */
static USHORT rtl8168h_2_get_adc_bias_ioffset(PR8168_ADAPTER a) {
    USHORT data1, data2, ioffset;

    r8168_mac_ocp_write(a, 0xDD02, 0x807D);
    data1 = r8168_mac_ocp_read(a, 0xDD02);
    data2 = r8168_mac_ocp_read(a, 0xDD00);

    ioffset = (USHORT)(((data2 >> 1) & 0x7FF8u) | (data2 & 0x0007u));
    if (data1 & BIT(7)) {
        ioffset |= (USHORT)BIT(15);
    }
    return ioffset;
}

/*
 * Linux rtl8168h_2_hw_phy_config() (firmware-independent parts).
 *
 * NOTE on external firmware (rtl_nic/rtl8168h-2.fw):
 * In Linux, r8169_apply_firmware() optionally loads Realtek's RAM microcode
 * patch (DSP/AFE tuning & EEE workarounds) into PHY MCU pages before these
 * register writes. If the firmware file is absent, Linux still runs all steps
 * below on the chip's built-in ROM DSP code and operates normally.
 */
static VOID rtl8168h_2_hw_phy_config(PR8168_ADAPTER a) {
    USHORT ioffset, rlen;
    LONG data;

    /* CHIN EST parameter update */
    r8168g_phy_param(a, 0x808A, 0x003F, 0x000A);

    /* Enable R-tune & PGA-retune function */
    r8168g_phy_param(a, 0x0811, 0x0000, 0x0800);
    rtl_phy_modify_paged(a, 0x0A42, 0x16, 0x0000, 0x0002);

    /* rtl8168g_enable_gphy_10m */
    rtl_phy_modify_paged(a, 0x0A44, 0x11, 0x0000, (USHORT)BIT(11));

    /* ADC bias ioffset calibration from eFuse */
    ioffset = rtl8168h_2_get_adc_bias_ioffset(a);
    if (ioffset != 0xFFFFu) {
        rtl_phy_write_paged(a, 0x0BCF, 0x16, ioffset);
    }

    /* Modify rlen (TX LPF corner frequency) level */
    data = rtl_phy_read_paged(a, 0x0BCD, 0x16);
    if (data >= 0) {
        ULONG d = (ULONG)data & 0x000Fu;
        rlen = (d > 3) ? (USHORT)(d - 3) : 0;
        rtl_phy_write_paged(a, 0x0BCD, 0x17,
            (USHORT)(rlen | (rlen << 4) | (rlen << 8) | (rlen << 12)));
    }

    /* Disable PHY PFM mode */
    rtl_phy_modify_paged(a, 0x0A44, 0x11, (USHORT)BIT(7), 0);

    /* Disable 10M PLL off */
    rtl_phy_modify_paged(a, 0x0A43, 0x10, (USHORT)BIT(0), 0);

    /* rtl8168g_disable_aldps */
    rtl_phy_modify_paged(a, 0x0A43, 0x10, (USHORT)BIT(2), 0);

    /* rtl8168g_config_eee_phy */
    rtl_phy_modify_paged(a, 0x0A43, 0x11, 0x0000, (USHORT)BIT(4));
}

/* Linux rtl8169_init_phy() + genphy_soft_reset() + genphy_config_aneg() */
static VOID rtl8169_init_phy(PR8168_ADAPTER a, BOOLEAN canSleep) {
    LONG bmcr;
    ULONG i;

    a->OcpBase = OCP_STD_PHY_BASE;

    if (a->MacVer == RTL_MAC_VER_46) {
        rtl8168h_2_hw_phy_config(a);
    } else if (a->MacVer == RTL_MAC_VER_40_44) {
        /* Disable ALDPS & enable EEE PHY on generic 8168g stepping */
        rtl_phy_modify_paged(a, 0x0A43, 0x10, (USHORT)BIT(2), 0);
        rtl_phy_modify_paged(a, 0x0A43, 0x11, 0x0000, (USHORT)BIT(4));
    }

    /* Ensure standard MII page 0 */
    rtl_writephy(a, 0x1F, 0);

    /* Wake PHY from power-down / isolate if needed */
    bmcr = rtl_readphy(a, MII_BMCR);
    if (bmcr >= 0 && (bmcr & (BMCR_PDOWN | BMCR_ISOLATE))) {
        rtl_writephy(a, MII_BMCR, (USHORT)(bmcr & ~(BMCR_PDOWN | BMCR_ISOLATE)));
        rtl_delay_us(1000, canSleep);
    }

    /* Standard MII soft reset */
    rtl_writephy(a, MII_BMCR, BMCR_RESET);
    for (i = 0; i < 50; i++) {
        rtl_delay_us(10000, canSleep);
        bmcr = rtl_readphy(a, MII_BMCR);
        if (bmcr >= 0 && !(bmcr & BMCR_RESET)) break;
    }

    /* Advertise 10/100/1000 FD/HD + symmetric/asymmetric pause, then restart AN */
    rtl_writephy(a, MII_ADVERTISE,
        ADVERTISE_CSMA | ADVERTISE_10HALF | ADVERTISE_10FULL |
        ADVERTISE_100HALF | ADVERTISE_100FULL |
        ADVERTISE_PAUSE_CAP | ADVERTISE_PAUSE_ASYM);
    rtl_writephy(a, MII_CTRL1000, ADVERTISE_1000FULL | ADVERTISE_1000HALF);
    rtl_writephy(a, MII_BMCR, BMCR_ANENABLE | BMCR_ANRESTART);
}

/* =========================================================================
 * Chip-Specific MAC Startup (Linux rtl_hw_start_8168h_1 / rtl_hw_start)
 * ========================================================================= */
static VOID rtl_hw_start_8168h_1(PR8168_ADAPTER a) {
    static const RTL_EPHY_INFO e_info_8168h_1[] = {
        { 0x1E, 0x0800, 0x0001 },
        { 0x1D, 0x0000, 0x0800 },
        { 0x05, 0xFFFF, 0x2089 },
        { 0x06, 0xFFFF, 0x5881 },
        { 0x04, 0xFFFF, 0x854A },
        { 0x01, 0xFFFF, 0x068B }
    };
    LONG rgSawCnt;

    rtl_ephy_init(a, e_info_8168h_1, ARRAY_SIZE(e_info_8168h_1));

    rtl_set_fifo_size(a, 0x08, 0x10, 0x02, 0x06);
    rtl8168g_set_pause_thresholds(a, 0x38, 0x48);

    rtl_set_def_aspm_entry_latency(a);

    rtl_reset_packet_filter(a);

    rtl_eri_set_bits(a, 0xDC, 0x001Cu);
    rtl_eri_write(a, 0x5F0, ERIAR_MASK_0011, 0x4F87u);

    rtl_disable_rxdvgate(a);

    rtl_eri_write(a, 0xC0, ERIAR_MASK_0011, 0x0000u);
    rtl_eri_write(a, 0xB8, ERIAR_MASK_0011, 0x0000u);

    rtl8168_config_eee_mac(a);

    rtl_w8(a, RTL_DLLPR, (UCHAR)(rtl_r8(a, RTL_DLLPR) & ~DLLPR_PFM_EN));
    rtl_w8(a, RTL_MISC_1, (UCHAR)(rtl_r8(a, RTL_MISC_1) & ~MISC_1_PFM_D3COLD_EN));
    rtl_w8(a, RTL_DLLPR, (UCHAR)(rtl_r8(a, RTL_DLLPR) & ~DLLPR_TX_10M_PS_EN));

    rtl_eri_clear_bits(a, 0x1B0, BIT(12));

    rtl_pcie_state_l2l3_disable(a);

    rgSawCnt = rtl_phy_read_paged(a, 0x0C42, 0x13);
    if (rgSawCnt > 0) {
        ULONG cnt = (ULONG)rgSawCnt & 0x3FFFu;
        if (cnt > 0) {
            USHORT swCnt1msIni = (USHORT)((16000000u / cnt) & 0x0FFFu);
            r8168_mac_ocp_modify(a, 0xD412, 0x0FFF, swCnt1msIni);
        }
    }

    r8168_mac_ocp_modify(a, 0xE056, 0x00F0, 0x0070);
    r8168_mac_ocp_modify(a, 0xE052, 0x6000, 0x8008);
    r8168_mac_ocp_modify(a, 0xE0D6, 0x01FF, 0x017F);
    r8168_mac_ocp_modify(a, 0xD420, 0x0FFF, 0x047F);

    r8168_mac_ocp_write(a, 0xE63E, 0x0001);
    r8168_mac_ocp_write(a, 0xE63E, 0x0000);
    r8168_mac_ocp_write(a, 0xC094, 0x0000);
    r8168_mac_ocp_write(a, 0xC09E, 0x0000);
}

static VOID rtl_hw_start_8168g_generic(PR8168_ADAPTER a) {
    rtl_set_fifo_size(a, 0x08, 0x10, 0x02, 0x06);
    rtl8168g_set_pause_thresholds(a, 0x38, 0x48);
    rtl_set_def_aspm_entry_latency(a);
    rtl_reset_packet_filter(a);
    rtl_eri_write(a, 0x2F8, ERIAR_MASK_0011, 0x1D8Fu);
    rtl_disable_rxdvgate(a);
    rtl_eri_write(a, 0xC0, ERIAR_MASK_0011, 0x0000u);
    rtl_eri_write(a, 0xB8, ERIAR_MASK_0011, 0x0000u);
    rtl8168_config_eee_mac(a);
    rtl_w0w1_eri(a, 0x2FC, 0x01u, 0x06u);
    rtl_eri_clear_bits(a, 0x1B0, BIT(12));
    rtl_pcie_state_l2l3_disable(a);
}

static VOID rtl_init_rings(PR8168_ADAPTER a) {
    ULONG i;

    for (i = 0; i < NUM_TX_DESC; i++) {
        ULONGLONG phys = (ULONGLONG)a->TxBufsPhys.QuadPart + (ULONGLONG)i * PKT_BUF_SIZE;
        a->TxRing[i].Opts1 = (i == NUM_TX_DESC - 1) ? DESC_EOR : 0;
        a->TxRing[i].Opts2 = 0;
        a->TxRing[i].AddrLow = (ULONG)(phys & 0xFFFFFFFFULL);
        a->TxRing[i].AddrHigh = (ULONG)(phys >> 32);
    }

    for (i = 0; i < NUM_RX_DESC; i++) {
        ULONG c = i / RX_CHUNK_DESCS;
        ULONG s = i % RX_CHUNK_DESCS;
        ULONGLONG phys = (ULONGLONG)a->RxBufsPhys[c].QuadPart + (ULONGLONG)s * PKT_BUF_SIZE;
        a->RxRing[i].Opts1 = DESC_OWN | PKT_BUF_SIZE | ((i == NUM_RX_DESC - 1) ? DESC_EOR : 0);
        a->RxRing[i].Opts2 = 0;
        a->RxRing[i].AddrLow = (ULONG)(phys & 0xFFFFFFFFULL);
        a->RxRing[i].AddrHigh = (ULONG)(phys >> 32);
    }

    a->TxHead = 0;
    a->TxTail = 0;
    a->RxIdx = 0;
    __asm__ __volatile__("" : : : "memory");
}

static BOOLEAN RtlUpdateLinkState(PR8168_ADAPTER a) {
    UCHAR ps = rtl_r8(a, RTL_PHYSTATUS);
    BOOLEAN oldLink = a->LinkUp;

    a->LinkUp = (ps & PHY_LINK_STATUS) ? TRUE : FALSE;
    if (ps & PHY_1000MF) {
        a->LinkSpeedBps = 10000000; /* 1 Gbps in NDIS 100bps units */
        a->FullDuplex = TRUE;
    } else if (ps & PHY_100M) {
        a->LinkSpeedBps = 1000000;  /* 100 Mbps */
        a->FullDuplex = (ps & PHY_FULL_DUP) ? TRUE : FALSE;
    } else {
        a->LinkSpeedBps = 100000;   /* 10 Mbps */
        a->FullDuplex = (ps & PHY_FULL_DUP) ? TRUE : FALSE;
    }
    return (a->LinkUp != oldLink) ? TRUE : FALSE;
}

/* Linux rtl8169_cleanup() + rtl8169_down() sequence */
static VOID rtl8169_stop_hw(PR8168_ADAPTER a, BOOLEAN canSleep) {
    rtl8169_irq_mask_and_ack(a);
    rtl_rx_close(a);

    if (a->MacVer >= RTL_MAC_VER_40_44) {
        rtl_enable_rxdvgate(a, canSleep);
        rtl_delay_us(2000, canSleep);
    } else {
        rtl_w8(a, RTL_CHIPCMD, (UCHAR)(rtl_r8(a, RTL_CHIPCMD) | CMD_STOP_REQ));
        rtl_delay_us(100, canSleep);
    }

    rtl_hw_reset(a, canSleep);
    rtl_disable_exit_l1(a);
    rtl8169_irq_mask_and_ack(a);
}

/* Linux rtl_hw_start() sequence */
static VOID RtlResetAndInitHw(PR8168_ADAPTER a, BOOLEAN canSleep, BOOLEAN initPhy) {
    rtl8169_irq_mask_and_ack(a);

    if (a->MacVer >= RTL_MAC_VER_40_44) {
        rtl_hw_init_8168g(a, canSleep);
    }
    rtl_hw_reset(a, canSleep);

    if (initPhy) {
        rtl8169_init_phy(a, canSleep);
    }

    rtl_rar_set(a, a->CurrMac);
    rtl_init_rings(a);

    rtl_unlock_config_regs(a);

    /* Disable ASPM / ClkReq before EPHY access (and keep off on non-ACPI Win98) */
    rtl_hw_aspm_clkreq_disable(a);

    /* Keep CPlusCmd clean (no HW VLAN strip / RX csum offload on NDIS 4.0) */
    rtl_w16(a, RTL_CPLUSCMD, a->CpCmd);

    rtl_set_eee_txidle_timer(a);

    /* Linux rtl_hw_start_8168() */
    if (a->MacVer >= RTL_MAC_VER_40_44) {
        rtl_w8(a, RTL_MAXTXPKTSIZE, EARLY_SIZE);
    } else {
        rtl_w8(a, RTL_MAXTXPKTSIZE, TX_PACKET_MAX);
    }

    if (a->MacVer == RTL_MAC_VER_46) {
        rtl_hw_start_8168h_1(a);
    } else if (a->MacVer == RTL_MAC_VER_40_44) {
        rtl_hw_start_8168g_generic(a);
    }

    /* Disable interrupt coalescing (Linux rtl_hw_start_8168) */
    rtl_w16(a, RTL_INTRMITIGATE, 0x0000);

    rtl_enable_exit_l1(a);
    rtl_hw_aspm_clkreq_disable(a);

    /* RxMaxSize capped to standard 802.3 Ethernet MTU+FCS (1518B) or buffer max */
    rtl_w16(a, RTL_RXMAXSIZE, MAX_FRAME_SIZE + 4);

    /* Program descriptor rings: High before Low (Linux rtl_set_rx_tx_desc_registers) */
    rtl_w32(a, RTL_TXDESC_ADDR_HI, 0);
    rtl_w32(a, RTL_TXDESC_ADDR_LO, a->TxRingPhysLo);
    rtl_w32(a, RTL_RXDESC_ADDR_HI, 0);
    rtl_w32(a, RTL_RXDESC_ADDR_LO, a->RxRingPhysLo);

    rtl_lock_config_regs(a);
    rtl_pci_commit(a);

    /* Enable RX/TX before programming RxConfig / TxConfig (Linux rtl_hw_start) */
    rtl_w8(a, RTL_CHIPCMD, CMD_TX_ENB | CMD_RX_ENB);
    rtl_init_rxcfg(a);
    rtl_w32(a, RTL_TXCONFIG,
        TCR_IFG_STD | TCR_MXDMA_UNLIMITED |
        ((a->MacVer >= RTL_MAC_VER_40_44) ? TCR_AUTO_FIFO : 0));

    rtl_set_rx_mode(a);

    RtlUpdateLinkState(a);

    rtl_w16(a, RTL_INTRSTATUS, 0xFFFF);
    if (!a->PollMode) {
        rtl8169_irq_enable(a);
    } else {
        rtl_pci_commit(a);
    }
}

/* =========================================================================
 * NDIS 4.0 Interrupt, Send, Receive, TransferData, OID & Lifecycle Handlers
 * ========================================================================= */
static VOID NTAPI R8168Isr(
    PBOOLEAN InterruptRecognized,
    PBOOLEAN QueueMiniportHandleInterrupt,
    NDIS_HANDLE MiniportAdapterContext)
{
    PR8168_ADAPTER a = (PR8168_ADAPTER)MiniportAdapterContext;
    USHORT status;

    if (!__atomic_load_n(&a->IntrEnabled, __ATOMIC_SEQ_CST)) {
        *InterruptRecognized = FALSE;
        *QueueMiniportHandleInterrupt = FALSE;
        return;
    }

    status = rtl_r16(a, RTL_INTRSTATUS);
    if (status == 0xFFFFu || !(status & RTL_INTR_EVENTS)) {
        *InterruptRecognized = FALSE;
        *QueueMiniportHandleInterrupt = FALSE;
        return;
    }

    /* Linux rtl8169_interrupt ordering: mask -> W1C ack -> PCI commit -> clear IntrEnabled */
    rtl_w16(a, RTL_INTRMASK, 0);
    rtl_w16(a, RTL_INTRSTATUS, status);
    rtl_pci_commit(a);
    __atomic_store_n(&a->IntrEnabled, FALSE, __ATOMIC_SEQ_CST);
    __atomic_fetch_or(&a->PendingIntr, status, __ATOMIC_SEQ_CST);

    *InterruptRecognized = TRUE;
    *QueueMiniportHandleInterrupt = TRUE;
}

static VOID NTAPI R8168HandleInterrupt(NDIS_HANDLE MiniportAdapterContext) {
    PR8168_ADAPTER a = (PR8168_ADAPTER)MiniportAdapterContext;
    USHORT status = __atomic_exchange_n(&a->PendingIntr, (USHORT)0, __ATOMIC_SEQ_CST);

    if (!__atomic_load_n(&a->InitComplete, __ATOMIC_SEQ_CST)) {
        if (!a->PollMode) {
            rtl8169_irq_enable(a);
        }
        return;
    }

    if (status & INT_LINKCHG) {
        if (RtlUpdateLinkState(a)) {
            NdisMIndicateStatus(a->AdapterHandle,
                a->LinkUp ? NDIS_STATUS_MEDIA_CONNECT : NDIS_STATUS_MEDIA_DISCONNECT,
                NULL, 0);
            NdisMIndicateStatusComplete(a->AdapterHandle);
        }
    }

    if (status & INT_TER) {
        a->TxErr++;
    }

    /* Reclaim completed TX descriptors (Linux rtl_tx) */
    {
        BOOLEAN reclaimed = FALSE;
        NdisDprAcquireSpinLock(&a->Lock);
        while (a->TxTail != a->TxHead) {
            if (a->TxRing[a->TxTail].Opts1 & DESC_OWN) {
                break;
            }
            a->TxOk++;
            a->TxTail = (a->TxTail + 1) % NUM_TX_DESC;
            a->TxHangTicks = 0;
            reclaimed = TRUE;
        }
        /* RTL8168 quirk (Linux rtl_tx): re-kick TxPoll NPQ if more TX pending */
        if (reclaimed && a->TxTail != a->TxHead) {
            rtl_w8(a, RTL_TXPOLL, TXPOLL_NPQ);
        }
        NdisDprReleaseSpinLock(&a->Lock);
        if (reclaimed) {
            NdisMSendResourcesAvailable(a->AdapterHandle);
        }
    }

    /* Drain RX ring (Linux rtl_rx) */
    {
        ULONG budget = NUM_RX_DESC;
        BOOLEAN indicated = FALSE;
        while (budget--) {
            PRTL_DESC d = &a->RxRing[a->RxIdx];
            ULONG opts1 = d->Opts1;
            if (opts1 & DESC_OWN) {
                break;
            }
            __asm__ __volatile__("" : : : "memory");

            if (opts1 & RX_RES) {
                a->RxErr++;
            } else if ((opts1 & (DESC_FS | DESC_LS)) != (DESC_FS | DESC_LS)) {
                /* Drop fragmented / over-MTU frames (Linux rtl8169_fragmented_frame) */
                a->RxErr++;
            } else {
                ULONG frameLen = (opts1 & 0x3FFFu);
                if (frameLen >= 18 && frameLen <= (MAX_FRAME_SIZE + 4u)) {
                    PUCHAR buf = a->RxBufs[a->RxIdx / RX_CHUNK_DESCS] +
                                 (a->RxIdx % RX_CHUNK_DESCS) * PKT_BUF_SIZE;
                    ULONG payloadLen = frameLen - 4u; /* strip 4-byte FCS */
                    if (payloadLen > 14u && payloadLen <= MAX_FRAME_SIZE) {
                        R8168_RX_CTX rx;
                        rx.Data = buf + 14;
                        rx.Length = payloadLen - 14u;
                        NdisMEthIndicateReceive(
                            a->AdapterHandle,
                            (NDIS_HANDLE)&rx,
                            (PCHAR)buf, 14,
                            (PCHAR)rx.Data, rx.Length,
                            rx.Length);
                        a->RxOk++;
                        indicated = TRUE;
                    }
                } else if (frameLen > (MAX_FRAME_SIZE + 4u)) {
                    a->RxErr++;
                }
            }
            d->Opts2 = 0;
            __asm__ __volatile__("" : : : "memory");
            d->Opts1 = DESC_OWN | PKT_BUF_SIZE | ((a->RxIdx == NUM_RX_DESC - 1) ? DESC_EOR : 0);
            a->RxIdx = (a->RxIdx + 1) % NUM_RX_DESC;
        }
        if (indicated) {
            NdisMEthIndicateReceiveComplete(a->AdapterHandle);
        }
    }

    if (!a->PollMode) {
        rtl8169_irq_enable(a);
    }
}

static VOID NTAPI R8168PollTimer(
    PVOID SystemSpecific1, PVOID FunctionContext, PVOID SystemSpecific2, PVOID SystemSpecific3)
{
    PR8168_ADAPTER a = (PR8168_ADAPTER)FunctionContext;
    USHORT st;
    UNREFERENCED_PARAMETER(SystemSpecific1);
    UNREFERENCED_PARAMETER(SystemSpecific2);
    UNREFERENCED_PARAMETER(SystemSpecific3);
    if (!a || !a->MmioBase || !__atomic_load_n(&a->InitComplete, __ATOMIC_SEQ_CST)) {
        return;
    }
    __atomic_fetch_add(&a->PollTimerActive, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&a->InitComplete, __ATOMIC_SEQ_CST) && a->MmioBase) {
        st = rtl_r16(a, RTL_INTRSTATUS);
        if (st != 0xFFFFu && (st & RTL_INTR_EVENTS)) {
            rtl_w16(a, RTL_INTRSTATUS, st);
            rtl_pci_commit(a);
            __atomic_fetch_or(&a->PendingIntr, st, __ATOMIC_SEQ_CST);
        }
        R8168HandleInterrupt(a);
    }
    __atomic_fetch_sub(&a->PollTimerActive, 1, __ATOMIC_SEQ_CST);
}

static BOOLEAN NTAPI R8168CheckForHang(NDIS_HANDLE MiniportAdapterContext) {
    PR8168_ADAPTER a = (PR8168_ADAPTER)MiniportAdapterContext;
    BOOLEAN stalled = FALSE;

    if (!__atomic_load_n(&a->InitComplete, __ATOMIC_SEQ_CST)) {
        return FALSE;
    }

    if (RtlUpdateLinkState(a)) {
        NdisMIndicateStatus(a->AdapterHandle,
            a->LinkUp ? NDIS_STATUS_MEDIA_CONNECT : NDIS_STATUS_MEDIA_DISCONNECT,
            NULL, 0);
        NdisMIndicateStatusComplete(a->AdapterHandle);
    }

    NdisDprAcquireSpinLock(&a->Lock);
    if (a->TxTail != a->TxHead) {
        if (a->TxTail == a->LastTxTail) {
            if (++a->TxHangTicks >= 3u) {
                stalled = TRUE;
                a->TxHangTicks = 0;
            }
        } else {
            a->LastTxTail = a->TxTail;
            a->TxHangTicks = 0;
        }
    } else {
        a->LastTxTail = a->TxTail;
        a->TxHangTicks = 0;
    }
    NdisDprReleaseSpinLock(&a->Lock);
    return stalled;
}

static NDIS_STATUS NTAPI R8168Send(
    NDIS_HANDLE MiniportAdapterContext,
    PNDIS_PACKET Packet,
    UINT Flags)
{
    PR8168_ADAPTER a = (PR8168_ADAPTER)MiniportAdapterContext;
    PNDIS_BUFFER ndisBuf;
    PVOID va;
    UINT bufLen, totalLen = 0;
    ULONG idx, nextIdx;
    PUCHAR dst;

    UNREFERENCED_PARAMETER(Flags);

    NdisAcquireSpinLock(&a->Lock);
    while (a->TxTail != a->TxHead && !(a->TxRing[a->TxTail].Opts1 & DESC_OWN)) {
        a->TxOk++;
        a->TxTail = (a->TxTail + 1) % NUM_TX_DESC;
    }
    idx = a->TxHead;
    nextIdx = (idx + 1) % NUM_TX_DESC;
    if (nextIdx == a->TxTail || (a->TxRing[idx].Opts1 & DESC_OWN)) {
        NdisReleaseSpinLock(&a->Lock);
        return NDIS_STATUS_RESOURCES;
    }

    dst = a->TxBufs + idx * PKT_BUF_SIZE;
    NdisQueryPacket(Packet, NULL, NULL, &ndisBuf, NULL);
    while (ndisBuf) {
        NdisQueryBuffer(ndisBuf, &va, &bufLen);
        if (bufLen > MAX_FRAME_SIZE - totalLen || (bufLen > 0 && !va)) {
            a->TxErr++;
            NdisReleaseSpinLock(&a->Lock);
            return NDIS_STATUS_FAILURE;
        }
        if (va && bufLen) {
            NdisMoveMemory(dst + totalLen, va, bufLen);
            totalLen += bufLen;
        }
        NdisGetNextBuffer(ndisBuf, &ndisBuf);
    }

    /* Pad short frames to 60 bytes (ETH_ZLEN) per RTL8168 hardware requirement */
    if (totalLen < ETH_ZLEN) {
        NdisZeroMemory(dst + totalLen, ETH_ZLEN - totalLen);
        totalLen = ETH_ZLEN;
    }

    a->TxRing[idx].Opts2 = 0;
    __asm__ __volatile__("" : : : "memory");
    a->TxRing[idx].Opts1 = DESC_OWN | DESC_FS | DESC_LS | (totalLen & 0xFFFFu) |
                           ((idx == NUM_TX_DESC - 1) ? DESC_EOR : 0);
    __asm__ __volatile__("" : : : "memory");
    a->TxHead = nextIdx;

    rtl_w8(a, RTL_TXPOLL, TXPOLL_NPQ);
    NdisReleaseSpinLock(&a->Lock);
    return NDIS_STATUS_SUCCESS;
}

/* Called synchronously from within NdisMEthIndicateReceive when a protocol
 * wants more than the lookahead; RxCtx points at the frame still in the ring. */
static NDIS_STATUS NTAPI R8168TransferData(
    PNDIS_PACKET Packet, PUINT BytesTransferred, NDIS_HANDLE Ctx,
    NDIS_HANDLE RxCtx, UINT Offset, UINT Len)
{
    R8168_RX_CTX *rx = (R8168_RX_CTX *)RxCtx;
    PNDIS_BUFFER b;
    PVOID va;
    UINT bl, done = 0;
    UNREFERENCED_PARAMETER(Ctx);

    *BytesTransferred = 0;
    if (!rx || Offset >= rx->Length) return NDIS_STATUS_SUCCESS;
    if (Len > rx->Length - Offset) Len = rx->Length - Offset;

    NdisQueryPacket(Packet, NULL, NULL, &b, NULL);
    while (b && done < Len) {
        NdisQueryBuffer(b, &va, &bl);
        if (bl > Len - done) bl = Len - done;
        if (va && bl) {
            NdisMoveMemory(va, rx->Data + Offset + done, bl);
            done += bl;
        }
        NdisGetNextBuffer(b, &b);
    }
    *BytesTransferred = done;
    return NDIS_STATUS_SUCCESS;
}

#ifdef WIN2K
#ifndef OID_GEN_VENDOR_DRIVER_VERSION
#define OID_GEN_VENDOR_DRIVER_VERSION 0x00010116UL
#endif
#ifndef OID_GEN_PHYSICAL_MEDIUM
#define OID_GEN_PHYSICAL_MEDIUM       0x00010202UL
#endif
#endif

static const NDIS_OID g_SupportedOids[] = {
    OID_GEN_SUPPORTED_LIST, OID_GEN_HARDWARE_STATUS, OID_GEN_MEDIA_SUPPORTED,
    OID_GEN_MEDIA_IN_USE, OID_GEN_MAXIMUM_LOOKAHEAD, OID_GEN_MAXIMUM_FRAME_SIZE,
    OID_GEN_LINK_SPEED, OID_GEN_TRANSMIT_BUFFER_SPACE, OID_GEN_RECEIVE_BUFFER_SPACE,
    OID_GEN_TRANSMIT_BLOCK_SIZE, OID_GEN_RECEIVE_BLOCK_SIZE, OID_GEN_VENDOR_ID,
    OID_GEN_VENDOR_DESCRIPTION, OID_GEN_CURRENT_PACKET_FILTER, OID_GEN_CURRENT_LOOKAHEAD,
    OID_GEN_DRIVER_VERSION, OID_GEN_MAXIMUM_TOTAL_SIZE, OID_GEN_MAC_OPTIONS,
    OID_GEN_MEDIA_CONNECT_STATUS, OID_GEN_XMIT_OK, OID_GEN_RCV_OK,
    OID_GEN_XMIT_ERROR, OID_GEN_RCV_ERROR, OID_GEN_RCV_NO_BUFFER,
#ifdef WIN2K
    OID_GEN_VENDOR_DRIVER_VERSION, OID_GEN_PHYSICAL_MEDIUM,
#endif
    OID_802_3_PERMANENT_ADDRESS, OID_802_3_CURRENT_ADDRESS,
    OID_802_3_MULTICAST_LIST, OID_802_3_MAXIMUM_LIST_SIZE,
    OID_802_3_RCV_ERROR_ALIGNMENT, OID_802_3_XMIT_ONE_COLLISION,
    OID_802_3_XMIT_MORE_COLLISIONS
};

static NDIS_STATUS NTAPI R8168QueryInformation(
    NDIS_HANDLE Ctx, NDIS_OID Oid, PVOID Buf, ULONG BufLen, PULONG Written, PULONG Needed)
{
    PR8168_ADAPTER a = (PR8168_ADAPTER)Ctx;
    ULONG v = 0;
    const VOID *src = &v;
    ULONG len = sizeof(ULONG);
#ifdef WIN2K
    static const CHAR vendorDesc[] = "Realtek RTL8111/8168h PCIe Gigabit Ethernet (Win2k/XP)";
#else
    static const CHAR vendorDesc[] = "Realtek RTL8111/8168h PCIe Gigabit Ethernet (Win98)";
#endif
    static const UCHAR vendorId[4] = { 0x00, 0xE0, 0x4C, 0x00 };

    switch (Oid) {
    case OID_GEN_SUPPORTED_LIST: src = g_SupportedOids; len = sizeof(g_SupportedOids); break;
    case OID_GEN_HARDWARE_STATUS: v = NdisHardwareStatusReady; break;
    case OID_GEN_MEDIA_SUPPORTED:
    case OID_GEN_MEDIA_IN_USE: v = NdisMedium802_3; break;
    case OID_GEN_MAXIMUM_LOOKAHEAD:
    case OID_GEN_MAXIMUM_FRAME_SIZE: v = 1500; break;
    case OID_GEN_CURRENT_LOOKAHEAD: v = a->CurrentLookahead; break;
    case OID_GEN_MAXIMUM_TOTAL_SIZE:
    case OID_GEN_TRANSMIT_BLOCK_SIZE:
    case OID_GEN_RECEIVE_BLOCK_SIZE: v = MAX_FRAME_SIZE; break;
    case OID_GEN_TRANSMIT_BUFFER_SPACE: v = NUM_TX_DESC * PKT_BUF_SIZE; break;
    case OID_GEN_RECEIVE_BUFFER_SPACE: v = NUM_RX_DESC * PKT_BUF_SIZE; break;
    case OID_GEN_LINK_SPEED: v = a->LinkSpeedBps; break;
    case OID_GEN_VENDOR_ID: src = vendorId; len = sizeof(vendorId); break;
    case OID_GEN_VENDOR_DESCRIPTION: src = vendorDesc; len = sizeof(vendorDesc); break;
    case OID_GEN_CURRENT_PACKET_FILTER: v = a->PacketFilter; break;
#ifdef WIN2K
    case OID_GEN_DRIVER_VERSION: v = 0x0500; len = sizeof(USHORT); break;
    case OID_GEN_VENDOR_DRIVER_VERSION: v = 0x00050001UL; break;
    case OID_GEN_PHYSICAL_MEDIUM: v = 0UL; break; /* NdisPhysicalMediumUnspecified */
#else
    case OID_GEN_DRIVER_VERSION: v = 0x0400; len = sizeof(USHORT); break;
#endif
    case OID_GEN_MAC_OPTIONS:
        v = NDIS_MAC_OPTION_TRANSFERS_NOT_PEND |
            NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA |
            NDIS_MAC_OPTION_NO_LOOPBACK;
        break;
    case OID_GEN_MEDIA_CONNECT_STATUS:
        v = a->LinkUp ? NdisMediaStateConnected : NdisMediaStateDisconnected;
        break;
    case OID_GEN_XMIT_OK: v = a->TxOk; break;
    case OID_GEN_RCV_OK: v = a->RxOk; break;
    case OID_GEN_XMIT_ERROR: v = a->TxErr; break;
    case OID_GEN_RCV_ERROR: v = a->RxErr; break;
    case OID_GEN_RCV_NO_BUFFER: v = 0; break;
    case OID_802_3_PERMANENT_ADDRESS: src = a->PermMac; len = ETH_ADDR_LEN; break;
    case OID_802_3_CURRENT_ADDRESS: src = a->CurrMac; len = ETH_ADDR_LEN; break;
    case OID_802_3_MULTICAST_LIST:
        src = a->MulticastList;
        len = a->MulticastCount * ETH_ADDR_LEN;
        break;
    case OID_802_3_MAXIMUM_LIST_SIZE: v = MAX_MULTICAST_LIST; break;
    case OID_802_3_RCV_ERROR_ALIGNMENT:
    case OID_802_3_XMIT_ONE_COLLISION:
    case OID_802_3_XMIT_MORE_COLLISIONS: v = 0; break;
    default: return NDIS_STATUS_NOT_SUPPORTED;
    }

    if (BufLen < len) { *Needed = len; *Written = 0; return NDIS_STATUS_BUFFER_TOO_SHORT; }
    if (len > 0) NdisMoveMemory(Buf, src, len);
    *Written = len; *Needed = 0;
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS NTAPI R8168SetInformation(
    NDIS_HANDLE Ctx, NDIS_OID Oid, PVOID Buf, ULONG BufLen, PULONG Read, PULONG Needed)
{
    PR8168_ADAPTER a = (PR8168_ADAPTER)Ctx;

    *Read = 0;
    *Needed = 0;

    if (Oid == OID_GEN_CURRENT_PACKET_FILTER) {
        if (BufLen < sizeof(ULONG)) { *Needed = sizeof(ULONG); return NDIS_STATUS_INVALID_LENGTH; }
        a->PacketFilter = *(PULONG)Buf;
        rtl_set_rx_mode(a);
        *Read = sizeof(ULONG);
        return NDIS_STATUS_SUCCESS;
    } else if (Oid == OID_GEN_CURRENT_LOOKAHEAD) {
        ULONG look;
        if (BufLen < sizeof(ULONG)) { *Needed = sizeof(ULONG); return NDIS_STATUS_INVALID_LENGTH; }
        look = *(PULONG)Buf;
        if (look > 1500u) return NDIS_STATUS_INVALID_DATA;
        a->CurrentLookahead = look;
        *Read = sizeof(ULONG);
        return NDIS_STATUS_SUCCESS;
    } else if (Oid == OID_802_3_MULTICAST_LIST) {
        ULONG count;
        if (BufLen % ETH_ADDR_LEN != 0) {
            *Needed = (BufLen / ETH_ADDR_LEN + 1) * ETH_ADDR_LEN;
            return NDIS_STATUS_INVALID_LENGTH;
        }
        count = BufLen / ETH_ADDR_LEN;
        if (count > MAX_MULTICAST_LIST) {
            *Needed = MAX_MULTICAST_LIST * ETH_ADDR_LEN;
            return NDIS_STATUS_MULTICAST_FULL;
        }
        a->MulticastCount = count;
        if (count > 0) {
            NdisMoveMemory(a->MulticastList, Buf, count * ETH_ADDR_LEN);
        }
        rtl_set_rx_mode(a);
        *Read = BufLen;
        return NDIS_STATUS_SUCCESS;
    }
    return NDIS_STATUS_NOT_SUPPORTED;
}

#ifdef WIN2K
static BOOLEAN NTAPI R8168SyncDisableIntr(PVOID Ctx) {
    PR8168_ADAPTER a = (PR8168_ADAPTER)Ctx;
    rtl8169_irq_mask_and_ack(a);
    __atomic_store_n(&a->PendingIntr, (USHORT)0, __ATOMIC_SEQ_CST);
    return TRUE;
}
#endif

static NDIS_STATUS NTAPI R8168Reset(PBOOLEAN AddressingReset, NDIS_HANDLE Ctx) {
    PR8168_ADAPTER a = (PR8168_ADAPTER)Ctx;
#ifdef WIN2K
    if (a->InterruptRegistered) {
        NdisMSynchronizeWithInterrupt(&a->Interrupt, R8168SyncDisableIntr, a);
    } else {
        rtl8169_irq_mask_and_ack(a);
        __atomic_store_n(&a->PendingIntr, (USHORT)0, __ATOMIC_SEQ_CST);
    }
#else
    ULONG flags;
    /* Synchronize with UP ISR cleanly without non-Win98 NDIS imports */
    __asm__ __volatile__("pushfl\n\tpopl %0\n\tcli" : "=r"(flags) : : "memory");
    rtl8169_irq_mask_and_ack(a);
    __atomic_store_n(&a->PendingIntr, (USHORT)0, __ATOMIC_SEQ_CST);
    if (flags & 0x0200u) {
        __asm__ __volatile__("sti" ::: "memory");
    }
#endif
    /* MiniportReset runs at DISPATCH_LEVEL: use busy-wait delays (canSleep=FALSE) */
    rtl8169_stop_hw(a, FALSE);
    RtlResetAndInitHw(a, FALSE, FALSE);
    *AddressingReset = FALSE;
    return NDIS_STATUS_SUCCESS;
}

static VOID NTAPI R8168Shutdown(PVOID ShutdownContext) {
    PR8168_ADAPTER a = (PR8168_ADAPTER)ShutdownContext;
    if (a && a->MmioBase) {
        rtl8169_stop_hw(a, FALSE);
    }
}

static VOID NTAPI R8168Halt(NDIS_HANDLE Ctx) {
    PR8168_ADAPTER a = (PR8168_ADAPTER)Ctx;
    __atomic_store_n(&a->InitComplete, FALSE, __ATOMIC_SEQ_CST);
    if (a->ShutdownRegistered) {
        NdisMDeregisterAdapterShutdownHandler(a->AdapterHandle);
        a->ShutdownRegistered = FALSE;
    }
    if (a->PollMode) {
        BOOLEAN cancelled = FALSE;
        NdisMCancelTimer(&a->PollTimer, &cancelled);
        a->PollMode = FALSE;
        while (__atomic_load_n(&a->PollTimerActive, __ATOMIC_SEQ_CST) != 0) {
            NdisMSleep(1000u);
        }
    }
    if (a->MmioBase) {
#ifdef WIN2K
        if (a->InterruptRegistered) {
            NdisMSynchronizeWithInterrupt(&a->Interrupt, R8168SyncDisableIntr, a);
        }
#endif
        rtl8169_stop_hw(a, TRUE);
    }
    if (a->InterruptRegistered) {
        NdisMDeregisterInterrupt(&a->Interrupt);
        a->InterruptRegistered = FALSE;
    }
    if (a->TxRingRaw) NdisMFreeSharedMemory(a->AdapterHandle, NUM_TX_DESC * sizeof(RTL_DESC) + RING_ALIGN, FALSE, a->TxRingRaw, a->TxRingRawPhys);
    if (a->RxRingRaw) NdisMFreeSharedMemory(a->AdapterHandle, NUM_RX_DESC * sizeof(RTL_DESC) + RING_ALIGN, FALSE, a->RxRingRaw, a->RxRingRawPhys);
    if (a->TxBufs) NdisMFreeSharedMemory(a->AdapterHandle, NUM_TX_DESC * PKT_BUF_SIZE, FALSE, a->TxBufs, a->TxBufsPhys);
    {
        UINT c;
        for (c = 0; c < NUM_RX_CHUNKS; c++) {
            if (a->RxBufs[c]) {
                NdisMFreeSharedMemory(a->AdapterHandle, RX_CHUNK_DESCS * PKT_BUF_SIZE, FALSE, a->RxBufs[c], a->RxBufsPhys[c]);
            }
        }
    }
    if (a->MapRegsAllocated) NdisMFreeMapRegisters(a->AdapterHandle);
    if (a->MmioBase) NdisMUnmapIoSpace(a->AdapterHandle, a->MmioBase, a->MmioLength);
    NdisFreeSpinLock(&a->Lock);
    NdisFreeMemory(a, sizeof(R8168_ADAPTER), 0);
}

static VOID rtl_pci_enable_device(NDIS_HANDLE MiniportAdapterHandle) {
    USHORT cmd = 0, pciStatus = 0;

    if (NdisReadPciSlotInformation(MiniportAdapterHandle, 0, 0x04, &cmd, sizeof(cmd)) != sizeof(cmd)) {
        return;
    }
    if (NdisReadPciSlotInformation(MiniportAdapterHandle, 0, 0x06, &pciStatus, sizeof(pciStatus)) == sizeof(pciStatus) &&
        (pciStatus & 0x0010u)) {
        UCHAR capPtr = 0;
        if (NdisReadPciSlotInformation(MiniportAdapterHandle, 0, 0x34, &capPtr, 1) == 1) {
            UINT steps;
            capPtr &= 0xFCu;
            for (steps = 0; steps < 48 && capPtr >= 0x40u; steps++) {
                UCHAR hdr[2] = { 0, 0 };
                if (NdisReadPciSlotInformation(MiniportAdapterHandle, 0, capPtr, hdr, 2) != 2) break;
                if (hdr[0] == 0xFFu || hdr[0] == 0x00u) break;
                if (hdr[0] == 0x01u) {
                    /* Force PM D0 */
                    USHORT pmcsr = 0;
                    if (NdisReadPciSlotInformation(MiniportAdapterHandle, 0, capPtr + 4u, &pmcsr, 2) == 2 &&
                        (pmcsr & 0x0003u) != 0) {
                        pmcsr &= (USHORT)~0x0003u;
                        NdisWritePciSlotInformation(MiniportAdapterHandle, 0, capPtr + 4u, &pmcsr, 2);
                        NdisMSleep(10000);
                    }
                } else if (hdr[0] == 0x05u) {
                    /* Disable MSI so legacy INTx routes to Win98 IRQ handler */
                    USHORT msiCtl = 0;
                    if (NdisReadPciSlotInformation(MiniportAdapterHandle, 0, capPtr + 2u, &msiCtl, 2) == 2 &&
                        (msiCtl & 0x0001u)) {
                        msiCtl &= (USHORT)~0x0001u;
                        NdisWritePciSlotInformation(MiniportAdapterHandle, 0, capPtr + 2u, &msiCtl, 2);
                    }
                } else if (hdr[0] == 0x11u) {
                    /* Disable MSI-X so legacy INTx routes to Win98 IRQ handler */
                    USHORT msixCtl = 0;
                    if (NdisReadPciSlotInformation(MiniportAdapterHandle, 0, capPtr + 2u, &msixCtl, 2) == 2 &&
                        (msixCtl & 0x8000u)) {
                        msixCtl &= (USHORT)~0x8000u;
                        NdisWritePciSlotInformation(MiniportAdapterHandle, 0, capPtr + 2u, &msixCtl, 2);
                    }
                }
                capPtr = (UCHAR)(hdr[1] & 0xFCu);
            }
        }
    }

    /* Ensure I/O + Memory + BusMaster enabled and DisINTx (bit 10) cleared */
    {
        USHORT newCmd = (USHORT)((cmd | 0x0007u) & ~0x0400u);
        if (newCmd != cmd) {
            NdisWritePciSlotInformation(MiniportAdapterHandle, 0, 0x04, &newCmd, sizeof(newCmd));
        }
    }
}

static NDIS_STATUS NTAPI R8168Initialize(
    PNDIS_STATUS OpenErrorStatus, PUINT SelectedMediumIndex, PNDIS_MEDIUM MediumArray,
    UINT MediumArraySize, NDIS_HANDLE MiniportAdapterHandle, NDIS_HANDLE WrapperConfigurationContext)
{
    PR8168_ADAPTER a = NULL;
    NDIS_STATUS status;
    UINT i;
    UCHAR resBuf[512];
    PNDIS_RESOURCE_LIST resList = (PNDIS_RESOURCE_LIST)resBuf;
    UINT resBufSize = sizeof(resBuf);
    NDIS_PHYSICAL_ADDRESS mmioPhys = { 0 };
    ULONG mmioLen = 0, irqLevel = 0, irqVector = 0;
    BOOLEAN hasMmio = FALSE, hasExactMacBar = FALSE, hasIrq = FALSE;

    UNREFERENCED_PARAMETER(OpenErrorStatus);

    for (i = 0; i < MediumArraySize; i++) {
        if (MediumArray[i] == NdisMedium802_3) break;
    }
    if (i == MediumArraySize) return NDIS_STATUS_UNSUPPORTED_MEDIA;
    *SelectedMediumIndex = i;

    status = NdisAllocateMemory((PVOID *)&a, sizeof(R8168_ADAPTER), 0, (NDIS_PHYSICAL_ADDRESS){ .QuadPart = -1 });
    if (status != NDIS_STATUS_SUCCESS || !a) return NDIS_STATUS_RESOURCES;
    NdisZeroMemory(a, sizeof(R8168_ADAPTER));
    a->AdapterHandle = MiniportAdapterHandle;
    a->OcpBase = OCP_STD_PHY_BASE;
    a->PacketFilter = 0;
    a->CurrentLookahead = 1500;
    NdisAllocateSpinLock(&a->Lock);

    /* Serialized NDIS 4.0 PCI Bus Master (Win98 Gold & Win98SE native) */
    NdisMSetAttributesEx(MiniportAdapterHandle, a, 0, NDIS_ATTRIBUTE_BUS_MASTER, NdisInterfacePci);
    rtl_pci_enable_device(MiniportAdapterHandle);

    NdisMQueryAdapterResources(&status, WrapperConfigurationContext, resList, &resBufSize);
    if (status == NDIS_STATUS_SUCCESS) {
        for (i = 0; i < resList->Count; i++) {
            PCM_PARTIAL_RESOURCE_DESCRIPTOR d = &resList->PartialDescriptors[i];
            if (d->Type == CmResourceTypeMemory) {
                /*
                 * RTL8168h (01:00.0) exposes BAR2 (4KB MAC MMIO) and BAR4 (16KB MSI-X).
                 * Explicitly prefer the <= 4KB MAC MMIO BAR over BAR4.
                 */
                if (!hasMmio || (!hasExactMacBar && d->u.Memory.Length <= 4096)) {
                    mmioPhys = d->u.Memory.Start;
                    mmioLen = d->u.Memory.Length;
                    hasMmio = TRUE;
                    if (d->u.Memory.Length <= 4096) {
                        hasExactMacBar = TRUE;
                    }
                }
            } else if (d->Type == CmResourceTypeInterrupt && !hasIrq) {
                irqLevel = d->u.Interrupt.Level;
                irqVector = d->u.Interrupt.Vector;
                hasIrq = TRUE;
            }
        }
    }

    if (!hasMmio) {
        R8168Halt(a);
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }

    status = NdisMMapIoSpace(&a->MmioBase, MiniportAdapterHandle, mmioPhys, mmioLen);
    if (status != NDIS_STATUS_SUCCESS) {
        R8168Halt(a);
        return status;
    }
    a->MmioLength = mmioLen;

    /* Identify chip revision via TxConfig XID bits (Linux rtl_init_one) */
    a->MacVer = rtl8169_identify_chip(a);
    if (a->ChipXid == 0xFFFF) {
        NdisMUnmapIoSpace(MiniportAdapterHandle, a->MmioBase, a->MmioLength);
        a->MmioBase = NULL;
        R8168Halt(a);
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }
    a->CpCmd = (USHORT)(rtl_r16(a, RTL_CPLUSCMD) & CPCMD_INTT_MASK);

    /* NDIS bus-master miniports must allocate map registers before
     * NdisMAllocateSharedMemory, otherwise shared memory allocation fails. */
    status = NdisMAllocateMapRegisters(MiniportAdapterHandle, 0, NDIS_DMA_32BITS, NUM_TX_DESC, PKT_BUF_SIZE);
    if (status != NDIS_STATUS_SUCCESS) {
        R8168Halt(a);
        return status;
    }
    a->MapRegsAllocated = TRUE;

    /* Over-allocate rings by RING_ALIGN (256B) and keep DMA chunks <= 32KB for Win98 */
    NdisMAllocateSharedMemory(MiniportAdapterHandle, NUM_TX_DESC * sizeof(RTL_DESC) + RING_ALIGN,
                              FALSE, &a->TxRingRaw, &a->TxRingRawPhys);
    NdisMAllocateSharedMemory(MiniportAdapterHandle, NUM_RX_DESC * sizeof(RTL_DESC) + RING_ALIGN,
                              FALSE, &a->RxRingRaw, &a->RxRingRawPhys);
    NdisMAllocateSharedMemory(MiniportAdapterHandle, NUM_TX_DESC * PKT_BUF_SIZE,
                              FALSE, (PVOID *)&a->TxBufs, &a->TxBufsPhys);
    for (i = 0; i < NUM_RX_CHUNKS; i++) {
        NdisMAllocateSharedMemory(MiniportAdapterHandle, RX_CHUNK_DESCS * PKT_BUF_SIZE,
                                  FALSE, (PVOID *)&a->RxBufs[i], &a->RxBufsPhys[i]);
        if (!a->RxBufs[i]) {
            R8168Halt(a);
            return NDIS_STATUS_RESOURCES;
        }
    }
    if (!a->TxRingRaw || !a->RxRingRaw || !a->TxBufs) {
        R8168Halt(a);
        return NDIS_STATUS_RESOURCES;
    }

    {
        ULONG txRawPa = NdisGetPhysicalAddressLow(a->TxRingRawPhys);
        ULONG txOff = (RING_ALIGN - (txRawPa & (RING_ALIGN - 1u))) & (RING_ALIGN - 1u);
        ULONG rxRawPa = NdisGetPhysicalAddressLow(a->RxRingRawPhys);
        ULONG rxOff = (RING_ALIGN - (rxRawPa & (RING_ALIGN - 1u))) & (RING_ALIGN - 1u);
        a->TxRing = (PRTL_DESC)((PUCHAR)a->TxRingRaw + txOff);
        a->TxRingPhysLo = txRawPa + txOff;
        a->RxRing = (PRTL_DESC)((PUCHAR)a->RxRingRaw + rxOff);
        a->RxRingPhysLo = rxRawPa + rxOff;
    }

    /* Early init matching Linux rtl_init_one(): RxConfig -> mask/ack IRQs ->
     * OOB exit (rtl_hw_init_8168g) -> reset -> read permanent MAC from ERI/MAC0. */
    rtl_init_rxcfg(a);
    rtl8169_irq_mask_and_ack(a);
    if (a->MacVer >= RTL_MAC_VER_40_44) {
        rtl_hw_init_8168g(a, TRUE);
    }
    rtl_hw_reset(a, TRUE);
    rtl_read_mac_address(a);

    /* Optional registry NetworkAddress override via NDIS configuration */
    {
        NDIS_HANDLE cfgHandle = NULL;
        PVOID netAddr = NULL;
        UINT netAddrLen = 0;
        NdisOpenConfiguration(&status, &cfgHandle, WrapperConfigurationContext);
        if (status == NDIS_STATUS_SUCCESS && cfgHandle) {
            NdisReadNetworkAddress(&status, &netAddr, &netAddrLen, cfgHandle);
            if (status == NDIS_STATUS_SUCCESS && netAddr && netAddrLen == ETH_ADDR_LEN &&
                rtl_is_valid_ether_addr((const UCHAR *)netAddr)) {
                NdisMoveMemory(a->CurrMac, netAddr, ETH_ADDR_LEN);
            }
            NdisCloseConfiguration(cfgHandle);
        }
    }

    if (hasIrq) {
        status = NdisMRegisterInterrupt(&a->Interrupt, MiniportAdapterHandle,
            irqVector, irqLevel, TRUE, TRUE, NdisInterruptLevelSensitive);
        if (status == NDIS_STATUS_SUCCESS) {
            a->InterruptRegistered = TRUE;
        }
    }
    if (!a->InterruptRegistered) {
        a->PollMode = TRUE;
        NdisMInitializeTimer(&a->PollTimer, MiniportAdapterHandle, R8168PollTimer, a);
    }

    RtlResetAndInitHw(a, TRUE, TRUE);
    NdisMRegisterAdapterShutdownHandler(MiniportAdapterHandle, a, R8168Shutdown);
    a->ShutdownRegistered = TRUE;
    __atomic_store_n(&a->InitComplete, TRUE, __ATOMIC_SEQ_CST);
    if (a->PollMode) {
        NdisMSetPeriodicTimer(&a->PollTimer, 10);
    }
    return NDIS_STATUS_SUCCESS;
}

NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
    NDIS_HANDLE wrapperHandle = NULL;
    NDIS40_MINIPORT_CHARACTERISTICS mc;
    NDIS_STATUS status;

    NdisMInitializeWrapper(&wrapperHandle, DriverObject, RegistryPath, NULL);
    NdisZeroMemory(&mc, sizeof(mc));
    mc.MajorNdisVersion = 4;
    mc.MinorNdisVersion = 0;
    mc.InitializeHandler = R8168Initialize;
    mc.HaltHandler = R8168Halt;
    mc.ResetHandler = R8168Reset;
    mc.CheckForHangHandler = R8168CheckForHang;
    mc.SendHandler = R8168Send;
    mc.TransferDataHandler = R8168TransferData;
    mc.QueryInformationHandler = R8168QueryInformation;
    mc.SetInformationHandler = R8168SetInformation;
    mc.ISRHandler = R8168Isr;
    mc.HandleInterruptHandler = R8168HandleInterrupt;

    status = NdisMRegisterMiniport(wrapperHandle, (PNDIS_MINIPORT_CHARACTERISTICS)&mc, sizeof(mc));
    if (status != NDIS_STATUS_SUCCESS) {
        NdisTerminateWrapper(wrapperHandle, NULL);
    }
    return status;
}
