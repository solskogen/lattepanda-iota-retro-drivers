/*
 * lpiota98.c - Self-Contained Windows 98 / 98SE Driver Pack Installer
 *              for LattePanda Iota (Intel N150 / Alder Lake-N)
 *
 * Toolchain: i686-w64-mingw32-gcc -nostdlib (freestanding Win32 GUI/CLI app).
 * Target OS: Windows 95 / 98 / 98SE (strict Win98 KERNEL32/USER32/GDI32/ADVAPI32
 *            imports only; zero CRT DLL or NT-only API dependencies).
 *
 * CLI flags (case-insensitive):
 *   /S or /SILENT     Unattended silent install of selected groups (writes INSTALL.LOG)
 *   /NOREBOOT         Do not prompt to restart Windows on completion
 *   /NOIGFX           Skip Display VBE/GOP driver (igfx98.drv / igfx98.vxd)
 *   /XHCITAKEOVER     Enable xHCI full USB 3.2 takeover (internal eMMC boot only)
 *   /NORAMLIMIT       Skip adding SYSTEM.INI 512 MB RAM safety limits
 *   /EXTRACT:<dir>    Extract all embedded drivers & INFs to <dir> only
 *   /? or /H          Show command-line usage
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stddef.h>
#include "payload_data.h"

/* Win98 Setup/Configuration Manager flags */
#ifndef CONFIGFLAG_REINSTALL
#define CONFIGFLAG_REINSTALL      0x00000020u
#endif
#ifndef CONFIGFLAG_FAILEDINSTALL
#define CONFIGFLAG_FAILEDINSTALL  0x00000040u
#endif

/* Control IDs */
#define ID_CHK_BASE     100
#define ID_CHK_CHIPSET  (ID_CHK_BASE + 0)
#define ID_CHK_EMMC     (ID_CHK_BASE + 1)
#define ID_CHK_USB      (ID_CHK_BASE + 2)
#define ID_CHK_AUDIO    (ID_CHK_BASE + 3)
#define ID_CHK_DISPLAY  (ID_CHK_BASE + 4)
#define ID_CHK_NET      (ID_CHK_BASE + 5)
#define ID_CHK_PLATFORM      (ID_CHK_BASE + 6)
#define ID_CHK_XHCI_TAKEOVER (ID_CHK_BASE + NUM_GROUPS)
#define ID_CHK_RAM_LIMIT     (ID_CHK_BASE + NUM_GROUPS + 1)

#define ID_EDIT_LOG     200
#define ID_BTN_INSTALL  IDOK
#define ID_BTN_EXTRACT  201
#define ID_BTN_CLOSE    IDCANCEL
#define ID_LBL_STATUS   202

#define NUM_GROUPS      7

static const char * const g_GroupLabels[NUM_GROUPS] = {
    "Chipset / UART / ACPI stubs (3 INFs)",
    "Intel eMMC SDHCI controller (emmc98.mpd)",
    "Intel xHCI USB 3.2 + USB Mass Storage (xhci98 / usbsto98 / usbmsc98)",
    "Intel HD Audio + Realtek ALC269VC (hda98.sys)",
    "Intel Display VBE/GOP + DirectDraw 2D HAL (igfx98.drv / igfx98.vxd / vmhal9x.dll)",
    "Networking: Realtek RTL8168h GbE + RTL8153 USB GbE",
    "Platform buses && RP2040 CDC (I2C, SMBus, SPI, MEI, PMT, GPIO, COM5)"
};

/* Global static buffers (keep stack frames tiny to avoid __chkstk) */
static HWND   g_hMainWnd    = NULL;
static HWND   g_hEditLog    = NULL;
static HWND   g_hLblStatus  = NULL;
static HANDLE g_hLogFile    = INVALID_HANDLE_VALUE;
static BOOL   g_bBusy       = FALSE;
static BOOL   g_bSilent     = FALSE;
static BOOL   g_bNoReboot   = FALSE;
static BOOL   g_bNoIgfx     = FALSE;
static BOOL   g_bXhciTakeover = FALSE;
static BOOL   g_bRamLimit     = TRUE;
static BOOL   g_bForceReinstall = FALSE;
static char   g_ExtractArg[MAX_PATH];

static char   g_WinDir[MAX_PATH];
static char   g_StageDir[MAX_PATH];
static char   g_LogBuf[32768];
static DWORD  g_LogLen      = 0;

static char   g_TmpPath[MAX_PATH];
static char   g_TmpPath2[MAX_PATH];
static char   g_WinInit[MAX_PATH];
static char   g_ShortDest[MAX_PATH];
static char   g_ShortNew[MAX_PATH];
static char   g_RegBuf[8192];
static char   g_HwBuf[1024];
static char   g_CompBuf[1024];
static char   g_DrvVal[256];
static char   g_ClassSub[512];
static char   g_InfPathVal[MAX_PATH];
static char   g_EnumSub[512];
static char   g_BusSub[256];
static char   g_DevSub[256];
static char   g_InstKey[256];
static char   g_DevKey[256];
static char   g_MaxPhysBuf[64];
static WIN32_FIND_DATAA g_FindData;
static WIN32_FIND_DATAA g_ScanFindData;
static char   g_SrcPathBuf[MAX_PATH];
static char   g_CabProbeBuf[MAX_PATH];
static char   g_SysDir[MAX_PATH];
static char   g_SysDriversDir[MAX_PATH];
static char   g_IoSubsysDir[MAX_PATH];
static char   g_ExpDir[MAX_PATH];
static char   g_InfDir[MAX_PATH];
static char   g_DefDevPath[MAX_PATH];
static char   g_CabCands[9][MAX_PATH];
static char   g_ScanPattern[MAX_PATH];
static char   g_ScanSubDir[MAX_PATH];
static char   g_ScanSubWin98[MAX_PATH];
static char   g_ExtractExe[MAX_PATH];
static char   g_ShortExtExe[MAX_PATH];
static char   g_ShortCabDir[MAX_PATH];
static char   g_ShortCabFile[MAX_PATH];
static char   g_ShortDestDir[MAX_PATH];
static char   g_ExtractCmd[1024];
static char   g_WdmInfPath[MAX_PATH];
static char   g_SvcVal[MAX_PATH];
static char   g_IniDrvBuf[1024];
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

static const char *s_basename(const char *path) {
    const char *p = path;
    const char *last = path;
    while (*p) {
        if (*p == '\\' || *p == '/') last = p + 1;
        p++;
    }
    return last;
}

static BOOL s_contains_ci_token(const char *list, char sep, const char *item) {
    size_t ilen = s_len(item);
    const char *p = list;
    while (*p) {
        const char *start;
        size_t tlen;
        while (*p == sep || *p == ' ' || *p == '\t') p++;
        if (!*p) break;
        start = p;
        while (*p && *p != sep) p++;
        tlen = (size_t)(p - start);
        while (tlen > 0 && (start[tlen - 1] == ' ' || start[tlen - 1] == '\t')) {
            tlen--;
        }
        if (tlen == ilen) {
            size_t k;
            BOOL eq = TRUE;
            for (k = 0; k < tlen; k++) {
                if (to_upper_ch(start[k]) != to_upper_ch(item[k])) {
                    eq = FALSE;
                    break;
                }
            }
            if (eq) return TRUE;
        }
    }
    return FALSE;
}

static BOOL s_contains_ci(const char *hay, const char *needle) {
    size_t nlen;
    size_t i;
    if (!needle || !*needle) return TRUE;
    if (!hay) return FALSE;
    nlen = s_len(needle);
    for (i = 0; hay[i]; i++) {
        size_t k = 0;
        while (k < nlen && hay[i + k] &&
               to_upper_ch(hay[i + k]) == to_upper_ch(needle[k])) {
            k++;
        }
        if (k == nlen) return TRUE;
    }
    return FALSE;
}

static void u32_to_dec(DWORD v, char *out, size_t cap) {
    char tmp[16];
    size_t n = 0, i = 0;
    if (cap == 0) return;
    if (v == 0) {
        if (cap >= 2) { out[0] = '0'; out[1] = '\0'; }
        else out[0] = '\0';
        return;
    }
    while (v && n < sizeof(tmp)) {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n > 0 && i + 1 < cap) {
        out[i++] = tmp[--n];
    }
    out[i] = '\0';
}

/* ---- Logging & UI pumping ----------------------------------------------- */

