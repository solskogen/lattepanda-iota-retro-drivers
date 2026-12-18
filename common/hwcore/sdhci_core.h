/*
 * sdhci_core.h - Portable SDHCI + eMMC 4.x/5.x Host Controller Core
 *
 * Ported from Linux v6.12 (GPL-2.0):
 *   - drivers/mmc/host/sdhci.h
 *   - drivers/mmc/host/sdhci.c
 *   - drivers/mmc/host/sdhci-pci-core.c (Intel GLK/ADL-N eMMC handling)
 *   - drivers/mmc/core/mmc.c
 *   - include/linux/mmc/mmc.h
 *
 * Target environments:
 *   - Bare-metal i386 QEMU test harness (tests/qemu/test_emmc.c)
 *   - Windows 98 / 98SE IOS SCSIPORT miniport (drivers/emmc_sdhci/emmc98.c)
 *
 * Rules: no OS headers, no locking, no floating point, no 64-bit division.
 */
#ifndef HWCORE_SDHCI_CORE_H
#define HWCORE_SDHCI_CORE_H

#include "osal.h"
#include <stdint.h>
#include <stddef.h>

/* ---- SDHCI Standard MMIO Registers (Linux drivers/mmc/host/sdhci.h) ----- */
#define SDHCI_DMA_ADDRESS           0x00u
#define SDHCI_ARGUMENT2             0x00u
#define SDHCI_BLOCK_SIZE            0x04u
#define  SDHCI_MAKE_BLKSZ(dma, bsz) ((uint16_t)((((dma) & 0x7u) << 12) | ((bsz) & 0xFFFu)))
#define SDHCI_BLOCK_COUNT           0x06u
#define SDHCI_ARGUMENT              0x08u
#define SDHCI_TRANSFER_MODE         0x0Cu
#define  SDHCI_TRNS_DMA             0x0001u
#define  SDHCI_TRNS_BLK_CNT_EN      0x0002u
#define  SDHCI_TRNS_AUTO_CMD12      0x0004u
#define  SDHCI_TRNS_AUTO_CMD23      0x0008u
#define  SDHCI_TRNS_READ            0x0010u
#define  SDHCI_TRNS_MULTI           0x0020u

#define SDHCI_COMMAND               0x0Eu
#define  SDHCI_CMD_RESP_NONE        0x00u
#define  SDHCI_CMD_RESP_LONG        0x01u
#define  SDHCI_CMD_RESP_SHORT       0x02u
#define  SDHCI_CMD_RESP_SHORT_BUSY  0x03u
#define  SDHCI_CMD_CRC              0x08u
#define  SDHCI_CMD_INDEX            0x10u
#define  SDHCI_CMD_DATA             0x20u
#define  SDHCI_CMD_ABORTCMD         0xC0u
#define  SDHCI_MAKE_CMD(c, f)       ((uint16_t)((((uint16_t)(c) & 0x3Fu) << 8) | ((f) & 0xFFu)))

#define SDHCI_RESPONSE              0x10u
#define SDHCI_BUFFER                0x20u

#define SDHCI_PRESENT_STATE         0x24u
#define  SDHCI_CMD_INHIBIT          0x00000001u
#define  SDHCI_DATA_INHIBIT         0x00000002u
#define  SDHCI_SPACE_AVAILABLE      0x00000400u
#define  SDHCI_DATA_AVAILABLE       0x00000800u
#define  SDHCI_DATA_0_LVL_MASK      0x00100000u

#define SDHCI_HOST_CONTROL          0x28u
#define  SDHCI_CTRL_LED             0x01u
#define  SDHCI_CTRL_4BITBUS         0x02u
#define  SDHCI_CTRL_HISPD           0x04u
#define  SDHCI_CTRL_DMA_MASK        0x18u
#define  SDHCI_CTRL_SDMA            0x00u
#define  SDHCI_CTRL_ADMA1           0x08u
#define  SDHCI_CTRL_ADMA32          0x10u
#define  SDHCI_CTRL_ADMA64          0x18u
#define  SDHCI_CTRL_8BITBUS         0x20u

