/*
 * lpiota2k.c - Self-Contained Windows 2000 SP4 / Windows XP (32-bit) Driver Pack Installer
 *              for LattePanda Iota (Intel N150 / Alder Lake-N)
 *
 * Toolchain: i686-w64-mingw32-gcc -nostdlib (freestanding Win32 GUI/CLI app).
 * Target OS: Windows 2000 SP4 (NT 5.0+, strict KERNEL32/USER32/GDI32/ADVAPI32/
 *            SETUPAPI/NEWDEV imports only; zero CRT DLL dependencies).
 *
 * CLI flags (case-insensitive):
 *   /S or /SILENT     Unattended silent install of selected groups (writes INSTALL.LOG)
 *   /NOREBOOT         Do not prompt to restart Windows on completion
 *   /NOIGFX           Skip Display driver (igfx2k.sys + igfx2kd.dll)
 *   /XHCITAKEOVER     Enable xHCI full USB 3.2 takeover (internal disk boot only)
 *   /PREPAREBOOT      Pre-stage xhci2k + usbsto2k + emmc2k as Start=0 + CriticalDeviceDatabase
 *                     (run inside QEMU/VirtualBox before moving disk to LattePanda Iota)
 *   /EXTRACT:<dir>    Extract all embedded drivers & INFs to <dir> only
 *   /? or /H          Show command-line usage
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <setupapi.h>
#include <newdev.h>
#include <stddef.h>
#ifdef WINXP64
#include "payloadxp64_data.h"
#define INSTALLER_TITLE      "LattePanda Iota - Windows XP x64 (64-bit) Driver Installer"
#define INSTALLER_SHORT_NAME "LattePanda Iota XP x64 Installer"
#define INSTALLER_CLASS_NAME "LPIOTAXP64_INSTALLER"
#define INSTALLER_STAGE_DIR  "LPIOTAXP64"
#define INSTALLER_BANNER     "=== LattePanda Iota Windows XP x64 (64-bit) Driver Installer ==="
#define INSTALLER_EXE_NAME   "lpiotaxp64.exe"
#else
#include "payload2k_data.h"
#define INSTALLER_TITLE      "LattePanda Iota - Windows 2000 SP4 / XP (32-bit) Driver Installer"
#define INSTALLER_SHORT_NAME "LattePanda Iota Win2k/XP Installer"
#define INSTALLER_CLASS_NAME "LPIOTA2K_INSTALLER"
#define INSTALLER_STAGE_DIR  "LPIOTA2K"
#define INSTALLER_BANNER     "=== LattePanda Iota Windows 2000 SP4 / XP (32-bit) Driver Installer ==="
#define INSTALLER_EXE_NAME   "lpiota2k.exe"
#endif

#ifndef INSTALLFLAG_FORCE
#define INSTALLFLAG_FORCE 0x00000001u
#endif
#ifndef SPOST_PATH
#define SPOST_PATH 1
#endif
#ifndef SPDRP_HARDWAREID
#define SPDRP_HARDWAREID 0x00000001u
#endif
#ifndef SPDRP_COMPATIBLEIDS
#define SPDRP_COMPATIBLEIDS 0x00000002u
#endif
#ifndef DIGCF_PRESENT
#define DIGCF_PRESENT 0x00000002u
#endif
#ifndef DIGCF_ALLCLASSES
#define DIGCF_ALLCLASSES 0x00000004u
#endif

/* Control IDs */
#define ID_CHK_BASE          100
#define ID_CHK_XHCI_TAKEOVER (ID_CHK_BASE + NUM_GROUPS)
#define ID_CHK_PREPARE_BOOT  (ID_CHK_BASE + NUM_GROUPS + 1)
#define ID_EDIT_LOG          200
#define ID_BTN_INSTALL       IDOK
#define ID_BTN_EXTRACT       201
#define ID_BTN_CLOSE         IDCANCEL
#define ID_LBL_STATUS        202

#define NUM_GROUPS           7

static const char * const g_GroupLabels[NUM_GROUPS] = {
    "Chipset / PCIe bridges / ACPI stubs (2 INFs)",
    "Intel eMMC SDHCI controller (emmc2k.sys)",
    "Intel xHCI USB 3.2 (xhci2k.sys + usbsto2k.sys boot BOT)",
    "Intel HD Audio + Realtek ALC269VC (hda2k.sys)",
    "Intel Display VBE/GOP Miniport (igfx2k.sys + shadow igfx2kd.dll)",
    "Networking: Realtek RTL8168h GbE + RTL8153 USB GbE",
    "Platform buses && RP2040 CDC (I2C, SMBus, SPI, MEI, PMT, GPIO, COM5)"
};

/* Global static buffers (keep stack frames tiny to avoid __chkstk) */
static HWND   g_hMainWnd      = NULL;
static HWND   g_hEditLog      = NULL;
static HWND   g_hLblStatus    = NULL;
static HANDLE g_hLogFile      = INVALID_HANDLE_VALUE;
static BOOL   g_bBusy         = FALSE;
static BOOL   g_bSilent       = FALSE;
static BOOL   g_bNoReboot     = FALSE;
static BOOL   g_bNoIgfx       = FALSE;
static BOOL   g_bXhciTakeover = FALSE;
static BOOL   g_bUsbBootMode  = FALSE;
static BOOL   g_bPrepareBoot  = FALSE;
static BOOL   g_bIsWinXP      = FALSE;
static char   g_ExtractArg[MAX_PATH];

static char   g_WinDir[MAX_PATH];
static char   g_StageDir[MAX_PATH];
static char   g_LogBuf[32768];
static DWORD  g_LogLen = 0;
static char   g_TmpPath[MAX_PATH];
static char   g_IdBuf[2048];
static char   g_LineBuf[512];
static unsigned char g_InfBuf[8192];