static void PumpMessages(void) {
    MSG msg;
    while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
        if (!g_hMainWnd || !IsDialogMessageA(g_hMainWnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
    }
}

static void LogAppendRaw(const char *text) {
    DWORD len = (DWORD)s_len(text);
    DWORD written = 0;

    if (g_hLogFile != INVALID_HANDLE_VALUE && len > 0) {
        WriteFile(g_hLogFile, text, len, &written, NULL);
    }

    if (g_hEditLog) {
        if (g_LogLen + len + 1 >= sizeof(g_LogBuf)) {
            /* Keep tail half when nearing buffer capacity */
            DWORD drop = sizeof(g_LogBuf) / 2u;
            DWORD remaining = g_LogLen > drop ? (g_LogLen - drop) : 0u;
            if (remaining > 0) {
                memmove(g_LogBuf, g_LogBuf + drop, remaining);
            }
            g_LogLen = remaining;
        }
        memcpy(g_LogBuf + g_LogLen, text, len);
        g_LogLen += len;
        g_LogBuf[g_LogLen] = '\0';
        SetWindowTextA(g_hEditLog, g_LogBuf);
        SendMessageA(g_hEditLog, EM_SETSEL, (WPARAM)g_LogLen, (LPARAM)g_LogLen);
        SendMessageA(g_hEditLog, EM_SCROLLCARET, 0, 0);
        PumpMessages();
    }
}

static void LogLine(const char *msg) {
    LogAppendRaw(msg);
    LogAppendRaw("\r\n");
}

static void LogKV(const char *prefix, const char *val) {
    LogAppendRaw(prefix);
    LogAppendRaw(val);
    LogAppendRaw("\r\n");
}

static void SetStatusText(const char *txt) {
    if (g_hLblStatus) {
        SetWindowTextA(g_hLblStatus, txt);
        PumpMessages();
    }
}

/* ---- Filesystem & WININIT helpers --------------------------------------- */

static void EnsureDirTree(const char *path) {
    char buf[MAX_PATH];
    size_t i = 0;
    s_copy(buf, sizeof(buf), path);
    while (buf[i]) {
        if (buf[i] == '\\' && i > 2) {
            buf[i] = '\0';
            CreateDirectoryA(buf, NULL);
            buf[i] = '\\';
        }
        i++;
    }
    if (i > 2) {
        CreateDirectoryA(buf, NULL);
    }
}

static BOOL FileExists(const char *path) {
    HANDLE h = FindFirstFileA(path, &g_FindData);
    BOOL ok = FALSE;
    if (h != INVALID_HANDLE_VALUE) {
        ok = ((g_FindData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0);
        FindClose(h);
    }
    return ok;
}

static BOOL HasWin98Cabs(const char *dir) {
    static const char *const kCabProbes[] = {
        "PRECOPY1.CAB", "BASE4.CAB", "WIN98_22.CAB", "DRIVER11.CAB"
    };
    UINT i;
    if (!dir || dir[0] == '\0') return FALSE;
    for (i = 0; i < (sizeof(kCabProbes) / sizeof(kCabProbes[0])); i++) {
        s_join_path(g_CabProbeBuf, sizeof(g_CabProbeBuf), dir, kCabProbes[i]);
        if (FileExists(g_CabProbeBuf)) {
            return TRUE;
        }
    }
    return FALSE;
}

static void StripNonRootTrailingSlash(char *p) {
    size_t n = s_len(p);
    while (n > 3 && (p[n - 1] == '\\' || p[n - 1] == '/')) {
        p[--n] = '\0';
    }
}

static BOOL TryStoreSourcePath(HKEY hSetup, const char *dir) {
    size_t len;
    BOOL regOk = FALSE;
    s_copy(g_SrcPathBuf, sizeof(g_SrcPathBuf), dir);
    len = s_len(g_SrcPathBuf);
    if (len > 0 && g_SrcPathBuf[len - 1] != '\\' && len + 1 < sizeof(g_SrcPathBuf)) {
        g_SrcPathBuf[len] = '\\';
        g_SrcPathBuf[len + 1] = '\0';
    }
    if (hSetup) {
        if (RegSetValueExA(hSetup, "SourcePath", 0, REG_SZ,
                           (const BYTE *)g_SrcPathBuf, (DWORD)(s_len(g_SrcPathBuf) + 1)) == ERROR_SUCCESS) {
            LogKV("  [OK]   Updated Setup\\SourcePath -> ", g_SrcPathBuf);
            regOk = TRUE;
        }
    }
    return regOk;
}

static BOOL IsSkippedRootScanDir(const char *name) {
    if (!name || !name[0]) return TRUE;
    if (lstrcmpiA(name, ".") == 0 || lstrcmpiA(name, "..") == 0) return TRUE;
    if (lstrcmpiA(name, "WINDOWS") == 0 || lstrcmpiA(name, "RECYCLED") == 0) return TRUE;
    if (lstrcmpiA(name, "PROGRA~1") == 0 || lstrcmpiA(name, "PROGRAM FILES") == 0) return TRUE;
    if (lstrcmpiA(name, "MYDOCU~1") == 0 || lstrcmpiA(name, "MY DOCUMENTS") == 0) return TRUE;
    return FALSE;
}

static BOOL EnsureWin98SourcePath(void) {
    HKEY hSetup = NULL;
    DWORD type = 0;
    DWORD cb = sizeof(g_SrcPathBuf) - 1;
    char drv;
    UINT i;
    HANDLE hScan;
    UINT prevErrMode = SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);

    memset(g_SrcPathBuf, 0, sizeof(g_SrcPathBuf));
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE,
                      "Software\\Microsoft\\Windows\\CurrentVersion\\Setup",
                      0, KEY_READ | KEY_WRITE, &hSetup) != ERROR_SUCCESS) {
        if (RegOpenKeyExA(HKEY_LOCAL_MACHINE,
                          "Software\\Microsoft\\Windows\\CurrentVersion\\Setup",
                          0, KEY_READ, &hSetup) != ERROR_SUCCESS) {
            hSetup = NULL;
        }
    }

    if (hSetup &&
        RegQueryValueExA(hSetup, "SourcePath", NULL, &type, (LPBYTE)g_SrcPathBuf, &cb) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ) &&
        g_SrcPathBuf[0] != '\0' &&
        HasWin98Cabs(g_SrcPathBuf)) {
        LogKV("  [OK]   Win98 CAB SourcePath: ", g_SrcPathBuf);
        RegCloseKey(hSetup);
        SetErrorMode(prevErrMode);
        return TRUE;
    }

    drv = ((g_WinDir[0] >= 'A' && g_WinDir[0] <= 'Z') ||
           (g_WinDir[0] >= 'a' && g_WinDir[0] <= 'z')) ? g_WinDir[0] : 'C';

    s_join_path(g_CabCands[0], sizeof(g_CabCands[0]), g_WinDir, "OPTIONS\\CABS");
    s_join_path(g_CabCands[1], sizeof(g_CabCands[1]), g_WinDir, "OPTIONS\\INSTALL");
    g_CabCands[2][0] = drv; g_CabCands[2][1] = ':'; g_CabCands[2][2] = '\0'; s_cat(g_CabCands[2], sizeof(g_CabCands[2]), "\\WINCD");
    g_CabCands[3][0] = drv; g_CabCands[3][1] = ':'; g_CabCands[3][2] = '\0'; s_cat(g_CabCands[3], sizeof(g_CabCands[3]), "\\WIN98");
    g_CabCands[4][0] = drv; g_CabCands[4][1] = ':'; g_CabCands[4][2] = '\0'; s_cat(g_CabCands[4], sizeof(g_CabCands[4]), "\\WIN98SE");
    g_CabCands[5][0] = drv; g_CabCands[5][1] = ':'; g_CabCands[5][2] = '\0'; s_cat(g_CabCands[5], sizeof(g_CabCands[5]), "\\CABS");
    g_CabCands[6][0] = drv; g_CabCands[6][1] = ':'; g_CabCands[6][2] = '\0'; s_cat(g_CabCands[6], sizeof(g_CabCands[6]), "\\WIN98CD");
    g_CabCands[7][0] = drv; g_CabCands[7][1] = ':'; g_CabCands[7][2] = '\0'; s_cat(g_CabCands[7], sizeof(g_CabCands[7]), "\\WINCD\\WIN98");
    g_CabCands[8][0] = drv; g_CabCands[8][1] = ':'; g_CabCands[8][2] = '\0'; s_cat(g_CabCands[8], sizeof(g_CabCands[8]), "\\WIN98\\WIN98");

    for (i = 0; i < 9; i++) {
        if (HasWin98Cabs(g_CabCands[i])) {
            BOOL regOk = TryStoreSourcePath(hSetup, g_CabCands[i]);
            if (hSetup) RegCloseKey(hSetup);
            SetErrorMode(prevErrMode);
            return regOk;
        }
    }

    /* Dynamic scan of top-level subdirectories on <drv>:\* for CAB folders */
    g_ScanPattern[0] = drv;
    g_ScanPattern[1] = ':';
    g_ScanPattern[2] = '\\';
    g_ScanPattern[3] = '*';
    g_ScanPattern[4] = '\0';
    hScan = FindFirstFileA(g_ScanPattern, &g_ScanFindData);
    if (hScan != INVALID_HANDLE_VALUE) {
        do {
            if ((g_ScanFindData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                !IsSkippedRootScanDir(g_ScanFindData.cFileName)) {
                g_ScanSubDir[0] = drv;
                g_ScanSubDir[1] = ':';
                g_ScanSubDir[2] = '\\';
                g_ScanSubDir[3] = '\0';
                s_cat(g_ScanSubDir, sizeof(g_ScanSubDir), g_ScanFindData.cFileName);
                if (HasWin98Cabs(g_ScanSubDir)) {
                    BOOL regOk = TryStoreSourcePath(hSetup, g_ScanSubDir);
                    FindClose(hScan);
                    if (hSetup) RegCloseKey(hSetup);
                    SetErrorMode(prevErrMode);
                    return regOk;
                }
                s_join_path(g_ScanSubWin98, sizeof(g_ScanSubWin98), g_ScanSubDir, "WIN98");
                if (HasWin98Cabs(g_ScanSubWin98)) {
                    BOOL regOk = TryStoreSourcePath(hSetup, g_ScanSubWin98);
                    FindClose(hScan);
                    if (hSetup) RegCloseKey(hSetup);
                    SetErrorMode(prevErrMode);
                    return regOk;
                }
            }
        } while (FindNextFileA(hScan, &g_ScanFindData));
        FindClose(hScan);
    }

    if (hSetup) RegCloseKey(hSetup);
    SetErrorMode(prevErrMode);
    return FALSE;
}

static BOOL HasCoreWdmAudioFiles(const char *sysDir, const char *sysDriversDir) {
    static const char *const kDrvFiles[] = {
        "PORTCLS.SYS", "KS.SYS", "WDMAUD.SYS", "KMIXER.SYS", "SYSAUDIO.SYS", "SWENUM.SYS"
    };
    static const char *const kSysFiles[] = {
        "WDMAUD.DRV", "KSUSER.DLL"
    };
    UINT i;

    for (i = 0; i < (sizeof(kDrvFiles) / sizeof(kDrvFiles[0])); i++) {
        s_join_path(g_CabProbeBuf, sizeof(g_CabProbeBuf), sysDriversDir, kDrvFiles[i]);
        if (!FileExists(g_CabProbeBuf)) return FALSE;
    }
    for (i = 0; i < (sizeof(kSysFiles) / sizeof(kSysFiles[0])); i++) {
        s_join_path(g_CabProbeBuf, sizeof(g_CabProbeBuf), sysDir, kSysFiles[i]);
        if (!FileExists(g_CabProbeBuf)) return FALSE;
    }
    return TRUE;
}

static BOOL IsWdmAudioInstalled(const char *sysDir, const char *sysDriversDir) {
    HKEY hKey = NULL;
    if (!HasCoreWdmAudioFiles(sysDir, sysDriversDir)) {
        return FALSE;
    }
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE,
                      "System\\CurrentControlSet\\Control\\MediaCategories",
                      0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return FALSE;
    }
    RegCloseKey(hKey);
    return TRUE;
}

static void RunHiddenExtract(const char *extractExeShort, const char *shortDest,
                             const char *shortCabFile, const char *cabWorkDir,
                             const char *fileName) {
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    DWORD ticks;

    s_copy(g_ExtractCmd, sizeof(g_ExtractCmd), extractExeShort);
    s_cat(g_ExtractCmd, sizeof(g_ExtractCmd), " /Y /A /L ");
    s_cat(g_ExtractCmd, sizeof(g_ExtractCmd), shortDest);
    s_cat(g_ExtractCmd, sizeof(g_ExtractCmd), " ");
    s_cat(g_ExtractCmd, sizeof(g_ExtractCmd), shortCabFile);
    s_cat(g_ExtractCmd, sizeof(g_ExtractCmd), " ");
    s_cat(g_ExtractCmd, sizeof(g_ExtractCmd), fileName);

    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    if (!CreateProcessA(NULL, g_ExtractCmd, NULL, NULL, FALSE, 0, NULL, cabWorkDir, &si, &pi)) {
        return;
    }
    for (ticks = 0; ticks < 300; ticks++) {
        if (WaitForSingleObject(pi.hProcess, 100) != WAIT_TIMEOUT) {
            break;
        }
        PumpMessages();
    }
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
}

static void PreExtractWdmAudioFromCabs(const char *cabDir, const char *sysDir, const char *sysDriversDir) {
    static const char *const kCabChains[] = { "DRIVER11.CAB", "WIN98_22.CAB", "BASE4.CAB" };
    static const char *const kDrvTargets[] = {
        "KS.SYS", "PORTCLS.SYS", "WDMAUD.SYS", "KMIXER.SYS",
        "SYSAUDIO.SYS", "SWENUM.SYS", "STREAM.SYS", "REDBOOK.SYS", "SWMIDI.SYS"
    };
    static const char *const kSysTargets[] = {
        "WDMAUD.DRV", "KSUSER.DLL", "STREAMCI.DLL"
    };
    UINT c, i;
    DWORD extracted = 0;
    DWORD rc;
    char cabChainExists[3];

    if (!cabDir || !cabDir[0]) return;

    s_join_path(g_ExtractExe, sizeof(g_ExtractExe), g_WinDir, "COMMAND\\EXTRACT.EXE");
    if (!FileExists(g_ExtractExe)) {
        s_join_path(g_ExtractExe, sizeof(g_ExtractExe), cabDir, "EXTRACT.EXE");
        if (!FileExists(g_ExtractExe)) {
            LogLine("  [WARN] EXTRACT.EXE not found; cannot pre-extract WDM audio files from CABs.");
            return;
        }
    }

    rc = GetShortPathNameA(g_ExtractExe, g_ShortExtExe, sizeof(g_ShortExtExe));
    if (rc == 0 || rc >= sizeof(g_ShortExtExe)) {
        s_copy(g_ShortExtExe, sizeof(g_ShortExtExe), g_ExtractExe);
    }

    s_copy(g_ShortCabDir, sizeof(g_ShortCabDir), cabDir);
    StripNonRootTrailingSlash(g_ShortCabDir);
    rc = GetShortPathNameA(g_ShortCabDir, g_TmpPath, sizeof(g_TmpPath));
    if (rc > 0 && rc < sizeof(g_ShortCabDir)) {
        s_copy(g_ShortCabDir, sizeof(g_ShortCabDir), g_TmpPath);
        StripNonRootTrailingSlash(g_ShortCabDir);
    }

    for (c = 0; c < 3; c++) {
        s_join_path(g_CabProbeBuf, sizeof(g_CabProbeBuf), g_ShortCabDir, kCabChains[c]);
        cabChainExists[c] = FileExists(g_CabProbeBuf) ? 1 : 0;
    }

    /* Extract SYSTEM32\DRIVERS targets */
    rc = GetShortPathNameA(sysDriversDir, g_ShortDestDir, sizeof(g_ShortDestDir));
    if (rc == 0 || rc >= sizeof(g_ShortDestDir)) {
        s_copy(g_ShortDestDir, sizeof(g_ShortDestDir), sysDriversDir);
    }
    StripNonRootTrailingSlash(g_ShortDestDir);

    for (i = 0; i < (sizeof(kDrvTargets) / sizeof(kDrvTargets[0])); i++) {
        s_join_path(g_TmpPath, sizeof(g_TmpPath), sysDriversDir, kDrvTargets[i]);
        if (FileExists(g_TmpPath)) continue;
        for (c = 0; c < 3; c++) {
            if (!cabChainExists[c]) continue;
            s_join_path(g_ShortCabFile, sizeof(g_ShortCabFile), g_ShortCabDir, kCabChains[c]);
            RunHiddenExtract(g_ShortExtExe, g_ShortDestDir, g_ShortCabFile, g_ShortCabDir, kDrvTargets[i]);
            if (FileExists(g_TmpPath)) {
                LogKV("  [CAB]  Extracted ", g_TmpPath);
                extracted++;
                break;
            }
        }
    }

    /* Extract SYSTEM targets */
    rc = GetShortPathNameA(sysDir, g_ShortDestDir, sizeof(g_ShortDestDir));
    if (rc == 0 || rc >= sizeof(g_ShortDestDir)) {
        s_copy(g_ShortDestDir, sizeof(g_ShortDestDir), sysDir);
    }
    StripNonRootTrailingSlash(g_ShortDestDir);

    for (i = 0; i < (sizeof(kSysTargets) / sizeof(kSysTargets[0])); i++) {
        s_join_path(g_TmpPath, sizeof(g_TmpPath), sysDir, kSysTargets[i]);
        if (FileExists(g_TmpPath)) continue;
        for (c = 0; c < 3; c++) {
            if (!cabChainExists[c]) continue;
            s_join_path(g_ShortCabFile, sizeof(g_ShortCabFile), g_ShortCabDir, kCabChains[c]);
            RunHiddenExtract(g_ShortExtExe, g_ShortDestDir, g_ShortCabFile, g_ShortCabDir, kSysTargets[i]);
            if (FileExists(g_TmpPath)) {
                LogKV("  [CAB]  Extracted ", g_TmpPath);
                extracted++;
                break;
            }
        }
    }

    if (extracted > 0) {
        char num[16];
        u32_to_dec(extracted, num, sizeof(num));
        LogKV("  [OK]   Pre-extracted Win98 WDM audio files from CABs: ", num);
    }
}