#define SDHCI_POWER_CONTROL         0x29u
#define  SDHCI_POWER_ON             0x01u
#define  SDHCI_POWER_180            0x0Au
#define  SDHCI_POWER_300            0x0Cu
#define  SDHCI_POWER_330            0x0Eu

#define SDHCI_BLOCK_GAP_CONTROL     0x2Au
#define SDHCI_WAKE_UP_CONTROL       0x2Bu

#define SDHCI_CLOCK_CONTROL         0x2Cu
#define  SDHCI_DIVIDER_SHIFT        8u
#define  SDHCI_DIVIDER_HI_SHIFT     6u
#define  SDHCI_DIV_MASK             0xFFu
#define  SDHCI_DIV_MASK_LEN         8u
#define  SDHCI_DIV_HI_MASK          0x300u
#define  SDHCI_CLOCK_CARD_EN        0x0004u
#define  SDHCI_CLOCK_INT_STABLE     0x0002u
#define  SDHCI_CLOCK_INT_EN         0x0001u

#define SDHCI_TIMEOUT_CONTROL       0x2Eu

#define SDHCI_SOFTWARE_RESET        0x2Fu
#define  SDHCI_RESET_ALL            0x01u
#define  SDHCI_RESET_CMD            0x02u
#define  SDHCI_RESET_DATA           0x04u

#define SDHCI_INT_STATUS            0x30u
#define SDHCI_INT_ENABLE            0x34u
#define SDHCI_SIGNAL_ENABLE         0x38u
#define  SDHCI_INT_RESPONSE         0x00000001u
#define  SDHCI_INT_DATA_END         0x00000002u
#define  SDHCI_INT_BLK_GAP          0x00000004u
#define  SDHCI_INT_DMA_END          0x00000008u
#define  SDHCI_INT_SPACE_AVAIL      0x00000010u
#define  SDHCI_INT_DATA_AVAIL       0x00000020u
#define  SDHCI_INT_ERROR            0x00008000u
#define  SDHCI_INT_TIMEOUT          0x00010000u
#define  SDHCI_INT_CRC              0x00020000u
#define  SDHCI_INT_END_BIT          0x00040000u
#define  SDHCI_INT_INDEX            0x00080000u
#define  SDHCI_INT_DATA_TIMEOUT     0x00100000u
#define  SDHCI_INT_DATA_CRC         0x00200000u
#define  SDHCI_INT_DATA_END_BIT     0x00400000u
#define  SDHCI_INT_BUS_POWER        0x00800000u
#define  SDHCI_INT_AUTO_CMD_ERR     0x01000000u
#define  SDHCI_INT_ADMA_ERROR       0x02000000u
#define  SDHCI_INT_ERROR_MASK       0xFFFF8000u
#define  SDHCI_INT_ERR_ENABLE_MASK  0x03FF0000u
#define  SDHCI_INT_NORMAL_ENABLE    (SDHCI_INT_RESPONSE | SDHCI_INT_DATA_END | \
                                     SDHCI_INT_DMA_END | SDHCI_INT_SPACE_AVAIL | \
                                     SDHCI_INT_DATA_AVAIL)
#define  SDHCI_INT_ENABLE_MASK      (SDHCI_INT_NORMAL_ENABLE | SDHCI_INT_ERR_ENABLE_MASK)

#define SDHCI_AUTO_CMD_STATUS       0x3Cu

#define SDHCI_HOST_CONTROL2         0x3Eu
#define  SDHCI_CTRL_UHS_MASK        0x0007u
#define  SDHCI_CTRL_UHS_SDR12       0x0000u
#define  SDHCI_CTRL_UHS_SDR25       0x0001u
#define  SDHCI_CTRL_VDD_180         0x0008u
#define  SDHCI_CTRL_V4_MODE         0x1000u
#define  SDHCI_CTRL_64BIT_ADDR      0x2000u
#define  SDHCI_CTRL_PRESET_VAL_EN   0x8000u