/* ---- Minimal CRT-free helpers ------------------------------------------- */

static char to_upper_ch(char c) {
    if (c >= 'a' && c <= 'z') return (char)(c - ('a' - 'A'));
    return c;
}

static size_t s_len(const char *s) {
    return (size_t)lstrlenA(s);
}

static void s_copy(char *dst, size_t cap, const char *src) {
    size_t i = 0;
    if (cap == 0) return;
    while (src[i] && i + 1 < cap) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static void s_cat(char *dst, size_t cap, const char *src) {
    size_t d = s_len(dst);
    size_t i = 0;
    if (d + 1 >= cap) return;
    while (src[i] && d + i + 1 < cap) {
        dst[d + i] = src[i];
        i++;
    }
    dst[d + i] = '\0';
}

static void s_join_path(char *dst, size_t cap, const char *dir, const char *file) {
    size_t n;
    s_copy(dst, cap, dir);
    n = s_len(dst);
    if (n > 0 && dst[n - 1] != '\\' && n + 1 < cap) {
        dst[n] = '\\';
        dst[n + 1] = '\0';
    }
    s_cat(dst, cap, file);
}

static int s_cmp_ci(const char *a, const char *b) {
    while (*a && *b) {
        char ca = to_upper_ch(*a++);
        char cb = to_upper_ch(*b++);
        if (ca != cb) return (int)(unsigned char)ca - (int)(unsigned char)cb;
    }
    return (int)(unsigned char)to_upper_ch(*a) - (int)(unsigned char)to_upper_ch(*b);
}

static BOOL s_starts_with_ci(const char *s, const char *prefix) {
    while (*prefix) {
        if (to_upper_ch(*s++) != to_upper_ch(*prefix++)) return FALSE;
    }
    return TRUE;
}

static void u32_to_hex(DWORD v, char *out) {
    static const char hex[] = "0123456789ABCDEF";
    int i;
    out[0] = '0'; out[1] = 'x';
    for (i = 0; i < 8; i++) {
        out[2 + i] = hex[(v >> (28 - i * 4)) & 0xFu];
    }
    out[10] = '\0';
}

static void pump_messages(void) {
    MSG msg;
    while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
}

static void log_line(const char *text) {
    DWORD written = 0;
    size_t n = s_len(text);
    if (g_hLogFile != INVALID_HANDLE_VALUE) {
        WriteFile(g_hLogFile, text, (DWORD)n, &written, NULL);
        WriteFile(g_hLogFile, "\r\n", 2, &written, NULL);
    }
    if (g_LogLen + n + 3 < sizeof(g_LogBuf)) {
        lstrcpyA(g_LogBuf + g_LogLen, text);
        g_LogLen += (DWORD)n;
        g_LogBuf[g_LogLen++] = '\r';
        g_LogBuf[g_LogLen++] = '\n';
        g_LogBuf[g_LogLen] = '\0';
    }
    if (g_hEditLog) {
        SetWindowTextA(g_hEditLog, g_LogBuf);
        SendMessageA(g_hEditLog, EM_LINESCROLL, 0, 9999);
        pump_messages();
    }
}

static void set_status(const char *text) {
    if (g_hLblStatus) {
        SetWindowTextA(g_hLblStatus, text);
        pump_messages();
    }
}

static BOOL ensure_dir(const char *path) {
    if (CreateDirectoryA(path, NULL)) return TRUE;
    return (GetLastError() == ERROR_ALREADY_EXISTS);
}

static BOOL write_file_bytes(const char *path, const unsigned char *data, DWORD size) {
    HANDLE h;
    DWORD written = 0;
    SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL);
    h = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    if (size > 0 && (!WriteFile(h, data, size, &written, NULL) || written != size)) {
        CloseHandle(h);
        return FALSE;
    }
    CloseHandle(h);
    return TRUE;
}

static BOOL service_is_boot_start(const char *subkey) {
    HKEY hKey = NULL;
    DWORD val = 0xFFFFFFFFu, sz = sizeof(val), typ = 0;
    BOOL isBoot = FALSE;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, subkey, 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        if (RegQueryValueExA(hKey, "Start", NULL, &typ, (LPBYTE)&val, &sz) == ERROR_SUCCESS &&
            typ == REG_DWORD && val == 0u) {
            isBoot = TRUE;
        }
        RegCloseKey(hKey);
    }
    return isBoot;
}

static BOOL detect_usb_boot_mode(void) {
    return service_is_boot_start("SYSTEM\\CurrentControlSet\\Services\\xhci2k") ||
           service_is_boot_start("SYSTEM\\CurrentControlSet\\Services\\usbsto2k");
}

static BOOL replace_once_inf(DWORD *pLen, DWORD cap, const char *oldStr, const char *newStr) {
    DWORD len = *pLen;
    DWORD olen = (DWORD)s_len(oldStr);
    DWORD nlen = (DWORD)s_len(newStr);
    DWORD i;

    if (olen == 0 || len < olen || len - olen + nlen >= cap) {
        return FALSE;
    }
    for (i = 0; i + olen <= len; i++) {
        DWORD k;
        BOOL match = TRUE;
        for (k = 0; k < olen; k++) {
            if (g_InfBuf[i + k] != (unsigned char)oldStr[k]) {
                match = FALSE;
                break;
            }
        }
        if (match) {
            if (nlen > olen) {
                DWORD shift = nlen - olen;
                DWORD j;
                for (j = len + shift; j >= i + nlen; j--) {
                    g_InfBuf[j] = g_InfBuf[j - shift];
                    if (j == 0) break;
                }
            } else if (olen > nlen) {
                DWORD shift = olen - nlen;
                DWORD j;
                for (j = i + nlen; j <= len - shift; j++) {
                    g_InfBuf[j] = g_InfBuf[j + shift];
                }
            }
            for (k = 0; k < nlen; k++) {
                g_InfBuf[i + k] = (unsigned char)newStr[k];
            }
            *pLen = len - olen + nlen;
            g_InfBuf[*pLen] = '\0';
            return TRUE;
        }
    }
    return FALSE;
}

