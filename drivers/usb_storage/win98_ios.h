/*
 * win98_ios.h - Clean-room Windows 98 / 98SE IOS (I/O Supervisor) & VMM ABI Header
 *
 * Defines the binary-exact Windows 98 DDK structures for an IOS Port Driver (.pdr):
 *   - VXD_DDB (80 bytes)
 *   - IOS_DRP (56 bytes) & IOS_ILB (56 bytes)
 *   - IOS_AEP & AEP_* message codes
 *   - IOS_ISP & ISP_* service packet structures
 *   - IOS_DCB / IOS_DCB_COMMON / IOS_DCB_BLOCKDEV / IOS_DCB_CD_ENTRY
 *   - IOS_IOR / IOS_IOP / IOS_BD_SG
 *
 * Includes compile-time offset and size assertions for every critical ABI field.
 */
#ifndef WIN98_IOS_H
#define WIN98_IOS_H

#include <stdint.h>
#include <stddef.h>

#define IOS_STATIC_ASSERT(name, cond) typedef char ios_assert_##name[(cond) ? 1 : -1]

/* ---- VMM Control Messages & Device IDs --------------------------------- */

#define VMM_DEVICE_ID               0x0001u
#define IOS_DEVICE_ID               0x0010u
#define SHELL_DEVICE_ID             0x0017u
#define UNDEFINED_DEVICE_ID         0x0000u
#define UNDEFINED_INIT_ORDER        0x80000000u
#define WIN98_DDK_VERSION           0x0400u

#define MSG_SYS_CRITICAL_INIT       0x0000u
#define MSG_DEVICE_INIT             0x0001u
#define MSG_INIT_COMPLETE           0x0002u
#define MSG_SYS_VM_TERMINATE        0x0005u
#define MSG_SYSTEM_EXIT             0x0006u
#define MSG_SYS_CRITICAL_EXIT       0x0007u
#define MSG_SYS_DYNAMIC_DEVICE_INIT 0x001Bu
#define MSG_SYS_DYNAMIC_DEVICE_EXIT 0x001Cu

/* SHELL_CallAtAppyTime flags */
#define CAAFL_RING0                 0x00000001u

/* ---- VXD_DDB (80 bytes) ------------------------------------------------ */

#pragma pack(push, 1)

typedef struct _VXD_DDB {
    uint32_t DDB_Next;
    uint16_t DDB_SDK_Version;
    uint16_t DDB_Req_Device_Number;
    uint8_t  DDB_Dev_Major_Version;
    uint8_t  DDB_Dev_Minor_Version;
    uint16_t DDB_Flags;
    char     DDB_Name[8];
    uint32_t DDB_Init_Order;
    uint32_t DDB_Control_Proc;
    uint32_t DDB_V86_API_Proc;
    uint32_t DDB_PM_API_Proc;
    uint32_t DDB_V86_API_CSIP;
    uint32_t DDB_PM_API_CSIP;
    uint32_t DDB_Reference_Data;
    uint32_t DDB_Service_Table_Ptr;
    uint32_t DDB_Service_Table_Size;
    uint32_t DDB_Win32_Service_Table;
    uint32_t DDB_Prev;
    uint32_t DDB_Size;
    uint32_t DDB_Reserved1;
    uint32_t DDB_Reserved2;
    uint32_t DDB_Reserved3;
} VXD_DDB;

IOS_STATIC_ASSERT(vxd_ddb_size, sizeof(VXD_DDB) == 0x50);
IOS_STATIC_ASSERT(vxd_ddb_name_off, offsetof(VXD_DDB, DDB_Name) == 0x0C);
IOS_STATIC_ASSERT(vxd_ddb_ctrl_off, offsetof(VXD_DDB, DDB_Control_Proc) == 0x18);
IOS_STATIC_ASSERT(vxd_ddb_ref_off,  offsetof(VXD_DDB, DDB_Reference_Data) == 0x2C);

/* ---- Forward declarations ---------------------------------------------- */

struct _IOS_IOP;
struct _IOS_DCB;
struct _IOS_ISP;

typedef void (__cdecl *PFN_IOS_IO_CALLBACK)(struct _IOS_IOP *iop);

/* ---- IOS Linkage Block (ILB, 56 bytes) --------------------------------- */