static void EnsureRegStringIfMissing(HKEY hRoot, const char *subKey, const char *valName, const char *valData) {
    HKEY hKey = NULL;
    DWORD type = 0, cb = sizeof(g_SvcVal) - 1;
    if (RegCreateKeyExA(hRoot, subKey, 0, NULL, 0, KEY_READ | KEY_WRITE, NULL, &hKey, NULL) != ERROR_SUCCESS) {
        return;
    }
    memset(g_SvcVal, 0, sizeof(g_SvcVal));
    if (RegQueryValueExA(hKey, valName, NULL, &type, (LPBYTE)g_SvcVal, &cb) != ERROR_SUCCESS ||
        type != REG_SZ || g_SvcVal[0] == '\0') {
        RegSetValueExA(hKey, valName, 0, REG_SZ, (const BYTE *)valData, (DWORD)(s_len(valData) + 1));
    }
    RegCloseKey(hKey);
}

static void EnsureSystemIniDriverEntry(const char *prefix, const char *drvName) {
    static const char *const kWaveKeys[10] = {
        "wave", "wave1", "wave2", "wave3", "wave4", "wave5", "wave6", "wave7", "wave8", "wave9"
    };
    static const char *const kMixerKeys[10] = {
        "mixer", "mixer1", "mixer2", "mixer3", "mixer4", "mixer5", "mixer6", "mixer7", "mixer8", "mixer9"
    };
    const char *const *keys = (lstrcmpiA(prefix, "wave") == 0) ? kWaveKeys : kMixerKeys;
    const char *firstEmpty = NULL;
    UINT i;

    for (i = 0; i < 10; i++) {
        memset(g_IniDrvBuf, 0, sizeof(g_IniDrvBuf));
        GetPrivateProfileStringA("drivers", keys[i], "", g_IniDrvBuf, sizeof(g_IniDrvBuf), "SYSTEM.INI");
        if (g_IniDrvBuf[0] == '\0') {
            if (!firstEmpty) firstEmpty = keys[i];
        } else if (lstrcmpiA(g_IniDrvBuf, drvName) == 0) {
            return;
        }
    }
    if (firstEmpty) {
        WritePrivateProfileStringA("drivers", firstEmpty, drvName, "SYSTEM.INI");
    }
}

static void EnsureWdmAudioRegistered(const char *sysDir, const char *sysDriversDir, BOOL *pRebootRequired) {
    HKEY hKey = NULL;
    HKEY hRunOnce = NULL;

    if (!HasCoreWdmAudioFiles(sysDir, sysDriversDir)) {
        return;
    }

    EnsureRegStringIfMissing(HKEY_LOCAL_MACHINE,
                             "System\\CurrentControlSet\\Services\\wdmaud",
                             "ImagePath",
                             "\\SystemRoot\\system32\\drivers\\wdmaud.sys");
    EnsureRegStringIfMissing(HKEY_LOCAL_MACHINE,
                             "System\\CurrentControlSet\\Services\\redbook",
                             "ImagePath",
                             "\\SystemRoot\\system32\\drivers\\redbook.sys");

    if (RegCreateKeyExA(HKEY_LOCAL_MACHINE,
                        "System\\CurrentControlSet\\Control\\MediaCategories",
                        0, NULL, 0, KEY_READ | KEY_WRITE, NULL, &hKey, NULL) == ERROR_SUCCESS) {
        RegCloseKey(hKey);
    }

    EnsureSystemIniDriverEntry("wave", "wdmaud.drv");
    EnsureSystemIniDriverEntry("mixer", "wdmaud.drv");

    s_join_path(g_WdmInfPath, sizeof(g_WdmInfPath), g_WinDir, "INF\\WDMAUDIO.inf");
    if (FileExists(g_WdmInfPath)) {
        BOOL needSysAudio = TRUE;
        BOOL needKmixer = TRUE;

        if (RegOpenKeyExA(HKEY_LOCAL_MACHINE,
                          "Enum\\SW\\{A7C7A5B0-5AF3-11D1-9CED-00A024BF0407}",
                          0, KEY_READ, &hKey) == ERROR_SUCCESS) {
            RegCloseKey(hKey);
            needSysAudio = FALSE;
        }
        if (RegOpenKeyExA(HKEY_LOCAL_MACHINE,
                          "Enum\\SW\\{B7EAFDC0-A680-11D0-96D8-00AA0051E51D}",
                          0, KEY_READ, &hKey) == ERROR_SUCCESS) {
            RegCloseKey(hKey);
            needKmixer = FALSE;
        }

        if ((needSysAudio || needKmixer) &&
            RegCreateKeyExA(HKEY_LOCAL_MACHINE,
                            "Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce",
                            0, NULL, 0, KEY_READ | KEY_WRITE, NULL, &hRunOnce, NULL) == ERROR_SUCCESS) {
            if (needSysAudio) {
                s_copy(g_ExtractCmd, sizeof(g_ExtractCmd),
                       "rundll32.exe /N streamci.dll,StreamingDeviceSetup {A7C7A5B0-5AF3-11D1-9CED-00A024BF0407},{9B365890-165F-11D0-A195-0020AFD156E4},{A7C7A5B1-5AF3-11D1-9CED-00A024BF0407},");
                s_cat(g_ExtractCmd, sizeof(g_ExtractCmd), g_WdmInfPath);
                s_cat(g_ExtractCmd, sizeof(g_ExtractCmd), ",WDM_SYSAUDIO.Interface.Install");
                RegSetValueExA(hRunOnce, "WDM_SYSAUDIO", 0, REG_SZ,
                               (const BYTE *)g_ExtractCmd, (DWORD)(s_len(g_ExtractCmd) + 1));
                if (pRebootRequired) *pRebootRequired = TRUE;
            }
            if (needKmixer) {
                s_copy(g_ExtractCmd, sizeof(g_ExtractCmd),
                       "rundll32.exe /N streamci.dll,StreamingDeviceSetup {B7EAFDC0-A680-11D0-96D8-00AA0051E51D},{9B365890-165F-11D0-A195-0020AFD156E4},{AD809C00-7B88-11D0-A5D6-28DB04C10000},");
                s_cat(g_ExtractCmd, sizeof(g_ExtractCmd), g_WdmInfPath);
                s_cat(g_ExtractCmd, sizeof(g_ExtractCmd), ",WDM_KMIXER.Interface.Install");
                RegSetValueExA(hRunOnce, "WDM_KMIXER0", 0, REG_SZ,
                               (const BYTE *)g_ExtractCmd, (DWORD)(s_len(g_ExtractCmd) + 1));

                s_copy(g_ExtractCmd, sizeof(g_ExtractCmd),
                       "rundll32.exe /N streamci.dll,StreamingDeviceSetup {B7EAFDC0-A680-11D0-96D8-00AA0051E51D},{9B365890-165F-11D0-A195-0020AFD156E4},{6994AD04-93EF-11D0-A3CC-00A0C9223196},");
                s_cat(g_ExtractCmd, sizeof(g_ExtractCmd), g_WdmInfPath);
                s_cat(g_ExtractCmd, sizeof(g_ExtractCmd), ",WDM_KMIXER.Interface.Install");
                RegSetValueExA(hRunOnce, "WDM_KMIXER1", 0, REG_SZ,
                               (const BYTE *)g_ExtractCmd, (DWORD)(s_len(g_ExtractCmd) + 1));
                if (pRebootRequired) *pRebootRequired = TRUE;
            }
            RegCloseKey(hRunOnce);
        }
    }
}

static BOOL WriteWholeFile(const char *path, const unsigned char *data, DWORD size, DWORD *outErr) {
    HANDLE hFile;
    DWORD written = 0;
    SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL);
    hFile = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) {
        if (outErr) *outErr = GetLastError();
        return FALSE;
    }
    if (size > 0 && (!WriteFile(hFile, data, size, &written, NULL) || written != size)) {
        if (outErr) *outErr = GetLastError();
        CloseHandle(hFile);
        return FALSE;
    }
    CloseHandle(hFile);
    if (outErr) *outErr = 0;
    return TRUE;
}

static void BuildShortRenamePath(const char *dirPath, const char *shortName, char *out, size_t cap) {
    char shortDir[MAX_PATH];
    DWORD rc = GetShortPathNameA(dirPath, shortDir, sizeof(shortDir));
    if (rc == 0 || rc >= sizeof(shortDir)) {
        s_copy(shortDir, sizeof(shortDir), dirPath);
    }
    s_join_path(out, cap, shortDir, shortName);
}

static char g_BakPath[MAX_PATH];
static char g_NewPath[MAX_PATH];

/* Replace a live driver file without ever leaving a truncated copy behind:
 * back up the old one, write + verify <dest>.LPN, then swap. If the file is
 * locked the caller falls back to WININIT.INI [Rename]. */
