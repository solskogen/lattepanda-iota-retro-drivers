# Windows 98 / 98SE USB Mass Storage + IOS Disk Subsystem Design

## 1. Overview & Architectural Choice

Windows 98SE does not ship with a native USB Mass Storage driver or Windows ME's `NTMAP.SYS` / `NTMAPHLP.PDR` WDM-to-IOS mapper. To give USB flash drives and multi-LUN card readers genuine Windows 98 drive letters (FAT16/FAT32, read & write, boot-time AND hot-plug/surprise-removal) on stock Windows 98SE, we implement a clean two-layer architecture:

```
  Explorer / VFAT / IFSMGR (FAT16 / FAT32)
                    │
             Windows 98 IOS
                    │  (AEP_* / IOR_* / ISP_*)
     ┌──────────────┴──────────────┐
     │  usbmsc98.pdr (32-bit LE)   │  \WINDOWS\SYSTEM\IOSUBSYS\usbmsc98.pdr
     │  Open Watcom v2 VxD/PDR     │  DDB "USBMSC98", DRP_MISC_PD, DRP_FC_DYNALOAD
     └──────────────┬──────────────┘
                    │  Ring-0 __cdecl bridge (USBMSC_BRIDGE_TABLE)
                    │  Rendezvous: VMM Get_DDB(0, "USBMSC98") -> DDB_Reference_Data -> DRP_reference_data
     ┌──────────────┴──────────────┐
     │  usbsto98.sys (32-bit PE)  │  \WINDOWS\SYSTEM32\DRIVERS\usbsto98.sys
     │  MinGW WDM 1.0 + usb_bot.c  │  Serialized per-device FIFO + ExQueueWorkItem
     └──────────────┬──────────────┘
                    │  IOCTL_INTERNAL_USB_SUBMIT_URB
             xhci98.sys / USBD
                    │
        USB Mass Storage BOT Devices
  (Samsung FIT 090C:1000, Genesys 05E3:0761, Class 08/06/50)
```

### Why a Native IOS Port Driver (`usbmsc98.pdr`) Instead of a SCSIPORT Virtual Miniport (`.mpd`)?

| Criterion | Native IOS `.pdr` (`usbmsc98.pdr`) | Virtual SCSIPORT `.mpd` |
|---|---|---|
| Dynamic hot-plug & surprise removal | Native via `ISP_CREATE_DCB` + `ISP_ASSOCIATE_DCB` / `ISP_DESTROY_DCB` (broadcasts `DBT_DEVICEARRIVAL` / `DBT_DEVICEREMOVECOMPLETE`) | `SCSIPORT.PDR` probes fixed bus at adapter init; poor hot-plug support |
| Async WDM I/O completion | Native: `UsbmscRequest` submits non-blocking to WDM FIFO and completes IOP asynchronously via `IopCallback` from NTKERN worker | `HwStartIo` runs under SCSIPORT spinlock/critical section; completion must be polled via `RequestTimerCall` |
| Partition / Superfloppy support | Handles both MBR primary FAT partitions and unpartitioned FAT12/16/32 superfloppy USB sticks cleanly | Relies on `DISKTSD` boot-time scan |
| Stock Win98SE compatibility | Zero dependency on WinME `NTMAP.SYS`/`NTMAPHLP.PDR`; standard `\WINDOWS\SYSTEM\IOSUBSYS` PDR | Requires virtual PnP SCSIAdapter DevNode |

## 2. Portable Bulk-Only Transport Core (`common/hwcore/usb_bot.{c,h}`)