typedef struct _IOS_ILB {
    void    (__cdecl *ILB_service)(struct _IOS_ISP *pisp);
    void    (__cdecl *ILB_dprintf)(const char *fmt, ...);
    void    (__cdecl *ILB_wait_10th_sec)(void);
    void    *ILB_internal_request;
    void    *ILB_io_criteria_rtn;
    void    *ILB_int_io_criteria_rtn;
    uint32_t ILB_dvt;
    uint32_t ILB_ios_mem_virt;
    void    (__cdecl *ILB_enqueue_iop)(struct _IOS_IOP *iop, struct _IOS_DCB *dcb);
    struct _IOS_IOP *(__cdecl *ILB_dequeue_iop)(struct _IOS_DCB *dcb);
    uint32_t ILB_reserved_1;
    uint32_t ILB_reserved_2;
    uint16_t ILB_flags;
    uint8_t  ILB_driver_numb;
    uint8_t  ILB_reserved_3;
} IOS_ILB;

IOS_STATIC_ASSERT(ios_ilb_size, sizeof(IOS_ILB) == 52);

/* ---- Driver Registration Packet (DRP, 56 bytes) ------------------------ */

#define DRP_MISC_PD             (1u << 0x13)    /* Miscellaneous Port Driver layer */
#define DRP_FC_DYNALOAD         0x00000010u     /* Dynamically loaded PDR */
#define DRP_IF_STD              0x00FFu
#define DRP_REMAIN_RESIDENT     1u
#define DRP_MINIMIZE            2u
#define DRP_ABORT               3u
#define DRP_INVALID_LAYER       4u

typedef struct _IOS_DRP {
    char     DRP_eyecatch_str[8];
    uint32_t DRP_LGN;
    void    *DRP_aer;
    IOS_ILB *DRP_ilb;
    char     DRP_ascii_name[16];
    uint8_t  DRP_revision;
    uint32_t DRP_feature_code;
    uint16_t DRP_if_requirements;
    uint8_t  DRP_bus_type;
    uint16_t DRP_reg_result;
    uint32_t DRP_reference_data;
    uint8_t  DRP_reserved1[2];
    uint32_t DRP_reserved2[1];
} IOS_DRP;

IOS_STATIC_ASSERT(ios_drp_size,    sizeof(IOS_DRP) == 56);
IOS_STATIC_ASSERT(ios_drp_aer_off, offsetof(IOS_DRP, DRP_aer) == 0x0C);
IOS_STATIC_ASSERT(ios_drp_ilb_off, offsetof(IOS_DRP, DRP_ilb) == 0x10);
IOS_STATIC_ASSERT(ios_drp_res_off, offsetof(IOS_DRP, DRP_reg_result) == 0x2C);
IOS_STATIC_ASSERT(ios_drp_ref_off, offsetof(IOS_DRP, DRP_reference_data) == 0x2E);

/* ---- Asynchronous Event Packets (AEP) ---------------------------------- */

#define AEP_INITIALIZE          0u
#define AEP_SYSTEM_CRIT_SHUTDOWN 1u
#define AEP_BOOT_COMPLETE       2u
#define AEP_CONFIG_DCB          3u
#define AEP_UNCONFIG_DCB        4u
#define AEP_IOP_TIMEOUT         5u
#define AEP_DEVICE_INQUIRY      6u
#define AEP_HALF_SEC            7u
#define AEP_1_SEC               8u
#define AEP_2_SECS              9u
#define AEP_4_SECS              10u
#define AEP_ASSOCIATE_DCB       12u
#define AEP_REAL_MODE_HANDOFF   13u
#define AEP_SYSTEM_SHUTDOWN     14u
#define AEP_UNINITIALIZE        15u
#define AEP_DCB_LOCK            16u
#define AEP_MOUNT_NOTIFY        17u
#define AEP_CREATE_VRP          18u
#define AEP_DESTROY_VRP         19u
#define AEP_REFRESH_DRIVE       20u
#define AEP_PEND_UNCONFIG_DCB   21u

#define AEP_SUCCESS             0x0000u
#define AEP_NO_INQ_DATA         0x0001u
#define AEP_NO_MORE_DEVICES     0x0002u
#define AEP_FAILURE             0xFFFFu