static BOOL WriteFileSafely(const char *dest, const char *fileName,
                            const unsigned char *data, DWORD size, DWORD *pErr)
{
    HANDLE h;
    DWORD sz;
    char bakDir[MAX_PATH];

    s_join_path(bakDir, sizeof(bakDir), g_StageDir, "BAK");
    EnsureDirTree(bakDir);
    s_join_path(g_BakPath, sizeof(g_BakPath), bakDir, fileName);

    SetFileAttributesA(dest, FILE_ATTRIBUTE_NORMAL);
    if (!CopyFileA(dest, g_BakPath, FALSE)) {
        /* Nothing to replace (fresh install): a plain write cannot corrupt anything. */
        return WriteWholeFile(dest, data, size, pErr);
    }

    s_copy(g_NewPath, sizeof(g_NewPath), dest);
    s_cat(g_NewPath, sizeof(g_NewPath), ".LPN");
    if (!WriteWholeFile(g_NewPath, data, size, pErr)) {
        DeleteFileA(g_NewPath);
        return FALSE;
    }
    h = CreateFileA(g_NewPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    sz = (h != INVALID_HANDLE_VALUE) ? GetFileSize(h, NULL) : 0xFFFFFFFFu;
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    if (sz != size) {
        DeleteFileA(g_NewPath);
        if (pErr) *pErr = ERROR_WRITE_FAULT;
        return FALSE;
    }
    if (!DeleteFileA(dest)) {
        if (pErr) *pErr = GetLastError();
        DeleteFileA(g_NewPath);
        return FALSE;
    }
    if (!MoveFileA(g_NewPath, dest)) {
        if (pErr) *pErr = GetLastError();
        CopyFileA(g_BakPath, dest, FALSE); /* restore the previous driver */
        DeleteFileA(g_NewPath);
        return FALSE;
    }
    if (pErr) *pErr = 0;
    return TRUE;
}

static BOOL DeployWithWinInitFallback(
    const char *destDir,
    const char *fileName,
    const unsigned char *data,
    DWORD size,
    BOOL *pRebootRequired)
{
    DWORD err = 0;
    char newName[MAX_PATH];
    char shortBase[16];
    const char *dot;
    size_t stemLen;

    s_join_path(g_TmpPath, sizeof(g_TmpPath), destDir, fileName);
    if (WriteFileSafely(g_TmpPath, fileName, data, size, &err)) {
        LogKV("  [OK]   ", g_TmpPath);
        return TRUE;
    }

    if (err == ERROR_SHARING_VIOLATION || err == ERROR_ACCESS_DENIED) {
        /* Destination driver/VxD is currently locked in memory; queue WININIT.INI rename */
        char ext0;
        char newExt[5];
        s_copy(shortBase, sizeof(shortBase), fileName);
        dot = shortBase;
        while (*dot && *dot != '.') dot++;
        ext0 = (*dot == '.' && dot[1] != '\0') ? to_upper_ch(dot[1]) : 'N';
        stemLen = (size_t)(dot - shortBase);
        if (stemLen > 8) stemLen = 8;
        s_copy(newName, sizeof(newName), "");
        if (stemLen > 0) {
            memcpy(newName, shortBase, stemLen);
            newName[stemLen] = '\0';
        }
        newExt[0] = '.';
        newExt[1] = ext0;
        newExt[2] = 'N';
        newExt[3] = 'W';
        newExt[4] = '\0';
        s_cat(newName, sizeof(newName), newExt);

        s_join_path(g_TmpPath2, sizeof(g_TmpPath2), destDir, newName);
        if (WriteWholeFile(g_TmpPath2, data, size, &err)) {
            s_join_path(g_WinInit, sizeof(g_WinInit), g_WinDir, "WININIT.INI");
            BuildShortRenamePath(destDir, fileName, g_ShortDest, sizeof(g_ShortDest));
            BuildShortRenamePath(destDir, newName, g_ShortNew, sizeof(g_ShortNew));
            if (WritePrivateProfileStringA("Rename", g_ShortDest, g_ShortNew, g_WinInit)) {
                if (pRebootRequired) *pRebootRequired = TRUE;
                LogKV("  [LOCKED -> WININIT.INI] ", g_TmpPath);
                return TRUE;
            }
            err = GetLastError();
            DeleteFileA(g_TmpPath2);
        }
    }

    {
        char num[16];
        u32_to_dec(err, num, sizeof(num));
        LogAppendRaw("  [FAIL] ");
        LogAppendRaw(g_TmpPath);
        LogAppendRaw(" (Win32 error ");
        LogAppendRaw(num);
        LogLine(")");
    }
    return FALSE;
}

/* ---- Registry helpers --------------------------------------------------- */

static BOOL AppendRegPathList(HKEY hRoot, const char *subKey, const char *valName, const char *dirToAdd, const char *defaultBase) {
    HKEY hKey = NULL;
    DWORD type = 0;
    DWORD cb = sizeof(g_RegBuf) - 1;
    LONG rc;

    rc = RegCreateKeyExA(hRoot, subKey, 0, NULL, 0, KEY_READ | KEY_WRITE, NULL, &hKey, NULL);
    if (rc != ERROR_SUCCESS) {
        return FALSE;
    }

    memset(g_RegBuf, 0, sizeof(g_RegBuf));
    rc = RegQueryValueExA(hKey, valName, NULL, &type, (LPBYTE)g_RegBuf, &cb);
    if (rc == ERROR_SUCCESS && type != REG_SZ && type != REG_EXPAND_SZ) {
        /* Unknown value type: never overwrite something we cannot round-trip. */
        RegCloseKey(hKey);
        return FALSE;
    }
    if (rc != ERROR_SUCCESS && rc != ERROR_FILE_NOT_FOUND) {
        /* ERROR_MORE_DATA / access errors: do NOT replace the user's search path
         * with just the default, that silently drops their other directories. */
        RegCloseKey(hKey);
        return FALSE;
    }
    if (rc != ERROR_SUCCESS) {
        type = REG_SZ; /* value does not exist yet */
    }
    if (rc != ERROR_SUCCESS || g_RegBuf[0] == '\0') {
        if (defaultBase && defaultBase[0]) {
            s_copy(g_RegBuf, sizeof(g_RegBuf), defaultBase);
        } else {
            g_RegBuf[0] = '\0';
        }
    } else {
        g_RegBuf[sizeof(g_RegBuf) - 1] = '\0';
    }

    if (!s_contains_ci_token(g_RegBuf, ';', dirToAdd)) {
        if (g_RegBuf[0] != '\0') {
            size_t cur = s_len(g_RegBuf);
            if (g_RegBuf[cur - 1] != ';') {
                s_cat(g_RegBuf, sizeof(g_RegBuf), ";");
            }
        }
        s_cat(g_RegBuf, sizeof(g_RegBuf), dirToAdd);
        rc = RegSetValueExA(hKey, valName, 0, type, (const BYTE *)g_RegBuf, (DWORD)(s_len(g_RegBuf) + 1));
        RegCloseKey(hKey);
        return (rc == ERROR_SUCCESS);
    }

    RegCloseKey(hKey);
    return TRUE;
}

static BOOL IsOtherInfReferenced(const char *shortName) {
    HKEY hCls = NULL;
    DWORD ci;
    char clsName[128];
    char subName[128];
    char val[MAX_PATH];
    BOOL found = FALSE;

    if (!shortName || !shortName[0]) return FALSE;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "System\\CurrentControlSet\\Services\\Class",
                      0, KEY_READ, &hCls) != ERROR_SUCCESS) {
        return FALSE;
    }
    for (ci = 0; !found; ci++) {
        HKEY hClass = NULL;
        DWORD si;
        DWORD n = sizeof(clsName);
        if (RegEnumKeyExA(hCls, ci, clsName, &n, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        if (RegOpenKeyExA(hCls, clsName, 0, KEY_READ, &hClass) != ERROR_SUCCESS) continue;
        for (si = 0; !found; si++) {
            HKEY hSub = NULL;
            DWORD type = 0, cb = sizeof(val) - 1;
            n = sizeof(subName);
            if (RegEnumKeyExA(hClass, si, subName, &n, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
            if (RegOpenKeyExA(hClass, subName, 0, KEY_READ, &hSub) != ERROR_SUCCESS) continue;
            memset(val, 0, sizeof(val));
            if (RegQueryValueExA(hSub, "InfPath", NULL, &type, (LPBYTE)val, &cb) == ERROR_SUCCESS &&
                type == REG_SZ && lstrcmpiA(s_basename(val), shortName) == 0) {
                found = TRUE;
            }
            RegCloseKey(hSub);
        }
        RegCloseKey(hClass);
    }
    RegCloseKey(hCls);
    return found;
}

static void RemoveStaleOtherInfs(UINT groupMask) {
    WIN32_FIND_DATAA fd;
    HANDLE hFind;
    char pattern[MAX_PATH];
    char infOtherDir[MAX_PATH];

    s_join_path(infOtherDir, sizeof(infOtherDir), g_WinDir, "INF\\OTHER");
    s_join_path(pattern, sizeof(pattern), infOtherDir, "LattePanda Iota*.inf");

    hFind = FindFirstFileA(pattern, &fd);
    if (hFind == INVALID_HANDLE_VALUE) {
        return;
    }
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            s_join_path(g_TmpPath, sizeof(g_TmpPath), infOtherDir, fd.cFileName);
            if (IsOtherInfReferenced(fd.cFileName) ||
                (fd.cAlternateFileName[0] && IsOtherInfReferenced(fd.cAlternateFileName))) {
                if ((groupMask & GRP_AUDIO) && s_contains_ci(fd.cFileName, "HDA98")) {
                    s_join_path(g_TmpPath2, sizeof(g_TmpPath2), g_StageDir, "HDA98.INF");
                    SetFileAttributesA(g_TmpPath, FILE_ATTRIBUTE_NORMAL);
                    if (CopyFileA(g_TmpPath2, g_TmpPath, FALSE)) {
                        LogKV("  [SYNC] Updated cached OEM INF from staged HDA98.INF: ", fd.cFileName);
                        continue;
                    }
                }
                /* A bound device still points at this OEM INF copy; deleting it
                 * would leave a dangling Class\...\InfPath. */
                LogKV("  [KEEP]  OEM INF still referenced by a bound device: ", fd.cFileName);
                continue;
            }
            if (DeleteFileA(g_TmpPath)) {
                LogKV("  [CLEAN] Removed stale OEM INF: ", fd.cFileName);
            }
        }
    } while (FindNextFileA(hFind, &fd));
    FindClose(hFind);
}

static void DeleteIfExists(const char *path, const char *label) {
    SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL);
    if (DeleteFileA(path)) {
        LogKV("  [CLEAN] Cleared PnP cache: ", label);
    }
}

/* ---- Enum scanner & DevNode re-enumeration ------------------------------ */

static const HWID_ENTRY *FindMatchingHwid(const char *tokenList, UINT groupMask) {
    const char *p = tokenList;
    while (*p) {
        const char *start;
        size_t tlen;
        UINT i;
        while (*p == ',' || *p == ' ' || *p == '\t') p++;
        if (!*p) break;
        start = p;
        while (*p && *p != ',') p++;
        tlen = (size_t)(p - start);
        while (tlen > 0 && (start[tlen - 1] == ' ' || start[tlen - 1] == '\t')) {
            tlen--;
        }
        if (tlen > 0) {
            for (i = 0; i < HWID_COUNT; i++) {
                const HWID_ENTRY *e = &g_HwidEntries[i];
                size_t elen;
                if (!(e->group_bit & groupMask)) continue;
                elen = s_len(e->hwid);
                if (elen == tlen) {
                    size_t k;
                    BOOL eq = TRUE;
                    for (k = 0; k < tlen; k++) {
                        if (to_upper_ch(start[k]) != to_upper_ch(e->hwid[k])) {
                            eq = FALSE;
                            break;
                        }
                    }
                    if (eq) return e;
                }
            }
        }
    }
    return NULL;
}

static BOOL IsBoundToExpectedInf(const char *driverVal, const char *expectedInf) {
    HKEY hClass = NULL;
    DWORD type = 0, cb = sizeof(g_InfPathVal) - 1;
    LONG rc;
    const char *base;
    char prov[128];

    if (!driverVal || !driverVal[0]) return FALSE;
    s_copy(g_ClassSub, sizeof(g_ClassSub), "System\\CurrentControlSet\\Services\\Class\\");
    s_cat(g_ClassSub, sizeof(g_ClassSub), driverVal);

    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, g_ClassSub, 0, KEY_READ, &hClass) != ERROR_SUCCESS) {
        return FALSE;
    }
    memset(g_InfPathVal, 0, sizeof(g_InfPathVal));
    rc = RegQueryValueExA(hClass, "InfPath", NULL, &type, (LPBYTE)g_InfPathVal, &cb);
    if (rc == ERROR_SUCCESS && type == REG_SZ && g_InfPathVal[0]) {
        g_InfPathVal[sizeof(g_InfPathVal) - 1] = '\0';
        base = s_basename(g_InfPathVal);
        if (lstrcmpiA(base, expectedInf) == 0) {
            RegCloseKey(hClass);
            return TRUE;
        }
    }
    /* Win98 copies OEM INFs to INF\OTHER under a short generated name
     * (e.g. LATTEP~1.INF), so the basename above essentially never equals
     * our INF name. Treat a device as already bound when its driver came from
     * this driver pack. Re-queuing bound boot-critical devices (eMMC, PCI
     * bridges) on every run is a boot risk. */
    memset(prov, 0, sizeof(prov));
    cb = sizeof(prov) - 1;
    rc = RegQueryValueExA(hClass, "ProviderName", NULL, &type, (LPBYTE)prov, &cb);
    RegCloseKey(hClass);
    return (rc == ERROR_SUCCESS && type == REG_SZ && s_contains_ci(prov, "LattePanda Iota")) ? TRUE : FALSE;
}