static void patch_xhci_takeover_inf(const char *path) {
    HANDLE h;
    DWORD rd = 0;
    BOOL changed = FALSE;

    h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    if (!ReadFile(h, g_InfBuf, sizeof(g_InfBuf) - 1, &rd, NULL)) {
        CloseHandle(h);
        return;
    }
    CloseHandle(h);
    g_InfBuf[rd] = '\0';

    if (replace_once_inf(&rd, sizeof(g_InfBuf),
                         "EnableXhciTakeover,0x00010001,0",
                         g_bUsbBootMode
                           ? "EnableXhciTakeover,0x00010001,1\r\nHKR,,BootUsbStorage,0x00010001,1"
                           : "EnableXhciTakeover,0x00010001,1")) {
        changed = TRUE;
    }
    if (g_bUsbBootMode) {
        if (replace_once_inf(&rd, sizeof(g_InfBuf), "StartType=3", "StartType=0")) {
            changed = TRUE;
        }
        if (replace_once_inf(&rd, sizeof(g_InfBuf),
                             "LoadOrderGroup=Base",
                             "LoadOrderGroup=Boot Bus Extender")) {
            changed = TRUE;
        }
    }
    if (changed) {
        write_file_bytes(path, g_InfBuf, rd);
        log_line(g_bUsbBootMode
                   ? "Preserved USB-boot settings (StartType=0, Takeover=1, BootUsbStorage=1) in xhci2k.inf"
                   : "Enabled EnableXhciTakeover=1 in staged xhci2k.inf");
    }
}

/* ---- Extraction & Installation ------------------------------------------ */

static BOOL extract_payload(const char *destDir, unsigned int groupMask, BOOL patchTakeover) {
    unsigned int i;
    BOOL ok = TRUE;
    ensure_dir(destDir);
    for (i = 0; i < PAYLOAD_COUNT; i++) {
        const PAYLOAD_ENTRY *e = &g_PayloadEntries[i];
        if ((e->group_mask & groupMask) == 0u) continue;
        s_join_path(g_TmpPath, sizeof(g_TmpPath), destDir, e->name);
        if (!write_file_bytes(g_TmpPath, e->data, e->size)) {
            s_copy(g_LineBuf, sizeof(g_LineBuf), "ERROR: failed to write ");
            s_cat(g_LineBuf, sizeof(g_LineBuf), g_TmpPath);
            log_line(g_LineBuf);
            ok = FALSE;
            continue;
        }
        if ((patchTakeover || g_bUsbBootMode) && s_cmp_ci(e->name, "xhci2k.inf") == 0) {
            patch_xhci_takeover_inf(g_TmpPath);
        }
    }
    return ok;
}

static BOOL hwid_matches_inf(const char *devId, const char *entryHwid) {
    size_t elen = s_len(entryHwid);
    size_t dlen = s_len(devId);
    size_t i;
    if (dlen < elen) return FALSE;
    for (i = 0; i < elen; i++) {
        if (to_upper_ch(devId[i]) != to_upper_ch(entryHwid[i])) return FALSE;
    }
    return (dlen == elen || devId[elen] == '&' || devId[elen] == '\0');
}