typedef struct _IOS_AEP_HDR {
    uint16_t AEP_func;
    uint16_t AEP_result;
    uint32_t AEP_ddb;
    uint8_t  AEP_lgn;
    uint8_t  AEP_align[3];
} IOS_AEP_HDR;

typedef struct _IOS_AEP_DCB {
    IOS_AEP_HDR      hdr;
    struct _IOS_DCB *dcb;
} IOS_AEP_DCB;

typedef struct _IOS_AEP_TIMEOUT {
    IOS_AEP_HDR      hdr;
    struct _IOS_IOP *iop;
} IOS_AEP_TIMEOUT;

IOS_STATIC_ASSERT(ios_aep_hdr_size, sizeof(IOS_AEP_HDR) == 12);
IOS_STATIC_ASSERT(ios_aep_dcb_off,  offsetof(IOS_AEP_DCB, dcb) == 12);

/* ---- Device Control Block (DCB) ---------------------------------------- */

#define DCB_SIG_VALID           0x4342u /* 'BC' */
#define DCB_TYPE_DISK           0x00u

#define DCB_DMD_SMALL_MEMORY    0x00000010u

#define DCB_DEV_WRITEABLE       0x00000002u
#define DCB_DEV_REMOVABLE       0x00000004u
#define DCB_DEV_MUST_CONFIGURE  0x00000400u
#define DCB_DEV_UNCERTAIN_MEDIA 0x00001000u
#define DCB_DEV_LOGICAL         0x00004000u
#define DCB_DEV_PHYSICAL        0x00008000u
#define DCB_DEV_MEDIA_CHANGED   0x00100000u

typedef struct _IOS_DCB_CD_ENTRY {
    PFN_IOS_IO_CALLBACK       DCB_cd_io_address;
    uint32_t                  DCB_cd_flags;
    void                     *DCB_cd_ddb;
    struct _IOS_DCB_CD_ENTRY *DCB_cd_next;
    uint16_t                  DCB_cd_expan_off;
    uint8_t                   DCB_cd_layer_flags;
    uint8_t                   DCB_cd_lgn;
} IOS_DCB_CD_ENTRY;

typedef struct _IOS_DCB_COMMON {
    uint32_t          DCB_physical_dcb;        /* +0x00 */
    uint32_t          DCB_expansion_length;    /* +0x04 */
    IOS_DCB_CD_ENTRY *DCB_ptr_cd;              /* +0x08 */
    uint32_t          DCB_next_dcb;            /* +0x0C */
    uint32_t          DCB_next_logical_dcb;    /* +0x10 */
    uint8_t           DCB_drive_lttr_equiv;    /* +0x14 */
    uint8_t           DCB_unit_number;         /* +0x15 */
    uint16_t          DCB_TSD_Flags;           /* +0x16 */
    uint32_t          DCB_vrp_ptr;             /* +0x18 */
    uint32_t          DCB_dmd_flags;           /* +0x1C */
    uint32_t          DCB_device_flags;        /* +0x20 */
    uint32_t          DCB_device_flags2;       /* +0x24 */
    uint32_t          DCB_Partition_Start;     /* +0x28 */
    uint32_t          DCB_track_table_ptr;     /* +0x2C */
    uint32_t          DCB_bds_ptr;             /* +0x30 */
    uint32_t          DCB_Reserved1;           /* +0x34 */
    uint32_t          DCB_Reserved2;           /* +0x38 */
    uint8_t           DCB_apparent_blk_shift;  /* +0x3C */
    uint8_t           DCB_partition_type;      /* +0x3D */
    uint16_t          DCB_sig;                 /* +0x3E */
    uint8_t           DCB_device_type;         /* +0x40 */
    uint32_t          DCB_Exclusive_VM;        /* +0x41 */
    uint8_t           DCB_disk_bpb_flags;      /* +0x45 */
    uint8_t           DCB_cAssoc;              /* +0x46 */
    uint8_t           DCB_Sstor_Host;          /* +0x47 */
    uint16_t          DCB_user_drvlet;         /* +0x48 */
    uint16_t          DCB_Reserved3;           /* +0x4A */
    uint32_t          DCB_Reserved4;           /* +0x4C */
} IOS_DCB_COMMON;