static void ScanBusAndMarkReinstall(
    const char *busName,
    UINT groupMask,
    DWORD *pMatched,
    DWORD *pMarked,
    BOOL *pRebootRequired)
{
    HKEY hBus = NULL;
    DWORD devIdx = 0;

    s_copy(g_BusSub, sizeof(g_BusSub), "Enum\\");
    s_cat(g_BusSub, sizeof(g_BusSub), busName);

    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, g_BusSub, 0, KEY_READ, &hBus) != ERROR_SUCCESS) {
        return;
    }

    for (devIdx = 0; ; devIdx++) {
        HKEY hDev = NULL;
        DWORD devLen = sizeof(g_DevKey);
        DWORD instIdx = 0;
        if (RegEnumKeyExA(hBus, devIdx, g_DevKey, &devLen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) {
            break;
        }
        s_copy(g_DevSub, sizeof(g_DevSub), g_BusSub);
        s_cat(g_DevSub, sizeof(g_DevSub), "\\");
        s_cat(g_DevSub, sizeof(g_DevSub), g_DevKey);
        if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, g_DevSub, 0, KEY_READ, &hDev) != ERROR_SUCCESS) {
            continue;
        }

        for (instIdx = 0; ; instIdx++) {
            HKEY hInst = NULL;
            DWORD instLen = sizeof(g_InstKey);
            DWORD type = 0, cb;
            const HWID_ENTRY *match = NULL;

            if (RegEnumKeyExA(hDev, instIdx, g_InstKey, &instLen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) {
                break;
            }
            s_copy(g_EnumSub, sizeof(g_EnumSub), g_DevSub);
            s_cat(g_EnumSub, sizeof(g_EnumSub), "\\");
            s_cat(g_EnumSub, sizeof(g_EnumSub), g_InstKey);

            if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, g_EnumSub, 0, KEY_READ | KEY_WRITE, &hInst) != ERROR_SUCCESS) {
                continue;
            }

            memset(g_HwBuf, 0, sizeof(g_HwBuf));
            cb = sizeof(g_HwBuf) - 1;
            if (RegQueryValueExA(hInst, "HardwareID", NULL, &type, (LPBYTE)g_HwBuf, &cb) == ERROR_SUCCESS &&
                type == REG_SZ) {
                match = FindMatchingHwid(g_HwBuf, groupMask);
            }

            if (!match) {
                memset(g_CompBuf, 0, sizeof(g_CompBuf));
                cb = sizeof(g_CompBuf) - 1;
                if (RegQueryValueExA(hInst, "CompatibleIDs", NULL, &type, (LPBYTE)g_CompBuf, &cb) == ERROR_SUCCESS &&
                    type == REG_SZ) {
                    match = FindMatchingHwid(g_CompBuf, groupMask);
                }
            }

            if (match) {
                DWORD cfgFlags = 0;
                DWORD cfgType = 0, cfgCb = sizeof(cfgFlags);
                DWORD drvType = 0, drvCb = sizeof(g_DrvVal) - 1;
                BOOL hasDriver;

                (*pMatched)++;

                if (RegQueryValueExA(hInst, "ConfigFlags", NULL, &cfgType, (LPBYTE)&cfgFlags, &cfgCb) != ERROR_SUCCESS ||
                    cfgCb < sizeof(DWORD)) {
                    cfgFlags = 0;
                }

                memset(g_DrvVal, 0, sizeof(g_DrvVal));
                hasDriver = (RegQueryValueExA(hInst, "Driver", NULL, &drvType, (LPBYTE)g_DrvVal, &drvCb) == ERROR_SUCCESS &&
                             drvType == REG_SZ && g_DrvVal[0] != '\0');

                if (hasDriver &&
                    !(cfgFlags & CONFIGFLAG_FAILEDINSTALL) &&
                    IsBoundToExpectedInf(g_DrvVal, match->inf_name) &&
                    (!g_bForceReinstall || (match->group_bit & (GRP_EMMC | GRP_CHIPSET)))) {
                    LogAppendRaw("  [OK]     ");
                    LogAppendRaw(busName);
                    LogAppendRaw("\\");
                    LogAppendRaw(g_DevKey);
                    LogAppendRaw(" -> already bound (");
                    LogAppendRaw(match->inf_name);
                    LogLine(")");
                } else {
                    DWORD newFlags = (cfgFlags & ~CONFIGFLAG_FAILEDINSTALL) | CONFIGFLAG_REINSTALL;
                    if (RegSetValueExA(hInst, "ConfigFlags", 0, REG_BINARY, (const BYTE *)&newFlags, sizeof(newFlags)) == ERROR_SUCCESS) {
                        (*pMarked)++;
                        *pRebootRequired = TRUE;
                        LogAppendRaw("  [MARKED] ");
                        LogAppendRaw(busName);
                        LogAppendRaw("\\");
                        LogAppendRaw(g_DevKey);
                        LogAppendRaw(" -> ");
                        LogAppendRaw(match->inf_name);
                        LogLine(" (queued for PnP install)");
                    }
                }
            }

            RegCloseKey(hInst);
        }
        RegCloseKey(hDev);
    }
    RegCloseKey(hBus);
}

/* ---- Core Actions: Extract Only & Full Install -------------------------- */

static BOOL StartsWithCIBuf(const unsigned char *buf, DWORD avail, const char *kw) {
    DWORD k = 0;
    while (kw[k]) {
        if (k >= avail || to_upper_ch((char)buf[k]) != kw[k]) {
            return FALSE;
        }
        k++;
    }
    return TRUE;
}

static BOOL WriteStagedInf(
    const char *path,
    const unsigned char *data,
    DWORD size,
    BOOL stripCopyFiles,
    BOOL enableXhciTakeover,
    BOOL stripWdmInclude,
    DWORD *pErr)
{
    DWORD i = 0;
    DWORD outLen = 0;
    BOOL inSkipSection = FALSE;
    if ((!stripCopyFiles && !enableXhciTakeover && !stripWdmInclude) || size >= sizeof(g_InfBuf) - 256) {
        return WriteWholeFile(path, data, size, pErr);
    }
    while (i < size) {
        DWORD lineStart = i;
        DWORD lineEnd;
        DWORD p;
        DWORD rem;
        BOOL commentOut = FALSE;
        BOOL rewriteTakeover = FALSE;
        while (i < size && data[i] != '\n') {
            i++;
        }
        lineEnd = (i < size) ? (i + 1) : i;
        p = lineStart;
        while (p < lineEnd && (data[p] == ' ' || data[p] == '\t')) {
            p++;
        }
        rem = lineEnd - p;
        if (stripCopyFiles) {
            if (rem > 0 && data[p] == '[') {
                inSkipSection = (StartsWithCIBuf(data + p, rem, "[SOURCEDISKSNAMES]") ||
                                 StartsWithCIBuf(data + p, rem, "[SOURCEDISKSFILES]"));
                commentOut = inSkipSection;
            } else if (inSkipSection) {
                commentOut = (p < lineEnd && data[p] != '\r' && data[p] != '\n' && data[p] != ';');
            } else if (rem > 9 && StartsWithCIBuf(data + p, rem, "COPYFILES") &&
                       (data[p + 9] == '=' || data[p + 9] == ' ' || data[p + 9] == '\t')) {
                commentOut = TRUE;
            }
        }
        if (stripWdmInclude && !commentOut) {
            if ((rem > 7 && StartsWithCIBuf(data + p, rem, "INCLUDE") &&
                 (data[p + 7] == '=' || data[p + 7] == ' ' || data[p + 7] == '\t')) ||
                (rem > 5 && StartsWithCIBuf(data + p, rem, "NEEDS") &&
                 (data[p + 5] == '=' || data[p + 5] == ' ' || data[p + 5] == '\t')) ||
                (stripCopyFiles && rem > 10 && StartsWithCIBuf(data + p, rem, "LAYOUTFILE") &&
                 (data[p + 10] == '=' || data[p + 10] == ' ' || data[p + 10] == '\t'))) {
                commentOut = TRUE;
            }
        }
        if (enableXhciTakeover && !commentOut &&
            rem >= 28 && StartsWithCIBuf(data + p, rem, "HKR,,ENABLEXHCITAKEOVER,1,00")) {
            rewriteTakeover = TRUE;
        }
        if (commentOut) {
            if (outLen + 1 >= sizeof(g_InfBuf)) {
                return WriteWholeFile(path, data, size, pErr);
            }
            g_InfBuf[outLen++] = ';';
        }
        if (outLen + (lineEnd - lineStart) > sizeof(g_InfBuf)) {
            return WriteWholeFile(path, data, size, pErr);
        }
        memcpy(g_InfBuf + outLen, data + lineStart, lineEnd - lineStart);
        if (rewriteTakeover) {
            memcpy(g_InfBuf + outLen + (p - lineStart), "HKR,,EnableXhciTakeover,1,01", 28);
        }
        outLen += (lineEnd - lineStart);
        i = lineEnd;
    }
    return WriteWholeFile(path, g_InfBuf, outLen, pErr);
}

static BOOL RunExtractOnly(const char *targetDir, UINT groupMask) {
    UINT i;
    DWORD err = 0;
    DWORD count = 0;
    char num[16];
    BOOL ok = TRUE;

    if (groupMask == 0) {
        if (!g_bSilent) {
            MessageBoxA(g_hMainWnd, "Please select at least one driver group.", "LattePanda Iota Win98 Installer", MB_ICONWARNING | MB_OK);
        }
        return FALSE;
    }

    g_bBusy = TRUE;
    if (g_hMainWnd) {
        EnableWindow(GetDlgItem(g_hMainWnd, ID_BTN_INSTALL), FALSE);
        EnableWindow(GetDlgItem(g_hMainWnd, ID_BTN_EXTRACT), FALSE);
    }

    EnsureDirTree(targetDir);
    s_join_path(g_ExpDir, sizeof(g_ExpDir), targetDir, "EXP");
    EnsureDirTree(g_ExpDir);

    LogKV("Extracting files to: ", targetDir);
    for (i = 0; i < PAYLOAD_COUNT; i++) {
        const PAYLOAD_ENTRY *e = &g_PayloadEntries[i];
        const char *destDir;
        if (!(e->group_mask & groupMask)) continue;
        destDir = (e->dest_kind == DEST_EXP_INF) ? g_ExpDir : targetDir;
        s_join_path(g_TmpPath, sizeof(g_TmpPath), destDir, e->name);
        if (!WriteWholeFile(g_TmpPath, e->data, e->size, &err)) {
            u32_to_dec(err, num, sizeof(num));
            LogAppendRaw("  [FAIL] ");
            LogAppendRaw(g_TmpPath);
            LogAppendRaw(" (err=");
            LogAppendRaw(num);
            LogLine(")");
            SetStatusText("Extraction failed. Check log.");
            ok = FALSE;
            break;
        }
        LogKV("  [EXT]  ", g_TmpPath);
        count++;
    }

    if (ok) {
        u32_to_dec(count, num, sizeof(num));
        LogKV("Extraction complete, files written: ", num);
        SetStatusText("Extraction complete.");
    }

    g_bBusy = FALSE;
    if (g_hMainWnd) {
        EnableWindow(GetDlgItem(g_hMainWnd, ID_BTN_INSTALL), TRUE);
        EnableWindow(GetDlgItem(g_hMainWnd, ID_BTN_EXTRACT), TRUE);
    }
    return ok;
}

