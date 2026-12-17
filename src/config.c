#include "config.h"
#include <stdio.h>
#include <wchar.h>
#include <wctype.h>

static const WCHAR *RUN_REG_KEY = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const WCHAR *RUN_VAL_NAME = L"MemTrim";

void ConfigGetIniPath(WCHAR *buf, DWORD buf_chars) {
    WCHAR exe_path[MAX_PATH] = {0};
    DWORD len = GetModuleFileNameW(NULL, exe_path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        wcsncpy(buf, L"memtrim.ini", buf_chars - 1);
        buf[buf_chars - 1] = L'\0';
        return;
    }
    WCHAR *last_slash = wcsrchr(exe_path, L'\\');
    if (last_slash) {
        *(last_slash + 1) = L'\0';
    }
    _snwprintf(buf, buf_chars, L"%smemtrim.ini", exe_path);
    buf[buf_chars - 1] = L'\0';
}

void ConfigSetDefaults(MemTrimConfig *cfg) {
    ZeroMemory(cfg, sizeof(*cfg));
    cfg->auto_enabled      = TRUE;
    cfg->threshold_pct     = 75;
    cfg->min_auto_pct      = 40;
    cfg->interval_min      = 30;
    cfg->edge_interval_min = 5;
    cfg->edge_min_ws_mb    = 20;
    cfg->show_balloon      = TRUE;
    cfg->skip_foreground   = TRUE;
    cfg->skip_fullscreen   = TRUE;
    wcsncpy(cfg->whitelist,
            L"MemTrim.exe,dwm.exe,csrss.exe,smss.exe,wininit.exe,services.exe,lsass.exe,audiodg.exe,llama-server.exe",
            MAX_WHITELIST_LEN - 1);
}

static int ClampInt(int val, int lo, int hi) {
    if (val < lo) return lo;
    if (val > hi) return hi;
    return val;
}

void ConfigLoad(MemTrimConfig *cfg) {
    ConfigSetDefaults(cfg);
    WCHAR ini_path[MAX_PATH];
    ConfigGetIniPath(ini_path, MAX_PATH);

    if (GetFileAttributesW(ini_path) == INVALID_FILE_ATTRIBUTES) {
        ConfigSave(cfg);
        return;
    }

    cfg->auto_enabled      = GetPrivateProfileIntW(L"General", L"AutoEnabled", 1, ini_path) != 0;
    cfg->threshold_pct     = ClampInt((int)GetPrivateProfileIntW(L"General", L"ThresholdPct", 75, ini_path), 0, 98);
    cfg->min_auto_pct      = ClampInt((int)GetPrivateProfileIntW(L"General", L"MinAutoCleanPct", 40, ini_path), 0, 95);
    cfg->interval_min      = ClampInt((int)GetPrivateProfileIntW(L"General", L"IntervalMin", 30, ini_path), 0, 1440);
    cfg->edge_interval_min = ClampInt((int)GetPrivateProfileIntW(L"Edge", L"EdgeIntervalMin", 5, ini_path), 0, 1440);
    cfg->edge_min_ws_mb    = ClampInt((int)GetPrivateProfileIntW(L"Edge", L"EdgeMinWorkingSetMB", 20, ini_path), 10, 4096);
    cfg->show_balloon      = GetPrivateProfileIntW(L"General", L"ShowBalloon", 1, ini_path) != 0;
    cfg->skip_foreground   = GetPrivateProfileIntW(L"General", L"SkipForeground", 1, ini_path) != 0;
    cfg->skip_fullscreen   = GetPrivateProfileIntW(L"General", L"SkipFullscreen", 1, ini_path) != 0;

    WCHAR wl[MAX_WHITELIST_LEN] = {0};
    DWORD n = GetPrivateProfileStringW(L"Filter", L"Whitelist", cfg->whitelist, wl, MAX_WHITELIST_LEN, ini_path);
    if (n > 0) {
        wcsncpy(cfg->whitelist, wl, MAX_WHITELIST_LEN - 1);
        cfg->whitelist[MAX_WHITELIST_LEN - 1] = L'\0';
    }
}