static BOOL install_pass(unsigned int passMask, BOOL *pNeedReboot) {
    HDEVINFO hSet;
    SP_DEVINFO_DATA devData;
    DWORD idx;
    BOOL anyErr = FALSE;
    unsigned char hwidDone[HWID_COUNT];
    unsigned int hi;

    for (hi = 0; hi < HWID_COUNT; hi++) {
        hwidDone[hi] = 0;
    }

    hSet = SetupDiGetClassDevsA(NULL, NULL, NULL, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (hSet == INVALID_HANDLE_VALUE) {
        log_line("ERROR: SetupDiGetClassDevsA failed");
        return FALSE;
    }

    for (idx = 0; ; idx++) {
        DWORD prop;
        BOOL matched = FALSE;
        devData.cbSize = sizeof(devData);
        if (!SetupDiEnumDeviceInfo(hSet, idx, &devData)) break;

        for (prop = 0; prop < 2 && !matched; prop++) {
            DWORD regType = 0, need = 0;
            DWORD propId = (prop == 0) ? SPDRP_HARDWAREID : SPDRP_COMPATIBLEIDS;
            const char *cur;

            g_IdBuf[0] = '\0'; g_IdBuf[1] = '\0';
            if (!SetupDiGetDeviceRegistryPropertyA(hSet, &devData, propId, &regType,
                                                   (PBYTE)g_IdBuf, sizeof(g_IdBuf) - 2, &need)) {
                continue;
            }
            for (cur = g_IdBuf; *cur && !matched; cur += s_len(cur) + 1) {
                unsigned int h;
                for (h = 0; h < HWID_COUNT; h++) {
                    const HWID_ENTRY *he = &g_HwidEntries[h];
                    BOOL reboot = FALSE;
                    if ((he->group_bit & passMask) == 0u) continue;
                    if (!hwid_matches_inf(cur, he->hwid)) continue;
                    if (g_bIsWinXP &&
                        (s_cmp_ci(he->hwid, "ACPI\\PNP0C0C") == 0 ||
                         s_cmp_ci(he->hwid, "ACPI\\PNP0C0E") == 0)) {
                        matched = TRUE;
                        break;
                    }
                    if (hwidDone[h]) {
                        matched = TRUE;
                        break;
                    }
                    hwidDone[h] = 1;

                    s_join_path(g_TmpPath, sizeof(g_TmpPath), g_StageDir, he->inf_name);
                    s_copy(g_LineBuf, sizeof(g_LineBuf), "Updating ");
                    s_cat(g_LineBuf, sizeof(g_LineBuf), he->hwid);
                    s_cat(g_LineBuf, sizeof(g_LineBuf), " -> ");
                    s_cat(g_LineBuf, sizeof(g_LineBuf), he->inf_name);
                    log_line(g_LineBuf);

                    if (UpdateDriverForPlugAndPlayDevicesA(g_hMainWnd, he->hwid, g_TmpPath,
                                                           INSTALLFLAG_FORCE, &reboot)) {
                        if (reboot) *pNeedReboot = TRUE;
                        log_line("  OK");
                    } else {
                        DWORD err = GetLastError();
                        char hexBuf[16];
                        u32_to_hex(err, hexBuf);
                        s_copy(g_LineBuf, sizeof(g_LineBuf), "  WARN: UpdateDriver error ");
                        s_cat(g_LineBuf, sizeof(g_LineBuf), hexBuf);
                        log_line(g_LineBuf);
                        if (err != 0xE000020Bu) { /* ERROR_NO_SUCH_DEVINST */
                            anyErr = TRUE;
                        }
                    }
                    matched = TRUE;
                    break;
                }
            }
        }
    }

    SetupDiDestroyDeviceInfoList(hSet);
    return !anyErr;
}

static void request_reboot_if_needed(BOOL needReboot) {
    HANDLE hTok = NULL;
    TOKEN_PRIVILEGES tkp;

    if (!needReboot || g_bNoReboot) return;
    if (!g_bSilent) {
        if (MessageBoxA(g_hMainWnd,
                        "Drivers installed. Restart Windows now to complete installation?",
                        INSTALLER_SHORT_NAME,
                        MB_YESNO | MB_ICONQUESTION) != IDYES) {
            return;
        }
    }
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &hTok)) {
        LookupPrivilegeValueA(NULL, "SeShutdownPrivilege", &tkp.Privileges[0].Luid);
        tkp.PrivilegeCount = 1;
        tkp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        AdjustTokenPrivileges(hTok, FALSE, &tkp, 0, NULL, NULL);
        CloseHandle(hTok);
    }
    ExitWindowsEx(EWX_REBOOT, 0);
}

static BOOL reg_write_dword(HKEY root, const char *subkey, const char *valName, DWORD val) {
    HKEY hKey = NULL;
    LONG rc = RegCreateKeyExA(root, subkey, 0, NULL, REG_OPTION_NON_VOLATILE,
                              KEY_WRITE, NULL, &hKey, NULL);
    if (rc != ERROR_SUCCESS) return FALSE;
    rc = RegSetValueExA(hKey, valName, 0, REG_DWORD, (const BYTE *)&val, sizeof(val));
    RegCloseKey(hKey);
    return (rc == ERROR_SUCCESS);
}

static BOOL reg_write_str(HKEY root, const char *subkey, const char *valName,
                          DWORD regType, const char *str) {
    HKEY hKey = NULL;
    LONG rc = RegCreateKeyExA(root, subkey, 0, NULL, REG_OPTION_NON_VOLATILE,
                              KEY_WRITE, NULL, &hKey, NULL);
    if (rc != ERROR_SUCCESS) return FALSE;
    rc = RegSetValueExA(hKey, valName, 0, regType, (const BYTE *)str, (DWORD)(s_len(str) + 1));
    RegCloseKey(hKey);
    return (rc == ERROR_SUCCESS);
}

static BOOL copy_sys_to_drivers(const char *fileName) {
    char dstDir[MAX_PATH], dstPath[MAX_PATH];
    s_join_path(g_TmpPath, sizeof(g_TmpPath), g_StageDir, fileName);
    s_join_path(dstDir, sizeof(dstDir), g_WinDir, "SYSTEM32\\DRIVERS");
    s_join_path(dstPath, sizeof(dstPath), dstDir, fileName);
    SetFileAttributesA(dstPath, FILE_ATTRIBUTE_NORMAL);
    if (CopyFileA(g_TmpPath, dstPath, FALSE)) {
        s_copy(g_LineBuf, sizeof(g_LineBuf), "  Copied ");
        s_cat(g_LineBuf, sizeof(g_LineBuf), fileName);
        s_cat(g_LineBuf, sizeof(g_LineBuf), " -> SYSTEM32\\DRIVERS");
        log_line(g_LineBuf);
        return TRUE;
    } else {
        char hexBuf[16];
        u32_to_hex(GetLastError(), hexBuf);
        s_copy(g_LineBuf, sizeof(g_LineBuf), "  ERROR: CopyFileA failed for ");
        s_cat(g_LineBuf, sizeof(g_LineBuf), fileName);
        s_cat(g_LineBuf, sizeof(g_LineBuf), " err=");
        s_cat(g_LineBuf, sizeof(g_LineBuf), hexBuf);
        log_line(g_LineBuf);
        return FALSE;
    }
}