static void UpdateInstalledXhciTakeover(BOOL enableTakeover, BOOL *pRebootRequired) {
    HKEY hUsb = NULL;
    DWORD idx = 0;

    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE,
                      "System\\CurrentControlSet\\Services\\Class\\USB",
                      0, KEY_READ, &hUsb) != ERROR_SUCCESS) {
        return;
    }

    for (idx = 0; ; idx++) {
        HKEY hSub = NULL;
        DWORD keyLen = sizeof(g_DevKey);
        DWORD type = 0, cb;
        BOOL matched = FALSE;
        BYTE curBuf[8];

        if (RegEnumKeyExA(hUsb, idx, g_DevKey, &keyLen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) {
            break;
        }
        if (RegOpenKeyExA(hUsb, g_DevKey, 0, KEY_READ | KEY_WRITE, &hSub) != ERROR_SUCCESS) {
            continue;
        }

        memset(g_DrvVal, 0, sizeof(g_DrvVal));
        cb = sizeof(g_DrvVal) - 1;
        if (RegQueryValueExA(hSub, "NTMPDriver", NULL, &type, (LPBYTE)g_DrvVal, &cb) == ERROR_SUCCESS &&
            type == REG_SZ && lstrcmpiA(g_DrvVal, "xhci98.sys") == 0) {
            matched = TRUE;
        }

        if (!matched) {
            memset(g_InfPathVal, 0, sizeof(g_InfPathVal));
            cb = sizeof(g_InfPathVal) - 1;
            if (RegQueryValueExA(hSub, "InfPath", NULL, &type, (LPBYTE)g_InfPathVal, &cb) == ERROR_SUCCESS &&
                type == REG_SZ && lstrcmpiA(s_basename(g_InfPathVal), "xhci98.inf") == 0) {
                matched = TRUE;
            }
        }

        if (!matched) {
            cb = sizeof(curBuf);
            if (RegQueryValueExA(hSub, "EnableXhciTakeover", NULL, &type, curBuf, &cb) == ERROR_SUCCESS) {
                matched = TRUE;
            }
        }

        if (matched) {
            BYTE flagVal = enableTakeover ? 1u : 0u;
            if (RegSetValueExA(hSub, "EnableXhciTakeover", 0, REG_BINARY, &flagVal, 1) == ERROR_SUCCESS) {
                *pRebootRequired = TRUE;
                LogAppendRaw("  [REG]    Class\\USB\\");
                LogAppendRaw(g_DevKey);
                LogAppendRaw(" EnableXhciTakeover=");
                LogLine(enableTakeover ? "01 (full xHCI takeover)" : "00 (passive / USB-boot safe)");
            }
        }

        RegCloseKey(hSub);
    }

    RegCloseKey(hUsb);
}

static void RepairInstalledPciBridge(BOOL *pRebootRequired) {
    HKEY hSys = NULL;
    DWORD idx = 0;

    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE,
                      "System\\CurrentControlSet\\Services\\Class\\System",
                      0, KEY_READ, &hSys) != ERROR_SUCCESS) {
        return;
    }

    for (idx = 0; ; idx++) {
        HKEY hSub = NULL;
        DWORD keyLen = sizeof(g_DevKey);
        DWORD type = 0, cb;
        BOOL matched = FALSE;

        if (RegEnumKeyExA(hSys, idx, g_DevKey, &keyLen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) {
            break;
        }
        if (RegOpenKeyExA(hSys, g_DevKey, 0, KEY_READ | KEY_WRITE, &hSub) != ERROR_SUCCESS) {
            continue;
        }

        memset(g_DrvVal, 0, sizeof(g_DrvVal));
        cb = sizeof(g_DrvVal) - 1;
        if (RegQueryValueExA(hSub, "MatchingDeviceId", NULL, &type, (LPBYTE)g_DrvVal, &cb) == ERROR_SUCCESS &&
            type == REG_SZ && s_contains_ci(g_DrvVal, "VEN_8086&DEV_54BE")) {
            matched = TRUE;
        }

        if (!matched) {
            memset(g_DrvVal, 0, sizeof(g_DrvVal));
            cb = sizeof(g_DrvVal) - 1;
            memset(g_InfPathVal, 0, sizeof(g_InfPathVal));
            if (RegQueryValueExA(hSub, "InfSection", NULL, &type, (LPBYTE)g_DrvVal, &cb) == ERROR_SUCCESS &&
                type == REG_SZ && lstrcmpiA(g_DrvVal, "PCI_BRIDGE_DRV") == 0) {
                cb = sizeof(g_InfPathVal) - 1;
                if (RegQueryValueExA(hSub, "ProviderName", NULL, &type, (LPBYTE)g_InfPathVal, &cb) == ERROR_SUCCESS &&
                    type == REG_SZ && s_contains_ci(g_InfPathVal, "LattePanda")) {
                    matched = TRUE;
                }
            }
        }

        if (matched) {
            BOOL delDev = (RegDeleteValueA(hSub, "DevLoader") == ERROR_SUCCESS);
            BOOL delEnum = (RegDeleteValueA(hSub, "Enumerator") == ERROR_SUCCESS);
            if (delDev || delEnum) {
                *pRebootRequired = TRUE;
                LogAppendRaw("  [REG]    Class\\System\\");
                LogAppendRaw(g_DevKey);
                LogLine(" cleared broken PCI bridge DevLoader/Enumerator");
            }
        }

        RegCloseKey(hSub);
    }

    RegCloseKey(hSys);
}

static void RepairInstalledR8168Net(BOOL *pRebootRequired) {
    HKEY hNet = NULL;
    DWORD idx = 0;
    static const char kDevLoader[] = "*ndis";
    static const char kDevVxd[] = "r8168_98.sys";

    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE,
                      "System\\CurrentControlSet\\Services\\Class\\Net",
                      0, KEY_READ, &hNet) != ERROR_SUCCESS) {
        return;
    }

    for (idx = 0; ; idx++) {
        HKEY hSub = NULL;
        DWORD keyLen = sizeof(g_DevKey);
        DWORD type = 0, cb;
        BOOL matched = FALSE;

        if (RegEnumKeyExA(hNet, idx, g_DevKey, &keyLen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) {
            break;
        }
        if (RegOpenKeyExA(hNet, g_DevKey, 0, KEY_READ | KEY_WRITE, &hSub) != ERROR_SUCCESS) {
            continue;
        }

        memset(g_DrvVal, 0, sizeof(g_DrvVal));
        cb = sizeof(g_DrvVal) - 1;
        if (RegQueryValueExA(hSub, "DeviceVxDs", NULL, &type, (LPBYTE)g_DrvVal, &cb) == ERROR_SUCCESS &&
            type == REG_SZ && lstrcmpiA(g_DrvVal, "r8168_98.sys") == 0) {
            matched = TRUE;
        }

        if (!matched) {
            memset(g_DrvVal, 0, sizeof(g_DrvVal));
            cb = sizeof(g_DrvVal) - 1;
            if (RegQueryValueExA(hSub, "NTMPDriver", NULL, &type, (LPBYTE)g_DrvVal, &cb) == ERROR_SUCCESS &&
                type == REG_SZ && lstrcmpiA(g_DrvVal, "r8168_98.sys") == 0) {
                matched = TRUE;
            }
        }

        if (!matched) {
            memset(g_InfPathVal, 0, sizeof(g_InfPathVal));
            cb = sizeof(g_InfPathVal) - 1;
            if (RegQueryValueExA(hSub, "InfPath", NULL, &type, (LPBYTE)g_InfPathVal, &cb) == ERROR_SUCCESS &&
                type == REG_SZ && lstrcmpiA(s_basename(g_InfPathVal), "r8168_98.inf") == 0) {
                matched = TRUE;
            }
        }

        if (!matched) {
            memset(g_DrvVal, 0, sizeof(g_DrvVal));
            cb = sizeof(g_DrvVal) - 1;
            if (RegQueryValueExA(hSub, "MatchingDeviceId", NULL, &type, (LPBYTE)g_DrvVal, &cb) == ERROR_SUCCESS &&
                type == REG_SZ && s_contains_ci(g_DrvVal, "VEN_10EC&DEV_8168")) {
                matched = TRUE;
            }
        }

        if (matched) {
            BOOL changed = FALSE;
            memset(g_DrvVal, 0, sizeof(g_DrvVal));
            cb = sizeof(g_DrvVal) - 1;
            if (RegQueryValueExA(hSub, "DevLoader", NULL, &type, (LPBYTE)g_DrvVal, &cb) != ERROR_SUCCESS ||
                type != REG_SZ || lstrcmpiA(g_DrvVal, kDevLoader) != 0) {
                if (RegSetValueExA(hSub, "DevLoader", 0, REG_SZ,
                                   (const BYTE *)kDevLoader, sizeof(kDevLoader)) == ERROR_SUCCESS) {
                    changed = TRUE;
                }
            }
            memset(g_DrvVal, 0, sizeof(g_DrvVal));
            cb = sizeof(g_DrvVal) - 1;
            if (RegQueryValueExA(hSub, "DeviceVxDs", NULL, &type, (LPBYTE)g_DrvVal, &cb) != ERROR_SUCCESS ||
                type != REG_SZ || lstrcmpiA(g_DrvVal, kDevVxd) != 0) {
                if (RegSetValueExA(hSub, "DeviceVxDs", 0, REG_SZ,
                                   (const BYTE *)kDevVxd, sizeof(kDevVxd)) == ERROR_SUCCESS) {
                    changed = TRUE;
                }
            }
            if (RegDeleteValueA(hSub, "NTMPDriver") == ERROR_SUCCESS) {
                changed = TRUE;
            }
            if (changed) {
                *pRebootRequired = TRUE;
                LogAppendRaw("  [REG]    Class\\Net\\");
                LogAppendRaw(g_DevKey);
                LogLine(" set DevLoader=*ndis (cleared stale NTMPDriver)");
            }
        }

        RegCloseKey(hSub);
    }

    RegCloseKey(hNet);
}

static void EnsureSystemIniRamSetting(
    const char *section, const char *key, const char *val, const char *desc, BOOL *pRebootRequired)
{
    memset(g_MaxPhysBuf, 0, sizeof(g_MaxPhysBuf));
    GetPrivateProfileStringA(section, key, "", g_MaxPhysBuf, sizeof(g_MaxPhysBuf), "SYSTEM.INI");
    if (g_MaxPhysBuf[0] != '\0') {
        s_copy(g_TmpPath, sizeof(g_TmpPath), "  [OK]   SYSTEM.INI [");
        s_cat(g_TmpPath, sizeof(g_TmpPath), section);
        s_cat(g_TmpPath, sizeof(g_TmpPath), "] ");
        s_cat(g_TmpPath, sizeof(g_TmpPath), key);
        s_cat(g_TmpPath, sizeof(g_TmpPath), "=");
        s_cat(g_TmpPath, sizeof(g_TmpPath), g_MaxPhysBuf);
        LogLine(g_TmpPath);
        return;
    }
    if (!g_bRamLimit) {
        s_copy(g_TmpPath, sizeof(g_TmpPath), "  [SKIP] SYSTEM.INI [");
        s_cat(g_TmpPath, sizeof(g_TmpPath), section);
        s_cat(g_TmpPath, sizeof(g_TmpPath), "] ");
        s_cat(g_TmpPath, sizeof(g_TmpPath), key);
        s_cat(g_TmpPath, sizeof(g_TmpPath), " not set (RAM safety limit disabled).");
        LogLine(g_TmpPath);
        return;
    }
    if (WritePrivateProfileStringA(section, key, val, "SYSTEM.INI")) {
        if (pRebootRequired) *pRebootRequired = TRUE;
        s_copy(g_TmpPath, sizeof(g_TmpPath), "  [SET]  SYSTEM.INI [");
        s_cat(g_TmpPath, sizeof(g_TmpPath), section);
        s_cat(g_TmpPath, sizeof(g_TmpPath), "] ");
        s_cat(g_TmpPath, sizeof(g_TmpPath), key);
        s_cat(g_TmpPath, sizeof(g_TmpPath), "=");
        s_cat(g_TmpPath, sizeof(g_TmpPath), val);
        s_cat(g_TmpPath, sizeof(g_TmpPath), desc);
        LogLine(g_TmpPath);
    } else {
        s_copy(g_TmpPath, sizeof(g_TmpPath), "  [WARN] Failed to write SYSTEM.INI [");
        s_cat(g_TmpPath, sizeof(g_TmpPath), section);
        s_cat(g_TmpPath, sizeof(g_TmpPath), "] ");
        s_cat(g_TmpPath, sizeof(g_TmpPath), key);
        s_cat(g_TmpPath, sizeof(g_TmpPath), "=");
        s_cat(g_TmpPath, sizeof(g_TmpPath), val);
        LogLine(g_TmpPath);
    }
}

