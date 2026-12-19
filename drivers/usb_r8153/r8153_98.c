/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * r8153_98.c - Windows 98SE NDIS 5.0 WDM (deserialized) USB miniport for Realtek RTL8153
 * Hardware: USB\VID_0BDA&PID_8153 (Realtek RTL8153A / RTL8153B USB 10/100/1000 LAN)
 *
 * Ported line-by-line from Linux v6.12:
 *   - drivers/net/usb/r8152.c
 *   - include/linux/usb/r8152.h
 *   - include/uapi/linux/mii.h
 *   - include/linux/crc32.h (ether_crc)
 *
 * Design notes:
 *   - NDIS-WDM miniports must be deserialized. We register MiniportSendPackets,
 *     queue packets internally when all TX slots are busy, and always complete
 *     via NdisMSendComplete (never return NDIS_STATUS_RESOURCES).
 *   - OCP register access follows Linux generic_ocp_read/write exactly:
 *     4-byte aligned wValue, byte-enable mask shifted by (addr & 3) for writes,
 *     wIndex = MCU type only for reads.
 *   - RX uses a 16 KB bulk-IN buffer (Linux agg_buf_sz) so aggregated transfers
 *     never overflow, and is resubmitted on transient errors.
 *   - All control URBs run strictly at PASSIVE_LEVEL (Initialize, Halt, and a
 *     serialized ExQueueWorkItem worker triggered by the Interrupt IN endpoint,
 *     periodic NDIS link timer, and SetInformation OIDs). Nothing ever blocks
 *     at DISPATCH_LEVEL.
 */

#if !defined(_AMD64_) && !defined(_X86_)
#define _X86_ 1
#endif
#define NDIS_MINIPORT_DRIVER 1
#define NDIS50_MINIPORT 1
#define NDIS_WDM 1
#define BINARY_COMPATIBLE 1

#include <ndis.h>
#include <usbdi.h>
#include <usbdlib.h>
#include "../../common/win98_usbd_helper.h"

#undef NdisQueryBuffer
#undef NdisAllocateSpinLock
#undef NdisFreeSpinLock
#undef NdisAcquireSpinLock
#undef NdisReleaseSpinLock
#undef NdisMIndicateStatus
#undef NdisMIndicateStatusComplete
#undef NdisMSendComplete
NDISAPI VOID NTAPI NdisQueryBuffer(IN PNDIS_BUFFER Buffer, OUT PVOID *VirtualAddress OPTIONAL, OUT PUINT Length);
NDISAPI VOID NTAPI NdisAllocateSpinLock(IN PNDIS_SPIN_LOCK SpinLock);
NDISAPI VOID NTAPI NdisFreeSpinLock(IN PNDIS_SPIN_LOCK SpinLock);
NDISAPI VOID NTAPI NdisAcquireSpinLock(IN PNDIS_SPIN_LOCK SpinLock);
NDISAPI VOID NTAPI NdisReleaseSpinLock(IN PNDIS_SPIN_LOCK SpinLock);
NDISAPI VOID NTAPI NdisMIndicateStatus(IN NDIS_HANDLE MiniportAdapterHandle, IN NDIS_STATUS GeneralStatus, IN PVOID StatusBuffer, IN UINT StatusBufferSize);
NDISAPI VOID NTAPI NdisMIndicateStatusComplete(IN NDIS_HANDLE MiniportAdapterHandle);
NDISAPI VOID NTAPI NdisMSendComplete(IN NDIS_HANDLE MiniportAdapterHandle, IN PNDIS_PACKET Packet, IN NDIS_STATUS Status);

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

/* =========================================================================
 * Linux include/linux/usb/r8152.h & drivers/net/usb/r8152.c constants
 * ========================================================================= */
#define RTL8152_REQ_GET_REGS    0x05
#define RTL8152_REQ_SET_REGS    0x05

#define BYTE_EN_DWORD           0xFF
#define BYTE_EN_WORD            0x33
#define BYTE_EN_BYTE            0x11
#define BYTE_EN_SIX_BYTES       0x3F

#define MCU_TYPE_PLA            0x0100
#define MCU_TYPE_USB            0x0000

/* PLA registers */
#define PLA_IDR                 0xC000
#define PLA_RCR                 0xC010
#define PLA_RMS                 0xC016
#define PLA_RXFIFO_CTRL0        0xC0A0
#define PLA_RXFIFO_CTRL1        0xC0A4
#define PLA_RXFIFO_CTRL2        0xC0A8
#define PLA_DMY_REG0            0xC0B0
#define PLA_FMC                 0xC0B4
#define PLA_TEREDO_CFG          0xC0BC
#define PLA_TEREDO_WAKE_BASE    0xC0C4
#define PLA_MAR                 0xCD00
#define PLA_BDC_CR              0xD1A0
#define PLA_TEREDO_TIMER        0xD2CC
#define PLA_REALWOW_TIMER       0xD2E8
#define PLA_SUSPEND_FLAG        0xD38A
#define PLA_INDICATE_FALG       0xD38C
#define PLA_EXTRA_STATUS        0xD398
#define PLA_EFUSE_DATA          0xDD00
#define PLA_EFUSE_CMD           0xDD02
#define PLA_LED_FEATURE         0xDD92
#define PLA_BOOT_CTRL           0xE004
#define PLA_LWAKE_CTRL_REG      0xE007
#define PLA_EEE_CR              0xE040
#define PLA_EEEP_CR             0xE080
#define PLA_MAC_PWR_CTRL2       0xE0CA
#define PLA_MAC_PWR_CTRL3       0xE0CC
#define PLA_MAC_PWR_CTRL4       0xE0CE
#define PLA_WDT6_CTRL           0xE428
#define PLA_TCR0                0xE610
#define PLA_TCR1                0xE612
#define PLA_MTPS                0xE615
#define PLA_TXFIFO_CTRL         0xE618
#define PLA_RSTTALLY            0xE800
#define PLA_CR                  0xE813
#define PLA_CRWECR              0xE81C
#define PLA_CONFIG34            0xE820
#define PLA_PHY_PWR             0xE84C
#define PLA_OOB_CTRL            0xE84F
#define PLA_CPCR                0xE854
#define PLA_MISC_1              0xE85A
#define PLA_OCP_GPHY_BASE       0xE86C
#define PLA_SFF_STS_7           0xE8DE
#define PLA_PHYSTATUS           0xE908
#define PLA_CONFIG6             0xE90A

/* USB registers */
#define USB_USB2PHY             0xB41E
#define USB_SSPHYLINK1          0xB426
#define USB_SSPHYLINK2          0xB428
#define USB_U2P3_CTRL           0xB460
#define USB_CSR_DUMMY1          0xB464
#define USB_CSR_DUMMY2          0xB466
#define USB_CONNECT_TIMER       0xCBF8
#define USB_MSC_TIMER           0xCBFC
#define USB_BURST_SIZE          0xCFC0
#define USB_LPM_CONFIG          0xCFD8
#define USB_MISC_2              0xCFFF
#define USB_USB_CTRL            0xD406
#define USB_RX_BUF_TH           0xD40C
#define USB_LPM_CTRL            0xD41A
#define USB_RX_EARLY_TIMEOUT    0xD42C
#define USB_RX_EARLY_SIZE       0xD42E
#define USB_RX_EXTRA_AGGR_TMR   0xD432 /* RTL8153B */
#define USB_UPT_RXDMA_OWN       0xD437
#define USB_TOLERANCE           0xD490
#define USB_BMU_RESET           0xD4B0
#define USB_U1U2_TIMER          0xD4DA
#define USB_FW_TASK             0xD4E8 /* RTL8153B */
#define USB_POWER_CUT           0xD80A
#define USB_MISC_0              0xD81A
#define USB_AFE_CTRL2           0xD824
#define USB_UPS_CFG             0xD842
#define USB_WDT11_CTRL          0xE43C

/* PHY OCP registers */
#define OCP_BASE_MII            0xA400
#define OCP_PHY_STATUS          0xA420
#define OCP_NCTL_CFG            0xA42C
#define OCP_POWER_CFG           0xA430
#define OCP_EEE_CFG             0xA432
#define OCP_SRAM_ADDR           0xA436
#define OCP_SRAM_DATA           0xA438
#define OCP_DOWN_SPEED          0xA442
#define OCP_EEE_ADV             0xA5D0
#define OCP_PHY_PATCH_STAT      0xB800
#define OCP_PHY_PATCH_CMD       0xB820
#define OCP_ADC_CFG             0xBC06
#define OCP_ADC_IOFFSET         0xBCFC
#define OCP_SYSCLK_CFG          0xC416

/* PHY SRAM registers */
#define SRAM_GREEN_CFG          0x8011
#define SRAM_LPF_CFG            0x8012
#define SRAM_10M_AMP1           0x8080
#define SRAM_10M_AMP2           0x8082
#define SRAM_IMPEDANCE          0x8084

/* Standard MII registers (from Linux include/uapi/linux/mii.h) */
#define MII_BMCR                0x00
#define MII_ADVERTISE           0x04
#define MII_CTRL1000            0x09

#define BMCR_ANRESTART          0x0200u
#define BMCR_PDOWN              0x0800u
#define BMCR_ANENABLE           0x1000u
#define BMCR_RESET              0x8000u

#define ADVERTISE_10HALF        0x0020u
#define ADVERTISE_10FULL        0x0040u
#define ADVERTISE_100HALF       0x0080u
#define ADVERTISE_100FULL       0x0100u
#define ADVERTISE_PAUSE_CAP     0x0400u
#define ADVERTISE_PAUSE_ASYM    0x0800u
#define ADVERTISE_1000HALF      0x0100u
#define ADVERTISE_1000FULL      0x0200u

/* PLA_RCR bits */
#define RCR_AAP                 0x00000001u
#define RCR_APM                 0x00000002u
#define RCR_AM                  0x00000004u
#define RCR_AB                  0x00000008u
#define RCR_ACPT_ALL            (RCR_AAP | RCR_APM | RCR_AM | RCR_AB)

/* PLA FIFO / TCR / CR / OOB / MISC bits */
#define RXFIFO_THR1_NORMAL      0x00080002u
#define RXFIFO_THR1_OOB         0x01800003u
#define RXFIFO_THR2_NORMAL      0x00A0u
#define RXFIFO_THR2_OOB         0x004Au
#define RXFIFO_THR3_NORMAL      0x0110u
#define RXFIFO_THR3_OOB         0x005Au
#define TXFIFO_THR_NORMAL2      0x01000008u

#define ECM_ALDPS               0x0002u
#define FMC_FCR_MCU_EN          0x0001u
#define EEEP_CR_EEEP_TX         0x0002u
#define WDT6_SET_MODE           0x0010u

#define TCR0_TX_EMPTY           0x0800u
#define TCR0_AUTO_FIFO          0x0080u

#define VERSION_MASK            0x7CF0u
#define IFG_MASK                (BIT(3) | BIT(9) | BIT(8))
#define IFG_144NS               BIT(9)
#define IFG_96NS                (BIT(9) | BIT(8))

#define MTPS_JUMBO              (12 * 1024 / 64)
#define MTPS_DEFAULT            (6 * 1024 / 64)

#define TALLY_RESET             0x0001u
#define CR_RST                  0x10u
#define CR_RE                   0x08u
#define CR_TE                   0x04u
#define CRWECR_NORMAL           0x00u
#define CRWECR_CONFIG           0xC0u

#define NOW_IS_OOB              0x80u
#define TXFIFO_EMPTY            0x20u
#define RXFIFO_EMPTY            0x10u
#define LINK_LIST_READY         0x02u
#define DIS_MCU_CLROOB          0x01u
#define FIFO_EMPTY              (TXFIFO_EMPTY | RXFIFO_EMPTY)

#define RXDY_GATED_EN           0x0008u
#define RE_INIT_LL              0x8000u
#define MCU_BORW_EN             0x4000u
#define CPCR_RX_VLAN            0x0040u

#define TEREDO_SEL              0x8000u
#define TEREDO_WAKE_MASK        0x7F00u
#define TEREDO_RS_EVENT_MASK    0x00FEu
#define OOB_TEREDO_EN           0x0001u
#define ALDPS_PROXY_MODE        0x0001u

#define EFUSE_READ_CMD          BIT(15)
#define EFUSE_DATA_BIT16        BIT(7)
#define LINK_OFF_WAKE_EN        0x0008u
#define LANWAKE_CLR_EN          BIT(0)
#define LED_MODE_MASK           0x0700u
#define PFM_PWM_SWITCH          0x0040u
#define TEST_IO_OFF             BIT(4)

#define MAC_CLK_SPDWN_EN        BIT(15)
#define PLA_MCU_SPDWN_EN        BIT(14)
#define TX10MIDLE_EN            0x0100u

#define EEE_RX_EN               0x0001u
#define EEE_TX_EN               0x0002u
#define AUTOLOAD_DONE           0x0002u
#define LANWAKE_PIN             BIT(7)
#define LINK_CHG_EVENT          BIT(0)
#define UPCOMING_RUNTIME_D3     BIT(0)
#define CUR_LINK_OK             BIT(15)
#define LINK_CHANGE_FLAG        BIT(8)
#define POLL_LINK_CHG           BIT(0)

/* USB register bits */
#define USB2PHY_SUSPEND         0x0001u
#define USB2PHY_L1              0x0002u
#define DELAY_PHY_PWR_CHG       BIT(1)
#define PWD_DN_SCALE_MASK       0x3FFEu
#define PWD_DN_SCALE(x)         ((x) << 1)
#define DYNAMIC_BURST           0x0001u
#define EP4_FULL_FC             0x0001u
#define LPM_U1U2_EN             BIT(0)

#define RX_THR_SUPPER           0x0C350180u
#define RX_THR_HIGH             0x7A120180u
#define RX_THR_SLOW             0xFFFF0180u
#define RX_THR_B                0x00010001u

#define BMU_RESET_EP_IN         0x01u
#define BMU_RESET_EP_OUT        0x02u
#define OWN_UPDATE              BIT(0)
#define OWN_CLEAR               BIT(1)
#define FC_PATCH_TASK           BIT(1)
#define UPS_FORCE_PWR_DOWN      BIT(0)

#define RX_AGG_DISABLE          0x0010u
#define RX_ZERO_EN              0x0080u
#define U2P3_ENABLE             0x0001u
#define PWR_EN                  0x0001u
#define PHASE2_EN               0x0008u
#define UPS_EN                  BIT(4)
#define USP_PREWAKE             BIT(5)
#define PCUT_STATUS             0x0001u

#define COALESCE_SUPER          85000u
#define COALESCE_HIGH           250000u
#define COALESCE_SLOW           524280u
#define COALESCE_8153B          15000u

#define TIMER11_EN              0x0001u
#define FIFO_EMPTY_1FB          0x30u
#define LPM_TIMER_500MS         0x04u
#define LPM_TIMER_500US         0x0Cu
#define ROK_EXIT_LPM            0x02u
#define SEN_VAL_MASK            0xF800u
#define SEN_VAL_NORMAL          0xA000u
#define SEL_RXIDLE              0x0100u
#define SAW_CNT_1MS_MASK        0x0FFFu

/* PHY OCP / SRAM bits */
#define PHY_STAT_MASK           0x0007u
#define PHY_STAT_EXT_INIT       2u
#define PHY_STAT_LAN_ON         3u
#define PHY_STAT_PWRDN          5u
#define PGA_RETURN_EN           BIT(1)
#define EEE_CLKDIV_EN           0x8000u
#define EN_ALDPS                0x0004u
#define EN_10M_PLLOFF           0x0001u
#define CTAP_SHORT_EN           0x0040u
#define EEE10_EN                0x0010u
#define EN_EEE_CMODE            BIT(14)
#define EN_EEE_1000             BIT(13)
#define EN_10M_CLKDIV           BIT(11)
#define EN_10M_BGOFF            0x0080u
#define PATCH_READY             BIT(6)
#define PATCH_REQUEST           BIT(4)
#define CKADSEL_L               0x0100u
#define ADC_EN                  0x0080u
#define EN_EMI_L                0x0040u
#define CLK_DIV_EXPO(x)         ((x) << 4)
#define GREEN_ETH_EN            BIT(15)
#define R_TUNE_EN               BIT(11)

/* PLA_PHYSTATUS bits */
#define PHY_1000BPS             0x0010u
#define PHY_100BPS              0x0008u
#define PHY_10BPS               0x0004u
#define PHY_LINK_STATUS         0x0002u
#define PHY_FULL_DUP            0x0001u

/* Interrupt IN endpoint payload */
#define INTBUFSIZE              2
#define INTR_LINK               0x0004u

/* TX/RX descriptors & buffers */
#define TX_FS                   (1u << 31)
#define TX_LS                   (1u << 30)
#define TX_LEN_MAX              0x3FFFFu
#define RX_LEN_MASK             0x7FFFu
#define RX_ALIGN                8u
#define ETH_FCS_LEN             4u
#define ETH_HDR_LEN             14u
#define ETH_ADDR_LEN            6u
#define VLAN_ETH_HLEN           18u
#define MTU_DEFAULT             1500u
#define MTU_TO_SIZE(m)          ((m) + VLAN_ETH_HLEN + ETH_FCS_LEN)