Modelled on Linux v6.12 `drivers/usb/storage/transport.c` and `protocol.c` (GPL-2.0):
- **OS-independent**: includes only `osal.h`, `<stdint.h>`, `<stddef.h>`; zero locking, zero floating point, zero 64-bit division.
- **Transport vtable (`usb_bot_ops_t`)**: `bulk_out`, `bulk_in`, `control`, `clear_halt`.
- **Wire framing**: 31-byte packed CBW (`0x43425355` `'USBC'`) and 13-byte packed CSW (`0x53425355` `'USBS'`), verified with compile-time size assertions.
- **Error & Recovery paths**:
  - **Get Max LUN (`0xFE`)**: `bmRequestType=0xA1`, `wValue=0`, `wIndex=iface`, `wLength=1`; STALL or invalid (>= 16) falls back cleanly to `max_lun = 0`.
  - **Data-stage STALL**: clears HALT on the stalled data pipe (`clear_halt`) and proceeds to fetch CSW per BOT 1.0 §§6.7.2–6.7.3.
  - **CSW STALL / ZLP / Skipped-data-phase**: retries 0-byte ZLP before CSW; on CSW STALL clears Bulk-IN HALT and retries CSW once; detects 13-byte CSW returned during short Bulk-IN data stage.
  - **BOT Reset Recovery**: triggered on CBW failure, fatal data error, double CSW STALL, bad CSW signature/tag, or `bCSWStatus == 2` (Phase Error). Executes class request `0xFF` (`bmRequestType=0x21`, `wValue=0`, `wIndex=iface`, `wLength=0`) -> `reset_delay_ms` -> `clear_halt(Bulk-IN)` -> `clear_halt(Bulk-OUT)`.
  - **Auto-Sense & Retries**: on `bCSWStatus == 1`, automatically issues `REQUEST SENSE (0x03, 18 bytes)`, parses fixed (0x70/0x71) and descriptor (0x72/0x73) sense formats, retries on `UNIT ATTENTION (0x06)` / `BECOMING READY (0x02/0x04/0x01)`, and fails immediately on `MEDIUM NOT PRESENT (0x02/0x3A)`, `DATA PROTECT (0x07/0x27)`, or `ILLEGAL REQUEST (0x05)`.
  - **SCSI commands**: `INQUIRY`, `TEST UNIT READY`, `REQUEST SENSE`, `READ CAPACITY(10)`, `READ(10)` (chunked at 32 KB), `WRITE(10)` (chunked at 32 KB), `MODE SENSE(6)` (WP bit), `PREVENT ALLOW MEDIUM REMOVAL`, plus `usb_bot_probe_lun()` and `usb_bot_parse_partitions()`.

## 3. Windows 98 IOS ABI Structure Layouts (`drivers/usb_storage/win98_ios.h`)

All structures are `#pragma pack(1)` and verified with compile-time `IOS_STATIC_ASSERT` checks:

| Structure | Size | Key Verified Offsets |
|---|---|---|
| `VXD_DDB` | `0x50` (80 B) | `+0x0C` `DDB_Name[8]`, `+0x18` `DDB_Control_Proc`, `+0x2C` `DDB_Reference_Data` (`&g_UsbmscDrp`) |
| `IOS_DRP` | `0x38` (56 B) | `+0x00` eye-catcher, `+0x08` `DRP_LGN` (`DRP_MISC_PD = 1<<19`), `+0x0C` `DRP_aer`, `+0x10` `DRP_ilb`, `+0x26` `DRP_feature_code` (`DRP_FC_DYNALOAD`), `+0x2C` `DRP_reg_result`, `+0x2E` `DRP_reference_data` (`&g_UsbmscBridge`) |
| `IOS_ILB` | `0x34` (52 B) | `+0x00` `ILB_service` (`__cdecl` ISP dispatcher) |
| `IOS_AEP_HDR` | `0x0C` (12 B) | `+0x00` `AEP_func`, `+0x02` `AEP_result`, `+0x04` `AEP_ddb`, `+0x08` `AEP_lgn`; `AEP_d_c_dcb` / `AEP_i_d_dcb` at `+0x0C` |
| `IOS_DCB_COMMON` | `0x50` (80 B) | `+0x00` `DCB_physical_dcb`, `+0x10` `DCB_next_logical_dcb`, `+0x14` `DCB_drive_lttr_equiv`, `+0x1C` `DCB_dmd_flags`, `+0x20` `DCB_device_flags`, `+0x28` `DCB_Partition_Start`, `+0x3C` `DCB_apparent_blk_shift`, `+0x3E` `DCB_sig` (`0x4342`), `+0x40` `DCB_device_type` |
| `IOS_DCB` | extends `DCB_COMMON` | `+0x50` `DCB_max_xfer_len` (32768), `+0x54` `DCB_actual_sector_cnt`, `+0x5C` `DCB_actual_blk_size`, `+0x77` `DCB_max_sg_elements` (16), `+0x8A` `DCB_vendor_id`, `+0xBA` `DCB_unit_on_ctl`, `+0xBB` `DCB_Port_Specific` (slot ID) |
| `IOS_IOR` | embedded in `IOP` | `+0x04` `IOR_func`, `+0x06` `IOR_status`, `+0x08` `IOR_flags`, `+0x10` `IOR_start_addr`, `+0x18` `IOR_xfer_count`, `+0x1C` `IOR_buffer_ptr` |
| `IOS_IOP` | wraps `IOR` | `+0x04` `IOP_physical_dcb`, `+0x08` `IOP_original_dcb`, `+0x14` `IOP_callback_ptr`, `+0x64` `IOP_ior` |
| `IOS_BD_SG` | `0x08` (8 B) | `+0x00` `BD_SG_Count` (sectors), `+0x04` `BD_SG_Buffer_Ptr` (Ring-0 linear VA; logical SGD because `DCB_dmd_phys_sgd` is 0) |
| `IOS_ISP_*` | 8–24 B | `ISP_CREATE_DDB` (0, 12B), `ISP_CREATE_DCB` (1, 12B), `ISP_INSERT_CALLDOWN` (5, 24B), `ISP_ASSOCIATE_DCB` (6, 12B), `ISP_DESTROY_DCB` (10, 8B) |

### VxD Dynamic Link Calls Used by `usbmsc98.pdr`
- `IOS_Register` (`INT 20h; DD 0x00100007`) — registers `g_UsbmscDrp` (`DRP_LGN = DRP_MISC_PD`, `DRP_feature_code = DRP_FC_DYNALOAD`).
- `_SHELL_CallAtAppyTime` (`INT 20h; DD 0x0017000E`) — schedules `UsbmscAppyMount` / `UsbmscAppyUnmount` at Ring-0 Appy Time (`CAAFL_RING0 = 1`) because `ISP_CREATE_DCB` / `ISP_ASSOCIATE_DCB` / `ISP_DESTROY_DCB` are Appy-Time-only services.

## 4. Ring-0 Rendezvous & Concurrency (`drivers/usb_storage/usbmsc_bridge.h`)

1. **Rendezvous**: Both `usbmsc98.pdr` and `usbsto98.sys` execute in Windows 98's single flat Ring-0 32-bit address space. `usbmsc98.pdr` sets `USBMSC98_DDB.DDB_Reference_Data = &g_UsbmscDrp` and `g_UsbmscDrp.DRP_reference_data = &g_UsbmscBridge`. When `usbsto98.sys` starts a USB storage device, it executes a 17-byte `NonPagedPool` stub calling `VMM_Get_DDB` (`INT 20h; DD 0x00010146`, `EAX=0`, `EDI="USBMSC98"`), walks `DDB_Reference_Data -> DRP_reference_data`, validates the DDB name, bridge magic (`'U98B'`), version (`0x00010000`), and size.
   - Using a writable `NonPagedPool` stub ensures VMM can patch `INT 20h` in place without modifying PE32 `.text`, and adds **zero** non-whitelisted PE imports to `usbsto98.sys`.
   - If `usbmsc98.pdr` is not loaded, `usbsto98.sys` degrades gracefully (stays loaded and serves WDM IOCTLs).