#define SDHCI_CAPABILITIES          0x40u
#define  SDHCI_CAN_DO_8BIT          0x00040000u
#define  SDHCI_CAN_DO_ADMA2         0x00080000u
#define  SDHCI_CAN_DO_HISPD         0x00200000u
#define  SDHCI_CAN_DO_SDMA          0x00400000u
#define  SDHCI_CAN_VDD_330          0x01000000u
#define  SDHCI_CAN_VDD_300          0x02000000u
#define  SDHCI_CAN_VDD_180          0x04000000u

#define SDHCI_CAPABILITIES_1        0x44u
#define SDHCI_ADMA_ERROR            0x54u
#define SDHCI_ADMA_ADDRESS          0x58u
#define SDHCI_ADMA_ADDRESS_HI       0x5Cu

/* Intel ADL-N / GLK vendor register (sdhci-pci-core.c) */
#define SDHCI_INTEL_HS400_ES_REG    0x78u
#define  SDHCI_INTEL_HS400_ES_BIT   0x00000001u

#define SDHCI_HOST_VERSION          0xFEu
#define  SDHCI_SPEC_VER_MASK        0x00FFu
#define  SDHCI_SPEC_100             0u
#define  SDHCI_SPEC_200             1u
#define  SDHCI_SPEC_300             2u
#define  SDHCI_SPEC_400             3u

/* ---- eMMC Commands & Constants (Linux include/linux/mmc/mmc.h) ---------- */
#define MMC_GO_IDLE_STATE           0u
#define MMC_SEND_OP_COND            1u
#define MMC_ALL_SEND_CID            2u
#define MMC_SET_RELATIVE_ADDR       3u
#define MMC_SWITCH                  6u
#define MMC_SELECT_CARD             7u
#define MMC_SEND_EXT_CSD            8u
#define MMC_SEND_CSD                9u
#define MMC_STOP_TRANSMISSION       12u
#define MMC_SEND_STATUS             13u
#define MMC_SET_BLOCKLEN            16u
#define MMC_READ_SINGLE_BLOCK       17u
#define MMC_READ_MULTIPLE_BLOCK     18u
#define MMC_SET_BLOCK_COUNT         23u
#define MMC_WRITE_BLOCK             24u
#define MMC_WRITE_MULTIPLE_BLOCK    25u

/* MMC R1 Card Status bits */
#define MMC_R1_OUT_OF_RANGE         (1u << 31)
#define MMC_R1_ADDRESS_ERROR        (1u << 30)
#define MMC_R1_BLOCK_LEN_ERROR      (1u << 29)
#define MMC_R1_WP_VIOLATION         (1u << 26)
#define MMC_R1_COM_CRC_ERROR        (1u << 23)
#define MMC_R1_ILLEGAL_COMMAND      (1u << 22)
#define MMC_R1_CARD_ECC_FAILED      (1u << 21)
#define MMC_R1_CC_ERROR             (1u << 20)
#define MMC_R1_ERROR                (1u << 19)
#define MMC_R1_STATUS_ERR_MASK      0xFDF90000u
#define MMC_R1_CURRENT_STATE(x)     (((x) >> 9) & 0x0Fu)
#define MMC_R1_READY_FOR_DATA       (1u << 8)
#define MMC_R1_SWITCH_ERROR         (1u << 7)

#define MMC_R1_STATE_TRAN           4u
#define MMC_R1_STATE_DATA           5u
#define MMC_R1_STATE_RCV            6u
#define MMC_R1_STATE_PRG            7u

/* EXT_CSD indices & values */
#define EXT_CSD_FLUSH_CACHE         32u
#define EXT_CSD_BUS_WIDTH           183u
#define EXT_CSD_HS_TIMING           185u
#define EXT_CSD_REV                 192u
#define EXT_CSD_CARD_TYPE           196u
#define EXT_CSD_SEC_CNT             212u
#define EXT_CSD_GENERIC_CMD6_TIME   248u