void ConfigSave(const MemTrimConfig *cfg) {
    WCHAR ini_path[MAX_PATH];
    ConfigGetIniPath(ini_path, MAX_PATH);

    HANDLE hf = CreateFileW(ini_path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) {
        return;
    }

    /* Write UTF-16LE BOM so Windows GetPrivateProfile* and Notepad handle Chinese comments cleanly */
    WORD bom = 0xFEFF;
    DWORD written = 0;
    WriteFile(hf, &bom, sizeof(bom), &written, NULL);

    WCHAR content[4096];
    int len = _snwprintf(
        content, 4096,
        L"; MemTrim 配置文件（修改保存后重启或等待下次清理生效）\r\n"
        L"[General]\r\n"
        L"; 是否启用自动后台优化 (1=开启, 0=关闭)\r\n"
        L"AutoEnabled=%d\r\n"
        L"; 物理内存占用达到该百分比时自动清理 (0=关闭按阈值触发)\r\n"
        L"ThresholdPct=%d\r\n"
        L"; 物理内存占用低于该百分比时跳过定时清理，减少无用功 (0=不跳过)\r\n"
        L"MinAutoCleanPct=%d\r\n"
        L"; 定时轻度清理全系统间隔（分钟，0=关闭定时）\r\n"
        L"IntervalMin=%d\r\n"
        L"; 清理后是否弹气泡通知 (1=是, 0=否)\r\n"
        L"ShowBalloon=%d\r\n"
        L"; 自动清理时跳过当前前台窗口进程 (1=是, 0=否)\r\n"
        L"SkipForeground=%d\r\n"
        L"; 检测到全屏游戏/视频时自动暂停后台清理 (1=是, 0=否)\r\n"
        L"SkipFullscreen=%d\r\n"
        L"\r\n"
        L"[Edge]\r\n"
        L"; 定时清理空闲 Edge / WebView2 标签页间隔（分钟，0=关闭）\r\n"
        L"EdgeIntervalMin=%d\r\n"
        L"; 仅修剪工作集超过该值(MB)的空闲 Edge 子进程\r\n"
        L"EdgeMinWorkingSetMB=%d\r\n"
        L"\r\n"
        L"[Filter]\r\n"
        L"; 逗号分隔的白名单进程名（自动清理时跳过，不区分大小写）\r\n"
        L"Whitelist=%ls\r\n",
        cfg->auto_enabled ? 1 : 0,
        cfg->threshold_pct,
        cfg->min_auto_pct,
        cfg->interval_min,
        cfg->show_balloon ? 1 : 0,
        cfg->skip_foreground ? 1 : 0,
        cfg->skip_fullscreen ? 1 : 0,
        cfg->edge_interval_min,
        cfg->edge_min_ws_mb,
        cfg->whitelist
    );

    if (len > 0) {
        if (len >= 4096) len = 4095;
        WriteFile(hf, content, (DWORD)(len * sizeof(WCHAR)), &written, NULL);
    }
    CloseHandle(hf);
}

BOOL ConfigIsWhitelisted(const MemTrimConfig *cfg, const WCHAR *proc_name) {
    if (!cfg || !proc_name || !proc_name[0]) return FALSE;
    const WCHAR *p = cfg->whitelist;
    while (*p) {
        while (*p == L' ' || *p == L'\t' || *p == L',' || *p == L';') p++;
        if (!*p) break;
        const WCHAR *start = p;
        while (*p && *p != L',' && *p != L';') p++;
        const WCHAR *end = p;
        while (end > start && (end[-1] == L' ' || end[-1] == L'\t')) end--;
        size_t item_len = (size_t)(end - start);
        if (item_len > 0 && wcslen(proc_name) == item_len && _wcsnicmp(start, proc_name, item_len) == 0) {
            return TRUE;
        }
    }
    return FALSE;
}

static const WCHAR *TASK_NAME = L"MemTrim_AdminAutostart";
static const WCHAR *TASK_REG_KEY = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Schedule\\TaskCache\\Tree\\MemTrim_AdminAutostart";