IOS_STATIC_ASSERT(dcb_cmn_size,    sizeof(IOS_DCB_COMMON) == 0x50);
IOS_STATIC_ASSERT(dcb_dmd_off,     offsetof(IOS_DCB_COMMON, DCB_dmd_flags) == 0x1C);
IOS_STATIC_ASSERT(dcb_dflags_off,  offsetof(IOS_DCB_COMMON, DCB_device_flags) == 0x20);
IOS_STATIC_ASSERT(dcb_pstart_off,  offsetof(IOS_DCB_COMMON, DCB_Partition_Start) == 0x28);
IOS_STATIC_ASSERT(dcb_bshift_off,  offsetof(IOS_DCB_COMMON, DCB_apparent_blk_shift) == 0x3C);
IOS_STATIC_ASSERT(dcb_sig_off,     offsetof(IOS_DCB_COMMON, DCB_sig) == 0x3E);
IOS_STATIC_ASSERT(dcb_type_off,    offsetof(IOS_DCB_COMMON, DCB_device_type) == 0x40);

typedef struct _IOS_DCB_BLOCKDEV {
    uint32_t DCB_BDD_Next;
    uint8_t  DCB_BDD_BD_Major_Version;
    uint8_t  DCB_BDD_BD_Minor_Version;
    uint8_t  DCB_BDD_Device_SubType;
    uint8_t  DCB_BDD_Int_13h_Number;
    uint32_t DCB_BDD_flags;
    char    *DCB_BDD_Name_Ptr;
    uint32_t DCB_apparent_sector_cnt_lo;
    uint32_t DCB_apparent_sector_cnt_hi;
    uint32_t DCB_apparent_blk_size;
    uint32_t DCB_apparent_head_cnt;
    uint32_t DCB_apparent_cyl_cnt;
    uint32_t DCB_apparent_spt;
    uint32_t DCB_BDD_Sync_Cmd_Proc;
    uint32_t DCB_BDD_Command_Proc;
    uint32_t DCB_BDD_Hw_Int_Proc;
    uint32_t DCB_BDP_Cmd_Queue_Ascending;
    uint32_t DCB_BDP_Cmd_Queue_Descending;
    uint32_t DCB_BDP_Current_Flags;
    uint32_t DCB_BDP_Int13_Param_Ptr;
    uint32_t DCB_BDP_Current_Command;
    uint32_t DCB_BDP_Current_Position[2];
    uint32_t DCB_BDP_Reserved[5];
    uint32_t DCB_fastdisk_bdd;
} IOS_DCB_BLOCKDEV;

typedef struct _IOS_DCB {
    IOS_DCB_COMMON   DCB_cmn;                  /* +0x00 */
    uint32_t         DCB_max_xfer_len;         /* +0x50 */
    uint32_t         DCB_actual_sector_cnt_lo; /* +0x54 */
    uint32_t         DCB_actual_sector_cnt_hi; /* +0x58 */
    uint32_t         DCB_actual_blk_size;      /* +0x5C */
    uint32_t         DCB_actual_head_cnt;      /* +0x60 */
    uint32_t         DCB_actual_cyl_cnt;       /* +0x64 */
    uint32_t         DCB_actual_spt;           /* +0x68 */
    void            *DCB_next_ddb_dcb;         /* +0x6C */
    void            *DCB_dev_node;             /* +0x70 */
    uint8_t          DCB_bus_type;             /* +0x74 */
    uint8_t          DCB_bus_number;           /* +0x75 */
    uint8_t          DCB_queue_freeze;         /* +0x76 */
    uint8_t          DCB_max_sg_elements;      /* +0x77 */
    uint8_t          DCB_io_pend_count;        /* +0x78 */
    uint8_t          DCB_lock_count;           /* +0x79 */
    uint16_t         DCB_SCSI_VSD_FLAGS;       /* +0x7A */
    uint8_t          DCB_scsi_target_id;       /* +0x7C */
    uint8_t          DCB_scsi_lun;             /* +0x7D */
    uint8_t          DCB_scsi_hba;             /* +0x7E */
    uint8_t          DCB_max_sense_data_len;   /* +0x7F */
    uint16_t         DCB_srb_ext_size;         /* +0x80 */
    uint8_t          DCB_inquiry_flags[8];     /* +0x82 */
    char             DCB_vendor_id[8];         /* +0x8A */
    char             DCB_product_id[16];       /* +0x92 */
    char             DCB_rev_level[4];         /* +0xA2 */
    char             DCB_port_name[8];         /* +0xA6 */
    uint8_t          DCB_current_unit;         /* +0xAE */
    uint32_t         DCB_blocked_iop;          /* +0xAF */
    uint32_t         DCB_vol_unlock_timer;     /* +0xB3 */
    uint8_t          DCB_access_timer;         /* +0xB7 */
    uint8_t          DCB_Vol_Flags;            /* +0xB8 */
    uint8_t          DCB_q_algo;               /* +0xB9 */
    uint8_t          DCB_unit_on_ctl;          /* +0xBA */
    uint32_t         DCB_Port_Specific;        /* +0xBB */
    uint32_t         DCB_spindown_timer;       /* +0xBF */
    IOS_DCB_BLOCKDEV DCB_bdd;                  /* +0xC3 */
} IOS_DCB;