#define EXT_CSD_BUS_WIDTH_1         0u
#define EXT_CSD_BUS_WIDTH_4         1u
#define EXT_CSD_BUS_WIDTH_8         2u

#define EXT_CSD_TIMING_BC           0u
#define EXT_CSD_TIMING_HS           1u

#define EXT_CSD_CARD_TYPE_HS_26     (1u << 0)
#define EXT_CSD_CARD_TYPE_HS_52     (1u << 1)

/* CMD6 SWITCH access mode: Write Byte = 3 */
#define MMC_SWITCH_MODE_WRITE_BYTE  3u

/* ---- ADMA2 32-bit Descriptor Format ------------------------------------- */
#define SDHCI_SECTOR_SIZE           512u
#define SDHCI_ADMA2_ALIGN           4u
#define SDHCI_ADMA2_DESC_SZ         8u
#define SDHCI_ADMA2_MAX_DESC_LEN    65536u
#define SDHCI_ADMA2_MAX_DESCS       128u

#define ADMA2_ATTR_VALID            0x0001u
#define ADMA2_ATTR_END              0x0002u
#define ADMA2_ATTR_INT              0x0004u
#define ADMA2_ATTR_ACT_NOP          0x0000u
#define ADMA2_ATTR_ACT_TRAN         0x0020u
#define ADMA2_TRAN_VALID            (ADMA2_ATTR_ACT_TRAN | ADMA2_ATTR_VALID)

typedef struct sdhci_adma2_desc {
    uint16_t attr;
    uint16_t len;   /* 16-bit byte length; 0 means 65536 bytes */
    uint32_t addr;  /* 32-bit physical address (4-byte aligned) */
} __attribute__((packed)) sdhci_adma2_desc_t;

typedef struct sdhci_sg_entry {
    uint32_t phys_addr;
    uint32_t len;
} sdhci_sg_entry_t;

/* ---- Quirk flags -------------------------------------------------------- */
#define SDHCI_QUIRK_INTEL_EMMC       (1u << 0) /* Intel GLK/ADL-N power retry, SDR25 for HS, HS400_ES clear */
#define SDHCI_QUIRK_ASYNC_DEFER_READY (1u << 1) /* Defer write CMD13 busy polling & error recovery out of IRQ */

/* ---- Error codes -------------------------------------------------------- */
#define SDHCI_OK                    0
#define SDHCI_ERR_TIMEOUT           (-1)
#define SDHCI_ERR_CMD               (-2)
#define SDHCI_ERR_DATA              (-3)
#define SDHCI_ERR_ADMA              (-4)
#define SDHCI_ERR_CARD              (-5)
#define SDHCI_ERR_PARAM             (-6)
#define SDHCI_ERR_NOMEM             (-7)
#define SDHCI_ERR_BUSY              (-8)

/* ---- Host Controller Context -------------------------------------------- */
typedef struct sdhci_host {
    volatile void      *mmio;
    uint32_t            quirks;

    uint8_t             spec_version;
    uint32_t            caps;
    uint32_t            caps1;
    uint32_t            base_clk_hz;
    uint32_t            cur_clk_hz;

    uint8_t             bus_width;      /* 1, 4, or 8 */
    uint8_t             high_speed;     /* 0 = BC (<=26MHz), 1 = HS (up to 52MHz) */
    uint8_t             use_adma2;      /* 1 if ADMA2 descriptor table ready & supported */
    uint8_t             high_capacity;  /* 1 if OCR bit 30 (sector addressing) */
    uint8_t             card_ready;     /* 1 after successful init */

    uint16_t            rca;
    uint32_t            ocr;
    uint32_t            cid[4];
    uint32_t            csd[4];
    uint32_t            sector_count;
    uint32_t            cmd6_timeout_ms;
    uint8_t             ext_csd[512];

    /* ADMA2 descriptor table (8-byte aligned, physically contiguous, < 4GB) */
    sdhci_adma2_desc_t *adma_desc;
    uint32_t            adma_desc_phys;
    uint32_t            adma_max_descs;
    uint8_t             adma_owned;

    /* Async transfer state (used by sdhci_start_adma_sg / sdhci_handle_irq) */
    uint8_t             async_active;
    uint8_t             async_is_write;
    uint8_t             async_wait_ready;
    uint8_t             async_need_recovery;
    uint16_t            async_blocks;
    uint32_t            async_lba;
    uint32_t            last_int_status;
    uint32_t            last_adma_err;
    uint32_t            last_acmd_err;
    uint32_t            last_r1_status;
} sdhci_host_t;