static BOOL IsCurrentProcessElevated(void) {
    HANDLE hToken = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hToken)) return FALSE;
    TOKEN_ELEVATION elev;
    DWORD len = 0;
    BOOL res = FALSE;
    if (GetTokenInformation(hToken, TokenElevation, &elev, sizeof(elev), &len)) {
        res = (elev.TokenIsElevated != 0);
    }
    CloseHandle(hToken);
    return res;
}

static BOOL RunSchtasksHidden(const WCHAR *args) {
    WCHAR cmd[MAX_PATH * 3];
    _snwprintf(cmd, MAX_PATH * 3, L"schtasks.exe %ls", args);
    cmd[MAX_PATH * 3 - 1] = L'\0';

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    ZeroMemory(&pi, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        return FALSE;
    }
    WaitForSingleObject(pi.hProcess, 8000);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return exit_code == 0;
}

static BOOL IsAdminTaskInstalled(void) {
    HKEY hkey = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, TASK_REG_KEY, 0, KEY_READ, &hkey) == ERROR_SUCCESS) {
        RegCloseKey(hkey);
        return TRUE;
    }
    return FALSE;
}

BOOL AutostartIsEnabled(void) {
    if (IsAdminTaskInstalled()) return TRUE;

    HKEY hkey = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_REG_KEY, 0, KEY_READ, &hkey) != ERROR_SUCCESS) {
        return FALSE;
    }
    DWORD type = 0;
    DWORD size = 0;
    LONG rc = RegQueryValueExW(hkey, RUN_VAL_NAME, NULL, &type, NULL, &size);
    RegCloseKey(hkey);
    return (rc == ERROR_SUCCESS && type == REG_SZ && size > sizeof(WCHAR));
}

BOOL AutostartSetEnabled(BOOL enable) {
    BOOL elevated = IsCurrentProcessElevated();
    WCHAR exe_path[MAX_PATH] = {0};
    DWORD len = GetModuleFileNameW(NULL, exe_path, MAX_PATH);
    if (enable && (len == 0 || len >= MAX_PATH)) return FALSE;

    if (enable && elevated) {
        /* Register elevated logon task so system cache purge works automatically without UAC prompt */
        WCHAR args[MAX_PATH * 2];
        _snwprintf(args, MAX_PATH * 2,
                   L"/Create /F /RL HIGHEST /SC ONLOGON /TN \"%ls\" /TR \"\\\"%ls\\\"\"",
                   TASK_NAME, exe_path);
        args[MAX_PATH * 2 - 1] = L'\0';
        if (RunSchtasksHidden(args)) {
            /* Clean up non-elevated HKCU Run to avoid double launch */
            HKEY hkey = NULL;
            if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_REG_KEY, 0, KEY_SET_VALUE, &hkey) == ERROR_SUCCESS) {
                RegDeleteValueW(hkey, RUN_VAL_NAME);
                RegCloseKey(hkey);
            }
            return TRUE;
        }
    }

    if (!enable && elevated && IsAdminTaskInstalled()) {
        WCHAR args[256];
        _snwprintf(args, 256, L"/Delete /F /TN \"%ls\"", TASK_NAME);
        RunSchtasksHidden(args);
    }

    HKEY hkey = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_REG_KEY, 0, KEY_SET_VALUE, &hkey) != ERROR_SUCCESS) {
        return FALSE;
    }
    LONG rc;
    if (enable) {
        WCHAR quoted[MAX_PATH + 4] = {0};
        _snwprintf(quoted, MAX_PATH + 4, L"\"%ls\"", exe_path);
        rc = RegSetValueExW(hkey, RUN_VAL_NAME, 0, REG_SZ,
                            (const BYTE *)quoted,
                            (DWORD)((wcslen(quoted) + 1) * sizeof(WCHAR)));
    } else {
        rc = RegDeleteValueW(hkey, RUN_VAL_NAME);
        if (rc == ERROR_FILE_NOT_FOUND) rc = ERROR_SUCCESS;
    }
    RegCloseKey(hkey);
    return rc == ERROR_SUCCESS;
}