IOS_STATIC_ASSERT(dcb_max_xfer_off, offsetof(IOS_DCB, DCB_max_xfer_len) == 0x50);
IOS_STATIC_ASSERT(dcb_sec_cnt_off,  offsetof(IOS_DCB, DCB_actual_sector_cnt_lo) == 0x54);
IOS_STATIC_ASSERT(dcb_blk_sz_off,   offsetof(IOS_DCB, DCB_actual_blk_size) == 0x5C);
IOS_STATIC_ASSERT(dcb_vendor_off,   offsetof(IOS_DCB, DCB_vendor_id) == 0x8A);
IOS_STATIC_ASSERT(dcb_unit_off,     offsetof(IOS_DCB, DCB_unit_on_ctl) == 0xBA);
IOS_STATIC_ASSERT(dcb_pspec_off,    offsetof(IOS_DCB, DCB_Port_Specific) == 0xBB);

/* ---- I/O Request (IOR) & I/O Packet (IOP) ------------------------------ */

#define IOR_READ                0x00u
#define IOR_WRITE               0x01u
#define IOR_VERIFY              0x02u
#define IOR_CANCEL              0x03u
#define IOR_WRITEV              0x04u
#define IOR_MEDIA_CHECK         0x05u
#define IOR_MEDIA_CHECK_RESET   0x06u
#define IOR_LOAD_MEDIA          0x07u
#define IOR_EJECT_MEDIA         0x08u
#define IOR_LOCK_MEDIA          0x09u
#define IOR_UNLOCK_MEDIA        0x0Au
#define IOR_REQUEST_SENSE       0x0Bu
#define IOR_COMPUTE_GEOM        0x0Cu
#define IOR_GEN_IOCTL           0x0Du
#define IOR_FORMAT              0x0Eu
#define IOR_SCSI_PASS_THROUGH   0x0Fu
#define IOR_CLEAR_QUEUE         0x10u
#define IOR_DOS_RESET           0x11u
#define IOR_SCSI_REQUEST        0x12u
#define IOR_SET_WRITE_STATUS    0x22u
#define IOR_RESTART_QUEUE       0x23u
#define IOR_ABORT_QUEUE         0x24u
#define IOR_SPIN_DOWN           0x25u
#define IOR_SPIN_UP             0x26u
#define IOR_FLUSH_DRIVE         0x27u
#define IOR_FLUSH_DRIVE_DISCARD 0x28u

#define IORF_SCATTER_GATHER     0x00000002u
#define IORF_16BIT_IOCTL        0x00000010u
#define IORF_CHAR_COMMAND       0x00000200u
#define IORF_LOGICAL_START_SEC  0x00080000u
#define IORF_PART_BIAS_ADDED    0x00100000u

/* BlockDev logical scatter-gather descriptor (when DCB_dmd_phys_sgd is 0) */
typedef struct _IOS_BD_SG {
    uint32_t BD_SG_Count;       /* Sector count (or byte count if IORF_CHAR_COMMAND) */
    void    *BD_SG_Buffer_Ptr;  /* Ring-0 linear virtual pointer */
} IOS_BD_SG;