static BOOL register_safeboot_storage(void) {
    static const char * const kKeys[] = {
        "SYSTEM\\CurrentControlSet\\Control\\SafeBoot\\Minimal\\xhci2k.sys",
        "SYSTEM\\CurrentControlSet\\Control\\SafeBoot\\Minimal\\usbsto2k.sys",
        "SYSTEM\\CurrentControlSet\\Control\\SafeBoot\\Minimal\\emmc2k.sys",
        "SYSTEM\\CurrentControlSet\\Control\\SafeBoot\\Network\\xhci2k.sys",
        "SYSTEM\\CurrentControlSet\\Control\\SafeBoot\\Network\\usbsto2k.sys",
        "SYSTEM\\CurrentControlSet\\Control\\SafeBoot\\Network\\emmc2k.sys"
    };
    BOOL ok = TRUE;
    unsigned int i;
    for (i = 0; i < (sizeof(kKeys) / sizeof(kKeys[0])); i++) {
        if (!reg_write_str(HKEY_LOCAL_MACHINE, kKeys[i], NULL, REG_SZ, "Driver")) {
            ok = FALSE;
        }
    }
    log_line(ok ? "  OK: SafeBoot\\Minimal + Network entries for xhci2k.sys, usbsto2k.sys & emmc2k.sys"
                : "  WARN: failed writing one or more SafeBoot entries for storage drivers");
    return ok;
}

static BOOL prepare_boot_storage(void) {
    BOOL ok = TRUE;
    static const char kXhciSvc[]   = "SYSTEM\\CurrentControlSet\\Services\\xhci2k";
    static const char kXhciPar[]   = "SYSTEM\\CurrentControlSet\\Services\\xhci2k\\Parameters";
    static const char kStorSvc[]   = "SYSTEM\\CurrentControlSet\\Services\\usbsto2k";
    static const char kStorPar[]   = "SYSTEM\\CurrentControlSet\\Services\\usbsto2k\\Parameters";
    static const char kEmmcSvc[]   = "SYSTEM\\CurrentControlSet\\Services\\emmc2k";
    static const char kEmmcPnp[]   = "SYSTEM\\CurrentControlSet\\Services\\emmc2k\\Parameters\\PnpInterface";
    static const char kCddXhci[]   = "SYSTEM\\CurrentControlSet\\Control\\CriticalDeviceDatabase\\pci#ven_8086&dev_54ed";
    static const char kCddBot[]    = "SYSTEM\\CurrentControlSet\\Control\\CriticalDeviceDatabase\\lpusbstor#bot";
    static const char kCddEmmc[]   = "SYSTEM\\CurrentControlSet\\Control\\CriticalDeviceDatabase\\pci#ven_8086&dev_54c4";
    static const char kClassUsb[]  = "{36FC9E60-C465-11CF-8056-444553540000}";
    static const char kClassScsi[] = "{4D36E97B-E325-11CE-BFC1-08002BE10318}";

    set_status("Preparing USB/eMMC boot-start drivers...");
    log_line("--- Preparing boot-start storage drivers (USB + eMMC) ---");

    if (!copy_sys_to_drivers("xhci2k.sys")) ok = FALSE;
    if (!copy_sys_to_drivers("usbsto2k.sys")) ok = FALSE;
    if (!copy_sys_to_drivers("emmc2k.sys")) ok = FALSE;

    /* xhci2k service (Boot Bus Extender, Start=0, Takeover=1, BootUsbStorage=1) */
    if (reg_write_dword(HKEY_LOCAL_MACHINE, kXhciSvc, "Type", 1u) &&
        reg_write_dword(HKEY_LOCAL_MACHINE, kXhciSvc, "Start", 0u) &&
        reg_write_dword(HKEY_LOCAL_MACHINE, kXhciSvc, "ErrorControl", 1u) &&
        reg_write_str(HKEY_LOCAL_MACHINE, kXhciSvc, "Group", REG_SZ, "Boot Bus Extender") &&
        reg_write_str(HKEY_LOCAL_MACHINE, kXhciSvc, "ImagePath", REG_EXPAND_SZ, "system32\\drivers\\xhci2k.sys") &&
        reg_write_dword(HKEY_LOCAL_MACHINE, kXhciPar, "EnableXhciTakeover", 1u) &&
        reg_write_dword(HKEY_LOCAL_MACHINE, kXhciPar, "BootUsbStorage", 1u)) {
        log_line("  OK: Services\\xhci2k (Start=0, Boot Bus Extender, Takeover=1, BootUsbStorage=1)");
    } else {
        log_line("  ERROR: failed writing Services\\xhci2k registry keys");
        ok = FALSE;
    }

    /* usbsto2k service (SCSI Miniport, Start=0, BootFixedDisk=1) */
    if (reg_write_dword(HKEY_LOCAL_MACHINE, kStorSvc, "Type", 1u) &&
        reg_write_dword(HKEY_LOCAL_MACHINE, kStorSvc, "Start", 0u) &&
        reg_write_dword(HKEY_LOCAL_MACHINE, kStorSvc, "ErrorControl", 1u) &&
        reg_write_str(HKEY_LOCAL_MACHINE, kStorSvc, "Group", REG_SZ, "SCSI Miniport") &&
        reg_write_str(HKEY_LOCAL_MACHINE, kStorSvc, "ImagePath", REG_EXPAND_SZ, "system32\\drivers\\usbsto2k.sys") &&
        reg_write_dword(HKEY_LOCAL_MACHINE, kStorPar, "BootFixedDisk", 1u)) {
        log_line("  OK: Services\\usbsto2k (Start=0, SCSI Miniport, BootFixedDisk=1)");
    } else {
        log_line("  ERROR: failed writing Services\\usbsto2k registry keys");
        ok = FALSE;
    }

    /* emmc2k service (SCSI Miniport, Start=0, PnpInterface\5=1) */
    if (reg_write_dword(HKEY_LOCAL_MACHINE, kEmmcSvc, "Type", 1u) &&
        reg_write_dword(HKEY_LOCAL_MACHINE, kEmmcSvc, "Start", 0u) &&
        reg_write_dword(HKEY_LOCAL_MACHINE, kEmmcSvc, "ErrorControl", 1u) &&
        reg_write_str(HKEY_LOCAL_MACHINE, kEmmcSvc, "Group", REG_SZ, "SCSI Miniport") &&
        reg_write_str(HKEY_LOCAL_MACHINE, kEmmcSvc, "ImagePath", REG_EXPAND_SZ, "system32\\drivers\\emmc2k.sys") &&
        reg_write_dword(HKEY_LOCAL_MACHINE, kEmmcPnp, "5", 1u)) {
        log_line("  OK: Services\\emmc2k (Start=0, SCSI Miniport, PnpInterface\\5=1)");
    } else {
        log_line("  ERROR: failed writing Services\\emmc2k registry keys");
        ok = FALSE;
    }

    /* CriticalDeviceDatabase bindings */
    if (reg_write_str(HKEY_LOCAL_MACHINE, kCddXhci, "Service", REG_SZ, "xhci2k") &&
        reg_write_str(HKEY_LOCAL_MACHINE, kCddXhci, "ClassGUID", REG_SZ, kClassUsb)) {
        log_line("  OK: CriticalDeviceDatabase\\pci#ven_8086&dev_54ed -> xhci2k");
    } else {
        log_line("  ERROR: failed writing CDDB entry for pci#ven_8086&dev_54ed");
        ok = FALSE;
    }

    if (reg_write_str(HKEY_LOCAL_MACHINE, kCddBot, "Service", REG_SZ, "usbsto2k") &&
        reg_write_str(HKEY_LOCAL_MACHINE, kCddBot, "ClassGUID", REG_SZ, kClassUsb)) {
        log_line("  OK: CriticalDeviceDatabase\\lpusbstor#bot -> usbsto2k");
    } else {
        log_line("  ERROR: failed writing CDDB entry for lpusbstor#bot");
        ok = FALSE;
    }

    if (reg_write_str(HKEY_LOCAL_MACHINE, kCddEmmc, "Service", REG_SZ, "emmc2k") &&
        reg_write_str(HKEY_LOCAL_MACHINE, kCddEmmc, "ClassGUID", REG_SZ, kClassScsi)) {
        log_line("  OK: CriticalDeviceDatabase\\pci#ven_8086&dev_54c4 -> emmc2k");
    } else {
        log_line("  ERROR: failed writing CDDB entry for pci#ven_8086&dev_54c4");
        ok = FALSE;
    }

    if (!register_safeboot_storage()) {
        ok = FALSE;
    }

    log_line(ok ? "--- Boot-start prep complete: safe to shut down and boot on LattePanda Iota ---"
                : "--- WARNING: one or more boot-start prep steps failed ---");
    return ok;
}