/* ---- Public API --------------------------------------------------------- */

/* Zero and bind MMIO base + quirks before calling sdhci_attach_adma / sdhci_init. */
void sdhci_host_setup(sdhci_host_t *host, volatile void *mmio, uint32_t quirks);

/* Optional: provide caller-owned physically contiguous ADMA2 descriptor table
 * (e.g., from Win98 ScsiPortGetUncachedExtension). Must be 8-byte aligned.
 * If not called before sdhci_init(), sdhci_init() allocates one via osal_dma_alloc(). */
void sdhci_attach_adma(sdhci_host_t *host, sdhci_adma2_desc_t *va,
                       uint32_t phys_addr, uint32_t max_descs);

/* Full controller reset + eMMC card initialization (CMD0/1/2/3/9/7/8/6). */
int  sdhci_init(sdhci_host_t *host);

/* Release resources allocated by sdhci_init() (e.g., owned ADMA2 table). */
void sdhci_shutdown(sdhci_host_t *host);

/* Synchronous block read/write via ADMA2 (using caller-built physical SG list). */
int  sdhci_rw_adma_sg(sdhci_host_t *host, int is_write, uint32_t lba,
                      uint16_t blocks, const sdhci_sg_entry_t *sg,
                      uint32_t sg_count);

/* Synchronous block read/write via ADMA2 (convenience wrapper using osal_virt_to_phys
 * and splitting at 4KB page boundaries). */
int  sdhci_rw_adma(sdhci_host_t *host, int is_write, uint32_t lba,
                   uint16_t blocks, void *buf);

/* Synchronous block read/write via PIO (fallback path, works for any alignment). */
int  sdhci_rw_pio(sdhci_host_t *host, int is_write, uint32_t lba,
                  uint16_t blocks, void *buf);

/* Asynchronous ADMA2 start (for Win98 HwStartIo): arms IRQ and issues command.
 * Returns SDHCI_OK when transfer is in flight; caller completes on sdhci_handle_irq(). */
int  sdhci_start_adma_sg(sdhci_host_t *host, int is_write, uint32_t lba,
                         uint16_t blocks, const sdhci_sg_entry_t *sg,
                         uint32_t sg_count);

/* Interrupt handler (for Win98 HwInterrupt or QEMU async poll test):
 * Returns 1 if the controller had pending interrupt(s), 0 if not our interrupt.
 * When the active async transfer finishes (success or error), sets *completed_out = 1
 * and *xfer_status_out = SDHCI_OK or SDHCI_ERR_*. */
int  sdhci_handle_irq(sdhci_host_t *host, int *completed_out, int *xfer_status_out);

/* Abort an in-flight async transfer and reset CMD/DATA lines. */
void sdhci_abort_async(sdhci_host_t *host);

/* Query card status via CMD13 and wait until card is in TRAN + READY_FOR_DATA. */
int  sdhci_wait_card_ready(sdhci_host_t *host, uint32_t timeout_ms);

/* Non-blocking/bounded single CMD13 poll: returns 1 if TRAN+ready, 0 if busy, < 0 on error. */
int  sdhci_poll_card_ready_once(sdhci_host_t *host);

/* Flush eMMC internal cache (if supported; no-op/OK if unsupported). */
int  sdhci_flush_cache(sdhci_host_t *host);

#endif /* HWCORE_SDHCI_CORE_H */
