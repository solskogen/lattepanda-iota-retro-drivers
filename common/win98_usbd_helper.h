/*
 * win98_usbd_helper.h - Pure-C USB descriptor/configuration URB helpers for Win98SE
 *
 * Replaces MinGW libusbd.a's broken undecorated USBD_ParseConfigurationDescriptorEx
 * and USBD_CreateConfigurationRequestEx imports (real Win98SE USBD.SYS exports
 * stdcall-decorated _USBD_*@N names, causing NTKERN.VXD Error Code 2 on load).
 */
#ifndef WIN98_USBD_HELPER_H
#define WIN98_USBD_HELPER_H

#ifndef W98_USBD_DEF_MAX_XFER
#ifdef USBD_DEFAULT_MAXIMUM_TRANSFER_SIZE
#define W98_USBD_DEF_MAX_XFER USBD_DEFAULT_MAXIMUM_TRANSFER_SIZE
#else
#define W98_USBD_DEF_MAX_XFER 65536UL
#endif
#endif

static __inline PUSB_INTERFACE_DESCRIPTOR
W98UsbdParseConfigurationDescriptorEx(PUSB_CONFIGURATION_DESCRIPTOR cfg,
                                      PVOID startPos,
                                      LONG ifaceNum,
                                      LONG altSetting,
                                      LONG ifaceClass,
                                      LONG ifaceSubClass,
                                      LONG ifaceProto) {
    const UCHAR *cur;
    const UCHAR *end;

    if (!cfg || !startPos || cfg->wTotalLength < sizeof(USB_CONFIGURATION_DESCRIPTOR)) {
        return NULL;
    }

    cur = (const UCHAR *)startPos;
    end = (const UCHAR *)cfg + cfg->wTotalLength;
    if (cur < (const UCHAR *)cfg || cur >= end) {
        return NULL;
    }

    while (cur + 2 <= end) {
        UCHAR bLen = cur[0];
        UCHAR bType = cur[1];
        if (bLen < 2 || cur + bLen > end) {
            break;
        }
        if (bType == USB_INTERFACE_DESCRIPTOR_TYPE &&
            bLen >= sizeof(USB_INTERFACE_DESCRIPTOR)) {
            PUSB_INTERFACE_DESCRIPTOR id = (PUSB_INTERFACE_DESCRIPTOR)cur;
            if ((ifaceNum == -1 || (LONG)id->bInterfaceNumber == ifaceNum) &&
                (altSetting == -1 || (LONG)id->bAlternateSetting == altSetting) &&
                (ifaceClass == -1 || (LONG)id->bInterfaceClass == ifaceClass) &&
                (ifaceSubClass == -1 || (LONG)id->bInterfaceSubClass == ifaceSubClass) &&
                (ifaceProto == -1 || (LONG)id->bInterfaceProtocol == ifaceProto)) {
                return id;
            }
        }
        cur += bLen;
    }
    return NULL;
}

static __inline PURB
W98UsbdCreateConfigurationRequestEx(PUSB_CONFIGURATION_DESCRIPTOR cfg,
                                    PUSBD_INTERFACE_LIST_ENTRY ifList) {
    ULONG totalSize;
    ULONG idx;
    PUCHAR raw;
    PURB urb;
    PUSBD_INTERFACE_INFORMATION info;

    if (!cfg || !ifList) {
        return NULL;
    }

    totalSize = FIELD_OFFSET(struct _URB_SELECT_CONFIGURATION, Interface);
    for (idx = 0; ifList[idx].InterfaceDescriptor != NULL; idx++) {
        PUSB_INTERFACE_DESCRIPTOR d = ifList[idx].InterfaceDescriptor;
        ULONG ifaceSz = (ULONG)FIELD_OFFSET(USBD_INTERFACE_INFORMATION, Pipes) +
                        (ULONG)d->bNumEndpoints * (ULONG)sizeof(USBD_PIPE_INFORMATION);
        totalSize += ifaceSz;
    }
    if (totalSize < sizeof(struct _URB_SELECT_CONFIGURATION)) {
        totalSize = sizeof(struct _URB_SELECT_CONFIGURATION);
    }

    raw = (PUCHAR)ExAllocatePool(NonPagedPool, totalSize);
    if (!raw) {
        return NULL;
    }
    for (idx = 0; idx < totalSize; idx++) {
        raw[idx] = 0;
    }

    urb = (PURB)raw;
    urb->UrbHeader.Length = (USHORT)totalSize;
    urb->UrbHeader.Function = URB_FUNCTION_SELECT_CONFIGURATION;
    urb->UrbSelectConfiguration.ConfigurationDescriptor = cfg;

    info = &urb->UrbSelectConfiguration.Interface;
    for (idx = 0; ifList[idx].InterfaceDescriptor != NULL; idx++) {
        PUSB_INTERFACE_DESCRIPTOR d = ifList[idx].InterfaceDescriptor;
        ULONG ifaceSz = (ULONG)FIELD_OFFSET(USBD_INTERFACE_INFORMATION, Pipes) +
                        (ULONG)d->bNumEndpoints * (ULONG)sizeof(USBD_PIPE_INFORMATION);
        UCHAR ep;

        info->Length = (USHORT)ifaceSz;
        info->InterfaceNumber = d->bInterfaceNumber;
        info->AlternateSetting = d->bAlternateSetting;
        info->NumberOfPipes = d->bNumEndpoints;
        for (ep = 0; ep < d->bNumEndpoints; ep++) {
            info->Pipes[ep].MaximumTransferSize = W98_USBD_DEF_MAX_XFER;
        }
        ifList[idx].Interface = info;
        info = (PUSBD_INTERFACE_INFORMATION)((PUCHAR)info + ifaceSz);
    }

    return urb;
}

#endif /* WIN98_USBD_HELPER_H */