static BOOL RunInstall(UINT groupMask) {
    UINT i;
    DWORD err = 0;
    DWORD stagedCount = 0;
    DWORD matchedCount = 0;
    DWORD markedCount = 0;
    BOOL rebootRequired = FALSE;
    BOOL deployOk = TRUE;
    BOOL allOk = TRUE;

    char num[16];

    if (groupMask == 0) {
        if (!g_bSilent) {
            MessageBoxA(g_hMainWnd, "Please select at least one driver group.", "LattePanda Iota Win98 Installer", MB_ICONWARNING | MB_OK);
        }
        return FALSE;
    }

    g_bBusy = TRUE;
    if (g_hMainWnd) {
        EnableWindow(GetDlgItem(g_hMainWnd, ID_BTN_INSTALL), FALSE);
        EnableWindow(GetDlgItem(g_hMainWnd, ID_BTN_EXTRACT), FALSE);
    }

    if (GetWindowsDirectoryA(g_WinDir, sizeof(g_WinDir)) == 0) {
        s_copy(g_WinDir, sizeof(g_WinDir), "C:\\WINDOWS");
    }

    s_join_path(g_StageDir, sizeof(g_StageDir), g_WinDir, "LPIOTA98");
    s_join_path(g_ExpDir, sizeof(g_ExpDir), g_StageDir, "EXP");
    s_join_path(g_SysDir, sizeof(g_SysDir), g_WinDir, "SYSTEM");
    s_join_path(g_SysDriversDir, sizeof(g_SysDriversDir), g_WinDir, "SYSTEM32\\DRIVERS");
    s_join_path(g_IoSubsysDir, sizeof(g_IoSubsysDir), g_WinDir, "SYSTEM\\IOSUBSYS");
    s_join_path(g_InfDir, sizeof(g_InfDir), g_WinDir, "INF");

    EnsureDirTree(g_StageDir);
    EnsureDirTree(g_ExpDir);
    EnsureDirTree(g_SysDir);
    EnsureDirTree(g_SysDriversDir);
    EnsureDirTree(g_IoSubsysDir);

    /* Open INSTALL.LOG in %WINDIR%\LPIOTA98\INSTALL.LOG */
    s_join_path(g_TmpPath, sizeof(g_TmpPath), g_StageDir, "INSTALL.LOG");
    g_hLogFile = CreateFileA(g_TmpPath, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);

    g_LogLen = 0;
    g_LogBuf[0] = '\0';
    if (g_hEditLog) SetWindowTextA(g_hEditLog, "");

    LogLine("=== LattePanda Iota Win98 / 98SE Driver Pack Installer ===");
    LogKV("Windows directory : ", g_WinDir);
    LogKV("Staging directory : ", g_StageDir);
    if (groupMask & GRP_USB) {
        LogKV("xHCI USB mode     : ", g_bXhciTakeover ? "Full takeover (internal eMMC boot)" : "Passive (USB-boot safe)");
    }

    /* Stage 1: Pre-deploy driver binaries to SYSTEM32\DRIVERS, IOSUBSYS, SYSTEM */
    SetStatusText("Stage 1/5: Deploying kernel/display binaries...");
    LogLine("");
    LogLine("[Stage 1/5] Pre-deploying driver binaries to Windows system folders...");
    for (i = 0; i < PAYLOAD_COUNT; i++) {
        const PAYLOAD_ENTRY *e = &g_PayloadEntries[i];
        const char *targetDir = NULL;
        if (!(e->group_mask & groupMask)) continue;
        if (e->dest_kind == DEST_SYS_DRIVERS) {
            targetDir = g_SysDriversDir;
        } else if (e->dest_kind == DEST_IOSUBSYS) {
            targetDir = g_IoSubsysDir;
        } else if (e->dest_kind == DEST_SYSTEM) {
            targetDir = g_SysDir;
        } else {
            continue;
        }
        if (!DeployWithWinInitFallback(targetDir, e->name, e->data, e->size, &rebootRequired)) {
            deployOk = FALSE;
            allOk = FALSE;
        }
    }

    /* Stage 2: Extract selected files to %WINDIR%\LPIOTA98\ (stripping
     * CopyFiles= from staged default INFs once binaries are pre-deployed so
     * Win98 SETUPX does not prompt Insert Disk looking in SourcePath). */
    SetStatusText("Stage 2/5: Staging INF and driver pack...");
    LogLine("");
    LogLine("[Stage 2/5] Staging INF and driver binaries...");
    {
        BOOL hasWin98Cabs = (groupMask & GRP_AUDIO) ? EnsureWin98SourcePath() : FALSE;
        BOOL wdmAudioReady = (groupMask & GRP_AUDIO) ? IsWdmAudioInstalled(g_SysDir, g_SysDriversDir) : FALSE;
        if ((groupMask & GRP_AUDIO) && !wdmAudioReady && hasWin98Cabs) {
            PreExtractWdmAudioFromCabs(g_SrcPathBuf, g_SysDir, g_SysDriversDir);
            EnsureWdmAudioRegistered(g_SysDir, g_SysDriversDir, &rebootRequired);
            wdmAudioReady = IsWdmAudioInstalled(g_SysDir, g_SysDriversDir);
        }
        for (i = 0; i < PAYLOAD_COUNT; i++) {
            const PAYLOAD_ENTRY *e = &g_PayloadEntries[i];
            const char *dstDir;
            BOOL stripCopy;
            BOOL xhciTakeoverInf;
            BOOL stripWdmInclude;
            if (!(e->group_mask & groupMask)) continue;
            dstDir = (e->dest_kind == DEST_EXP_INF) ? g_ExpDir : g_StageDir;
            stripCopy = (e->dest_kind == DEST_INF && deployOk);
            xhciTakeoverInf = (e->dest_kind == DEST_INF && g_bXhciTakeover &&
                               lstrcmpiA(e->name, "xhci98.inf") == 0);
            stripWdmInclude = (e->dest_kind == DEST_INF && deployOk && wdmAudioReady &&
                               lstrcmpiA(e->name, "hda98.inf") == 0);
            s_join_path(g_TmpPath, sizeof(g_TmpPath), dstDir, e->name);
            if (!WriteStagedInf(g_TmpPath, e->data, e->size, stripCopy, xhciTakeoverInf, stripWdmInclude, &err)) {
                u32_to_dec(err, num, sizeof(num));
                LogAppendRaw("  [FAIL] ");
                LogAppendRaw(g_TmpPath);
                LogAppendRaw(" (err=");
                LogAppendRaw(num);
                LogLine(")");
                allOk = FALSE;
            } else {
                stagedCount++;
            }
        }
        if (groupMask & GRP_AUDIO) {
            if (wdmAudioReady) {
                LogLine("  [OK]   Win98 WDM audio ready (omitted ks.inf/wdmaudio.inf/LayoutFile prompts in staged hda98.inf).");
            } else {
                LogLine("  [WARN] Win98 WDM audio core files are still incomplete; if Windows asks for ks.cat / ksclockf.ax / ksdata.ax / ksproxy.ax on reboot, click Skip File (never Cancel).");
            }
        }
    }
    u32_to_dec(stagedCount, num, sizeof(num));
    LogKV("  [OK]   Staged files: ", num);

    /* Stage 3: Register %WINDIR%\LPIOTA98 with Win98 PnP and flush INF cache */
    SetStatusText("Stage 3/5: Registering INF paths with Win98 PnP...");
    LogLine("");
    LogLine("[Stage 3/5] Registering DevicePath and clearing PnP INF cache...");
    RemoveStaleOtherInfs(groupMask);

    s_copy(g_DefDevPath, sizeof(g_DefDevPath), g_InfDir);
    if (AppendRegPathList(HKEY_LOCAL_MACHINE,
                          "Software\\Microsoft\\Windows\\CurrentVersion",
                          "DevicePath",
                          g_StageDir,
                          g_DefDevPath)) {
        LogKV("  [OK]   DevicePath includes ", g_StageDir);
    } else {
        LogLine("  [WARN] Failed updating HKLM\\...\\CurrentVersion\\DevicePath");
        allOk = FALSE;
    }

    if (AppendRegPathList(HKEY_LOCAL_MACHINE,
                          "Software\\Microsoft\\Windows\\CurrentVersion\\Setup",
                          "OtherDevicePath",
                          g_StageDir,
                          "")) {
        LogKV("  [OK]   OtherDevicePath includes ", g_StageDir);
    } else {
        LogLine("  [WARN] Failed updating HKLM\\...\\Setup\\OtherDevicePath");
    }

    s_join_path(g_TmpPath, sizeof(g_TmpPath), g_InfDir, "DRVIDX.BIN");
    DeleteIfExists(g_TmpPath, "DRVIDX.BIN");
    s_join_path(g_TmpPath, sizeof(g_TmpPath), g_InfDir, "DRVDATA.BIN");
    DeleteIfExists(g_TmpPath, "DRVDATA.BIN");

    /* Stage 4: Scan HKLM\Enum (PCI, USB, ACPI) */
    SetStatusText("Stage 4/5: Scanning hardware devices in HKLM\\Enum...");
    LogLine("");
    LogLine("[Stage 4/5] Scanning HKLM\\Enum (PCI, USB, ACPI)...");
    ScanBusAndMarkReinstall("PCI", groupMask, &matchedCount, &markedCount, &rebootRequired);
    ScanBusAndMarkReinstall("USB", groupMask, &matchedCount, &markedCount, &rebootRequired);
    ScanBusAndMarkReinstall("ACPI", groupMask, &matchedCount, &markedCount, &rebootRequired);
    if (groupMask & GRP_CHIPSET) {
        RepairInstalledPciBridge(&rebootRequired);
    }
    if (groupMask & GRP_USB) {
        UpdateInstalledXhciTakeover(g_bXhciTakeover, &rebootRequired);
    }
    if (groupMask & GRP_NET) {
        RepairInstalledR8168Net(&rebootRequired);
    }

    /* Stage 5: Check system configuration & finalize (Win98 PnP binds queued
     * drivers cleanly in Chipset -> Bridge -> Storage -> Audio -> Display order
     * during startup; live root CM_Reenumerate_DevNode resets active VGA CRTC). */
    SetStatusText("Stage 5/5: Checking system configuration & finalizing...");
    LogLine("");
    LogLine("[Stage 5/5] Checking system configuration & finalizing...");
    u32_to_dec(matchedCount, num, sizeof(num));
    LogKV("  Summary - matching devices found: ", num);
    u32_to_dec(markedCount, num, sizeof(num));
    LogKV("  Summary - devices queued for PnP install: ", num);
    LogLine("  [OK]   Windows 98 PnP will install queued drivers on next startup.");

    EnsureSystemIniRamSetting("386Enh", "MaxPhysPage", "20000", " (512 MB Win98 safety limit)", &rebootRequired);
    EnsureSystemIniRamSetting("vcache", "MaxFileCache", "65536", " (64 MB VCACHE cap)", &rebootRequired);

    LogLine("");
    if (allOk) {
        LogLine(rebootRequired
            ? "=== DONE (restart recommended to complete hardware/display activation) ==="
            : "=== DONE (all selected components staged and verified) ===");
        SetStatusText(rebootRequired ? "Complete. Restart recommended." : "Installation complete.");
    } else {
        LogLine("=== FINISHED WITH WARNINGS/ERRORS (see INSTALL.LOG) ===");
        SetStatusText("Finished with errors. Check log.");
    }

    if (g_hLogFile != INVALID_HANDLE_VALUE) {
        CloseHandle(g_hLogFile);
        g_hLogFile = INVALID_HANDLE_VALUE;
    }

    g_bBusy = FALSE;
    if (g_hMainWnd) {
        EnableWindow(GetDlgItem(g_hMainWnd, ID_BTN_INSTALL), TRUE);
        EnableWindow(GetDlgItem(g_hMainWnd, ID_BTN_EXTRACT), TRUE);
    }

    if (allOk && rebootRequired && !g_bSilent && !g_bNoReboot) {
        if (MessageBoxA(
                g_hMainWnd,
                "Driver installation is complete.\n\nRestart Windows now to finish activating all drivers?",
                "LattePanda Iota Win98 Driver Installer",
                MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES) {
            ExitWindowsEx(EWX_REBOOT, 0);
        }
    }

    return allOk;
}

/* ---- GUI Window Procedure ----------------------------------------------- */

static UINT ReadGroupCheckboxes(HWND hWnd) {
    UINT mask = 0;
    int i;
    for (i = 0; i < NUM_GROUPS; i++) {
        if (SendMessageA(GetDlgItem(hWnd, ID_CHK_BASE + i), BM_GETCHECK, 0, 0) == BST_CHECKED) {
            mask |= (1u << i);
        }
    }
    return mask;
}

static LRESULT CALLBACK MainWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        HFONT hFont = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        HWND hCtl;
        HWND hBtnInstall;
        int y = 10;
        int i;

        hCtl = CreateWindowExA(
            0, "STATIC",
            "Installs all Windows 98 / 98SE drivers for LattePanda Iota (Intel N150) to %WINDIR%\\LPIOTA98 and "
            "configures Windows 98 Plug && Play.",
            WS_CHILD | WS_VISIBLE | SS_LEFT,
            12, y, 508, 30, hWnd, NULL, NULL, NULL);
        SendMessageA(hCtl, WM_SETFONT, (WPARAM)hFont, FALSE);
        y += 34;

        for (i = 0; i < NUM_GROUPS; i++) {
            BOOL checked = TRUE;
            if (g_bNoIgfx && ((1u << i) == GRP_DISPLAY)) {
                checked = FALSE;
            }
            hCtl = CreateWindowExA(
                0, "BUTTON", g_GroupLabels[i],
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                16, y, 500, 18, hWnd, (HMENU)(UINT_PTR)(ID_CHK_BASE + i), NULL, NULL);
            SendMessageA(hCtl, WM_SETFONT, (WPARAM)hFont, FALSE);
            SendMessageA(hCtl, BM_SETCHECK, checked ? BST_CHECKED : BST_UNCHECKED, 0);
            y += 20;

            if (i == 2) {
                hCtl = CreateWindowExA(
                    0, "BUTTON",
                    "Enable xHCI full USB 3.2 takeover (internal eMMC boot only, NOT USB)",
                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                    32, y, 484, 18, hWnd, (HMENU)(UINT_PTR)ID_CHK_XHCI_TAKEOVER, NULL, NULL);
                SendMessageA(hCtl, WM_SETFONT, (WPARAM)hFont, FALSE);
                SendMessageA(hCtl, BM_SETCHECK, g_bXhciTakeover ? BST_CHECKED : BST_UNCHECKED, 0);
                y += 20;
            }
        }

        hCtl = CreateWindowExA(
            0, "BUTTON",
            "Apply 512 MB RAM safety limits to SYSTEM.INI (MaxPhysPage=20000, MaxFileCache=65536)",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
            16, y, 500, 18, hWnd, (HMENU)(UINT_PTR)ID_CHK_RAM_LIMIT, NULL, NULL);
        SendMessageA(hCtl, WM_SETFONT, (WPARAM)hFont, FALSE);
        SendMessageA(hCtl, BM_SETCHECK, g_bRamLimit ? BST_CHECKED : BST_UNCHECKED, 0);
        y += 20;

        y += 6;
        g_hEditLog = CreateWindowExA(
            WS_EX_CLIENTEDGE, "EDIT", "",
            WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_TABSTOP | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
            12, y, 508, 140, hWnd, (HMENU)ID_EDIT_LOG, NULL, NULL);
        SendMessageA(g_hEditLog, WM_SETFONT, (WPARAM)hFont, FALSE);
        y += 148;

        g_hLblStatus = CreateWindowExA(
            0, "STATIC", "Ready. Click Install Drivers to begin.",
            WS_CHILD | WS_VISIBLE | SS_LEFT,
            12, y + 4, 240, 22, hWnd, (HMENU)ID_LBL_STATUS, NULL, NULL);
        SendMessageA(g_hLblStatus, WM_SETFONT, (WPARAM)hFont, FALSE);

        hBtnInstall = CreateWindowExA(
            0, "BUTTON", "&Install Drivers",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
            258, y, 96, 24, hWnd, (HMENU)ID_BTN_INSTALL, NULL, NULL);
        SendMessageA(hBtnInstall, WM_SETFONT, (WPARAM)hFont, FALSE);

        hCtl = CreateWindowExA(
            0, "BUTTON", "&Extract Only",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            360, y, 86, 24, hWnd, (HMENU)ID_BTN_EXTRACT, NULL, NULL);
        SendMessageA(hCtl, WM_SETFONT, (WPARAM)hFont, FALSE);

        hCtl = CreateWindowExA(
            0, "BUTTON", "Close",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            452, y, 68, 24, hWnd, (HMENU)ID_BTN_CLOSE, NULL, NULL);
        SendMessageA(hCtl, WM_SETFONT, (WPARAM)hFont, FALSE);

        SetFocus(hBtnInstall);

        LogLine("LattePanda Iota Windows 98 / 98SE Driver Pack Ready.");
        LogLine("Contains 17 driver binaries, 18 INFs, and experimental/igfx98_vga.inf fallback.");
        return 0;
    }

    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN: {
        HDC hdc = (HDC)wParam;
        SetBkMode(hdc, TRANSPARENT);
        SetBkColor(hdc, GetSysColor(COLOR_BTNFACE));
        return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
    }

    case WM_COMMAND:
        if (g_bBusy) return 0;
        switch (LOWORD(wParam)) {
        case ID_CHK_USB: {
            BOOL usbChecked = (SendMessageA(GetDlgItem(hWnd, ID_CHK_USB), BM_GETCHECK, 0, 0) == BST_CHECKED);
            HWND hSub = GetDlgItem(hWnd, ID_CHK_XHCI_TAKEOVER);
            EnableWindow(hSub, usbChecked);
            if (!usbChecked) {
                SendMessageA(hSub, BM_SETCHECK, BST_UNCHECKED, 0);
            }
            return 0;
        }
        case ID_BTN_INSTALL: {
            UINT mask = ReadGroupCheckboxes(hWnd);
            g_bXhciTakeover = ((mask & GRP_USB) != 0) &&
                              (SendMessageA(GetDlgItem(hWnd, ID_CHK_XHCI_TAKEOVER), BM_GETCHECK, 0, 0) == BST_CHECKED);
            g_bRamLimit = (SendMessageA(GetDlgItem(hWnd, ID_CHK_RAM_LIMIT), BM_GETCHECK, 0, 0) == BST_CHECKED);
            RunInstall(mask);
            return 0;
        }
        case ID_BTN_EXTRACT: {
            char extDir[MAX_PATH];
            g_LogLen = 0;
            g_LogBuf[0] = '\0';
            if (g_hEditLog) SetWindowTextA(g_hEditLog, "");
            if (GetWindowsDirectoryA(g_WinDir, sizeof(g_WinDir)) == 0) {
                s_copy(g_WinDir, sizeof(g_WinDir), "C:\\WINDOWS");
            }
            s_join_path(extDir, sizeof(extDir), g_WinDir, "LPIOTA98");
            RunExtractOnly(extDir, ReadGroupCheckboxes(hWnd));
            return 0;
        }
        case ID_BTN_CLOSE:
            DestroyWindow(hWnd);
            return 0;
        }
        break;

    case WM_CLOSE:
        if (!g_bBusy) {
            DestroyWindow(hWnd);
        }
        return 0;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hWnd, msg, wParam, lParam);
}