2. **ABI Safety**: Every function pointer in `USBMSC_BRIDGE_TABLE` and `USBMSC_LUN_DESC` is explicitly `__cdecl`, matching both Open Watcom (`wcc386 -ecc`) and MinGW (`i686-w64-mingw32-gcc`).
3. **Non-Blocking IOS -> Serialized WDM Worker**:
   - `UsbmscRequest(IOP *)` validates LBA bounds, adds `DCB_Partition_Start` when `IORF_LOGICAL_START_SECTOR` is set (and `IORF_PARTITION_BIAS_ADDED` is clear), flattens up to 16 `IOS_BD_SG` entries into `USBMSC_IO_REQ`, and calls `wdm_submit_io()`.
   - `StorBridgeSubmitIo()` never blocks: it enqueues a `USBSTOR_IO_NODE` onto the device's `KSPIN_LOCK`-protected FIFO and schedules `StorWorkerRoutine` via `ExQueueWorkItem(..., DelayedWorkQueue)`.
   - `StorWorkerRoutine()` runs at `PASSIVE_LEVEL` in an NTKERN system worker thread, acquires `ext->BotMutex` (strictly serializing all BOT CBW/Data/CSW transfers across all LUNs on that USB device), executes the SCSI/BOT command via `usb_bot.c` -> `xhci98.sys`, maps the result + sense key/ASC to `IORS_*`, and calls `bridge->pdr_complete_io(iop, ios_status)` which decrements `IOP_callback_ptr` and invokes the upper IOS layer callback.
4. **Hot-Plug & Surprise Removal**:
   - On USB arrival: `usbsto98.sys` probes all LUNs (`0..MaxLun`), reads LBA 0, parses MBR/superfloppy partitions via `usb_bot_parse_partitions()`, and registers each ready LUN with `usbmsc98.pdr`. `UsbmscAppyMount` creates a physical DCB + per-partition logical DCBs (each with its own calldown node so `ISP_DESTROY_DCB` never double-frees) and calls `ISP_ASSOCIATE_DCB` scanning drives `C:`..`Z:` for the first free letter.
   - On surprise removal / `IRP_MN_REMOVE_DEVICE`: `usbsto98.sys` marks the device removed, calls `pdr_unregister_lun()` (immediately failing racing IORs with `IORS_NO_MEDIA` and scheduling `ISP_DESTROY_DCB` at Appy Time), and waits for `WorkerIdleEvent` before detaching/deleting the FDO.

## 5. Known Risks & Untested Runtime Areas

- **Real Windows 98SE boot/mount testing**: `usb_bot.c` (all BOT protocol paths, STALL recovery, Reset Recovery, auto-sense, residue, multi-sector R/W, and MBR/superfloppy parsing) is verified in bare-metal QEMU (`make -C tests/qemu run-bot`). However, the live Windows 98SE IOS/VMM runtime interactions (`IOS_Register`, `_SHELL_CallAtAppyTime`, `ISP_ASSOCIATE_DCB`, `VMM_Get_DDB` from NTKERN, and `xhci98.sys` URB delivery) cannot be executed in the bare-metal QEMU harness and require testing inside a Windows 98SE guest or on the LattePanda Iota hardware.
- **VFAT / IFSMGR `IOR_GEN_IOCTL` edge cases**: Basic lock/unlock volume subfunctions (`0x440D` minor `0x4A`/`0x6A`) are acknowledged and BPB-derived ioctls are left to VFAT/VOLTRACK (`IORS_INVALID_COMMAND`); formatting utilities (`FORMAT.COM`) or low-level disk tools on Win98 may require additional `0x440D` subfunctions (`0x60` Get Device Parameters / `0x66` Get Media ID) if VFAT forwards them down.
- **Multi-LUN card reader media insertion after boot**: Empty card reader slots at boot (e.g. Genesys `05E3:0761` with no SD card inserted) are probed and skipped cleanly; detecting later card insertion into an already-attached reader slot would require periodic TUR polling or an `AEP_2_SECS` poll hook.
- **Logical vs. physical SGD flag**: `usbmsc98.pdr` sets `DCB_dmd_flags = DCB_DMD_SMALL_MEMORY` (leaving `DCB_dmd_phys_sgd = 0`) so IOS supplies linear virtual `IOS_BD_SG` pointers (`{sector_count, linear_ptr}`). If any upper filter forces `IORF_PHYS_SGDS`, physical-to-linear translation would be required.
