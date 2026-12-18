/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * i801_core.c - Portable Intel i801 / ICH SMBus Host Controller Core
 */
#include "i801_core.h"

int i801_init(i801_dev_t *dev, uint16_t io_base) {
    if (!dev || !io_base) {
        return I801_ERR_PARAM;
    }
    dev->io_base = io_base;
    /* Clear any sticky status flags and release hardware INUSE semaphore */
    osal_out8((uint16_t)(io_base + I801_SMBHSTSTS),
              (uint8_t)(I801_STS_FLAGS | I801_STS_INUSE));
    return I801_OK;
}

int i801_xfer(i801_dev_t *dev, uint8_t addr7, uint8_t read_write,
              uint8_t command, uint8_t protocol, uint16_t *data) {
    uint16_t base;
    uint8_t st = 0;
    uint8_t ctrl;
    uint32_t timeout;

    if (!dev || !dev->io_base) {
        return I801_ERR_PARAM;
    }
    base = dev->io_base;

    /* Wait for any prior transaction to finish before clearing sticky status */
    timeout = 5000u;
    while (timeout > 0u) {
        if (!(osal_in8((uint16_t)(base + I801_SMBHSTSTS)) & I801_STS_HOST_BUSY)) {
            break;
        }
        osal_udelay(10u);
        timeout--;
    }
    if (timeout == 0u) {
        return I801_ERR_BUSY;
    }

    /* Clear sticky completion/error status before starting */
    osal_out8((uint16_t)(base + I801_SMBHSTSTS), I801_STS_FLAGS);

    osal_out8((uint16_t)(base + I801_SMBHSTADD),
              (uint8_t)(((addr7 & 0x7Fu) << 1) | (read_write ? 1u : 0u)));
    osal_out8((uint16_t)(base + I801_SMBHSTCMD), command);

    switch (protocol) {
    case I801_PROTO_QUICK:
        ctrl = I801_CMD_QUICK;
        break;
    case I801_PROTO_BYTE:
        ctrl = I801_CMD_BYTE;
        if (!read_write) {
            osal_out8((uint16_t)(base + I801_SMBHSTCMD), (uint8_t)(data ? *data : 0u));
        }
        break;
    case I801_PROTO_BYTE_DATA:
        ctrl = I801_CMD_BYTE_DATA;
        if (!read_write) {
            osal_out8((uint16_t)(base + I801_SMBHSTDAT0), (uint8_t)(data ? *data : 0u));
        }
        break;
    case I801_PROTO_WORD_DATA:
        ctrl = I801_CMD_WORD_DATA;
        if (!read_write) {
            uint16_t val = data ? *data : 0u;
            osal_out8((uint16_t)(base + I801_SMBHSTDAT0), (uint8_t)(val & 0xFFu));
            osal_out8((uint16_t)(base + I801_SMBHSTDAT1), (uint8_t)(val >> 8));
        }
        break;
    default:
        return I801_ERR_PARAM;
    }

    /* Trigger SMBus transaction */
    osal_out8((uint16_t)(base + I801_SMBHSTCNT), (uint8_t)(ctrl | I801_CNT_START));

    timeout = 20000u;
    while (timeout > 0u) {
        st = osal_in8((uint16_t)(base + I801_SMBHSTSTS));
        if (!(st & I801_STS_HOST_BUSY) &&
            (st & (I801_STS_INTR | I801_STS_ERROR_FLAGS))) {
            break;
        }
        osal_udelay(10u);
        timeout--;
    }

    if (timeout == 0u) {
        osal_out8((uint16_t)(base + I801_SMBHSTCNT), I801_CNT_KILL);
        osal_udelay(100u);
        osal_out8((uint16_t)(base + I801_SMBHSTCNT), 0u);
        osal_out8((uint16_t)(base + I801_SMBHSTSTS),
                  (uint8_t)(I801_STS_FLAGS | I801_STS_INUSE));
        return I801_ERR_TIMEOUT;
    }

    if (st & I801_STS_ERROR_FLAGS) {
        osal_out8((uint16_t)(base + I801_SMBHSTSTS),
                  (uint8_t)(I801_STS_FLAGS | I801_STS_INUSE));
        return I801_ERR_DEV;
    }

    if (read_write && data) {
        if (protocol == I801_PROTO_BYTE || protocol == I801_PROTO_BYTE_DATA) {
            *data = osal_in8((uint16_t)(base + I801_SMBHSTDAT0));
        } else if (protocol == I801_PROTO_WORD_DATA) {
            *data = (uint16_t)osal_in8((uint16_t)(base + I801_SMBHSTDAT0)) |
                    ((uint16_t)osal_in8((uint16_t)(base + I801_SMBHSTDAT1)) << 8);
        }
    }

    /* Clear completion flags and release INUSE semaphore */
    osal_out8((uint16_t)(base + I801_SMBHSTSTS),
              (uint8_t)(I801_STS_FLAGS | I801_STS_INUSE));
    return I801_OK;
}