/* ---- Command-line parser ------------------------------------------------ */

static BOOL MatchSwitch(const char *arg, const char *sw) {
    return (lstrcmpiA(arg, sw) == 0);
}

static BOOL StartsWithSwitchCI(const char *arg, const char *prefix, const char **outRest) {
    size_t i = 0;
    while (prefix[i]) {
        if (to_upper_ch(arg[i]) != to_upper_ch(prefix[i])) return FALSE;
        i++;
    }
    if (outRest) *outRest = arg + i;
    return TRUE;
}

static int ParseCommandLineFlags(const char *cmdLine) {
    const char *p = cmdLine;
    BOOL firstToken = TRUE;

    g_ExtractArg[0] = '\0';

    while (*p) {
        char tok[MAX_PATH];
        size_t len = 0;
        BOOL inQuotes = FALSE;
        const char *rest = NULL;

        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;

        while (*p) {
            if (*p == '"') {
                inQuotes = !inQuotes;
                p++;
                continue;
            }
            if (!inQuotes && (*p == ' ' || *p == '\t')) {
                break;
            }
            if (len + 1 < sizeof(tok)) {
                tok[len++] = *p;
            }
            p++;
        }
        tok[len] = '\0';

        /* Skip argv[0] executable path */
        if (firstToken) {
            firstToken = FALSE;
            continue;
        }

        if (MatchSwitch(tok, "/S") || MatchSwitch(tok, "-S") ||
            MatchSwitch(tok, "/SILENT") || MatchSwitch(tok, "-SILENT")) {
            g_bSilent = TRUE;
        } else if (MatchSwitch(tok, "/NOREBOOT") || MatchSwitch(tok, "-NOREBOOT")) {
            g_bNoReboot = TRUE;
        } else if (MatchSwitch(tok, "/NOIGFX") || MatchSwitch(tok, "-NOIGFX")) {
            g_bNoIgfx = TRUE;
        } else if (MatchSwitch(tok, "/XHCITAKEOVER") || MatchSwitch(tok, "-XHCITAKEOVER")) {
            g_bXhciTakeover = TRUE;
        } else if (MatchSwitch(tok, "/NORAMLIMIT") || MatchSwitch(tok, "-NORAMLIMIT")) {
            g_bRamLimit = FALSE;
        } else if (MatchSwitch(tok, "/REINSTALL") || MatchSwitch(tok, "-REINSTALL")) {
            g_bForceReinstall = TRUE;
        } else if (MatchSwitch(tok, "/?") || MatchSwitch(tok, "-?") ||
                   MatchSwitch(tok, "/H") || MatchSwitch(tok, "-H")) {
            MessageBoxA(
                NULL,
                "LattePanda Iota Win98 / 98SE Driver Pack Installer\n\n"
                "Usage: lpiota98.exe [options]\n\n"
                "  (no args)         Open interactive GUI installer\n"
                "  /S, /SILENT       Unattended install (writes %WINDIR%\\LPIOTA98\\INSTALL.LOG)\n"
                "  /NOREBOOT         Suppress restart prompt after install\n"
                "  /NOIGFX           Skip igfx98 display driver\n"
                "  /XHCITAKEOVER     Enable xHCI full USB 3.2 takeover (internal eMMC boot only)\n"
                "  /NORAMLIMIT       Skip writing SYSTEM.INI MaxPhysPage/MaxFileCache limits\n"
                "  /REINSTALL        Re-queue already bound devices (never eMMC/chipset)\n"
                "  /EXTRACT:<dir>    Extract all driver/INF files to <dir> only\n"
                "  /?, /H            Show this help message",
                "lpiota98.exe",
                MB_OK | MB_ICONINFORMATION);
            return 1;
        } else if (StartsWithSwitchCI(tok, "/EXTRACT:", &rest) ||
                   StartsWithSwitchCI(tok, "-EXTRACT:", &rest)) {
            if (rest && rest[0]) {
                s_copy(g_ExtractArg, sizeof(g_ExtractArg), rest);
            }
        }
    }
    return 0;
}

/* ---- Freestanding Win32 Entry Point ------------------------------------- */

void __stdcall WinMainCRTStartup(void) {
    HINSTANCE hInst = GetModuleHandleA(NULL);
    const char *cmdLine = GetCommandLineA();
    UINT groupMask;
    WNDCLASSA wc;
    MSG msg;
    int scrW, scrH, winW = 538, winH = 438;

    if (ParseCommandLineFlags(cmdLine) != 0) {
        ExitProcess(0);
    }

    groupMask = g_bNoIgfx ? (GRP_ALL & ~GRP_DISPLAY) : GRP_ALL;

    if (g_ExtractArg[0] != '\0') {
        BOOL ok = RunExtractOnly(g_ExtractArg, groupMask);
        ExitProcess(ok ? 0u : 1u);
    }

    if (g_bSilent) {
        BOOL ok = RunInstall(groupMask);
        ExitProcess(ok ? 0u : 1u);
    }

    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc   = MainWndProc;
    wc.hInstance     = hInst;
    wc.hIcon         = LoadIconA(NULL, IDI_APPLICATION);
    wc.hCursor       = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = "LpIotaWin98Setup";

    if (!RegisterClassA(&wc)) {
        ExitProcess(1);
    }

    scrW = GetSystemMetrics(SM_CXSCREEN);
    scrH = GetSystemMetrics(SM_CYSCREEN);

    g_hMainWnd = CreateWindowExA(
        WS_EX_DLGMODALFRAME,
        wc.lpszClassName,
        "LattePanda Iota Windows 98 / 98SE Driver Pack Installer",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        (scrW > winW) ? (scrW - winW) / 2 : 0,
        (scrH > winH) ? (scrH - winH) / 2 : 0,
        winW, winH,
        NULL, NULL, hInst, NULL);

    if (!g_hMainWnd) {
        ExitProcess(1);
    }

    ShowWindow(g_hMainWnd, SW_SHOW);
    UpdateWindow(g_hMainWnd);
    SetFocus(GetDlgItem(g_hMainWnd, ID_BTN_INSTALL));

    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        if (!IsDialogMessageA(g_hMainWnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
    }

    ExitProcess((UINT)msg.wParam);
}