#define R8153_TX_SLOTS          8
#define R8153_TX_BUF_SIZE       2048
#define R8153_RX_BUF_SIZE       16384
#define R8153_RX_MAX_ERRORS     16
#define R8153_INTR_MAX_ERRORS   16
#define R8153_MAX_MULTICAST     32
#define R8153_LINK_POLL_MS      2000
#define R8153_URB_TIMEOUT_MS    2000u

/* Work item flags (executed serialized at PASSIVE_LEVEL) */
#define R8153_WORK_LINK_CHG     0x00000001L
#define R8153_WORK_SET_RX_MODE  0x00000002L
#define R8153_WORK_RESUBMIT_RX  0x00000004L
#define R8153_WORK_RESUBMIT_INTR 0x00000008L
#define R8153_WORK_PUMP_TX      0x00000010L
#define R8153_WORK_RESET_RX     0x00000020L
#define R8153_WORK_RESET_INTR   0x00000040L
#define R8153_WORK_RESET_TX     0x00000080L

typedef enum _RTL_VERSION {
    RTL_VER_UNKNOWN = 0,
    RTL_VER_03,                 /* RTL8153A (0x5c00) */
    RTL_VER_04,                 /* RTL8153A (0x5c10) */
    RTL_VER_05,                 /* RTL8153A (0x5c20) */
    RTL_VER_06,                 /* RTL8153A (0x5c30) */
    RTL_VER_08,                 /* RTL8153B (0x6000) */
    RTL_VER_09,                 /* RTL8153B (0x6010) */
    RTL_VER_14                  /* RTL8153C (0x6400) */
} RTL_VERSION;

typedef enum _R8153_USB_SPEED {
    R8153_USB_FULL = 0,
    R8153_USB_HIGH,
    R8153_USB_SUPER
} R8153_USB_SPEED;

#pragma pack(push, 1)
typedef struct _RTL8153_TX_DESC {
    ULONG Opts1;
    ULONG Opts2;
} RTL8153_TX_DESC;

typedef struct _RTL8153_RX_DESC {
    ULONG Opts1;
    ULONG Opts2;
    ULONG Opts3;
    ULONG Opts4;
    ULONG Opts5;
    ULONG Opts6;
} RTL8153_RX_DESC;
#pragma pack(pop)

/* Queue link stored in the miniport-reserved area of each NDIS packet */
#define PKT_NEXT(p) (*(PNDIS_PACKET *)&(p)->MiniportReserved[0])

struct _R8153_ADAPTER;

typedef struct _R8153_TX_CTX {
    struct _R8153_ADAPTER                   *Adapter;
    PNDIS_PACKET                             Packet;
    PIRP                                     Irp;
    LONG                                     IrpRef;
    struct _URB_BULK_OR_INTERRUPT_TRANSFER   Urb;
    BOOLEAN                                  InUse;
    UCHAR                                    Buf[R8153_TX_BUF_SIZE];
} R8153_TX_CTX, *PR8153_TX_CTX;

/* Receive context handed to NDIS so MiniportTransferData can copy from it */
typedef struct _R8153_RX_CTX {
    PUCHAR Data;
    ULONG  Length;
} R8153_RX_CTX;

typedef struct _R8153_ADAPTER {
    NDIS_HANDLE                              AdapterHandle;
    PDEVICE_OBJECT                           Pdo;
    PDEVICE_OBJECT                           NextDevice;
    USBD_PIPE_HANDLE                         BulkInPipe;
    USBD_PIPE_HANDLE                         BulkOutPipe;
    USBD_PIPE_HANDLE                         IntrInPipe;
    USHORT                                   BulkOutMaxPacket;

    RTL_VERSION                              Version;
    R8153_USB_SPEED                          UsbSpeed;
    ULONG                                    Coalesce;
    USHORT                                   OcpBase;
    BOOLEAN                                  HwInitialized;

    UCHAR                                    PermMac[ETH_ADDR_LEN];
    UCHAR                                    CurrMac[ETH_ADDR_LEN];

    NDIS_SPIN_LOCK                           FilterLock;
    ULONG                                    PacketFilter;
    UCHAR                                    MulticastList[R8153_MAX_MULTICAST][ETH_ADDR_LEN];
    ULONG                                    MulticastCount;

    ULONG                                    LinkSpeedBps;
    BOOLEAN                                  LinkUp;
    BOOLEAN                                  FullDuplex;
    volatile BOOLEAN                         Running;
    volatile BOOLEAN                         TxRunning;
    volatile BOOLEAN                         InitComplete;
    volatile BOOLEAN                         DeviceGone;
    ULONG                                    CtrlTimeouts;
    ULONG                                    CurrentLookahead;
    LONG                                     PendingIrps;
    KEVENT                                   DrainEvent;

    /* Serialized passive-level worker (ExQueueWorkItem) + periodic timer */
    WORK_QUEUE_ITEM                          WorkItem;
    volatile LONG                            WorkPendingFlags;
    volatile LONG                            WorkScheduled;
    KEVENT                                   WorkDoneEvent;
    NDIS_MINIPORT_TIMER                      LinkTimer;
    BOOLEAN                                  TimerActive;
    volatile LONG                            TimerInFlight;
    volatile BOOLEAN                         RxSubmitting;
    volatile BOOLEAN                         IntrSubmitting;

    NDIS_SPIN_LOCK                           TxLock;
    R8153_TX_CTX                             TxSlots[R8153_TX_SLOTS];
    PNDIS_PACKET                             TxQHead;
    PNDIS_PACKET                             TxQTail;

    NDIS_SPIN_LOCK                           RxLock;
    PIRP                                     RxIrp;
    LONG                                     RxIrpRef;
    ULONG                                    RxConsecErrors;
    struct _URB_BULK_OR_INTERRUPT_TRANSFER   RxUrb;
    UCHAR                                    RxBuf[R8153_RX_BUF_SIZE];

    PIRP                                     IntrIrp;
    LONG                                     IntrIrpRef;
    ULONG                                    IntrConsecErrors;
    struct _URB_BULK_OR_INTERRUPT_TRANSFER   IntrUrb;
    UCHAR                                    IntrBuf[INTBUFSIZE];

    ULONG                                    TxOk;
    ULONG                                    TxErr;
    ULONG                                    RxOk;
    ULONG                                    RxErr;
} R8153_ADAPTER, *PR8153_ADAPTER;

static __inline BOOLEAN R8153IsB(PR8153_ADAPTER a) {
    return (a->Version == RTL_VER_08 || a->Version == RTL_VER_09 || a->Version == RTL_VER_14)
           ? TRUE : FALSE;
}

/* =========================================================================
 * Synchronous URB & OCP Register Access Helpers (PASSIVE_LEVEL ONLY)
 * ========================================================================= */