static BOOL run_install(unsigned int groupMask, BOOL xhciTakeover, BOOL prepareBoot) {
    unsigned int i;
    BOOL needReboot = FALSE;
    unsigned int stageMask = groupMask;

    if (prepareBoot) {
        g_bUsbBootMode = TRUE;
        xhciTakeover = TRUE;
        stageMask |= (GRP_USB | GRP_EMMC);
    }

    set_status("Staging files...");
    log_line(INSTALLER_BANNER);
#ifdef WINXP64
    log_line("Detected OS: Windows XP Professional x64 Edition (NT 5.2 AMD64)");
#else
    log_line(g_bIsWinXP ? "Detected OS: Windows XP (32-bit)" : "Detected OS: Windows 2000");
#endif
    s_copy(g_LineBuf, sizeof(g_LineBuf), "Staging directory: ");
    s_cat(g_LineBuf, sizeof(g_LineBuf), g_StageDir);
    log_line(g_LineBuf);

    if (!extract_payload(g_StageDir, stageMask, xhciTakeover)) {
        log_line("WARNING: one or more files failed to stage.");
    }

    set_status("Registering OEM INFs...");
    for (i = 0; i < PAYLOAD_COUNT; i++) {
        const PAYLOAD_ENTRY *e = &g_PayloadEntries[i];
        if (e->dest_kind != DEST_INF || (e->group_mask & stageMask) == 0u) continue;
        s_join_path(g_TmpPath, sizeof(g_TmpPath), g_StageDir, e->name);
        if (SetupCopyOEMInfA(g_TmpPath, g_StageDir, SPOST_PATH, 0, NULL, 0, NULL, NULL)) {
            s_copy(g_LineBuf, sizeof(g_LineBuf), "Registered INF: ");
            s_cat(g_LineBuf, sizeof(g_LineBuf), e->name);
            log_line(g_LineBuf);
        } else {
            char hexBuf[16];
            u32_to_hex(GetLastError(), hexBuf);
            s_copy(g_LineBuf, sizeof(g_LineBuf), "WARN: SetupCopyOEMInfA failed for ");
            s_cat(g_LineBuf, sizeof(g_LineBuf), e->name);
            s_cat(g_LineBuf, sizeof(g_LineBuf), " err=");
            s_cat(g_LineBuf, sizeof(g_LineBuf), hexBuf);
            log_line(g_LineBuf);
        }
    }

    if (prepareBoot) {
        prepare_boot_storage();
    } else if (g_bUsbBootMode) {
        register_safeboot_storage();
    }

    /* Pass 1: Chipset & PCIe Root Port #7 (so secondary bus 01 RTL8168h enumerates) */
    if (groupMask & GRP_CHIPSET) {
        set_status("Installing chipset & PCIe bridges...");
        install_pass(GRP_CHIPSET, &needReboot);
    }

    /* Pass 2: All remaining selected groups */
    if (groupMask & (GRP_ALL & ~GRP_CHIPSET)) {
        set_status("Installing device drivers...");
        install_pass(groupMask & (GRP_ALL & ~GRP_CHIPSET), &needReboot);
    }

    set_status(needReboot ? "Done. Reboot required." : "Done.");
    log_line("=== Installation complete ===");
    request_reboot_if_needed(needReboot);
    return TRUE;
}