typedef struct _IOS_IOR_IOCTL {
    uint16_t IOR_ioctl_drive;
    uint16_t IOR_ioctl_function;
    uint32_t IOR_ioctl_control_param;
    uint32_t IOR_ioctl_buffer_ptr;
    uint32_t IOR_ioctl_client_params;
    uint32_t IOR_ioctl_return;
} IOS_IOR_IOCTL;

typedef union _IOS_IOR_REQ_USAGE {
    uint32_t      raw[5];
    IOS_IOR_IOCTL ioctl;
} IOS_IOR_REQ_USAGE;

typedef struct _IOS_IOR {
    uint32_t          IOR_next;
    uint16_t          IOR_func;
    uint16_t          IOR_status;
    uint32_t          IOR_flags;
    void             *IOR_callback;
    uint32_t          IOR_start_addr_lo;
    uint32_t          IOR_start_addr_hi;
    uint32_t          IOR_xfer_count;
    void             *IOR_buffer_ptr;
    uint32_t          IOR_private_client;
    uint32_t          IOR_private_IOS;
    uint32_t          IOR_private_port;
    IOS_IOR_REQ_USAGE ureq;
    uint32_t          IOR_req_req_handle;
    uint32_t          IOR_req_vol_handle;
    uint32_t          IOR_sgd_lin_phys;
    uint8_t           IOR_num_sgds;
    uint8_t           IOR_vol_designtr;
    uint16_t          IOR_ios_private_1;
    uint32_t          IOR_reserved_2[2];
} IOS_IOR;

IOS_STATIC_ASSERT(ior_func_off,   offsetof(IOS_IOR, IOR_func) == 0x04);
IOS_STATIC_ASSERT(ior_stat_off,   offsetof(IOS_IOR, IOR_status) == 0x06);
IOS_STATIC_ASSERT(ior_flags_off,  offsetof(IOS_IOR, IOR_flags) == 0x08);
IOS_STATIC_ASSERT(ior_start_off,  offsetof(IOS_IOR, IOR_start_addr_lo) == 0x10);
IOS_STATIC_ASSERT(ior_xfer_off,   offsetof(IOS_IOR, IOR_xfer_count) == 0x18);
IOS_STATIC_ASSERT(ior_buf_off,    offsetof(IOS_IOR, IOR_buffer_ptr) == 0x1C);

#define IOP_CALLBACK_TABLE_DEPTH 6

typedef struct _IOS_IOP_CB_ENTRY {
    PFN_IOS_IO_CALLBACK IOP_CB_address;
    uint32_t            IOP_CB_ref_data;
} IOS_IOP_CB_ENTRY;

IOS_STATIC_ASSERT(iop_cb_size, sizeof(IOS_IOP_CB_ENTRY) == 8);

typedef struct _IOS_IOP {
    uint32_t          IOP_physical;
    IOS_DCB          *IOP_physical_dcb;
    IOS_DCB          *IOP_original_dcb;
    uint16_t          IOP_timer;
    uint16_t          IOP_timer_orig;
    IOS_DCB_CD_ENTRY *IOP_calldown_ptr;
    IOS_IOP_CB_ENTRY *IOP_callback_ptr;
    uint32_t          IOP_voltrk_private;
    uint32_t          IOP_Thread_Handle;
    uint32_t          IOP_srb;
    uint32_t          IOP_reserved[2];
    IOS_IOP_CB_ENTRY  IOP_callback_table[IOP_CALLBACK_TABLE_DEPTH];
    uint8_t           IOP_format_head;
    uint8_t           IOP_format_xfer_rate;
    uint16_t          IOP_format_track;
    uint32_t          IOP_format_num_sectors;
    IOS_IOR           IOP_ior;
} IOS_IOP;

IOS_STATIC_ASSERT(iop_cbptr_off, offsetof(IOS_IOP, IOP_callback_ptr) == 0x14);
IOS_STATIC_ASSERT(iop_ior_off,   offsetof(IOS_IOP, IOP_ior) == 0x64);

/* ---- IOS Service Packets (ISP) ----------------------------------------- */

