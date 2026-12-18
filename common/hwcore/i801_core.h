/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * i801_core.h - Portable Intel i801 / ICH SMBus Host Controller Core
 *
 * Reference: Linux drivers/i2c/busses/i2c-i801.c
 * Shared by drivers/smbus_i801/i801smb98.c and tests/qemu/test_i801.c.
 *
 * Rules: no OS headers, no internal locking, no floating point, no 64-bit div.
 */
#ifndef HWCORE_I801_CORE_H
#define HWCORE_I801_CORE_H

#include "osal.h"
#include <stdint.h>

/* i801 SMBus I/O register offsets */
#define I801_SMBHSTSTS          0x00u
#define I801_SMBHSTCNT          0x02u
#define I801_SMBHSTCMD          0x03u
#define I801_SMBHSTADD          0x04u
#define I801_SMBHSTDAT0         0x05u
#define I801_SMBHSTDAT1         0x06u
#define I801_SMBBLKDAT          0x07u
#define I801_SMBPEC             0x08u
#define I801_SMBAUXSTS          0x0Cu
#define I801_SMBAUXCTL          0x0Du

/* PCI Configuration offset 0x40 (HOSTC) */
#define I801_SMBHSTCFG          0x40u
#define I801_SMBHSTCFG_HST_EN   0x01u

/* SMBHSTSTS bits */
#define I801_STS_BYTE_DONE      0x80u
#define I801_STS_INUSE          0x40u
#define I801_STS_SMBALERT       0x20u
#define I801_STS_FAILED         0x10u
#define I801_STS_BUS_ERR        0x08u
#define I801_STS_DEV_ERR        0x04u
#define I801_STS_INTR           0x02u
#define I801_STS_HOST_BUSY      0x01u
#define I801_STS_ERROR_FLAGS    (I801_STS_FAILED | I801_STS_BUS_ERR | I801_STS_DEV_ERR)
#define I801_STS_FLAGS          (I801_STS_BYTE_DONE | I801_STS_INTR | I801_STS_ERROR_FLAGS)

/* SMBHSTCNT bits */
#define I801_CNT_START          0x40u
#define I801_CNT_KILL           0x02u
#define I801_CMD_QUICK          0x00u
#define I801_CMD_BYTE           0x04u
#define I801_CMD_BYTE_DATA      0x08u
#define I801_CMD_WORD_DATA      0x0Cu
#define I801_CMD_BLOCK_DATA     0x14u

/* Logical transaction protocol IDs */
#define I801_PROTO_QUICK        0u
#define I801_PROTO_BYTE         1u
#define I801_PROTO_BYTE_DATA    2u
#define I801_PROTO_WORD_DATA    3u

/* Core return status codes */
#define I801_OK                 0
#define I801_ERR_PARAM          (-1)
#define I801_ERR_BUSY           (-2)
#define I801_ERR_TIMEOUT        (-3)
#define I801_ERR_DEV            (-4)

typedef struct i801_dev {
    uint16_t io_base;
} i801_dev_t;

int i801_init(i801_dev_t *dev, uint16_t io_base);
int i801_xfer(i801_dev_t *dev, uint8_t addr7, uint8_t read_write,
              uint8_t command, uint8_t protocol, uint16_t *data);

#endif /* HWCORE_I801_CORE_H */