/* ---- GUI & Entry Point -------------------------------------------------- */

static unsigned int read_gui_group_mask(HWND hWnd) {
    unsigned int mask = 0;
    int i;
    for (i = 0; i < NUM_GROUPS; i++) {
        if (SendDlgItemMessageA(hWnd, ID_CHK_BASE + i, BM_GETCHECK, 0, 0) == BST_CHECKED) {
            mask |= (1u << i);
        }
    }
    return mask;
}

static LRESULT CALLBACK WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        int i, y = 14;
        for (i = 0; i < NUM_GROUPS; i++) {
            HWND chk = CreateWindowA("BUTTON", g_GroupLabels[i],
                                     WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                     16, y, 540, 20, hWnd, (HMENU)(UINT_PTR)(ID_CHK_BASE + i),
                                     NULL, NULL);
            if (!(g_bNoIgfx && (1u << i) == GRP_DISPLAY)) {
                SendMessageA(chk, BM_SETCHECK, BST_CHECKED, 0);
            }
            y += 22;
        }
        {
            HWND chkT = CreateWindowA("BUTTON",
                                      "Enable xHCI USB 3.2 takeover (OFF by default; internal disk boot only)",
                                      WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                      16, y + 4, 540, 20, hWnd, (HMENU)(UINT_PTR)ID_CHK_XHCI_TAKEOVER,
                                      NULL, NULL);
            if (g_bXhciTakeover) {
                SendMessageA(chkT, BM_SETCHECK, BST_CHECKED, 0);
            }
            y += 24;
        }
        {
            HWND chkP = CreateWindowA("BUTTON",
                                      "Prepare for LattePanda Iota USB/eMMC Boot (run inside QEMU/VirtualBox)",
                                      WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                      16, y + 2, 540, 20, hWnd, (HMENU)(UINT_PTR)ID_CHK_PREPARE_BOOT,
                                      NULL, NULL);
            if (g_bPrepareBoot) {
                SendMessageA(chkP, BM_SETCHECK, BST_CHECKED, 0);
            }
            y += 28;
        }
        g_hLblStatus = CreateWindowA("STATIC", "Ready.", WS_CHILD | WS_VISIBLE,
                                     16, y, 540, 18, hWnd, (HMENU)(UINT_PTR)ID_LBL_STATUS, NULL, NULL);
        y += 22;
        g_hEditLog = CreateWindowA("EDIT", "",
                                   WS_CHILD | WS_VISIBLE | WS_BORDER | WS_VSCROLL |
                                   ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                                   16, y, 540, 150, hWnd, (HMENU)(UINT_PTR)ID_EDIT_LOG, NULL, NULL);
        y += 160;
        CreateWindowA("BUTTON", "Install", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
                      276, y, 88, 26, hWnd, (HMENU)(UINT_PTR)ID_BTN_INSTALL, NULL, NULL);
        CreateWindowA("BUTTON", "Extract...", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                      372, y, 88, 26, hWnd, (HMENU)(UINT_PTR)ID_BTN_EXTRACT, NULL, NULL);
        CreateWindowA("BUTTON", "Close", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                      468, y, 88, 26, hWnd, (HMENU)(UINT_PTR)ID_BTN_CLOSE, NULL, NULL);
        return 0;
    }

    case WM_COMMAND: {
        WORD id = LOWORD(wParam);
        if (g_bBusy) return 0;
        if (id == ID_BTN_INSTALL) {
            unsigned int mask = read_gui_group_mask(hWnd);
            BOOL take = (SendDlgItemMessageA(hWnd, ID_CHK_XHCI_TAKEOVER, BM_GETCHECK, 0, 0) == BST_CHECKED);
            BOOL prep = (SendDlgItemMessageA(hWnd, ID_CHK_PREPARE_BOOT, BM_GETCHECK, 0, 0) == BST_CHECKED);
            if (mask == 0 && !prep) {
                MessageBoxA(hWnd, "Select at least one driver group.", INSTALLER_SHORT_NAME, MB_ICONWARNING);
                return 0;
            }
            g_bBusy = TRUE;
            EnableWindow(GetDlgItem(hWnd, ID_BTN_INSTALL), FALSE);
            run_install(mask, take, prep);
            EnableWindow(GetDlgItem(hWnd, ID_BTN_INSTALL), TRUE);
            g_bBusy = FALSE;
            return 0;
        }
        if (id == ID_BTN_EXTRACT) {
            char dir[MAX_PATH];
            s_join_path(dir, sizeof(dir), g_StageDir, "EXTRACTED");
            if (extract_payload(dir, read_gui_group_mask(hWnd), FALSE)) {
                s_copy(g_LineBuf, sizeof(g_LineBuf), "Extracted files to ");
                s_cat(g_LineBuf, sizeof(g_LineBuf), dir);
                log_line(g_LineBuf);
                set_status("Extraction complete.");
            }
            return 0;
        }
        if (id == ID_BTN_CLOSE) {
            DestroyWindow(hWnd);
            return 0;
        }
        break;
    }

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hWnd, msg, wParam, lParam);
}