static NTSTATUS NTAPI R8153SyncCompletion(PDEVICE_OBJECT DevObj, PIRP Irp, PVOID Context) {
    UNREFERENCED_PARAMETER(DevObj);
    UNREFERENCED_PARAMETER(Irp);
    KeSetEvent((PKEVENT)Context, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS R8153SubmitUrbSync(PR8153_ADAPTER a, PURB urb) {
    KEVENT event;
    PIRP irp;
    PIO_STACK_LOCATION sp;
    NTSTATUS status;

    if (!a || !a->NextDevice || a->DeviceGone) {
        return STATUS_DEVICE_NOT_CONNECTED;
    }

    KeInitializeEvent(&event, NotificationEvent, FALSE);
    irp = IoAllocateIrp(a->NextDevice->StackSize, FALSE);
    if (!irp) return STATUS_INSUFFICIENT_RESOURCES;

    sp = IoGetNextIrpStackLocation(irp);
    sp->MajorFunction = IRP_MJ_INTERNAL_DEVICE_CONTROL;
    sp->Parameters.DeviceIoControl.IoControlCode = IOCTL_INTERNAL_USB_SUBMIT_URB;
    sp->Parameters.Others.Argument1 = urb;
    IoSetCompletionRoutine(irp, R8153SyncCompletion, &event, TRUE, TRUE, TRUE);

    status = IoCallDriver(a->NextDevice, irp);
    if (status == STATUS_PENDING) {
        LARGE_INTEGER due;
        due.QuadPart = -((LONGLONG)R8153_URB_TIMEOUT_MS * 10000LL);
        if (KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, &due) == STATUS_TIMEOUT) {
            IoCancelIrp(irp);
            KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
            status = STATUS_IO_TIMEOUT;
        } else {
            status = irp->IoStatus.Status;
        }
    }
    IoFreeIrp(irp);
    return status;
}

static NTSTATUS R8153VendorXfer(PR8153_ADAPTER a, BOOLEAN in, USHORT value, USHORT index, PVOID data, ULONG len) {
    struct _URB_CONTROL_VENDOR_OR_CLASS_REQUEST urb;
    NTSTATUS status;
    NdisZeroMemory(&urb, sizeof(urb));
    urb.Hdr.Length = sizeof(urb);
    urb.Hdr.Function = URB_FUNCTION_VENDOR_DEVICE;
    urb.TransferFlags = in ? (USBD_TRANSFER_DIRECTION_IN | USBD_SHORT_TRANSFER_OK)
                           : USBD_TRANSFER_DIRECTION_OUT;
    urb.TransferBufferLength = len;
    urb.TransferBuffer = data;
    urb.Request = in ? RTL8152_REQ_GET_REGS : RTL8152_REQ_SET_REGS;
    urb.Value = value;
    urb.Index = index;
    status = R8153SubmitUrbSync(a, (PURB)&urb);
    if (NT_SUCCESS(status)) {
        a->CtrlTimeouts = 0;
    } else if (status == STATUS_DEVICE_NOT_CONNECTED || status == STATUS_NO_SUCH_DEVICE ||
               urb.Hdr.Status == USBD_STATUS_DEVICE_GONE) {
        a->DeviceGone = TRUE;
    } else if (status == STATUS_IO_TIMEOUT) {
        if (++a->CtrlTimeouts >= 3u) {
            a->DeviceGone = TRUE;
        }
    }
    return status;
}

static NTSTATUS R8153ResetPipeSync(PR8153_ADAPTER a, USBD_PIPE_HANDLE pipe) {
    struct _URB_PIPE_REQUEST urb;
    if (!a || !pipe || a->DeviceGone) return STATUS_DEVICE_NOT_CONNECTED;
    NdisZeroMemory(&urb, sizeof(urb));
    urb.Hdr.Length = sizeof(urb);
    urb.Hdr.Function = URB_FUNCTION_RESET_PIPE;
    urb.PipeHandle = pipe;
    return R8153SubmitUrbSync(a, (PURB)&urb);
}

static NTSTATUS R8153AbortPipeSync(PR8153_ADAPTER a, USBD_PIPE_HANDLE pipe) {
    struct _URB_PIPE_REQUEST urb;
    if (!a || !pipe || a->DeviceGone) return STATUS_DEVICE_NOT_CONNECTED;
    NdisZeroMemory(&urb, sizeof(urb));
    urb.Hdr.Length = sizeof(urb);
    urb.Hdr.Function = URB_FUNCTION_ABORT_PIPE;
    urb.PipeHandle = pipe;
    return R8153SubmitUrbSync(a, (PURB)&urb);
}

static VOID R8153UnconfigureUsb(PR8153_ADAPTER a) {
    struct _URB_SELECT_CONFIGURATION urb;
    if (!a || !a->NextDevice || a->DeviceGone) return;
    NdisZeroMemory(&urb, sizeof(urb));
    urb.Hdr.Length = sizeof(urb);
    urb.Hdr.Function = URB_FUNCTION_SELECT_CONFIGURATION;
    urb.ConfigurationDescriptor = NULL;
    (VOID)R8153SubmitUrbSync(a, (PURB)&urb);
}

/* Linux generic_ocp_read: wValue = aligned addr, wIndex = MCU type (no byte enables) */
static ULONG OcpReadDword(PR8153_ADAPTER a, USHORT type, USHORT addr) {
    ULONG v = 0;
    R8153VendorXfer(a, TRUE, (USHORT)(addr & ~3u), type, &v, 4);
    return v;
}

static UCHAR OcpReadByte(PR8153_ADAPTER a, USHORT type, USHORT addr) {
    return (UCHAR)(OcpReadDword(a, type, addr) >> ((addr & 3u) * 8));
}

static USHORT OcpReadWord(PR8153_ADAPTER a, USHORT type, USHORT addr) {
    ULONG v = 0;
    ULONG shift = addr & 2u;
    R8153VendorXfer(a, TRUE, (USHORT)(addr & ~3u), (USHORT)(type | (BYTE_EN_WORD << shift)), &v, 4);
    return (USHORT)(v >> (shift * 8));
}

/* Linux generic_ocp_write / ocp_write_*: aligned wValue, wIndex = type | (byte_en << shift) */
static VOID OcpWriteBuf(PR8153_ADAPTER a, USHORT type, USHORT addr, USHORT byteEn, const VOID *buf, ULONG len) {
    UCHAR local[16];
    if (len > sizeof(local)) len = sizeof(local);
    NdisMoveMemory(local, buf, len);
    if (byteEn == BYTE_EN_SIX_BYTES && len == 8u) {
        R8153VendorXfer(a, FALSE, (USHORT)(addr & ~3u), (USHORT)(type | BYTE_EN_DWORD), local, 4);
        R8153VendorXfer(a, FALSE, (USHORT)((addr & ~3u) + 4u), (USHORT)(type | BYTE_EN_WORD), local + 4, 4);
        return;
    }
    R8153VendorXfer(a, FALSE, (USHORT)(addr & ~3u), (USHORT)(type | byteEn), local, len);
}

static VOID OcpWriteDword(PR8153_ADAPTER a, USHORT type, USHORT addr, ULONG v) {
    R8153VendorXfer(a, FALSE, (USHORT)(addr & ~3u), (USHORT)(type | BYTE_EN_DWORD), &v, 4);
}

static VOID OcpWriteWord(PR8153_ADAPTER a, USHORT type, USHORT addr, USHORT v) {
    ULONG shift = addr & 2u;
    ULONG tmp = (ULONG)v << (shift * 8);
    R8153VendorXfer(a, FALSE, (USHORT)(addr & ~3u), (USHORT)(type | (BYTE_EN_WORD << shift)), &tmp, 4);
}

static VOID OcpWriteByte(PR8153_ADAPTER a, USHORT type, USHORT addr, UCHAR v) {
    ULONG shift = addr & 3u;
    ULONG tmp = (ULONG)v << (shift * 8);
    R8153VendorXfer(a, FALSE, (USHORT)(addr & ~3u), (USHORT)(type | (BYTE_EN_BYTE << shift)), &tmp, 4);
}

/* Linux ocp_reg_read / ocp_reg_write / r8152_mdio_read / write / sram_read / write */
static USHORT OcpRegRead(PR8153_ADAPTER a, USHORT addr) {
    USHORT base = (USHORT)(addr & 0xF000u);
    USHORT idx;

    if (base != a->OcpBase) {
        OcpWriteWord(a, MCU_TYPE_PLA, PLA_OCP_GPHY_BASE, base);
        a->OcpBase = base;
    }
    idx = (USHORT)((addr & 0x0FFFu) | 0xB000u);
    return OcpReadWord(a, MCU_TYPE_PLA, idx);
}

static VOID OcpRegWrite(PR8153_ADAPTER a, USHORT addr, USHORT data) {
    USHORT base = (USHORT)(addr & 0xF000u);
    USHORT idx;

    if (base != a->OcpBase) {
        OcpWriteWord(a, MCU_TYPE_PLA, PLA_OCP_GPHY_BASE, base);
        a->OcpBase = base;
    }
    idx = (USHORT)((addr & 0x0FFFu) | 0xB000u);
    OcpWriteWord(a, MCU_TYPE_PLA, idx, data);
}

static USHORT R8152MdioRead(PR8153_ADAPTER a, ULONG reg) {
    return OcpRegRead(a, (USHORT)(OCP_BASE_MII + reg * 2u));
}

static VOID R8152MdioWrite(PR8153_ADAPTER a, ULONG reg, USHORT val) {
    OcpRegWrite(a, (USHORT)(OCP_BASE_MII + reg * 2u), val);
}

static USHORT SramRead(PR8153_ADAPTER a, USHORT addr) {
    OcpRegWrite(a, OCP_SRAM_ADDR, addr);
    return OcpRegRead(a, OCP_SRAM_DATA);
}

static VOID SramWrite(PR8153_ADAPTER a, USHORT addr, USHORT data) {
    OcpRegWrite(a, OCP_SRAM_ADDR, addr);
    OcpRegWrite(a, OCP_SRAM_DATA, data);
}

static ULONG R8152EfuseRead(PR8153_ADAPTER a, UCHAR addr) {
    ULONG d;
    OcpWriteWord(a, MCU_TYPE_PLA, PLA_EFUSE_CMD, (USHORT)(EFUSE_READ_CMD | addr));
    d = OcpReadWord(a, MCU_TYPE_PLA, PLA_EFUSE_CMD);
    d = (d & EFUSE_DATA_BIT16) << 9;
    d |= OcpReadWord(a, MCU_TYPE_PLA, PLA_EFUSE_DATA);
    return d;
}

/* =========================================================================
 * Ethernet CRC32 & Multicast Hash Filter (Linux ether_crc + _rtl8152_set_rx_mode)
 * ========================================================================= */
static ULONG r8153_bitrev32(ULONG x) {
    x = ((x & 0x55555555u) << 1) | ((x >> 1) & 0x55555555u);
    x = ((x & 0x33333333u) << 2) | ((x >> 2) & 0x33333333u);
    x = ((x & 0x0F0F0F0Fu) << 4) | ((x >> 4) & 0x0F0F0F0Fu);
    x = ((x & 0x00FF00FFu) << 8) | ((x >> 8) & 0x00FF00FFu);
    return (x << 16) | (x >> 16);
}

static ULONG r8153_swab32(ULONG x) {
    return ((x & 0x000000FFu) << 24) |
           ((x & 0x0000FF00u) << 8)  |
           ((x & 0x00FF0000u) >> 8)  |
           ((x & 0xFF000000u) >> 24);
}

static ULONG r8153_ether_crc(const UCHAR *data, ULONG len) {
    ULONG crc = 0xFFFFFFFFu;
    ULONG i, b;

    for (i = 0; i < len; i++) {
        crc ^= (ULONG)data[i];
        for (b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
        }
    }
    return r8153_bitrev32(crc);
}

/* =========================================================================
 * USB Configuration (Bulk IN, Bulk OUT, Interrupt IN + Speed Detection)
 * ========================================================================= */
static NTSTATUS R8153ConfigureUsb(PR8153_ADAPTER a) {
    struct _URB_CONTROL_DESCRIPTOR_REQUEST descUrb;
    USB_DEVICE_DESCRIPTOR devDesc;
    USB_CONFIGURATION_DESCRIPTOR cfgHdr;
    PUSB_CONFIGURATION_DESCRIPTOR fullCfg = NULL;
    PUSB_INTERFACE_DESCRIPTOR ifDesc = NULL;
    PURB selUrb;
    USBD_INTERFACE_LIST_ENTRY ifList[2];
    NTSTATUS status;
    ULONG i, numConfigs = 1, cfgIdx;

    NdisZeroMemory(&devDesc, sizeof(devDesc));
    NdisZeroMemory(&descUrb, sizeof(descUrb));
    descUrb.Hdr.Length = sizeof(descUrb);
    descUrb.Hdr.Function = URB_FUNCTION_GET_DESCRIPTOR_FROM_DEVICE;
    descUrb.TransferBufferLength = sizeof(devDesc);
    descUrb.TransferBuffer = &devDesc;
    descUrb.DescriptorType = USB_DEVICE_DESCRIPTOR_TYPE;
    if (NT_SUCCESS(R8153SubmitUrbSync(a, (PURB)&descUrb)) && devDesc.bNumConfigurations > 0) {
        numConfigs = devDesc.bNumConfigurations;
    }

    /* Scan configurations for the vendor-specific (class 0xFF) interface */
    for (cfgIdx = 0; cfgIdx < numConfigs; cfgIdx++) {
        PUSB_CONFIGURATION_DESCRIPTOR cand;
        PUSB_INTERFACE_DESCRIPTOR candIf;

        NdisZeroMemory(&descUrb, sizeof(descUrb));
        descUrb.Hdr.Length = sizeof(descUrb);
        descUrb.Hdr.Function = URB_FUNCTION_GET_DESCRIPTOR_FROM_DEVICE;
        descUrb.TransferBufferLength = sizeof(cfgHdr);
        descUrb.TransferBuffer = &cfgHdr;
        descUrb.DescriptorType = USB_CONFIGURATION_DESCRIPTOR_TYPE;
        descUrb.Index = (UCHAR)cfgIdx;
        status = R8153SubmitUrbSync(a, (PURB)&descUrb);
        if (!NT_SUCCESS(status) || cfgHdr.wTotalLength < sizeof(cfgHdr)) {
            continue;
        }

        cand = (PUSB_CONFIGURATION_DESCRIPTOR)ExAllocatePool(NonPagedPool, cfgHdr.wTotalLength);
        if (!cand) return STATUS_INSUFFICIENT_RESOURCES;

        descUrb.TransferBufferLength = cfgHdr.wTotalLength;
        descUrb.TransferBuffer = cand;
        status = R8153SubmitUrbSync(a, (PURB)&descUrb);
        if (!NT_SUCCESS(status)) {
            ExFreePool(cand);
            continue;
        }

        candIf = W98UsbdParseConfigurationDescriptorEx(cand, cand, -1, -1, 0xFF, -1, -1);
        if (candIf) {
            if (fullCfg) ExFreePool(fullCfg);
            fullCfg = cand;
            ifDesc = candIf;
            break;
        }
        if (!fullCfg) {
            fullCfg = cand;
            ifDesc = W98UsbdParseConfigurationDescriptorEx(cand, cand, -1, -1, -1, -1, -1);
        } else {
            ExFreePool(cand);
        }
    }

    if (!fullCfg || !ifDesc) {
        if (fullCfg) ExFreePool(fullCfg);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    NdisZeroMemory(ifList, sizeof(ifList));
    ifList[0].InterfaceDescriptor = ifDesc;

    selUrb = W98UsbdCreateConfigurationRequestEx(fullCfg, ifList);
    if (!selUrb) { ExFreePool(fullCfg); return STATUS_INSUFFICIENT_RESOURCES; }

    status = R8153SubmitUrbSync(a, selUrb);
    if (NT_SUCCESS(status) && ifList[0].Interface) {
        PUSBD_INTERFACE_INFORMATION iface = ifList[0].Interface;
        a->UsbSpeed = R8153_USB_HIGH;
        a->BulkOutMaxPacket = 512;
        for (i = 0; i < iface->NumberOfPipes; i++) {
            PUSBD_PIPE_INFORMATION p = &iface->Pipes[i];
            if (p->PipeType == UsbdPipeTypeBulk) {
                if (USB_ENDPOINT_DIRECTION_IN(p->EndpointAddress)) {
                    a->BulkInPipe = p->PipeHandle;
                    if (p->MaximumPacketSize >= 1024) a->UsbSpeed = R8153_USB_SUPER;
                    else if (p->MaximumPacketSize >= 512) a->UsbSpeed = R8153_USB_HIGH;
                    else a->UsbSpeed = R8153_USB_FULL;
                } else {
                    a->BulkOutPipe = p->PipeHandle;
                    if (p->MaximumPacketSize > 0) a->BulkOutMaxPacket = p->MaximumPacketSize;
                }
            } else if (p->PipeType == UsbdPipeTypeInterrupt) {
                if (USB_ENDPOINT_DIRECTION_IN(p->EndpointAddress)) {
                    a->IntrInPipe = p->PipeHandle;
                }
            }
        }
    }

    ExFreePool(selUrb);
    ExFreePool(fullCfg);
    if (a->BulkInPipe && a->BulkOutPipe) {
        return STATUS_SUCCESS;
    }
    if (NT_SUCCESS(status)) {
        R8153UnconfigureUsb(a);
    }
    return STATUS_DEVICE_CONFIGURATION_ERROR;
}

/* =========================================================================
 * Version Detection & RTL8153A / RTL8153B Hardware Sequences
 * Ported line-by-line from Linux v6.12 drivers/net/usb/r8152.c
 * ========================================================================= */

/* Linux __rtl_get_hw_ver() / rtl8152_get_version() */
static RTL_VERSION Rtl8152GetVersion(PR8153_ADAPTER a) {
    ULONG tmp = 0, ocpData = 0;
    ULONG i;

    for (i = 0; i < 3; i++) {
        if (NT_SUCCESS(R8153VendorXfer(a, TRUE, PLA_TCR0, MCU_TYPE_PLA, &tmp, 4))) {
            ocpData = (tmp >> 16) & VERSION_MASK;
            break;
        }
    }

    switch (ocpData) {
    case 0x5C00: return RTL_VER_03;
    case 0x5C10: return RTL_VER_04;
    case 0x5C20: return RTL_VER_05;
    case 0x5C30: return RTL_VER_06;
    case 0x6000: return RTL_VER_08;
    case 0x6010: return RTL_VER_09;
    case 0x6400: return RTL_VER_14;
    default:     return RTL_VER_06; /* Safe RTL8153A fallback */
    }
}

static VOID R8153U1U2En(PR8153_ADAPTER a, BOOLEAN enable) {
    UCHAR u1u2[8];
    ULONG i;
    for (i = 0; i < 8; i++) u1u2[i] = enable ? 0xFF : 0x00;
    OcpWriteBuf(a, MCU_TYPE_USB, USB_TOLERANCE, BYTE_EN_SIX_BYTES, u1u2, sizeof(u1u2));
}

static VOID R8153bU1U2En(PR8153_ADAPTER a, BOOLEAN enable) {
    USHORT d = OcpReadWord(a, MCU_TYPE_USB, USB_LPM_CONFIG);
    if (enable) d |= LPM_U1U2_EN;
    else d &= ~LPM_U1U2_EN;
    OcpWriteWord(a, MCU_TYPE_USB, USB_LPM_CONFIG, d);
}

static VOID R8153U2P3En(PR8153_ADAPTER a, BOOLEAN enable) {
    USHORT d = OcpReadWord(a, MCU_TYPE_USB, USB_U2P3_CTRL);
    if (enable) d |= U2P3_ENABLE;
    else d &= ~U2P3_ENABLE;
    OcpWriteWord(a, MCU_TYPE_USB, USB_U2P3_CTRL, d);
}

static VOID R8153MacClkSpeedDown(PR8153_ADAPTER a, BOOLEAN enable) {
    USHORT d = OcpReadWord(a, MCU_TYPE_PLA, PLA_MAC_PWR_CTRL2);
    if (enable) d |= MAC_CLK_SPDWN_EN;
    else d &= ~MAC_CLK_SPDWN_EN;
    OcpWriteWord(a, MCU_TYPE_PLA, PLA_MAC_PWR_CTRL2, d);
}

static VOID R8153PowerCutEn(PR8153_ADAPTER a, BOOLEAN enable) {
    USHORT d = OcpReadWord(a, MCU_TYPE_USB, USB_POWER_CUT);
    if (enable) d |= (PWR_EN | PHASE2_EN);
    else d &= ~(PWR_EN | PHASE2_EN);
    OcpWriteWord(a, MCU_TYPE_USB, USB_POWER_CUT, d);

    d = OcpReadWord(a, MCU_TYPE_USB, USB_MISC_0);
    d &= ~PCUT_STATUS;
    OcpWriteWord(a, MCU_TYPE_USB, USB_MISC_0, d);
}

static VOID R8153bPowerCutEn(PR8153_ADAPTER a, BOOLEAN enable) {
    USHORT d = OcpReadWord(a, MCU_TYPE_USB, USB_POWER_CUT);
    if (enable) d |= (PWR_EN | PHASE2_EN);
    else d &= ~PWR_EN;
    OcpWriteWord(a, MCU_TYPE_USB, USB_POWER_CUT, d);

    d = OcpReadWord(a, MCU_TYPE_USB, USB_MISC_0);
    d &= ~PCUT_STATUS;
    OcpWriteWord(a, MCU_TYPE_USB, USB_MISC_0, d);
}

static VOID R8153bUpsDisable(PR8153_ADAPTER a) {
    UCHAR d = OcpReadByte(a, MCU_TYPE_USB, USB_POWER_CUT);
    d &= (UCHAR)~(UPS_EN | USP_PREWAKE);
    OcpWriteByte(a, MCU_TYPE_USB, USB_POWER_CUT, d);

    d = OcpReadByte(a, MCU_TYPE_USB, USB_MISC_2);
    d &= (UCHAR)~UPS_FORCE_PWR_DOWN;
    OcpWriteByte(a, MCU_TYPE_USB, USB_MISC_2, d);

    if (OcpReadWord(a, MCU_TYPE_USB, USB_MISC_0) & PCUT_STATUS) {
        ULONG i;
        for (i = 0; i < 50 && !a->DeviceGone; i++) {
            if (OcpReadWord(a, MCU_TYPE_PLA, PLA_BOOT_CTRL) & AUTOLOAD_DONE) break;
            NdisMSleep(20000);
        }
    }
}

static VOID R8153QueueWakeDisable(PR8153_ADAPTER a) {
    UCHAR b = OcpReadByte(a, MCU_TYPE_PLA, PLA_INDICATE_FALG);
    b &= (UCHAR)~UPCOMING_RUNTIME_D3;
    OcpWriteByte(a, MCU_TYPE_PLA, PLA_INDICATE_FALG, b);

    b = OcpReadByte(a, MCU_TYPE_PLA, PLA_SUSPEND_FLAG);
    b &= (UCHAR)~LINK_CHG_EVENT;
    OcpWriteByte(a, MCU_TYPE_PLA, PLA_SUSPEND_FLAG, b);

    OcpWriteWord(a, MCU_TYPE_PLA, PLA_EXTRA_STATUS,
        (USHORT)(OcpReadWord(a, MCU_TYPE_PLA, PLA_EXTRA_STATUS) & ~LINK_CHANGE_FLAG));
}

static VOID R8153RuntimeSuspendDisable(PR8153_ADAPTER a) {
    OcpWriteByte(a, MCU_TYPE_PLA, PLA_CRWECR, CRWECR_CONFIG);
    OcpWriteWord(a, MCU_TYPE_PLA, PLA_CONFIG34,
        (USHORT)(OcpReadWord(a, MCU_TYPE_PLA, PLA_CONFIG34) & ~LINK_OFF_WAKE_EN));
    OcpWriteByte(a, MCU_TYPE_PLA, PLA_CRWECR, CRWECR_NORMAL);
}

static USHORT R8153PhyStatus(PR8153_ADAPTER a, USHORT desired) {
    USHORT data = 0;
    ULONG i;

    for (i = 0; i < 50 && !a->DeviceGone; i++) {
        data = (USHORT)(OcpRegRead(a, OCP_PHY_STATUS) & PHY_STAT_MASK);
        if (desired) {
            if (data == desired) break;
        } else if (data == PHY_STAT_LAN_ON || data == PHY_STAT_PWRDN || data == PHY_STAT_EXT_INIT) {
            break;
        }
        NdisMSleep(20000);
    }
    return data;
}

static VOID R8153AldpsEn(PR8153_ADAPTER a, BOOLEAN enable) {
    USHORT data = OcpRegRead(a, OCP_POWER_CFG);
    if (enable) {
        data |= EN_ALDPS;
        OcpRegWrite(a, OCP_POWER_CFG, data);
    } else {
        ULONG i;
        data &= ~EN_ALDPS;
        OcpRegWrite(a, OCP_POWER_CFG, data);
        for (i = 0; i < 20 && !a->DeviceGone; i++) {
            NdisMSleep(1000);
            if (OcpReadWord(a, MCU_TYPE_PLA, 0xE000) & 0x0100) break;
        }
    }
}

static VOID R8153EeeEnable(PR8153_ADAPTER a, BOOLEAN enable) {
    USHORT pla = OcpReadWord(a, MCU_TYPE_PLA, PLA_EEE_CR);
    USHORT cfg = OcpRegRead(a, OCP_EEE_CFG);

    if (enable) {
        pla |= (EEE_RX_EN | EEE_TX_EN);
        cfg |= EEE10_EN;
    } else {
        pla &= ~(EEE_RX_EN | EEE_TX_EN);
        cfg &= ~EEE10_EN;
    }
    OcpWriteWord(a, MCU_TYPE_PLA, PLA_EEE_CR, pla);
    OcpRegWrite(a, OCP_EEE_CFG, cfg);
    OcpRegWrite(a, OCP_EEE_ADV, enable ? 0x0006u : 0x0000u);
}

static BOOLEAN RtlPhyPatchRequest(PR8153_ADAPTER a, BOOLEAN request) {
    USHORT data = OcpRegRead(a, OCP_PHY_PATCH_CMD);
    USHORT check = request ? 0u : PATCH_READY;
    ULONG i;

    if (request) data |= PATCH_REQUEST;
    else data &= ~PATCH_REQUEST;
    OcpRegWrite(a, OCP_PHY_PATCH_CMD, data);

    for (i = 0; i < 500 && !a->DeviceGone; i++) {
        USHORT st;
        NdisMSleep(1000);
        st = OcpRegRead(a, OCP_PHY_PATCH_STAT);
        if ((st & PATCH_READY) ^ check) break;
    }
    if (request && !(OcpRegRead(a, OCP_PHY_PATCH_STAT) & PATCH_READY)) {
        OcpRegWrite(a, OCP_PHY_PATCH_CMD, (USHORT)(OcpRegRead(a, OCP_PHY_PATCH_CMD) & ~PATCH_REQUEST));
        return FALSE;
    }
    return TRUE;
}

static VOID R8152bEnableFc(PR8153_ADAPTER a) {
    USHORT anar = R8152MdioRead(a, MII_ADVERTISE);
    anar |= (ADVERTISE_PAUSE_CAP | ADVERTISE_PAUSE_ASYM);
    R8152MdioWrite(a, MII_ADVERTISE, anar);
}

static VOID R8153TeredoOff(PR8153_ADAPTER a) {
    if (R8153IsB(a)) {
        OcpWriteByte(a, MCU_TYPE_PLA, PLA_TEREDO_CFG, 0xFF);
    } else {
        USHORT d = OcpReadWord(a, MCU_TYPE_PLA, PLA_TEREDO_CFG);
        d &= ~(TEREDO_SEL | TEREDO_RS_EVENT_MASK | OOB_TEREDO_EN);
        OcpWriteWord(a, MCU_TYPE_PLA, PLA_TEREDO_CFG, d);
    }
    OcpWriteWord(a, MCU_TYPE_PLA, PLA_WDT6_CTRL, WDT6_SET_MODE);
    OcpWriteWord(a, MCU_TYPE_PLA, PLA_REALWOW_TIMER, 0);
    OcpWriteDword(a, MCU_TYPE_PLA, PLA_TEREDO_TIMER, 0);
}

static VOID RtlResetBmu(PR8153_ADAPTER a) {
    UCHAR d = OcpReadByte(a, MCU_TYPE_USB, USB_BMU_RESET);
    d &= (UCHAR)~(BMU_RESET_EP_IN | BMU_RESET_EP_OUT);
    OcpWriteByte(a, MCU_TYPE_USB, USB_BMU_RESET, d);
    d |= (BMU_RESET_EP_IN | BMU_RESET_EP_OUT);
    OcpWriteByte(a, MCU_TYPE_USB, USB_BMU_RESET, d);
}

static VOID WaitOobLinkListReady(PR8153_ADAPTER a) {
    ULONG i;
    for (i = 0; i < 100 && !a->DeviceGone; i++) {
        if (OcpReadByte(a, MCU_TYPE_PLA, PLA_OOB_CTRL) & LINK_LIST_READY) break;
        NdisMSleep(1000);
    }
}

static VOID Rtl8152NicReset(PR8153_ADAPTER a) {
    ULONG i;
    OcpWriteByte(a, MCU_TYPE_PLA, PLA_CR, CR_RST);
    for (i = 0; i < 1000 && !a->DeviceGone; i++) {
        if (!(OcpReadByte(a, MCU_TYPE_PLA, PLA_CR) & CR_RST)) break;
        NdisMSleep(100);
    }
}

static VOID RxdyGatedEn(PR8153_ADAPTER a, BOOLEAN enable) {
    USHORT d = OcpReadWord(a, MCU_TYPE_PLA, PLA_MISC_1);
    if (enable) d |= RXDY_GATED_EN;
    else d &= ~RXDY_GATED_EN;
    OcpWriteWord(a, MCU_TYPE_PLA, PLA_MISC_1, d);
}

static VOID R8152bResetPacketFilter(PR8153_ADAPTER a) {
    USHORT d = OcpReadWord(a, MCU_TYPE_PLA, PLA_FMC);
    d &= ~FMC_FCR_MCU_EN;
    OcpWriteWord(a, MCU_TYPE_PLA, PLA_FMC, d);
    d |= FMC_FCR_MCU_EN;
    OcpWriteWord(a, MCU_TYPE_PLA, PLA_FMC, d);
}

static VOID RtlTallyReset(PR8153_ADAPTER a) {
    USHORT d = OcpReadWord(a, MCU_TYPE_PLA, PLA_RSTTALLY);
    d |= TALLY_RESET;
    OcpWriteWord(a, MCU_TYPE_PLA, PLA_RSTTALLY, d);
}

/* Linux r8153_init() (RTL8153A: RTL_VER_03..06) */
static VOID R8153InitA(PR8153_ADAPTER a) {
    ULONG i;
    USHORT data;
    UCHAR b;

    R8153U1U2En(a, FALSE);

    for (i = 0; i < 50 && !a->DeviceGone; i++) {
        if (OcpReadWord(a, MCU_TYPE_PLA, PLA_BOOT_CTRL) & AUTOLOAD_DONE) break;
        NdisMSleep(20000);
    }

    (VOID)R8153PhyStatus(a, 0);

    if (a->Version == RTL_VER_03 || a->Version == RTL_VER_04 || a->Version == RTL_VER_05) {
        OcpRegWrite(a, OCP_ADC_CFG, CKADSEL_L | ADC_EN | EN_EMI_L);
    }

    data = R8152MdioRead(a, MII_BMCR);
    if (data & BMCR_PDOWN) {
        data &= ~BMCR_PDOWN;
        R8152MdioWrite(a, MII_BMCR, data);
    }

    (VOID)R8153PhyStatus(a, PHY_STAT_LAN_ON);

    R8153U2P3En(a, FALSE);

    if (a->Version == RTL_VER_04) {
        data = OcpReadWord(a, MCU_TYPE_USB, USB_SSPHYLINK2);
        data &= ~PWD_DN_SCALE_MASK;
        data |= PWD_DN_SCALE(96);
        OcpWriteWord(a, MCU_TYPE_USB, USB_SSPHYLINK2, data);

        b = OcpReadByte(a, MCU_TYPE_USB, USB_USB2PHY);
        b |= (USB2PHY_L1 | USB2PHY_SUSPEND);
        OcpWriteByte(a, MCU_TYPE_USB, USB_USB2PHY, b);
    } else if (a->Version == RTL_VER_05) {
        b = OcpReadByte(a, MCU_TYPE_PLA, PLA_DMY_REG0);
        b &= (UCHAR)~ECM_ALDPS;
        OcpWriteByte(a, MCU_TYPE_PLA, PLA_DMY_REG0, b);

        b = OcpReadByte(a, MCU_TYPE_USB, USB_CSR_DUMMY1);
        if (OcpReadWord(a, MCU_TYPE_USB, USB_BURST_SIZE) == 0) b &= (UCHAR)~DYNAMIC_BURST;
        else b |= DYNAMIC_BURST;
        OcpWriteByte(a, MCU_TYPE_USB, USB_CSR_DUMMY1, b);
    } else if (a->Version == RTL_VER_06) {
        b = OcpReadByte(a, MCU_TYPE_USB, USB_CSR_DUMMY1);
        if (OcpReadWord(a, MCU_TYPE_USB, USB_BURST_SIZE) == 0) b &= (UCHAR)~DYNAMIC_BURST;
        else b |= DYNAMIC_BURST;
        OcpWriteByte(a, MCU_TYPE_USB, USB_CSR_DUMMY1, b);

        R8153QueueWakeDisable(a);

        data = OcpReadWord(a, MCU_TYPE_PLA, PLA_EXTRA_STATUS);
        if (OcpReadWord(a, MCU_TYPE_PLA, PLA_PHYSTATUS) & PHY_LINK_STATUS) data |= CUR_LINK_OK;
        else data &= ~CUR_LINK_OK;
        data |= POLL_LINK_CHG;
        OcpWriteWord(a, MCU_TYPE_PLA, PLA_EXTRA_STATUS, data);
    }

    b = OcpReadByte(a, MCU_TYPE_USB, USB_CSR_DUMMY2);
    b |= EP4_FULL_FC;
    OcpWriteByte(a, MCU_TYPE_USB, USB_CSR_DUMMY2, b);

    data = OcpReadWord(a, MCU_TYPE_USB, USB_WDT11_CTRL);
    data &= ~TIMER11_EN;
    OcpWriteWord(a, MCU_TYPE_USB, USB_WDT11_CTRL, data);

    data = OcpReadWord(a, MCU_TYPE_PLA, PLA_LED_FEATURE);
    data &= ~LED_MODE_MASK;
    OcpWriteWord(a, MCU_TYPE_PLA, PLA_LED_FEATURE, data);

    b = FIFO_EMPTY_1FB | ROK_EXIT_LPM;
    if (a->Version == RTL_VER_04 && a->UsbSpeed < R8153_USB_SUPER) b |= LPM_TIMER_500MS;
    else b |= LPM_TIMER_500US;
    OcpWriteByte(a, MCU_TYPE_USB, USB_LPM_CTRL, b);

    data = OcpReadWord(a, MCU_TYPE_USB, USB_AFE_CTRL2);
    data &= ~SEN_VAL_MASK;
    data |= (SEN_VAL_NORMAL | SEL_RXIDLE);
    OcpWriteWord(a, MCU_TYPE_USB, USB_AFE_CTRL2, data);

    OcpWriteWord(a, MCU_TYPE_USB, USB_CONNECT_TIMER, 0x0001);

    R8153PowerCutEn(a, FALSE);
    R8153RuntimeSuspendDisable(a);
    R8153MacClkSpeedDown(a, FALSE);
    R8153U1U2En(a, TRUE);

    b = OcpReadByte(a, MCU_TYPE_PLA, PLA_CONFIG6);
    b |= LANWAKE_CLR_EN;
    OcpWriteByte(a, MCU_TYPE_PLA, PLA_CONFIG6, b);

    b = OcpReadByte(a, MCU_TYPE_PLA, PLA_LWAKE_CTRL_REG);
    b &= (UCHAR)~LANWAKE_PIN;
    OcpWriteByte(a, MCU_TYPE_PLA, PLA_LWAKE_CTRL_REG, b);

    /* Enable RX aggregation */
    data = OcpReadWord(a, MCU_TYPE_USB, USB_USB_CTRL);
    data &= ~(RX_AGG_DISABLE | RX_ZERO_EN);
    OcpWriteWord(a, MCU_TYPE_USB, USB_USB_CTRL, data);

    RtlTallyReset(a);

    if (a->UsbSpeed == R8153_USB_SUPER) a->Coalesce = COALESCE_SUPER;
    else if (a->UsbSpeed == R8153_USB_HIGH) a->Coalesce = COALESCE_HIGH;
    else a->Coalesce = COALESCE_SLOW;
}

/* Linux r8153b_init() (RTL8153B/C: RTL_VER_08 / 09 / 14) */
static VOID R8153bInit(PR8153_ADAPTER a) {
    ULONG i;
    USHORT data;

    R8153bU1U2En(a, FALSE);

    for (i = 0; i < 50 && !a->DeviceGone; i++) {
        if (OcpReadWord(a, MCU_TYPE_PLA, PLA_BOOT_CTRL) & AUTOLOAD_DONE) break;
        NdisMSleep(20000);
    }

    (VOID)R8153PhyStatus(a, 0);

    data = R8152MdioRead(a, MII_BMCR);
    if (data & BMCR_PDOWN) {
        data &= ~BMCR_PDOWN;
        R8152MdioWrite(a, MII_BMCR, data);
    }

    (VOID)R8153PhyStatus(a, PHY_STAT_LAN_ON);

    R8153U2P3En(a, FALSE);

    /* MSC timer = 0xfff * 8ms = 32760 ms */
    OcpWriteWord(a, MCU_TYPE_USB, USB_MSC_TIMER, 0x0FFF);

    R8153bPowerCutEn(a, FALSE);
    R8153bUpsDisable(a);
    R8153QueueWakeDisable(a);
    R8153RuntimeSuspendDisable(a);

    data = OcpReadWord(a, MCU_TYPE_PLA, PLA_EXTRA_STATUS);
    if (OcpReadWord(a, MCU_TYPE_PLA, PLA_PHYSTATUS) & PHY_LINK_STATUS) data |= CUR_LINK_OK;
    else data &= ~CUR_LINK_OK;
    data |= POLL_LINK_CHG;
    OcpWriteWord(a, MCU_TYPE_PLA, PLA_EXTRA_STATUS, data);

    if (a->UsbSpeed == R8153_USB_SUPER) {
        R8153bU1U2En(a, TRUE);
    }

    R8153MacClkSpeedDown(a, TRUE);

    data = OcpReadWord(a, MCU_TYPE_PLA, PLA_MAC_PWR_CTRL3);
    data &= ~PLA_MCU_SPDWN_EN;
    OcpWriteWord(a, MCU_TYPE_PLA, PLA_MAC_PWR_CTRL3, data);

    if (a->Version == RTL_VER_09) {
        if (OcpReadByte(a, MCU_TYPE_PLA, 0xDC00) & BIT(5)) {
            data = OcpReadWord(a, MCU_TYPE_PLA, PLA_PHY_PWR);
            data |= TEST_IO_OFF;
            OcpWriteWord(a, MCU_TYPE_PLA, PLA_PHY_PWR, data);
        }
    }

    /* Enable RX aggregation */
    data = OcpReadWord(a, MCU_TYPE_USB, USB_USB_CTRL);
    data &= ~(RX_AGG_DISABLE | RX_ZERO_EN);
    OcpWriteWord(a, MCU_TYPE_USB, USB_USB_CTRL, data);

    RtlTallyReset(a);
    a->Coalesce = COALESCE_8153B;
}

/*
 * Linux r8153_hw_phy_cfg() (firmware-independent parts).
 * External firmware (rtl_nic/rtl8153a-4.fw) is optional in Linux; the built-in
 * ROM microcode handles standard 10/100/1000 operation.
 */
static VOID R8153HwPhyCfgA(PR8153_ADAPTER a) {
    USHORT data;

    R8153AldpsEn(a, FALSE);
    R8153EeeEnable(a, FALSE);

    if (a->Version == RTL_VER_03) {
        data = OcpRegRead(a, OCP_EEE_CFG);
        data &= ~CTAP_SHORT_EN;
        OcpRegWrite(a, OCP_EEE_CFG, data);
    }

    data = OcpRegRead(a, OCP_POWER_CFG);
    data |= EEE_CLKDIV_EN;
    OcpRegWrite(a, OCP_POWER_CFG, data);

    data = OcpRegRead(a, OCP_DOWN_SPEED);
    data |= EN_10M_BGOFF;
    OcpRegWrite(a, OCP_DOWN_SPEED, data);

    data = OcpRegRead(a, OCP_POWER_CFG);
    data |= EN_10M_PLLOFF;
    OcpRegWrite(a, OCP_POWER_CFG, data);

    SramWrite(a, SRAM_IMPEDANCE, 0x0B13);

    data = OcpReadWord(a, MCU_TYPE_PLA, PLA_PHY_PWR);
    data |= PFM_PWM_SWITCH;
    OcpWriteWord(a, MCU_TYPE_PLA, PLA_PHY_PWR, data);

    SramWrite(a, SRAM_LPF_CFG, 0xF70F);
    SramWrite(a, SRAM_10M_AMP1, 0x00AF);
    SramWrite(a, SRAM_10M_AMP2, 0x0208);

    R8153AldpsEn(a, TRUE);
    R8152bEnableFc(a);

    if (a->Version == RTL_VER_05 || a->Version == RTL_VER_06) {
        R8153U2P3En(a, TRUE);
    }
}

/*
 * Linux r8153b_hw_phy_cfg() (firmware-independent parts).
 * External firmware (rtl_nic/rtl8153b-2.fw) is optional in Linux.
 */
static VOID R8153bHwPhyCfg(PR8153_ADAPTER a) {
    ULONG ocpData;
    USHORT data;

    data = OcpReadWord(a, MCU_TYPE_USB, USB_MISC_0);
    if (data & PCUT_STATUS) {
        data &= ~PCUT_STATUS;
        OcpWriteWord(a, MCU_TYPE_USB, USB_MISC_0, data);
    }

    R8153AldpsEn(a, FALSE);
    R8153EeeEnable(a, FALSE);

    /* U1/U2/L1 idle timer = 500 us */
    OcpWriteWord(a, MCU_TYPE_USB, USB_U1U2_TIMER, 500);

    data = R8153PhyStatus(a, 0);
    if (data == PHY_STAT_PWRDN || data == PHY_STAT_EXT_INIT) {
        data = R8152MdioRead(a, MII_BMCR);
        data &= ~BMCR_PDOWN;
        R8152MdioWrite(a, MII_BMCR, data);
    }

    /* Green Ethernet */
    SramWrite(a, 0x8045, 0x0000);
    SramWrite(a, 0x804D, 0x1222);
    SramWrite(a, 0x805D, 0x0022);
    data = SramRead(a, SRAM_GREEN_CFG);
    data |= (GREEN_ETH_EN | R_TUNE_EN);
    SramWrite(a, SRAM_GREEN_CFG, data);

    data = OcpRegRead(a, OCP_NCTL_CFG);
    data |= PGA_RETURN_EN;
    OcpRegWrite(a, OCP_NCTL_CFG, data);

    /* ADC Bias Calibration from eFuse 0x7d */
    ocpData = R8152EfuseRead(a, 0x7D);
    data = (USHORT)(((ocpData & 0x1FFF0u) >> 1) | (ocpData & 0x0007u));
    if (data != 0xFFFFu) {
        OcpRegWrite(a, OCP_ADC_IOFFSET, data);
    }

    /* UPS tx-link-pulse timing adjustment */
    ocpData = OcpRegRead(a, 0xC426) & 0x3FFFu;
    if (ocpData) {
        USHORT swrCnt = (USHORT)((16000000u / ocpData) & SAW_CNT_1MS_MASK);
        data = OcpReadWord(a, MCU_TYPE_USB, USB_UPS_CFG);
        data = (USHORT)((data & ~SAW_CNT_1MS_MASK) | swrCnt);
        OcpWriteWord(a, MCU_TYPE_USB, USB_UPS_CFG, data);
    }

    data = OcpReadWord(a, MCU_TYPE_PLA, PLA_PHY_PWR);
    data |= PFM_PWM_SWITCH;
    OcpWriteWord(a, MCU_TYPE_PLA, PLA_PHY_PWR, data);

    /* Advance EEE clock configuration */
    if (RtlPhyPatchRequest(a, TRUE)) {
        data = OcpRegRead(a, OCP_POWER_CFG);
        data |= EEE_CLKDIV_EN;
        OcpRegWrite(a, OCP_POWER_CFG, data);

        data = OcpRegRead(a, OCP_DOWN_SPEED);
        data |= (EN_EEE_CMODE | EN_EEE_1000 | EN_10M_CLKDIV);
        OcpRegWrite(a, OCP_DOWN_SPEED, data);

        OcpRegWrite(a, OCP_SYSCLK_CFG, 0);
        OcpRegWrite(a, OCP_SYSCLK_CFG, CLK_DIV_EXPO(5));

        RtlPhyPatchRequest(a, FALSE);
    }

    R8153AldpsEn(a, TRUE);
    R8152bEnableFc(a);
}

/* Linux rtl8152_set_speed() for autonegotiation (10/100/1000 FD/HD) */
static VOID R8153StartAutoneg(PR8153_ADAPTER a) {
    USHORT orig, val;
    ULONG i;

    /* Reset PHY first and wait for reset completion before writing advertisement & ANRESTART */
    R8152MdioWrite(a, MII_BMCR, BMCR_RESET);
    for (i = 0; i < 50 && !a->DeviceGone; i++) {
        NdisMSleep(10000);
        if (!(R8152MdioRead(a, MII_BMCR) & BMCR_RESET)) break;
    }

    orig = R8152MdioRead(a, MII_ADVERTISE);
    val = (USHORT)((orig & ~(ADVERTISE_10HALF | ADVERTISE_10FULL |
                             ADVERTISE_100HALF | ADVERTISE_100FULL)) |
                   ADVERTISE_10HALF | ADVERTISE_10FULL |
                   ADVERTISE_100HALF | ADVERTISE_100FULL |
                   ADVERTISE_PAUSE_CAP | ADVERTISE_PAUSE_ASYM);
    if (orig != val) {
        R8152MdioWrite(a, MII_ADVERTISE, val);
    }

    orig = R8152MdioRead(a, MII_CTRL1000);
    val = (USHORT)((orig & ~(ADVERTISE_1000FULL | ADVERTISE_1000HALF)) | ADVERTISE_1000FULL);
    if (orig != val) {
        R8152MdioWrite(a, MII_CTRL1000, val);
    }

    R8152MdioWrite(a, MII_BMCR, BMCR_ANENABLE | BMCR_ANRESTART);
}

/* Linux r8153_first_init() */
static VOID R8153FirstInit(PR8153_ADAPTER a) {
    ULONG d;
    USHORT w;
    UCHAR b;

    RxdyGatedEn(a, TRUE);
    R8153TeredoOff(a);

    d = OcpReadDword(a, MCU_TYPE_PLA, PLA_RCR);
    d &= ~RCR_ACPT_ALL;
    OcpWriteDword(a, MCU_TYPE_PLA, PLA_RCR, d);

    Rtl8152NicReset(a);
    RtlResetBmu(a);

    b = OcpReadByte(a, MCU_TYPE_PLA, PLA_OOB_CTRL);
    b &= (UCHAR)~NOW_IS_OOB;
    OcpWriteByte(a, MCU_TYPE_PLA, PLA_OOB_CTRL, b);

    w = OcpReadWord(a, MCU_TYPE_PLA, PLA_SFF_STS_7);
    w &= ~MCU_BORW_EN;
    OcpWriteWord(a, MCU_TYPE_PLA, PLA_SFF_STS_7, w);

    WaitOobLinkListReady(a);

    w = OcpReadWord(a, MCU_TYPE_PLA, PLA_SFF_STS_7);
    w |= RE_INIT_LL;
    OcpWriteWord(a, MCU_TYPE_PLA, PLA_SFF_STS_7, w);

    WaitOobLinkListReady(a);

    /* Disable HW RX VLAN stripping */
    w = OcpReadWord(a, MCU_TYPE_PLA, PLA_CPCR);
    w &= ~CPCR_RX_VLAN;
    OcpWriteWord(a, MCU_TYPE_PLA, PLA_CPCR, w);

    /* rtl8153_change_mtu */
    OcpWriteWord(a, MCU_TYPE_PLA, PLA_RMS, (USHORT)MTU_TO_SIZE(MTU_DEFAULT));
    OcpWriteByte(a, MCU_TYPE_PLA, PLA_MTPS, MTPS_JUMBO);

    w = OcpReadWord(a, MCU_TYPE_PLA, PLA_TCR0);
    w |= TCR0_AUTO_FIFO;
    OcpWriteWord(a, MCU_TYPE_PLA, PLA_TCR0, w);

    Rtl8152NicReset(a);

    /* RX/TX share FIFO thresholds */
    OcpWriteDword(a, MCU_TYPE_PLA, PLA_RXFIFO_CTRL0, RXFIFO_THR1_NORMAL);
    OcpWriteWord(a, MCU_TYPE_PLA, PLA_RXFIFO_CTRL1, RXFIFO_THR2_NORMAL);
    OcpWriteWord(a, MCU_TYPE_PLA, PLA_RXFIFO_CTRL2, RXFIFO_THR3_NORMAL);
    OcpWriteDword(a, MCU_TYPE_PLA, PLA_TXFIFO_CTRL, TXFIFO_THR_NORMAL2);
}

/* Linux rtl8153_up() / rtl8153b_up() */
static VOID R8153Up(PR8153_ADAPTER a) {
    if (R8153IsB(a)) {
        USHORT w;
        R8153bU1U2En(a, FALSE);
        R8153U2P3En(a, FALSE);
        R8153AldpsEn(a, FALSE);

        R8153FirstInit(a);
        OcpWriteDword(a, MCU_TYPE_USB, USB_RX_BUF_TH, RX_THR_B);

        w = OcpReadWord(a, MCU_TYPE_PLA, PLA_MAC_PWR_CTRL3);
        w &= ~PLA_MCU_SPDWN_EN;
        OcpWriteWord(a, MCU_TYPE_PLA, PLA_MAC_PWR_CTRL3, w);

        R8153AldpsEn(a, TRUE);
        if (a->UsbSpeed == R8153_USB_SUPER) {
            R8153bU1U2En(a, TRUE);
        }
    } else {
        UCHAR b;
        USHORT w;
        R8153U1U2En(a, FALSE);
        R8153U2P3En(a, FALSE);
        R8153AldpsEn(a, FALSE);

        R8153FirstInit(a);
        OcpWriteDword(a, MCU_TYPE_USB, USB_RX_BUF_TH,
            (a->UsbSpeed == R8153_USB_SUPER) ? RX_THR_SUPPER :
            (a->UsbSpeed == R8153_USB_HIGH)  ? RX_THR_HIGH : RX_THR_SLOW);

        b = OcpReadByte(a, MCU_TYPE_PLA, PLA_CONFIG6);
        b |= LANWAKE_CLR_EN;
        OcpWriteByte(a, MCU_TYPE_PLA, PLA_CONFIG6, b);

        b = OcpReadByte(a, MCU_TYPE_PLA, PLA_LWAKE_CTRL_REG);
        b &= (UCHAR)~LANWAKE_PIN;
        OcpWriteByte(a, MCU_TYPE_PLA, PLA_LWAKE_CTRL_REG, b);

        w = OcpReadWord(a, MCU_TYPE_USB, USB_SSPHYLINK1);
        w &= ~DELAY_PHY_PWR_CHG;
        OcpWriteWord(a, MCU_TYPE_USB, USB_SSPHYLINK1, w);

        R8153AldpsEn(a, TRUE);
        if (a->Version == RTL_VER_05 || a->Version == RTL_VER_06) {
            R8153U2P3En(a, TRUE);
        }
        R8153U1U2En(a, TRUE);
    }
}

/* Linux r8153_set_rx_early_timeout / r8153_set_rx_early_size / rtl_set_ifg / rtl8153_enable */
static VOID R8153EnableHardware(PR8153_ADAPTER a, USHORT speed) {
    ULONG earlySize = R8153_RX_BUF_SIZE - (MTU_TO_SIZE(MTU_DEFAULT) + sizeof(RTL8153_RX_DESC) + RX_ALIGN);
    USHORT w;
    UCHAR b;

    /* rtl_set_eee_plus */
    w = OcpReadWord(a, MCU_TYPE_PLA, PLA_EEEP_CR);
    if (speed & PHY_10BPS) w |= EEEP_CR_EEEP_TX;
    else w &= ~EEEP_CR_EEEP_TX;
    OcpWriteWord(a, MCU_TYPE_PLA, PLA_EEEP_CR, w);

    /* r8153_set_rx_early_timeout & r8153_set_rx_early_size */
    if (R8153IsB(a)) {
        OcpWriteWord(a, MCU_TYPE_USB, USB_RX_EARLY_TIMEOUT, (USHORT)(128u / 8u));
        OcpWriteWord(a, MCU_TYPE_USB, USB_RX_EXTRA_AGGR_TMR, (USHORT)(a->Coalesce / 8u));
        OcpWriteWord(a, MCU_TYPE_USB, USB_RX_EARLY_SIZE, (USHORT)(earlySize / 8u));
    } else {
        OcpWriteWord(a, MCU_TYPE_USB, USB_RX_EARLY_TIMEOUT, (USHORT)(a->Coalesce / 8u));
        OcpWriteWord(a, MCU_TYPE_USB, USB_RX_EARLY_SIZE, (USHORT)(earlySize / 4u));
    }

    /* rtl_set_ifg */
    w = OcpReadWord(a, MCU_TYPE_PLA, PLA_TCR1);
    w &= ~IFG_MASK;
    if ((speed & (PHY_10BPS | PHY_100BPS)) && !(speed & PHY_FULL_DUP)) {
        w |= IFG_144NS;
        OcpWriteWord(a, MCU_TYPE_PLA, PLA_TCR1, w);
        w = OcpReadWord(a, MCU_TYPE_PLA, PLA_MAC_PWR_CTRL4);
        w &= ~TX10MIDLE_EN;
        OcpWriteWord(a, MCU_TYPE_PLA, PLA_MAC_PWR_CTRL4, w);
    } else {
        w |= IFG_96NS;
        OcpWriteWord(a, MCU_TYPE_PLA, PLA_TCR1, w);
        w = OcpReadWord(a, MCU_TYPE_PLA, PLA_MAC_PWR_CTRL4);
        w |= TX10MIDLE_EN;
        OcpWriteWord(a, MCU_TYPE_PLA, PLA_MAC_PWR_CTRL4, w);
    }

    if (a->Version == RTL_VER_09 || a->Version == RTL_VER_14) {
        w = OcpReadWord(a, MCU_TYPE_USB, USB_FW_TASK);
        w &= ~FC_PATCH_TASK;
        OcpWriteWord(a, MCU_TYPE_USB, USB_FW_TASK, w);
        NdisMSleep(1000);
        w |= FC_PATCH_TASK;
        OcpWriteWord(a, MCU_TYPE_USB, USB_FW_TASK, w);
    }

    /* rtl_enable */
    R8152bResetPacketFilter(a);

    b = OcpReadByte(a, MCU_TYPE_PLA, PLA_CR);
    b |= (CR_RE | CR_TE);
    OcpWriteByte(a, MCU_TYPE_PLA, PLA_CR, b);

    if (R8153IsB(a)) {
        /* r8153b_rx_agg_chg_indicate */
        OcpWriteByte(a, MCU_TYPE_USB, USB_UPT_RXDMA_OWN, OWN_UPDATE | OWN_CLEAR);
    }

    RxdyGatedEn(a, FALSE);
}

/* Linux _rtl8152_set_rx_mode() - PASSIVE_LEVEL ONLY */
static VOID R8153ApplyRxModePassive(PR8153_ADAPTER a) {
    ULONG filter, mcCount, i;
    UCHAR mcCopy[R8153_MAX_MULTICAST][ETH_ADDR_LEN];
    ULONG mcFilter[2];
    ULONG marWords[2];
    ULONG ocpData;

    NdisAcquireSpinLock(&a->FilterLock);
    filter = a->PacketFilter;
    mcCount = a->MulticastCount;
    if (mcCount > R8153_MAX_MULTICAST) mcCount = R8153_MAX_MULTICAST;
    if (mcCount > 0) {
        NdisMoveMemory(mcCopy, a->MulticastList, mcCount * ETH_ADDR_LEN);
    }
    NdisReleaseSpinLock(&a->FilterLock);

    ocpData = OcpReadDword(a, MCU_TYPE_PLA, PLA_RCR);
    ocpData &= ~RCR_ACPT_ALL;

    if (filter & NDIS_PACKET_TYPE_PROMISCUOUS) {
        ocpData |= RCR_ACPT_ALL;
        mcFilter[0] = 0xFFFFFFFFu;
        mcFilter[1] = 0xFFFFFFFFu;
    } else {
        if (filter & NDIS_PACKET_TYPE_DIRECTED)  ocpData |= RCR_APM;
        if (filter & NDIS_PACKET_TYPE_BROADCAST) ocpData |= RCR_AB;

        if (filter & NDIS_PACKET_TYPE_ALL_MULTICAST) {
            ocpData |= RCR_AM;
            mcFilter[0] = 0xFFFFFFFFu;
            mcFilter[1] = 0xFFFFFFFFu;
        } else if ((filter & NDIS_PACKET_TYPE_MULTICAST) && mcCount > 0) {
            mcFilter[0] = 0;
            mcFilter[1] = 0;
            for (i = 0; i < mcCount; i++) {
                ULONG bitNr = r8153_ether_crc(mcCopy[i], ETH_ADDR_LEN) >> 26;
                mcFilter[bitNr >> 5] |= (1u << (bitNr & 31u));
            }
            ocpData |= RCR_AM;
        } else {
            mcFilter[0] = 0;
            mcFilter[1] = 0;
        }
    }

    marWords[0] = r8153_swab32(mcFilter[1]);
    marWords[1] = r8153_swab32(mcFilter[0]);

    OcpWriteBuf(a, MCU_TYPE_PLA, PLA_MAR, BYTE_EN_DWORD, marWords, sizeof(marWords));
    OcpWriteDword(a, MCU_TYPE_PLA, PLA_RCR, ocpData);
}

/* Linux rtl_disable() + r8153_enter_oob() + rtl8153_down() / rtl8153b_down() */
static VOID R8153DownHardware(PR8153_ADAPTER a) {
    ULONG d, i;
    USHORT w;
    UCHAR b;

    if (R8153IsB(a)) {
        w = OcpReadWord(a, MCU_TYPE_PLA, PLA_MAC_PWR_CTRL3);
        w |= PLA_MCU_SPDWN_EN;
        OcpWriteWord(a, MCU_TYPE_PLA, PLA_MAC_PWR_CTRL3, w);
        R8153bU1U2En(a, FALSE);
        R8153U2P3En(a, FALSE);
        R8153bPowerCutEn(a, FALSE);
    } else {
        b = OcpReadByte(a, MCU_TYPE_PLA, PLA_CONFIG6);
        b &= (UCHAR)~LANWAKE_CLR_EN;
        OcpWriteByte(a, MCU_TYPE_PLA, PLA_CONFIG6, b);
        R8153U1U2En(a, FALSE);
        R8153U2P3En(a, FALSE);
        R8153PowerCutEn(a, FALSE);
    }

    R8153AldpsEn(a, FALSE);

    /* Stop RX/TX and drain FIFOs (Linux rtl_disable) */
    d = OcpReadDword(a, MCU_TYPE_PLA, PLA_RCR);
    d &= ~RCR_ACPT_ALL;
    OcpWriteDword(a, MCU_TYPE_PLA, PLA_RCR, d);

    RxdyGatedEn(a, TRUE);

    for (i = 0; i < 100 && !a->DeviceGone; i++) {
        if ((OcpReadByte(a, MCU_TYPE_PLA, PLA_OOB_CTRL) & FIFO_EMPTY) == FIFO_EMPTY) break;
        NdisMSleep(1000);
    }
    for (i = 0; i < 100 && !a->DeviceGone; i++) {
        if (OcpReadWord(a, MCU_TYPE_PLA, PLA_TCR0) & TCR0_TX_EMPTY) break;
        NdisMSleep(1000);
    }

    Rtl8152NicReset(a);
    RtlResetBmu(a);
    R8153AldpsEn(a, TRUE);
}

/* =========================================================================
 * Live Link Check & Serialized Passive-Level Worker (ExQueueWorkItem)
 * ========================================================================= */
static VOID R8153CheckLinkPassive(PR8153_ADAPTER a) {
    USHORT ps = OcpReadWord(a, MCU_TYPE_PLA, PLA_PHYSTATUS);
    BOOLEAN linkUp = (ps & PHY_LINK_STATUS) ? TRUE : FALSE;
    BOOLEAN changed = (linkUp != a->LinkUp) ? TRUE : FALSE;

    if (ps & PHY_1000BPS) a->LinkSpeedBps = 10000000;
    else if (ps & PHY_100BPS) a->LinkSpeedBps = 1000000;
    else a->LinkSpeedBps = 100000;
    a->FullDuplex = (ps & PHY_FULL_DUP) ? TRUE : FALSE;

    if (changed) {
        if (linkUp) {
            R8153EnableHardware(a, ps);
            R8153ApplyRxModePassive(a);
        }
        a->LinkUp = linkUp;
        if (a->Running && a->InitComplete) {
            NdisMIndicateStatus(a->AdapterHandle,
                linkUp ? NDIS_STATUS_MEDIA_CONNECT : NDIS_STATUS_MEDIA_DISCONNECT,
                NULL, 0);
            NdisMIndicateStatusComplete(a->AdapterHandle);
        }
    }
}

static VOID R8153SubmitIntr(PR8153_ADAPTER a);
static VOID R8153SubmitRx(PR8153_ADAPTER a);
static VOID R8153PumpTx(PR8153_ADAPTER a);

static VOID NTAPI R8153WorkerRoutine(PVOID Context) {
    PR8153_ADAPTER a = (PR8153_ADAPTER)Context;

    for (;;) {
        LONG flags;

        NdisAcquireSpinLock(&a->RxLock);
        flags = a->WorkPendingFlags;
        a->WorkPendingFlags = 0;
        if (!flags || !a->Running) {
            InterlockedExchange((PLONG)&a->WorkScheduled, 0);
            NdisReleaseSpinLock(&a->RxLock);
            KeSetEvent(&a->WorkDoneEvent, IO_NO_INCREMENT, FALSE);
            break;
        }
        NdisReleaseSpinLock(&a->RxLock);

        if (flags & R8153_WORK_LINK_CHG) {
            R8153CheckLinkPassive(a);
            if (a->Running && a->InitComplete && !a->DeviceGone) {
                if (a->RxIrp == NULL && a->RxConsecErrors == 0) R8153SubmitRx(a);
                if (a->IntrIrp == NULL && a->IntrConsecErrors == 0) R8153SubmitIntr(a);
            }
        }
        if (flags & R8153_WORK_SET_RX_MODE) {
            R8153ApplyRxModePassive(a);
            if (a->Running && a->InitComplete && !a->DeviceGone) {
                if (a->RxIrp == NULL && a->RxConsecErrors == 0) R8153SubmitRx(a);
                if (a->IntrIrp == NULL && a->IntrConsecErrors == 0) R8153SubmitIntr(a);
            }
        }
        if (flags & R8153_WORK_RESUBMIT_RX) {
            R8153SubmitRx(a);
        }
        if (flags & R8153_WORK_RESUBMIT_INTR) {
            R8153SubmitIntr(a);
        }
        if (flags & R8153_WORK_PUMP_TX) {
            R8153PumpTx(a);
        }
        if (flags & R8153_WORK_RESET_RX) {
            if (a->RxConsecErrors > 1) NdisMSleep(10000);
            if (a->Running && !a->DeviceGone &&
                NT_SUCCESS(R8153ResetPipeSync(a, a->BulkInPipe))) {
                R8153SubmitRx(a);
            }
        }
        if (flags & R8153_WORK_RESET_INTR) {
            if (a->IntrConsecErrors > 1) NdisMSleep(10000);
            if (a->Running && !a->DeviceGone &&
                NT_SUCCESS(R8153ResetPipeSync(a, a->IntrInPipe))) {
                R8153SubmitIntr(a);
            }
        }
        if (flags & R8153_WORK_RESET_TX) {
            if (a->Running && !a->DeviceGone &&
                NT_SUCCESS(R8153ResetPipeSync(a, a->BulkOutPipe))) {
                R8153PumpTx(a);
            }
        }
        if (a->DeviceGone) {
            /* Drain queued TX packets cleanly on surprise removal */
            PNDIS_PACKET q;
            NdisAcquireSpinLock(&a->TxLock);
            q = a->TxQHead;
            a->TxQHead = a->TxQTail = NULL;
            NdisReleaseSpinLock(&a->TxLock);
            while (q) {
                PNDIS_PACKET nxt = PKT_NEXT(q);
                NdisMSendComplete(a->AdapterHandle, q, NDIS_STATUS_FAILURE);
                q = nxt;
            }
        }
    }
}

static VOID R8153ScheduleWork(PR8153_ADAPTER a, LONG flag) {
    BOOLEAN queueNow = FALSE;
    NdisAcquireSpinLock(&a->RxLock);
    if (a->Running) {
        a->WorkPendingFlags |= flag;
        if (InterlockedExchange((PLONG)&a->WorkScheduled, 1) == 0) {
            KeClearEvent(&a->WorkDoneEvent);
            queueNow = TRUE;
        }
    }
    NdisReleaseSpinLock(&a->RxLock);

    if (queueNow) {
        ExInitializeWorkItem(&a->WorkItem, R8153WorkerRoutine, a);
        ExQueueWorkItem(&a->WorkItem, DelayedWorkQueue);
    }
}

static VOID NTAPI R8153LinkTimerDpc(
    PVOID SystemSpecific1,
    PVOID FunctionContext,
    PVOID SystemSpecific2,
    PVOID SystemSpecific3)
{
    PR8153_ADAPTER a = (PR8153_ADAPTER)FunctionContext;
    UNREFERENCED_PARAMETER(SystemSpecific1);
    UNREFERENCED_PARAMETER(SystemSpecific2);
    UNREFERENCED_PARAMETER(SystemSpecific3);

    if (a->Running) {
        InterlockedIncrement((PLONG)&a->TimerInFlight);
        if (a->Running) {
            R8153ScheduleWork(a, R8153_WORK_LINK_CHG);
        }
        InterlockedDecrement((PLONG)&a->TimerInFlight);
    }
}

static VOID R8153InitHardware(PR8153_ADAPTER a) {
    UCHAR mac[8];
    ULONG lo, hi;
    USHORT ps;

    a->OcpBase = 0xFFFF;
    a->Version = Rtl8152GetVersion(a);

    if (R8153IsB(a)) {
        R8153bInit(a);
        R8153bHwPhyCfg(a);
    } else {
        R8153InitA(a);
        R8153HwPhyCfgA(a);
    }

    R8153StartAutoneg(a);
    R8153Up(a);

    /* Read MAC address: pla_ocp_read(PLA_IDR, 8) */
    lo = OcpReadDword(a, MCU_TYPE_PLA, PLA_IDR);
    hi = OcpReadDword(a, MCU_TYPE_PLA, PLA_IDR + 4);
    NdisMoveMemory(&mac[0], &lo, 4);
    NdisMoveMemory(&mac[4], &hi, 4);
    NdisMoveMemory(a->PermMac, mac, ETH_ADDR_LEN);
    NdisMoveMemory(a->CurrMac, mac, ETH_ADDR_LEN);

    ps = OcpReadWord(a, MCU_TYPE_PLA, PLA_PHYSTATUS);
    a->LinkUp = (ps & PHY_LINK_STATUS) ? TRUE : FALSE;
    if (ps & PHY_1000BPS) a->LinkSpeedBps = 10000000;
    else if (ps & PHY_100BPS) a->LinkSpeedBps = 1000000;
    else a->LinkSpeedBps = 100000;
    a->FullDuplex = (ps & PHY_FULL_DUP) ? TRUE : FALSE;

    R8153EnableHardware(a, ps);
    R8153ApplyRxModePassive(a);
    a->HwInitialized = TRUE;
}

static UINT CopyToPacket(PNDIS_PACKET Packet, PUCHAR src, UINT len) {
    PNDIS_BUFFER b;
    PVOID va;
    UINT bl, done = 0;
    NdisQueryPacket(Packet, NULL, NULL, &b, NULL);
    while (b && done < len) {
        NdisQueryBuffer(b, &va, &bl);
        if (bl > len - done) bl = len - done;
        if (va && bl) {
            NdisMoveMemory(va, src + done, bl);
            done += bl;
        }
        NdisGetNextBuffer(b, &b);
    }
    return done;
}

/* =========================================================================
 * Asynchronous Interrupt-IN Endpoint (Linux intr_callback)
 * ========================================================================= */
static NTSTATUS NTAPI R8153IntrComplete(PDEVICE_OBJECT DevObj, PIRP Irp, PVOID Context) {
    PR8153_ADAPTER a = (PR8153_ADAPTER)Context;
    NTSTATUS status = Irp->IoStatus.Status;
    USBD_STATUS urbSt = a->IntrUrb.Hdr.Status;
    BOOLEAN syncDone = !Irp->PendingReturned;
    BOOLEAN resubmit, needReset;
    LONG ref;
    UNREFERENCED_PARAMETER(DevObj);

    if (NT_SUCCESS(status) && a->IntrUrb.TransferBufferLength >= INTBUFSIZE) {
        USHORT intrVal = (USHORT)a->IntrBuf[0] | ((USHORT)a->IntrBuf[1] << 8);
        BOOLEAN hwLink = (intrVal & INTR_LINK) ? TRUE : FALSE;
        a->IntrConsecErrors = 0;
        if (hwLink != a->LinkUp) {
            R8153ScheduleWork(a, R8153_WORK_LINK_CHG);
        }
    } else if (status != STATUS_CANCELLED) {
        a->IntrConsecErrors++;
        if (status == STATUS_DEVICE_NOT_CONNECTED || status == STATUS_NO_SUCH_DEVICE ||
            urbSt == USBD_STATUS_DEVICE_GONE) {
            a->DeviceGone = TRUE;
        }
    }

    NdisAcquireSpinLock(&a->RxLock);
    if (a->IntrIrp == Irp) a->IntrIrp = NULL;
    ref = InterlockedDecrement(&a->IntrIrpRef);
    resubmit = a->Running && !a->DeviceGone && NT_SUCCESS(status);
    needReset = a->Running && !a->DeviceGone && !NT_SUCCESS(status) &&
                status != STATUS_CANCELLED && a->IntrConsecErrors < R8153_INTR_MAX_ERRORS;
    NdisReleaseSpinLock(&a->RxLock);

    if (ref == 0) IoFreeIrp(Irp);

    if (resubmit) {
        if (syncDone) {
            R8153ScheduleWork(a, R8153_WORK_RESUBMIT_INTR);
        } else {
            R8153SubmitIntr(a);
        }
    } else if (needReset) {
        R8153ScheduleWork(a, R8153_WORK_RESET_INTR);
    }
    if (InterlockedDecrement(&a->PendingIrps) == 0 && !a->Running) {
        KeSetEvent(&a->DrainEvent, IO_NO_INCREMENT, FALSE);
    }
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static VOID R8153SubmitIntr(PR8153_ADAPTER a) {
    PIRP irp;
    PIO_STACK_LOCATION sp;

    if (!a->Running || !a->IntrInPipe) return;
    irp = IoAllocateIrp(a->NextDevice->StackSize, FALSE);
    if (!irp) return;

    NdisAcquireSpinLock(&a->RxLock);
    if (!a->Running || a->IntrIrp != NULL || a->IntrSubmitting) {
        NdisReleaseSpinLock(&a->RxLock);
        IoFreeIrp(irp);
        return;
    }
    a->IntrSubmitting = TRUE;
    a->IntrIrp = irp;
    a->IntrIrpRef = 1;
    InterlockedIncrement(&a->PendingIrps);
    NdisReleaseSpinLock(&a->RxLock);

    NdisZeroMemory(&a->IntrUrb, sizeof(a->IntrUrb));
    a->IntrUrb.Hdr.Length = sizeof(a->IntrUrb);
    a->IntrUrb.Hdr.Function = URB_FUNCTION_BULK_OR_INTERRUPT_TRANSFER;
    a->IntrUrb.PipeHandle = a->IntrInPipe;
    a->IntrUrb.TransferFlags = USBD_TRANSFER_DIRECTION_IN | USBD_SHORT_TRANSFER_OK;
    a->IntrUrb.TransferBufferLength = INTBUFSIZE;
    a->IntrUrb.TransferBuffer = a->IntrBuf;

    sp = IoGetNextIrpStackLocation(irp);
    sp->MajorFunction = IRP_MJ_INTERNAL_DEVICE_CONTROL;
    sp->Parameters.DeviceIoControl.IoControlCode = IOCTL_INTERNAL_USB_SUBMIT_URB;
    sp->Parameters.Others.Argument1 = &a->IntrUrb;
    IoSetCompletionRoutine(irp, R8153IntrComplete, a, TRUE, TRUE, TRUE);

    NdisAcquireSpinLock(&a->RxLock);
    a->IntrSubmitting = FALSE;
    NdisReleaseSpinLock(&a->RxLock);

    IoCallDriver(a->NextDevice, irp);
}

/* =========================================================================
 * Asynchronous bulk-IN RX
 * ========================================================================= */
static NTSTATUS NTAPI R8153RxComplete(PDEVICE_OBJECT DevObj, PIRP Irp, PVOID Context) {
    PR8153_ADAPTER a = (PR8153_ADAPTER)Context;
    NTSTATUS status = Irp->IoStatus.Status;
    USBD_STATUS urbSt = a->RxUrb.Hdr.Status;
    ULONG totalBytes = a->RxUrb.TransferBufferLength;
    BOOLEAN syncDone = !Irp->PendingReturned;
    BOOLEAN resubmit, needReset;
    LONG ref;
    UNREFERENCED_PARAMETER(DevObj);

    if (NT_SUCCESS(status)) {
        ULONG off = 0;
        BOOLEAN indicated = FALSE;
        a->RxConsecErrors = 0;
        if (a->InitComplete && a->Running) {
#ifdef WIN2K
            KIRQL rxOldIrql = KeGetCurrentIrql();
            BOOLEAN raised = FALSE;
            if (rxOldIrql < DISPATCH_LEVEL) {
#ifdef _WIN64
                KeRaiseIrql(DISPATCH_LEVEL, &rxOldIrql);
#else
                rxOldIrql = KfRaiseIrql(DISPATCH_LEVEL);
#endif
                raised = TRUE;
            }
#endif
            while (off + sizeof(RTL8153_RX_DESC) <= totalBytes) {
                RTL8153_RX_DESC *desc = (RTL8153_RX_DESC *)(a->RxBuf + off);
                ULONG pktLen = desc->Opts1 & RX_LEN_MASK;
                PUCHAR frame = a->RxBuf + off + sizeof(RTL8153_RX_DESC);
                if (pktLen < ETH_HDR_LEN + ETH_FCS_LEN || off + sizeof(RTL8153_RX_DESC) + pktLen > totalBytes) {
                    break;
                }
                {
                    ULONG payloadLen = pktLen - ETH_FCS_LEN;
                    if (payloadLen > ETH_HDR_LEN && payloadLen <= 1514u) {
                        R8153_RX_CTX rx;
                        rx.Data = frame + ETH_HDR_LEN;
                        rx.Length = payloadLen - ETH_HDR_LEN;
                        NdisMEthIndicateReceive(a->AdapterHandle, (NDIS_HANDLE)&rx,
                            (PCHAR)frame, ETH_HDR_LEN,
                            (PCHAR)rx.Data, rx.Length, rx.Length);
                        InterlockedIncrement((PLONG)&a->RxOk);
                        indicated = TRUE;
                    } else if (payloadLen > 1514u) {
                        InterlockedIncrement((PLONG)&a->RxErr);
                    }
                }
                off += sizeof(RTL8153_RX_DESC) + pktLen;
                off = (off + RX_ALIGN - 1) & ~(RX_ALIGN - 1);
            }
            if (indicated) {
                NdisMEthIndicateReceiveComplete(a->AdapterHandle);
            }
#ifdef WIN2K
            if (raised) {
#ifdef _WIN64
                KeLowerIrql(rxOldIrql);
#else
                KfLowerIrql(rxOldIrql);
#endif
            }
#endif
        }
    } else {
        InterlockedIncrement((PLONG)&a->RxErr);
        if (status != STATUS_CANCELLED) {
            a->RxConsecErrors++;
            if (status == STATUS_DEVICE_NOT_CONNECTED || status == STATUS_NO_SUCH_DEVICE ||
                urbSt == USBD_STATUS_DEVICE_GONE) {
                a->DeviceGone = TRUE;
            }
        }
    }

    NdisAcquireSpinLock(&a->RxLock);
    if (a->RxIrp == Irp) a->RxIrp = NULL;
    ref = InterlockedDecrement(&a->RxIrpRef);
    resubmit = a->Running && !a->DeviceGone && NT_SUCCESS(status);
    needReset = a->Running && !a->DeviceGone && !NT_SUCCESS(status) &&
                status != STATUS_CANCELLED && a->RxConsecErrors < R8153_RX_MAX_ERRORS;
    NdisReleaseSpinLock(&a->RxLock);

    if (ref == 0) IoFreeIrp(Irp);

    if (resubmit) {
        if (syncDone) {
            R8153ScheduleWork(a, R8153_WORK_RESUBMIT_RX);
        } else {
            R8153SubmitRx(a);
        }
    } else if (needReset) {
        R8153ScheduleWork(a, R8153_WORK_RESET_RX);
    }
    if (InterlockedDecrement(&a->PendingIrps) == 0 && !a->Running) {
        KeSetEvent(&a->DrainEvent, IO_NO_INCREMENT, FALSE);
    }
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static VOID R8153SubmitRx(PR8153_ADAPTER a) {
    PIRP irp;
    PIO_STACK_LOCATION sp;

    if (!a->Running) return;
    irp = IoAllocateIrp(a->NextDevice->StackSize, FALSE);
    if (!irp) return;

    NdisAcquireSpinLock(&a->RxLock);
    if (!a->Running || a->RxIrp != NULL || a->RxSubmitting) {
        NdisReleaseSpinLock(&a->RxLock);
        IoFreeIrp(irp);
        return;
    }
    a->RxSubmitting = TRUE;
    a->RxIrp = irp;
    a->RxIrpRef = 1;
    InterlockedIncrement(&a->PendingIrps);
    NdisReleaseSpinLock(&a->RxLock);

    NdisZeroMemory(&a->RxUrb, sizeof(a->RxUrb));
    a->RxUrb.Hdr.Length = sizeof(a->RxUrb);
    a->RxUrb.Hdr.Function = URB_FUNCTION_BULK_OR_INTERRUPT_TRANSFER;
    a->RxUrb.PipeHandle = a->BulkInPipe;
    a->RxUrb.TransferFlags = USBD_TRANSFER_DIRECTION_IN | USBD_SHORT_TRANSFER_OK;
    a->RxUrb.TransferBufferLength = R8153_RX_BUF_SIZE;
    a->RxUrb.TransferBuffer = a->RxBuf;

    sp = IoGetNextIrpStackLocation(irp);
    sp->MajorFunction = IRP_MJ_INTERNAL_DEVICE_CONTROL;
    sp->Parameters.DeviceIoControl.IoControlCode = IOCTL_INTERNAL_USB_SUBMIT_URB;
    sp->Parameters.Others.Argument1 = &a->RxUrb;
    IoSetCompletionRoutine(irp, R8153RxComplete, a, TRUE, TRUE, TRUE);

    NdisAcquireSpinLock(&a->RxLock);
    a->RxSubmitting = FALSE;
    NdisReleaseSpinLock(&a->RxLock);

    IoCallDriver(a->NextDevice, irp);
}

/* =========================================================================
 * Asynchronous bulk-OUT TX with internal queue (deserialized)
 * ========================================================================= */
static NTSTATUS NTAPI R8153TxComplete(PDEVICE_OBJECT DevObj, PIRP Irp, PVOID Context) {
    PR8153_TX_CTX slot = (PR8153_TX_CTX)Context;
    PR8153_ADAPTER a = slot->Adapter;
    PNDIS_PACKET pkt = slot->Packet;
    NTSTATUS status = Irp->IoStatus.Status;
    USBD_STATUS urbSt = slot->Urb.Hdr.Status;
    NDIS_STATUS ndisSt = NT_SUCCESS(status) ? NDIS_STATUS_SUCCESS : NDIS_STATUS_FAILURE;
    BOOLEAN syncDone = !Irp->PendingReturned;
    LONG ref;
    UNREFERENCED_PARAMETER(DevObj);

    NdisAcquireSpinLock(&a->TxLock);
    if (slot->Irp == Irp) slot->Irp = NULL;
    ref = InterlockedDecrement(&slot->IrpRef);
    slot->Packet = NULL;
    slot->InUse = FALSE;
    NdisReleaseSpinLock(&a->TxLock);

    if (ref == 0) IoFreeIrp(Irp);

    if (ndisSt == NDIS_STATUS_SUCCESS) InterlockedIncrement((PLONG)&a->TxOk);
    else InterlockedIncrement((PLONG)&a->TxErr);

    NdisMSendComplete(a->AdapterHandle, pkt, ndisSt);

    if (!NT_SUCCESS(status) && a->Running && !a->DeviceGone) {
        if (status == STATUS_DEVICE_NOT_CONNECTED || status == STATUS_NO_SUCH_DEVICE ||
            urbSt == USBD_STATUS_DEVICE_GONE) {
            a->DeviceGone = TRUE;
        } else if (urbSt == USBD_STATUS_STALL_PID || urbSt == USBD_STATUS_ENDPOINT_HALTED ||
                   urbSt == USBD_STATUS_XACT_ERROR || urbSt == USBD_STATUS_DATA_BUFFER_ERROR ||
                   status == STATUS_DEVICE_DATA_ERROR || status == STATUS_UNSUCCESSFUL) {
            R8153ScheduleWork(a, R8153_WORK_RESET_TX);
        }
    }
    if (a->Running) {
        if (a->DeviceGone) {
            R8153ScheduleWork(a, R8153_WORK_PUMP_TX);
        } else if (syncDone) {
            R8153ScheduleWork(a, R8153_WORK_PUMP_TX);
        } else {
            R8153PumpTx(a);
        }
    }
    if (InterlockedDecrement(&a->PendingIrps) == 0 && !a->Running) {
        KeSetEvent(&a->DrainEvent, IO_NO_INCREMENT, FALSE);
    }
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static VOID R8153PumpTx(PR8153_ADAPTER a) {
    for (;;) {
        PR8153_TX_CTX slot = NULL;
        PNDIS_PACKET pkt;
        PNDIS_BUFFER ndisBuf;
        PVOID va;
        UINT bufLen, totalLen = 0, i;
        BOOLEAN badPkt = FALSE;
        RTL8153_TX_DESC *hdr;
        PIRP irp;
        PIO_STACK_LOCATION sp;
        ULONG xferLen;

        NdisAcquireSpinLock(&a->TxLock);
        if (!a->TxRunning || !a->TxQHead) {
            NdisReleaseSpinLock(&a->TxLock);
            return;
        }
        if (a->DeviceGone) {
            pkt = a->TxQHead;
            a->TxQHead = PKT_NEXT(pkt);
            if (!a->TxQHead) a->TxQTail = NULL;
            NdisReleaseSpinLock(&a->TxLock);
            a->TxErr++;
            NdisMSendComplete(a->AdapterHandle, pkt, NDIS_STATUS_FAILURE);
            continue;
        }
        for (i = 0; i < R8153_TX_SLOTS; i++) {
            if (!a->TxSlots[i].InUse) { slot = &a->TxSlots[i]; break; }
        }
        if (!slot) {
            NdisReleaseSpinLock(&a->TxLock);
            return; /* resumes from R8153TxComplete */
        }

        irp = IoAllocateIrp(a->NextDevice->StackSize, FALSE);
        if (!irp) {
            pkt = a->TxQHead;
            a->TxQHead = PKT_NEXT(pkt);
            if (!a->TxQHead) a->TxQTail = NULL;
            NdisReleaseSpinLock(&a->TxLock);
            a->TxErr++;
            NdisMSendComplete(a->AdapterHandle, pkt, NDIS_STATUS_RESOURCES);
            continue;
        }

        pkt = a->TxQHead;
        a->TxQHead = PKT_NEXT(pkt);
        if (!a->TxQHead) a->TxQTail = NULL;
        slot->InUse = TRUE;
        NdisReleaseSpinLock(&a->TxLock);

        NdisQueryPacket(pkt, NULL, NULL, &ndisBuf, NULL);
        while (ndisBuf) {
            NdisQueryBuffer(ndisBuf, &va, &bufLen);
            if ((bufLen > 0 && !va) || (sizeof(RTL8153_TX_DESC) + totalLen + bufLen > R8153_TX_BUF_SIZE)) {
                badPkt = TRUE;
                break;
            }
            if (va && bufLen) {
                NdisMoveMemory(slot->Buf + sizeof(RTL8153_TX_DESC) + totalLen, va, bufLen);
                totalLen += bufLen;
            }
            NdisGetNextBuffer(ndisBuf, &ndisBuf);
        }

        if (badPkt || totalLen == 0) {
            IoFreeIrp(irp);
            NdisAcquireSpinLock(&a->TxLock);
            slot->InUse = FALSE;
            NdisReleaseSpinLock(&a->TxLock);
            a->TxErr++;
            NdisMSendComplete(a->AdapterHandle, pkt, NDIS_STATUS_FAILURE);
            continue;
        }

        if (totalLen < 60u) {
            NdisZeroMemory(slot->Buf + sizeof(RTL8153_TX_DESC) + totalLen, 60u - totalLen);
            totalLen = 60u;
        }

        hdr = (RTL8153_TX_DESC *)slot->Buf;
        hdr->Opts1 = TX_FS | TX_LS | (totalLen & TX_LEN_MAX);
        hdr->Opts2 = 0;
        xferLen = sizeof(RTL8153_TX_DESC) + totalLen;

        slot->Adapter = a;
        slot->Packet = pkt;
        NdisZeroMemory(&slot->Urb, sizeof(slot->Urb));
        slot->Urb.Hdr.Length = sizeof(slot->Urb);
        slot->Urb.Hdr.Function = URB_FUNCTION_BULK_OR_INTERRUPT_TRANSFER;
        slot->Urb.PipeHandle = a->BulkOutPipe;
        slot->Urb.TransferFlags = USBD_TRANSFER_DIRECTION_OUT;
        slot->Urb.TransferBufferLength = xferLen;
        slot->Urb.TransferBuffer = slot->Buf;

        sp = IoGetNextIrpStackLocation(irp);
        sp->MajorFunction = IRP_MJ_INTERNAL_DEVICE_CONTROL;
        sp->Parameters.DeviceIoControl.IoControlCode = IOCTL_INTERNAL_USB_SUBMIT_URB;
        sp->Parameters.Others.Argument1 = &slot->Urb;
        IoSetCompletionRoutine(irp, R8153TxComplete, slot, TRUE, TRUE, TRUE);

        NdisAcquireSpinLock(&a->TxLock);
        if (!a->TxRunning || a->DeviceGone) {
            slot->Packet = NULL;
            slot->InUse = FALSE;
            NdisReleaseSpinLock(&a->TxLock);
            IoFreeIrp(irp);
            NdisMSendComplete(a->AdapterHandle, pkt, NDIS_STATUS_FAILURE);
            continue;
        }
        slot->Irp = irp;
        slot->IrpRef = 1;
        InterlockedIncrement(&a->PendingIrps);
        NdisReleaseSpinLock(&a->TxLock);

        IoCallDriver(a->NextDevice, irp);
    }
}

static VOID NTAPI R8153SendPackets(NDIS_HANDLE Ctx, PPNDIS_PACKET PacketArray, UINT NumberOfPackets) {
    PR8153_ADAPTER a = (PR8153_ADAPTER)Ctx;
    UINT i;

    for (i = 0; i < NumberOfPackets; i++) {
        PNDIS_PACKET pkt = PacketArray[i];
        PKT_NEXT(pkt) = NULL;
        NdisAcquireSpinLock(&a->TxLock);
        if (!a->TxRunning || a->DeviceGone) {
            NdisReleaseSpinLock(&a->TxLock);
            NdisMSendComplete(a->AdapterHandle, pkt, NDIS_STATUS_FAILURE);
            continue;
        }
        if (a->TxQTail) PKT_NEXT(a->TxQTail) = pkt;
        else a->TxQHead = pkt;
        a->TxQTail = pkt;
        NdisReleaseSpinLock(&a->TxLock);
    }
    R8153PumpTx(a);
}

static NDIS_STATUS NTAPI R8153TransferData(
    PNDIS_PACKET Packet, PUINT BytesTransferred, NDIS_HANDLE Ctx,
    NDIS_HANDLE RxCtx, UINT Offset, UINT Len)
{
    R8153_RX_CTX *rx = (R8153_RX_CTX *)RxCtx;
    UNREFERENCED_PARAMETER(Ctx);
    if (!rx || Offset >= rx->Length) {
        *BytesTransferred = 0;
        return NDIS_STATUS_SUCCESS;
    }
    if (Len > rx->Length - Offset) Len = rx->Length - Offset;
    *BytesTransferred = CopyToPacket(Packet, rx->Data + Offset, Len);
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

static const NDIS_OID g_R8153Oids[] = {
    OID_GEN_SUPPORTED_LIST, OID_GEN_HARDWARE_STATUS, OID_GEN_MEDIA_SUPPORTED,
    OID_GEN_MEDIA_IN_USE, OID_GEN_MAXIMUM_LOOKAHEAD, OID_GEN_MAXIMUM_FRAME_SIZE,
    OID_GEN_LINK_SPEED, OID_GEN_TRANSMIT_BUFFER_SPACE, OID_GEN_RECEIVE_BUFFER_SPACE,
    OID_GEN_TRANSMIT_BLOCK_SIZE, OID_GEN_RECEIVE_BLOCK_SIZE, OID_GEN_VENDOR_ID,
    OID_GEN_VENDOR_DESCRIPTION, OID_GEN_CURRENT_PACKET_FILTER, OID_GEN_CURRENT_LOOKAHEAD,
    OID_GEN_DRIVER_VERSION, OID_GEN_MAXIMUM_TOTAL_SIZE, OID_GEN_MAC_OPTIONS,
    OID_GEN_MEDIA_CONNECT_STATUS, OID_GEN_MAXIMUM_SEND_PACKETS, OID_GEN_XMIT_OK, OID_GEN_RCV_OK,
    OID_GEN_XMIT_ERROR, OID_GEN_RCV_ERROR, OID_GEN_RCV_NO_BUFFER,
#ifdef WIN2K
    OID_GEN_VENDOR_DRIVER_VERSION, OID_GEN_PHYSICAL_MEDIUM,
#endif
    OID_802_3_PERMANENT_ADDRESS, OID_802_3_CURRENT_ADDRESS,
    OID_802_3_MULTICAST_LIST, OID_802_3_MAXIMUM_LIST_SIZE,
    OID_802_3_RCV_ERROR_ALIGNMENT, OID_802_3_XMIT_ONE_COLLISION,
    OID_802_3_XMIT_MORE_COLLISIONS
};

static NDIS_STATUS NTAPI R8153QueryInfo(
    NDIS_HANDLE Ctx, NDIS_OID Oid, PVOID Buf, ULONG BufLen, PULONG Written, PULONG Needed)
{
    PR8153_ADAPTER a = (PR8153_ADAPTER)Ctx;
    ULONG v = 0;
    const VOID *src = &v;
    ULONG len = sizeof(ULONG);
#ifdef WIN2K
    static const CHAR desc[] = "Realtek RTL8153 USB 10/100/1000 LAN (Win2k/XP)";
#else
    static const CHAR desc[] = "Realtek RTL8153 USB 10/100/1000 LAN (Win98)";
#endif
    static const UCHAR vid[4] = { 0x00, 0xE0, 0x4C, 0x00 };

    if (Oid == OID_802_3_MULTICAST_LIST) {
        ULONG mcBytes;
        NdisAcquireSpinLock(&a->FilterLock);
        mcBytes = a->MulticastCount * ETH_ADDR_LEN;
        if (BufLen < mcBytes) {
            NdisReleaseSpinLock(&a->FilterLock);
            *Needed = mcBytes;
            *Written = 0;
            return NDIS_STATUS_BUFFER_TOO_SHORT;
        }
        if (mcBytes > 0) NdisMoveMemory(Buf, a->MulticastList, mcBytes);
        NdisReleaseSpinLock(&a->FilterLock);
        *Written = mcBytes;
        *Needed = 0;
        return NDIS_STATUS_SUCCESS;
    }

    switch (Oid) {
    case OID_GEN_SUPPORTED_LIST: src = g_R8153Oids; len = sizeof(g_R8153Oids); break;
    case OID_GEN_HARDWARE_STATUS: v = NdisHardwareStatusReady; break;
    case OID_GEN_MEDIA_SUPPORTED:
    case OID_GEN_MEDIA_IN_USE: v = NdisMedium802_3; break;
    case OID_GEN_MAXIMUM_LOOKAHEAD:
    case OID_GEN_MAXIMUM_FRAME_SIZE: v = 1500; break;
    case OID_GEN_CURRENT_LOOKAHEAD: v = a->CurrentLookahead; break;
    case OID_GEN_MAXIMUM_TOTAL_SIZE:
    case OID_GEN_TRANSMIT_BLOCK_SIZE:
    case OID_GEN_RECEIVE_BLOCK_SIZE: v = 1514; break;
    case OID_GEN_TRANSMIT_BUFFER_SPACE: v = R8153_TX_SLOTS * R8153_TX_BUF_SIZE; break;
    case OID_GEN_RECEIVE_BUFFER_SPACE: v = R8153_RX_BUF_SIZE; break;
    case OID_GEN_MAXIMUM_SEND_PACKETS: v = R8153_TX_SLOTS; break;
    case OID_GEN_LINK_SPEED: v = a->LinkSpeedBps; break;
    case OID_GEN_VENDOR_ID: src = vid; len = sizeof(vid); break;
    case OID_GEN_VENDOR_DESCRIPTION: src = desc; len = sizeof(desc); break;
    case OID_GEN_CURRENT_PACKET_FILTER: v = a->PacketFilter; break;
    case OID_GEN_DRIVER_VERSION: v = 0x0500; len = sizeof(USHORT); break;
#ifdef WIN2K
    case OID_GEN_VENDOR_DRIVER_VERSION: v = 0x00050001UL; break;
    case OID_GEN_PHYSICAL_MEDIUM: v = 0UL; break; /* NdisPhysicalMediumUnspecified */
#endif
    case OID_GEN_MAC_OPTIONS:
        v = NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA | NDIS_MAC_OPTION_TRANSFERS_NOT_PEND |
            NDIS_MAC_OPTION_NO_LOOPBACK;
        break;
    case OID_GEN_MEDIA_CONNECT_STATUS: v = a->LinkUp ? NdisMediaStateConnected : NdisMediaStateDisconnected; break;
    case OID_GEN_XMIT_OK: v = a->TxOk; break;
    case OID_GEN_RCV_OK: v = a->RxOk; break;
    case OID_GEN_XMIT_ERROR: v = a->TxErr; break;
    case OID_GEN_RCV_ERROR: v = a->RxErr; break;
    case OID_GEN_RCV_NO_BUFFER: v = 0; break;
    case OID_802_3_PERMANENT_ADDRESS: src = a->PermMac; len = ETH_ADDR_LEN; break;
    case OID_802_3_CURRENT_ADDRESS: src = a->CurrMac; len = ETH_ADDR_LEN; break;
    case OID_802_3_MAXIMUM_LIST_SIZE: v = R8153_MAX_MULTICAST; break;
    case OID_802_3_RCV_ERROR_ALIGNMENT:
    case OID_802_3_XMIT_ONE_COLLISION:
    case OID_802_3_XMIT_MORE_COLLISIONS: v = 0; break;
    default: return NDIS_STATUS_NOT_SUPPORTED;
    }

    if (BufLen < len) { *Needed = len; *Written = 0; return NDIS_STATUS_BUFFER_TOO_SHORT; }
    NdisMoveMemory(Buf, src, len);
    *Written = len; *Needed = 0;
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS NTAPI R8153SetInfo(
    NDIS_HANDLE Ctx, NDIS_OID Oid, PVOID Buf, ULONG BufLen, PULONG Read, PULONG Needed)
{
    PR8153_ADAPTER a = (PR8153_ADAPTER)Ctx;

    *Read = 0;
    *Needed = 0;

    if (Oid == OID_GEN_CURRENT_PACKET_FILTER) {
        if (BufLen < sizeof(ULONG)) { *Needed = sizeof(ULONG); return NDIS_STATUS_INVALID_LENGTH; }
        NdisAcquireSpinLock(&a->FilterLock);
        a->PacketFilter = *(PULONG)Buf;
        NdisReleaseSpinLock(&a->FilterLock);
        /* Defer PLA_RCR / PLA_MAR programming to PASSIVE_LEVEL worker */
        R8153ScheduleWork(a, R8153_WORK_SET_RX_MODE);
        *Read = sizeof(ULONG);
        return NDIS_STATUS_SUCCESS;
    }
    if (Oid == OID_GEN_CURRENT_LOOKAHEAD) {
        ULONG look;
        if (BufLen < sizeof(ULONG)) { *Needed = sizeof(ULONG); return NDIS_STATUS_INVALID_LENGTH; }
        look = *(PULONG)Buf;
        if (look > 1500u) return NDIS_STATUS_INVALID_DATA;
        a->CurrentLookahead = look;
        *Read = sizeof(ULONG);
        return NDIS_STATUS_SUCCESS;
    }
    if (Oid == OID_802_3_MULTICAST_LIST) {
        ULONG count;
        if (BufLen % ETH_ADDR_LEN != 0) {
            *Needed = (BufLen / ETH_ADDR_LEN + 1) * ETH_ADDR_LEN;
            return NDIS_STATUS_INVALID_LENGTH;
        }
        count = BufLen / ETH_ADDR_LEN;
        if (count > R8153_MAX_MULTICAST) {
            *Needed = R8153_MAX_MULTICAST * ETH_ADDR_LEN;
            return NDIS_STATUS_MULTICAST_FULL;
        }
        NdisAcquireSpinLock(&a->FilterLock);
        a->MulticastCount = count;
        if (count > 0) {
            NdisMoveMemory(a->MulticastList, Buf, count * ETH_ADDR_LEN);
        }
        NdisReleaseSpinLock(&a->FilterLock);
        /* Defer PLA_MAR CRC32 hash programming to PASSIVE_LEVEL worker */
        R8153ScheduleWork(a, R8153_WORK_SET_RX_MODE);
        *Read = BufLen;
        return NDIS_STATUS_SUCCESS;
    }
    return NDIS_STATUS_NOT_SUPPORTED;
}

static NDIS_STATUS NTAPI R8153Reset(PBOOLEAN AddressingReset, NDIS_HANDLE Ctx) {
    PR8153_ADAPTER a = (PR8153_ADAPTER)Ctx;
    NdisAcquireSpinLock(&a->RxLock);
    a->RxConsecErrors = 0;
    a->IntrConsecErrors = 0;
    NdisReleaseSpinLock(&a->RxLock);
    R8153ScheduleWork(a, R8153_WORK_RESET_RX | R8153_WORK_RESET_TX | R8153_WORK_RESET_INTR |
                         R8153_WORK_LINK_CHG | R8153_WORK_SET_RX_MODE);
    *AddressingReset = FALSE;
    return NDIS_STATUS_SUCCESS;
}

static VOID NTAPI R8153Halt(NDIS_HANDLE Ctx) {
    PR8153_ADAPTER a = (PR8153_ADAPTER)Ctx;
    PNDIS_PACKET pkt;
    PIRP rxIrp = NULL, intrIrp = NULL;
    PIRP txIrps[R8153_TX_SLOTS];
    ULONG i, attempt;

    NdisZeroMemory(txIrps, sizeof(txIrps));

    NdisAcquireSpinLock(&a->RxLock);
    a->Running = FALSE;
    if (a->RxIrp) {
        rxIrp = a->RxIrp;
        InterlockedIncrement(&a->RxIrpRef);
    }
    if (a->IntrIrp) {
        intrIrp = a->IntrIrp;
        InterlockedIncrement(&a->IntrIrpRef);
    }
    NdisReleaseSpinLock(&a->RxLock);

    NdisAcquireSpinLock(&a->TxLock);
    a->TxRunning = FALSE;
    for (i = 0; i < R8153_TX_SLOTS; i++) {
        if (a->TxSlots[i].Irp) {
            txIrps[i] = a->TxSlots[i].Irp;
            InterlockedIncrement(&a->TxSlots[i].IrpRef);
        }
    }
    NdisReleaseSpinLock(&a->TxLock);

    if (a->TimerActive) {
        BOOLEAN cancelled = FALSE;
        NdisMCancelTimer(&a->LinkTimer, &cancelled);
        a->TimerActive = FALSE;
        while (a->TimerInFlight != 0) {
            NdisMSleep(1000u);
        }
    }

    if (rxIrp) {
        IoCancelIrp(rxIrp);
        if (InterlockedDecrement(&a->RxIrpRef) == 0) IoFreeIrp(rxIrp);
    }
    if (intrIrp) {
        IoCancelIrp(intrIrp);
        if (InterlockedDecrement(&a->IntrIrpRef) == 0) IoFreeIrp(intrIrp);
    }
    for (i = 0; i < R8153_TX_SLOTS; i++) {
        if (txIrps[i]) {
            IoCancelIrp(txIrps[i]);
            if (InterlockedDecrement(&a->TxSlots[i].IrpRef) == 0) IoFreeIrp(txIrps[i]);
        }
    }

    for (attempt = 0; attempt < 3u && a->PendingIrps > 0; attempt++) {
        LARGE_INTEGER drainDue;
        drainDue.QuadPart = -((LONGLONG)R8153_URB_TIMEOUT_MS * 10000LL);
        if (KeWaitForSingleObject(&a->DrainEvent, Executive, KernelMode, FALSE, &drainDue) == STATUS_TIMEOUT) {
            if (!a->DeviceGone) {
                if (a->BulkInPipe)  R8153AbortPipeSync(a, a->BulkInPipe);
                if (a->BulkOutPipe) R8153AbortPipeSync(a, a->BulkOutPipe);
                if (a->IntrInPipe)  R8153AbortPipeSync(a, a->IntrInPipe);
            }
        }
    }

    /* Wait unconditionally for any active ExQueueWorkItem passive worker to finish */
    KeWaitForSingleObject(&a->WorkDoneEvent, Executive, KernelMode, FALSE, NULL);

    if (a->HwInitialized && !a->DeviceGone) {
        R8153DownHardware(a);
    }
    a->HwInitialized = FALSE;

    R8153UnconfigureUsb(a);

    /* Deserialized miniports must complete every queued send before Halt returns */
    NdisAcquireSpinLock(&a->TxLock);
    pkt = a->TxQHead;
    a->TxQHead = a->TxQTail = NULL;
    NdisReleaseSpinLock(&a->TxLock);
    while (pkt) {
        PNDIS_PACKET next = PKT_NEXT(pkt);
        NdisMSendComplete(a->AdapterHandle, pkt, NDIS_STATUS_FAILURE);
        pkt = next;
    }

    /* Never free adapter context while lower-layer IRPs are still outstanding */
    if (a->PendingIrps == 0) {
        NdisFreeSpinLock(&a->FilterLock);
        NdisFreeSpinLock(&a->TxLock);
        NdisFreeSpinLock(&a->RxLock);
        NdisFreeMemory(a, sizeof(R8153_ADAPTER), 0);
    }
}

static NDIS_STATUS NTAPI R8153Initialize(
    PNDIS_STATUS OpenErrorStatus, PUINT SelectedMediumIndex, PNDIS_MEDIUM MediumArray,
    UINT MediumArraySize, NDIS_HANDLE AdapterHandle, NDIS_HANDLE WrapperConfig)
{
    PR8153_ADAPTER a = NULL;
    NDIS_STATUS status;
    UINT i;
    UNREFERENCED_PARAMETER(OpenErrorStatus);

    for (i = 0; i < MediumArraySize; i++) {
        if (MediumArray[i] == NdisMedium802_3) break;
    }
    if (i == MediumArraySize) return NDIS_STATUS_UNSUPPORTED_MEDIA;
    *SelectedMediumIndex = i;

    status = NdisAllocateMemory((PVOID *)&a, sizeof(R8153_ADAPTER), 0, (NDIS_PHYSICAL_ADDRESS){ .QuadPart = -1 });
    if (status != NDIS_STATUS_SUCCESS || !a) return NDIS_STATUS_RESOURCES;
    NdisZeroMemory(a, sizeof(R8153_ADAPTER));
    a->AdapterHandle = AdapterHandle;
    a->PacketFilter = 0;
    a->CurrentLookahead = 1500;
    NdisAllocateSpinLock(&a->FilterLock);
    NdisAllocateSpinLock(&a->TxLock);
    NdisAllocateSpinLock(&a->RxLock);
    KeInitializeEvent(&a->DrainEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&a->WorkDoneEvent, NotificationEvent, TRUE);

    /* NDIS-WDM miniports must be deserialized */
#ifdef WIN2K
    NdisMSetAttributesEx(AdapterHandle, a, 0,
                         NDIS_ATTRIBUTE_DESERIALIZE | NDIS_ATTRIBUTE_SURPRISE_REMOVE_OK,
                         NdisInterfaceInternal);
#else
    NdisMSetAttributesEx(AdapterHandle, a, 0, NDIS_ATTRIBUTE_DESERIALIZE, NdisInterfaceInternal);
#endif
    NdisMGetDeviceProperty(AdapterHandle, &a->Pdo, NULL, &a->NextDevice, NULL, NULL);
    if (!a->NextDevice || !NT_SUCCESS(R8153ConfigureUsb(a))) {
        NDIS_STATUS err = a->NextDevice ? NDIS_STATUS_FAILURE : NDIS_STATUS_ADAPTER_NOT_FOUND;
        NdisFreeSpinLock(&a->FilterLock);
        NdisFreeSpinLock(&a->TxLock);
        NdisFreeSpinLock(&a->RxLock);
        NdisFreeMemory(a, sizeof(R8153_ADAPTER), 0);
        return err;
    }

    R8153InitHardware(a);
    {
        ULONG macSum = a->PermMac[0] | a->PermMac[1] | a->PermMac[2] |
                       a->PermMac[3] | a->PermMac[4] | a->PermMac[5];
        if (a->DeviceGone || macSum == 0 || (a->PermMac[0] & 1u) != 0) {
            R8153UnconfigureUsb(a);
            NdisFreeSpinLock(&a->FilterLock);
            NdisFreeSpinLock(&a->TxLock);
            NdisFreeSpinLock(&a->RxLock);
            NdisFreeMemory(a, sizeof(R8153_ADAPTER), 0);
            return NDIS_STATUS_ADAPTER_NOT_FOUND;
        }
    }

    /* Optional registry NetworkAddress override via NDIS configuration */
    if (WrapperConfig) {
        NDIS_HANDLE cfgHandle = NULL;
        PVOID netAddr = NULL;
        UINT netAddrLen = 0;
        NdisOpenConfiguration(&status, &cfgHandle, WrapperConfig);
        if (status == NDIS_STATUS_SUCCESS && cfgHandle) {
            NdisReadNetworkAddress(&status, &netAddr, &netAddrLen, cfgHandle);
            if (status == NDIS_STATUS_SUCCESS && netAddr && netAddrLen == ETH_ADDR_LEN &&
                !(((const UCHAR *)netAddr)[0] & 1u)) {
                NdisMoveMemory(a->CurrMac, netAddr, ETH_ADDR_LEN);
                OcpWriteDword(a, MCU_TYPE_PLA, PLA_IDR,
                              ((ULONG)a->CurrMac[3] << 24) | ((ULONG)a->CurrMac[2] << 16) |
                              ((ULONG)a->CurrMac[1] << 8) | (ULONG)a->CurrMac[0]);
                OcpWriteWord(a, MCU_TYPE_PLA, PLA_IDR + 4,
                             ((USHORT)a->CurrMac[5] << 8) | (USHORT)a->CurrMac[4]);
            }
            NdisCloseConfiguration(cfgHandle);
        }
    }

    a->Running = TRUE;
    a->TxRunning = TRUE;
    a->InitComplete = TRUE;

    NdisMInitializeTimer(&a->LinkTimer, AdapterHandle, R8153LinkTimerDpc, a);
    NdisMSetPeriodicTimer(&a->LinkTimer, R8153_LINK_POLL_MS);
    a->TimerActive = TRUE;

    return NDIS_STATUS_SUCCESS;
}

NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
    NDIS_HANDLE wrapperHandle = NULL;
    NDIS_MINIPORT_CHARACTERISTICS mc;
    NDIS_STATUS status;

    NdisMInitializeWrapper(&wrapperHandle, DriverObject, RegistryPath, NULL);
    NdisZeroMemory(&mc, sizeof(mc));
    mc.MajorNdisVersion = 5;
    mc.MinorNdisVersion = 0;
    mc.InitializeHandler = R8153Initialize;
    mc.HaltHandler = R8153Halt;
    mc.ResetHandler = R8153Reset;
    mc.SendPacketsHandler = R8153SendPackets;
    mc.TransferDataHandler = R8153TransferData;
    mc.QueryInformationHandler = R8153QueryInfo;
    mc.SetInformationHandler = R8153SetInfo;

    status = NdisMRegisterMiniport(wrapperHandle, &mc, sizeof(mc));
    if (status != NDIS_STATUS_SUCCESS) {
        NdisTerminateWrapper(wrapperHandle, NULL);
    }
    return status;
}