#define ISP_CREATE_DDB          0u
#define ISP_CREATE_DCB          1u
#define ISP_INSERT_CALLDOWN     5u
#define ISP_ASSOCIATE_DCB       6u
#define ISP_DESTROY_DCB         10u
#define ISP_QUERY_REMOVE_DCB    12u
#define ISP_DISASSOCIATE_DCB    15u
#define ISP_DRIVE_LETTER_PICK   16u
#define ISP_BROADCAST_AEP       20u

typedef struct _IOS_ISP {
    uint16_t ISP_func;
    uint16_t ISP_result;
} IOS_ISP;

typedef struct _IOS_ISP_DDB_CREATE {
    IOS_ISP  hdr;
    uint16_t ddb_size;
    uint32_t ddb_ptr;
    uint8_t  ddb_flags;
    uint8_t  pad0;
} IOS_ISP_DDB_CREATE;

typedef struct _IOS_ISP_DCB_CREATE {
    IOS_ISP  hdr;
    uint16_t dcb_size;
    uint32_t dcb_ptr;
    uint8_t  pad1[2];
} IOS_ISP_DCB_CREATE;

typedef struct _IOS_ISP_CALLDOWN_INSERT {
    IOS_ISP  hdr;
    uint32_t dcb;
    void    *req_rtn;
    uint32_t ddb;
    uint16_t expan_len;
    uint32_t flags;
    uint8_t  lgn;
    uint8_t  pad4;
} IOS_ISP_CALLDOWN_INSERT;

typedef struct _IOS_ISP_DCB_ASSOCIATE {
    IOS_ISP  hdr;
    uint32_t dcb;
    uint8_t  drive;
    uint8_t  flags;
    uint16_t pad;
} IOS_ISP_DCB_ASSOCIATE;

typedef struct _IOS_ISP_DCB_DESTROY {
    IOS_ISP  hdr;
    uint32_t dcb;
} IOS_ISP_DCB_DESTROY;

typedef struct _IOS_ISP_DCB_DISASSOCIATE {
    IOS_ISP  hdr;
    uint8_t  drive;
    uint8_t  pad[3];
} IOS_ISP_DCB_DISASSOCIATE;

typedef struct _IOS_ISP_DRIVE_LETTER_PICK {
    IOS_ISP  hdr;   /* +0x00: ISP_func=16, +0x02: ISP_result */
    uint32_t dcb;   /* +0x04: logical DCB pointer */
    uint8_t  drive; /* +0x08: output picked drive index (0=A..25=Z) */
    uint8_t  pad0;  /* +0x09 */
    uint8_t  flags; /* +0x0A: 0 = next available drive letter */
    uint8_t  pad1;  /* +0x0B */
} IOS_ISP_DRIVE_LETTER_PICK;

typedef struct _IOS_ISP_BROADCAST_AEP {
    IOS_ISP      hdr; /* +0x00: ISP_func=ISP_BROADCAST_AEP (20), +0x02: ISP_result */
    IOS_AEP_HDR *aep; /* +0x04: pointer to AEP packet (e.g. IOS_AEP_DCB) */
} IOS_ISP_BROADCAST_AEP;

IOS_STATIC_ASSERT(isp_ddb_sz,     sizeof(IOS_ISP_DDB_CREATE) == 12);
IOS_STATIC_ASSERT(isp_dcb_sz,     sizeof(IOS_ISP_DCB_CREATE) == 12);
IOS_STATIC_ASSERT(isp_cd_sz,      sizeof(IOS_ISP_CALLDOWN_INSERT) == 24);
IOS_STATIC_ASSERT(isp_assoc_sz,   sizeof(IOS_ISP_DCB_ASSOCIATE) == 12);
IOS_STATIC_ASSERT(isp_dest_sz,    sizeof(IOS_ISP_DCB_DESTROY) == 8);
IOS_STATIC_ASSERT(isp_disass_sz,  sizeof(IOS_ISP_DCB_DISASSOCIATE) == 8);
IOS_STATIC_ASSERT(isp_pick_sz,    sizeof(IOS_ISP_DRIVE_LETTER_PICK) == 12);
IOS_STATIC_ASSERT(isp_bcast_sz,   sizeof(IOS_ISP_BROADCAST_AEP) == 8);

#pragma pack(pop)

#endif /* WIN98_IOS_H */