static void parse_cmdline(const char *cmd) {
    const char *p = cmd;
    while (*p) {
        char tok[MAX_PATH];
        size_t n = 0;
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (*p == '"') {
            p++;
            while (*p && *p != '"' && n + 1 < sizeof(tok)) tok[n++] = *p++;
            if (*p == '"') p++;
        } else {
            while (*p && *p != ' ' && *p != '\t' && n + 1 < sizeof(tok)) tok[n++] = *p++;
        }
        tok[n] = '\0';
        if (s_cmp_ci(tok, "/S") == 0 || s_cmp_ci(tok, "/SILENT") == 0) {
            g_bSilent = TRUE;
        } else if (s_cmp_ci(tok, "/NOREBOOT") == 0) {
            g_bNoReboot = TRUE;
        } else if (s_cmp_ci(tok, "/NOIGFX") == 0) {
            g_bNoIgfx = TRUE;
        } else if (s_cmp_ci(tok, "/XHCITAKEOVER") == 0) {
            g_bXhciTakeover = TRUE;
        } else if (s_cmp_ci(tok, "/PREPAREBOOT") == 0) {
            g_bPrepareBoot = TRUE;
            g_bXhciTakeover = TRUE;
        } else if (s_starts_with_ci(tok, "/EXTRACT:")) {
            s_copy(g_ExtractArg, sizeof(g_ExtractArg), tok + 9);
        } else if (s_cmp_ci(tok, "/?") == 0 || s_cmp_ci(tok, "/H") == 0) {
            MessageBoxA(NULL,
                        INSTALLER_EXE_NAME " - " INSTALLER_TITLE "\n\n"
                        "/S, /SILENT      Unattended install\n"
                        "/NOREBOOT        Skip reboot prompt\n"
                        "/NOIGFX          Skip Display driver (igfx2k.sys + igfx2kd.dll)\n"
                        "/XHCITAKEOVER    Enable xHCI USB 3.2 takeover (internal disk boot)\n"
                        "/PREPAREBOOT     Install Start=0 USB+eMMC boot drivers & CDDB (for VM->HW)\n"
                        "/EXTRACT:<dir>   Extract embedded drivers & INFs only",
                        "Usage", MB_ICONINFORMATION);
            ExitProcess(0);
        }
    }
}

void __stdcall WinMainCRTStartup(void) {
    OSVERSIONINFOA osv;
    WNDCLASSA wc;
    MSG msg;
    char logPath[MAX_PATH];

    osv.dwOSVersionInfoSize = sizeof(osv);
#ifdef WINXP64
    if (!GetVersionExA(&osv) || osv.dwPlatformId != VER_PLATFORM_WIN32_NT ||
        !(osv.dwMajorVersion > 5 || (osv.dwMajorVersion == 5 && osv.dwMinorVersion >= 2))) {
        MessageBoxA(NULL,
                    "This installer is for Windows XP Professional x64 Edition (NT 5.2+ AMD64).\n"
                    "On 32-bit Windows 2000/XP, run lpiota2k.exe. On Windows 98/98SE, run lpiota98.exe.",
                    INSTALLER_SHORT_NAME, MB_ICONERROR);
        ExitProcess(1);
    }
    g_bIsWinXP = TRUE;
#else
    if (!GetVersionExA(&osv) || osv.dwPlatformId != VER_PLATFORM_WIN32_NT || osv.dwMajorVersion < 5) {
        MessageBoxA(NULL,
                    "This installer is for Windows 2000 SP4 / Windows XP (32-bit, NT 5.0+).\n"
                    "On Windows 98 / 98SE, please run lpiota98.exe instead.",
                    INSTALLER_SHORT_NAME, MB_ICONERROR);
        ExitProcess(1);
    }
    if (osv.dwMajorVersion > 5 || (osv.dwMajorVersion == 5 && osv.dwMinorVersion >= 1)) {
        g_bIsWinXP = TRUE;
    }
#endif

    parse_cmdline(GetCommandLineA());
    if (detect_usb_boot_mode()) {
        g_bUsbBootMode = TRUE;
        g_bXhciTakeover = TRUE;
    }

    GetWindowsDirectoryA(g_WinDir, sizeof(g_WinDir));
    s_join_path(g_StageDir, sizeof(g_StageDir), g_WinDir, INSTALLER_STAGE_DIR);
    ensure_dir(g_StageDir);

    if (g_ExtractArg[0]) {
        BOOL ok = extract_payload(g_ExtractArg, GRP_ALL, g_bXhciTakeover);
        ExitProcess(ok ? 0 : 1);
    }

    s_join_path(logPath, sizeof(logPath), g_StageDir, "INSTALL.LOG");
    g_hLogFile = CreateFileA(logPath, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                             CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);

    if (g_bSilent) {
        unsigned int mask = GRP_ALL;
        if (g_bNoIgfx) mask &= ~GRP_DISPLAY;
        run_install(mask, g_bXhciTakeover, g_bPrepareBoot);
        if (g_hLogFile != INVALID_HANDLE_VALUE) CloseHandle(g_hLogFile);
        ExitProcess(0);
    }

    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = INSTALLER_CLASS_NAME;
    RegisterClassA(&wc);

    g_hMainWnd = CreateWindowA(INSTALLER_CLASS_NAME,
                               INSTALLER_TITLE,
                               WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                               CW_USEDEFAULT, CW_USEDEFAULT, 582, 460,
                               NULL, NULL, wc.hInstance, NULL);
    ShowWindow(g_hMainWnd, SW_SHOW);
    UpdateWindow(g_hMainWnd);

    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }

    if (g_hLogFile != INVALID_HANDLE_VALUE) CloseHandle(g_hLogFile);
    ExitProcess(0);
}
