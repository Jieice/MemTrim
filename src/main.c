#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define _WIN32_IE 0x0600

#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include "config.h"
#include "engine.h"

#define WM_TRAYICON       (WM_APP + 1)
#define WM_CLEAN_COMPLETE (WM_APP + 2)

#define TIMER_POLL_ID     1
#define POLL_INTERVAL_MS  3000

/* Context menu IDs */
#define IDM_STATUS          1000
#define IDM_CLEAN_ALL       1001
#define IDM_CLEAN_EDGE      1002
#define IDM_CLEAN_DEEP      1003
#define IDM_ELEVATE         1004

#define IDM_AUTO_TOGGLE     1010
#define IDM_THRESH_65       1011
#define IDM_THRESH_75       1012
#define IDM_THRESH_85       1013
#define IDM_THRESH_OFF      1014

#define IDM_INT_10          1020
#define IDM_INT_30          1021
#define IDM_INT_60          1022
#define IDM_INT_OFF         1023

#define IDM_EDGE_INT_5      1030
#define IDM_EDGE_INT_10     1031
#define IDM_EDGE_INT_30     1032
#define IDM_EDGE_INT_OFF    1033

#define IDM_BALLOON_TOGGLE    1040
#define IDM_FULLSCREEN_TOGGLE 1044
#define IDM_OPEN_INI          1041
#define IDM_RELOAD_INI        1042
#define IDM_AUTOSTART         1043
#define IDM_EXIT              1099

typedef struct {
    CleanMode mode;
    BOOL      is_manual;
} CleanRequest;

static HWND            g_hwnd = NULL;
static NOTIFYICONDATAW g_nid;
static HICON           g_tray_icon = NULL;
static int             g_last_icon_pct = -1;
static MemTrimConfig   g_cfg;
static MemorySnapshot  g_snap;
static LONGLONG        g_last_freed_mb = 0;
static volatile LONG   g_cleaning = 0;
static UINT            g_wm_taskbar_created = 0;

static ULONGLONG       g_last_auto_clean_ms = 0;
static ULONGLONG       g_last_edge_clean_ms = 0;
static ULONGLONG       g_last_thresh_clean_ms = 0;

/* --- CLI UTF-8 output helper (works for both pipes and attached consoles) --- */
static void CliPrintW(const WCHAR *msg) {
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!hOut || hOut == INVALID_HANDLE_VALUE) return;

    DWORD mode = 0;
    if (GetConsoleMode(hOut, &mode)) {
        DWORD written = 0;
        WriteConsoleW(hOut, msg, (DWORD)wcslen(msg), &written, NULL);
    } else {
        int needed = WideCharToMultiByte(CP_UTF8, 0, msg, -1, NULL, 0, NULL, NULL);
        if (needed > 1) {
            char *utf8 = (char *)malloc((size_t)needed);
            if (utf8) {
                WideCharToMultiByte(CP_UTF8, 0, msg, -1, utf8, needed, NULL, NULL);
                DWORD written = 0;
                WriteFile(hOut, utf8, (DWORD)(needed - 1), &written, NULL);
                free(utf8);
            }
        }
    }
}

static void FormatGB(ULONGLONG bytes, WCHAR *buf, size_t cap) {
    double gb = (double)bytes / (1024.0 * 1024.0 * 1024.0);
    _snwprintf(buf, cap, L"%.1f GB", gb);
    buf[cap - 1] = L'\0';
}

/* --- Dynamic tray icon showing real-time RAM% --- */
static HICON CreatePctTrayIcon(int pct) {
    if (pct < 0) pct = 0;
    if (pct > 99) pct = 99;

    int size = 32;
    BITMAPINFO bi;
    ZeroMemory(&bi, sizeof(bi));
    bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth       = size;
    bi.bmiHeader.biHeight      = -size; /* top-down */
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    DWORD *pixels = NULL;
    HDC hdcScreen = GetDC(NULL);
    HDC hdcMem = CreateCompatibleDC(hdcScreen);
    HBITMAP hbmColor = CreateDIBSection(hdcMem, &bi, DIB_RGB_COLORS, (void **)&pixels, NULL, 0);
    HBITMAP hbmOld = (HBITMAP)SelectObject(hdcMem, hbmColor);

    /* Color by memory load: emerald <65%, amber 65-79%, crimson >=80% */
    COLORREF bg_ref;
    if (pct < 65) {
        bg_ref = RGB(22, 163, 74);
    } else if (pct < 80) {
        bg_ref = RGB(217, 119, 6);
    } else {
        bg_ref = RGB(220, 38, 38);
    }

    HBRUSH hBrush = CreateSolidBrush(bg_ref);
    RECT rc = {0, 0, size, size};
    FillRect(hdcMem, &rc, hBrush);
    DeleteObject(hBrush);

    /* Draw crisp percentage digits */
    HFONT hFont = CreateFontW(
        -22, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI"
    );
    HFONT hOldFont = (HFONT)SelectObject(hdcMem, hFont);
    SetBkMode(hdcMem, TRANSPARENT);
    SetTextColor(hdcMem, RGB(255, 255, 255));

    WCHAR num[8];
    _snwprintf(num, 8, L"%d", pct);
    DrawTextW(hdcMem, num, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    SelectObject(hdcMem, hOldFont);
    DeleteObject(hFont);
    GdiFlush();

    /* Fix alpha channel (GDI zeros alpha) and round 4 corners softly */
    if (pixels) {
        for (int y = 0; y < size; y++) {
            for (int x = 0; x < size; x++) {
                BOOL corner =
                    ((x < 3 && y < 3) && (x + y < 3)) ||
                    ((x >= size - 3 && y < 3) && ((size - 1 - x) + y < 3)) ||
                    ((x < 3 && y >= size - 3) && (x + (size - 1 - y) < 3)) ||
                    ((x >= size - 3 && y >= size - 3) && ((size - 1 - x) + (size - 1 - y) < 3));
                DWORD *p = &pixels[y * size + x];
                if (corner) {
                    *p = 0x00000000;
                } else {
                    *p |= 0xFF000000;
                }
            }
        }
    }

    SelectObject(hdcMem, hbmOld);
    DeleteDC(hdcMem);
    ReleaseDC(NULL, hdcScreen);

    HBITMAP hbmMask = CreateBitmap(size, size, 1, 1, NULL);
    ICONINFO ii;
    ZeroMemory(&ii, sizeof(ii));
    ii.fIcon    = TRUE;
    ii.hbmColor = hbmColor;
    ii.hbmMask  = hbmMask;

    HICON hIcon = CreateIconIndirect(&ii);
    DeleteObject(hbmColor);
    DeleteObject(hbmMask);
    return hIcon;
}

static void UpdateTrayTooltipAndIcon(BOOL force_add) {
    int pct = (int)g_snap.load_pct;
    if (pct != g_last_icon_pct || !g_tray_icon) {
        HICON new_icon = CreatePctTrayIcon(pct);
        if (new_icon) {
            if (g_tray_icon) DestroyIcon(g_tray_icon);
            g_tray_icon = new_icon;
            g_last_icon_pct = pct;
        }
    }

    WCHAR used_gb[32], total_gb[32], edge_gb[32];
    FormatGB(g_snap.used_phys_bytes, used_gb, 32);
    FormatGB(g_snap.total_phys_bytes, total_gb, 32);
    FormatGB(g_snap.edge_ws_bytes, edge_gb, 32);

    g_nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
    g_nid.hIcon  = g_tray_icon;
    _snwprintf(g_nid.szTip, ARRAYSIZE(g_nid.szTip),
               L"MemTrim | 内存 %lu%% (%ls/%ls)\nEdge: %ls (%lu进程)%ls",
               g_snap.load_pct, used_gb, total_gb, edge_gb, g_snap.edge_proc_count,
               EngineIsElevated() ? L" [管理员]" : L"");
    g_nid.szTip[ARRAYSIZE(g_nid.szTip) - 1] = L'\0';

    Shell_NotifyIconW(force_add ? NIM_ADD : NIM_MODIFY, &g_nid);
}

static void ShowTrayBalloon(const WCHAR *title, const WCHAR *text) {
    if (!g_cfg.show_balloon) return;
    g_nid.uFlags      = NIF_INFO;
    g_nid.dwInfoFlags = NIIF_INFO | NIIF_NOSOUND;
    wcsncpy(g_nid.szInfoTitle, title, ARRAYSIZE(g_nid.szInfoTitle) - 1);
    g_nid.szInfoTitle[ARRAYSIZE(g_nid.szInfoTitle) - 1] = L'\0';
    wcsncpy(g_nid.szInfo, text, ARRAYSIZE(g_nid.szInfo) - 1);
    g_nid.szInfo[ARRAYSIZE(g_nid.szInfo) - 1] = L'\0';
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}

/* --- Background clean worker thread --- */
typedef struct {
    CleanMode   mode;
    BOOL        is_manual;
    CleanResult result;
} CleanCompletedPayload;

static DWORD WINAPI CleanWorkerProc(LPVOID param) {
    CleanRequest *req = (CleanRequest *)param;
    CleanCompletedPayload *payload = (CleanCompletedPayload *)calloc(1, sizeof(CleanCompletedPayload));
    if (payload && req) {
        payload->mode      = req->mode;
        payload->is_manual = req->is_manual;
        EngineRunClean(req->mode, &g_cfg, &payload->result);
        PostMessageW(g_hwnd, WM_CLEAN_COMPLETE, 0, (LPARAM)payload);
    } else {
        if (payload) free(payload);
        InterlockedExchange(&g_cleaning, 0);
    }
    if (req) free(req);
    return 0;
}

static void TriggerCleanAsync(CleanMode mode, BOOL is_manual) {
    if (InterlockedCompareExchange(&g_cleaning, 1, 0) != 0) {
        return; /* Already cleaning */
    }
    CleanRequest *req = (CleanRequest *)calloc(1, sizeof(CleanRequest));
    if (!req) {
        InterlockedExchange(&g_cleaning, 0);
        return;
    }
    req->mode      = mode;
    req->is_manual = is_manual;
    HANDLE hThread = CreateThread(NULL, 0, CleanWorkerProc, req, 0, NULL);
    if (hThread) {
        CloseHandle(hThread);
    } else {
        free(req);
        InterlockedExchange(&g_cleaning, 0);
    }
}

static void RelaunchElevated(void) {
    WCHAR exe_path[MAX_PATH] = {0};
    if (GetModuleFileNameW(NULL, exe_path, MAX_PATH) == 0) return;

    /* Remove tray icon and exit only if UAC launch succeeds */
    HINSTANCE hInst = ShellExecuteW(NULL, L"runas", exe_path, L"--replace", NULL, SW_SHOWNORMAL);
    if ((INT_PTR)hInst > 32) {
        PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
    }
}

static void ShowContextMenu(HWND hwnd) {
    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return;

    WCHAR used_gb[32], total_gb[32], edge_gb[32], status_line[160];
    FormatGB(g_snap.used_phys_bytes, used_gb, 32);
    FormatGB(g_snap.total_phys_bytes, total_gb, 32);
    FormatGB(g_snap.edge_ws_bytes, edge_gb, 32);
    _snwprintf(status_line, 160, L"内存 %lu%% (%ls/%ls) | Edge %ls",
               g_snap.load_pct, used_gb, total_gb, edge_gb);

    AppendMenuW(hMenu, MF_STRING | MF_DISABLED | MF_GRAYED, IDM_STATUS, status_line);
    if (g_last_freed_mb > 0) {
        WCHAR last_line[96];
        _snwprintf(last_line, 96, L"上次释放: %lld MB", g_last_freed_mb);
        AppendMenuW(hMenu, MF_STRING | MF_DISABLED | MF_GRAYED, IDM_STATUS + 100, last_line);
    }
    AppendMenuW(hMenu, MF_SEPARATOR, 0, NULL);

    AppendMenuW(hMenu, MF_STRING, IDM_CLEAN_ALL,  L"立即清理（全系统 + Edge）");
    AppendMenuW(hMenu, MF_STRING, IDM_CLEAN_EDGE, L"仅清理 Edge（msedge / WebView2）");
    if (EngineIsElevated()) {
        AppendMenuW(hMenu, MF_STRING, IDM_CLEAN_DEEP, L"深度清理（含系统缓存 / Standby）");
    } else {
        AppendMenuW(hMenu, MF_STRING, IDM_ELEVATE, L"以管理员重启（解锁系统深度清理）");
    }

    AppendMenuW(hMenu, MF_SEPARATOR, 0, NULL);

    /* Auto-clean submenu */
    HMENU hAuto = CreatePopupMenu();
    AppendMenuW(hAuto, MF_STRING | (g_cfg.auto_enabled ? MF_CHECKED : 0), IDM_AUTO_TOGGLE, L"启用后台自动优化");
    AppendMenuW(hAuto, MF_STRING | (g_cfg.skip_fullscreen ? MF_CHECKED : 0), IDM_FULLSCREEN_TOGGLE, L"全屏游戏/视频免打扰");
    AppendMenuW(hAuto, MF_SEPARATOR, 0, NULL);
    AppendMenuW(hAuto, MF_STRING | (g_cfg.threshold_pct == 65 ? MF_CHECKED : 0), IDM_THRESH_65,  L"占用触发阈值: 65%");
    AppendMenuW(hAuto, MF_STRING | (g_cfg.threshold_pct == 75 ? MF_CHECKED : 0), IDM_THRESH_75,  L"占用触发阈值: 75%（推荐）");
    AppendMenuW(hAuto, MF_STRING | (g_cfg.threshold_pct == 85 ? MF_CHECKED : 0), IDM_THRESH_85,  L"占用触发阈值: 85%");
    AppendMenuW(hAuto, MF_STRING | (g_cfg.threshold_pct == 0  ? MF_CHECKED : 0), IDM_THRESH_OFF, L"关闭按阈值触发");
    AppendMenuW(hAuto, MF_SEPARATOR, 0, NULL);
    AppendMenuW(hAuto, MF_STRING | (g_cfg.interval_min == 10 ? MF_CHECKED : 0), IDM_INT_10,  L"全系统定时: 每 10 分钟");
    AppendMenuW(hAuto, MF_STRING | (g_cfg.interval_min == 30 ? MF_CHECKED : 0), IDM_INT_30,  L"全系统定时: 每 30 分钟（推荐）");
    AppendMenuW(hAuto, MF_STRING | (g_cfg.interval_min == 60 ? MF_CHECKED : 0), IDM_INT_60,  L"全系统定时: 每 60 分钟");
    AppendMenuW(hAuto, MF_STRING | (g_cfg.interval_min == 0  ? MF_CHECKED : 0), IDM_INT_OFF, L"关闭全系统定时");
    AppendMenuW(hAuto, MF_SEPARATOR, 0, NULL);
    AppendMenuW(hAuto, MF_STRING | (g_cfg.edge_interval_min == 5  ? MF_CHECKED : 0), IDM_EDGE_INT_5,   L"Edge 空闲定时: 每 5 分钟（推荐）");
    AppendMenuW(hAuto, MF_STRING | (g_cfg.edge_interval_min == 10 ? MF_CHECKED : 0), IDM_EDGE_INT_10,  L"Edge 空闲定时: 每 10 分钟");
    AppendMenuW(hAuto, MF_STRING | (g_cfg.edge_interval_min == 30 ? MF_CHECKED : 0), IDM_EDGE_INT_30,  L"Edge 空闲定时: 每 30 分钟");
    AppendMenuW(hAuto, MF_STRING | (g_cfg.edge_interval_min == 0  ? MF_CHECKED : 0), IDM_EDGE_INT_OFF, L"关闭 Edge 定时");
    AppendMenuW(hMenu, MF_POPUP, (UINT_PTR)hAuto, L"自动优化策略");

    AppendMenuW(hMenu, MF_STRING | (g_cfg.show_balloon ? MF_CHECKED : 0), IDM_BALLOON_TOGGLE, L"清理后显示通知");
    AppendMenuW(hMenu, MF_STRING | (AutostartIsEnabled() ? MF_CHECKED : 0), IDM_AUTOSTART, L"开机自启");
    AppendMenuW(hMenu, MF_STRING, IDM_OPEN_INI,   L"编辑配置文件 (memtrim.ini)");
    AppendMenuW(hMenu, MF_STRING, IDM_RELOAD_INI, L"重新加载配置");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(hMenu, MF_STRING, IDM_EXIT, L"退出");

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    TrackPopupMenu(hMenu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd, NULL);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(hMenu);
}

static BOOL IsFullscreenActive(void) {
    QUERY_USER_NOTIFICATION_STATE state = QUNS_ACCEPTS_NOTIFICATIONS;
    if (SUCCEEDED(SHQueryUserNotificationState(&state))) {
        if (state == QUNS_BUSY ||
            state == QUNS_RUNNING_D3D_FULL_SCREEN ||
            state == QUNS_PRESENTATION_MODE) {
            return TRUE;
        }
    }
    return FALSE;
}

static void HandleTimerTick(void) {
    EngineGetMemorySnapshot(&g_snap);
    UpdateTrayTooltipAndIcon(FALSE);

    if (!g_cfg.auto_enabled || g_cleaning) return;
    if (g_cfg.skip_fullscreen && IsFullscreenActive()) return;

    ULONGLONG now = GetTickCount64();

    /* 1. Threshold trigger (min 3 min cooldown so we never thrash) */
    if (g_cfg.threshold_pct > 0 && (int)g_snap.load_pct >= g_cfg.threshold_pct) {
        if (now - g_last_thresh_clean_ms >= 180000ULL) {
            g_last_thresh_clean_ms = now;
            g_last_auto_clean_ms   = now;
            TriggerCleanAsync(CLEAN_MODE_SMART_THRESHOLD, FALSE);
            return;
        }
    }

    /* Skip periodic cleans when total RAM usage is already low */
    if (g_cfg.min_auto_pct > 0 && (int)g_snap.load_pct < g_cfg.min_auto_pct) {
        return;
    }

    /* 2. Periodic smart full clean */
    if (g_cfg.interval_min > 0) {
        ULONGLONG interval_ms = (ULONGLONG)g_cfg.interval_min * 60000ULL;
        if (now - g_last_auto_clean_ms >= interval_ms) {
            g_last_auto_clean_ms = now;
            TriggerCleanAsync(CLEAN_MODE_SMART_AUTO, FALSE);
            return;
        }
    }

    /* 3. Periodic idle Edge-only clean */
    if (g_cfg.edge_interval_min > 0 && g_snap.edge_proc_count > 0) {
        ULONGLONG edge_ms = (ULONGLONG)g_cfg.edge_interval_min * 60000ULL;
        if (now - g_last_edge_clean_ms >= edge_ms) {
            g_last_edge_clean_ms = now;
            TriggerCleanAsync(CLEAN_MODE_EDGE_IDLE, FALSE);
            return;
        }
    }
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == g_wm_taskbar_created && g_wm_taskbar_created != 0) {
        UpdateTrayTooltipAndIcon(TRUE);
        return 0;
    }

    switch (msg) {
    case WM_TIMER:
        if (wp == TIMER_POLL_ID) {
            HandleTimerTick();
        }
        return 0;

    case WM_TRAYICON:
        if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) {
            ShowContextMenu(hwnd);
        } else if (lp == WM_LBUTTONDBLCLK) {
            TriggerCleanAsync(CLEAN_MODE_ALL_MANUAL, TRUE);
        }
        return 0;

    case WM_CLEAN_COMPLETE: {
        CleanCompletedPayload *p = (CleanCompletedPayload *)lp;
        InterlockedExchange(&g_cleaning, 0);
        if (p) {
            g_snap = p->result.after;
            LONGLONG freed_mb = p->result.freed_phys_bytes / (1024LL * 1024LL);
            LONGLONG edge_mb  = p->result.edge_freed_bytes / (1024LL * 1024LL);
            if (freed_mb > 0) g_last_freed_mb = freed_mb;
            UpdateTrayTooltipAndIcon(FALSE);

            if (p->is_manual || (freed_mb >= 128) || (edge_mb >= 128)) {
                WCHAR msg_buf[256];
                if (p->mode == CLEAN_MODE_EDGE_FORCE || p->mode == CLEAN_MODE_EDGE_IDLE) {
                    _snwprintf(msg_buf, 256,
                               L"Edge 释放 %lld MB（共整理 %lu 个进程），当前总占用 %lu%%",
                               edge_mb > 0 ? edge_mb : 0,
                               p->result.trimmed_procs,
                               p->result.after.load_pct);
                } else {
                    _snwprintf(msg_buf, 256,
                               L"释放 %lld MB（%lu%% -> %lu%%）| Edge 减负 %lld MB%ls",
                               freed_mb > 0 ? freed_mb : 0,
                               p->result.before.load_pct,
                               p->result.after.load_pct,
                               edge_mb > 0 ? edge_mb : 0,
                               p->result.kernel_purged ? L" | 已清系统缓存" : L"");
                }
                ShowTrayBalloon(L"MemTrim 内存优化完成", msg_buf);
            }
            free(p);
        }
        return 0;
    }

    case WM_COMMAND: {
        UINT id = LOWORD(wp);
        BOOL save_cfg = FALSE;
        switch (id) {
        case IDM_CLEAN_ALL:  TriggerCleanAsync(CLEAN_MODE_ALL_MANUAL, TRUE); break;
        case IDM_CLEAN_EDGE: TriggerCleanAsync(CLEAN_MODE_EDGE_FORCE, TRUE); break;
        case IDM_CLEAN_DEEP: TriggerCleanAsync(CLEAN_MODE_DEEP_SYSTEM, TRUE); break;
        case IDM_ELEVATE:    RelaunchElevated(); break;

        case IDM_AUTO_TOGGLE:    g_cfg.auto_enabled = !g_cfg.auto_enabled; save_cfg = TRUE; break;
        case IDM_THRESH_65:      g_cfg.threshold_pct = 65; save_cfg = TRUE; break;
        case IDM_THRESH_75:      g_cfg.threshold_pct = 75; save_cfg = TRUE; break;
        case IDM_THRESH_85:      g_cfg.threshold_pct = 85; save_cfg = TRUE; break;
        case IDM_THRESH_OFF:     g_cfg.threshold_pct = 0;  save_cfg = TRUE; break;

        case IDM_INT_10:         g_cfg.interval_min = 10; save_cfg = TRUE; break;
        case IDM_INT_30:         g_cfg.interval_min = 30; save_cfg = TRUE; break;
        case IDM_INT_60:         g_cfg.interval_min = 60; save_cfg = TRUE; break;
        case IDM_INT_OFF:        g_cfg.interval_min = 0;  save_cfg = TRUE; break;

        case IDM_EDGE_INT_5:     g_cfg.edge_interval_min = 5;  save_cfg = TRUE; break;
        case IDM_EDGE_INT_10:    g_cfg.edge_interval_min = 10; save_cfg = TRUE; break;
        case IDM_EDGE_INT_30:    g_cfg.edge_interval_min = 30; save_cfg = TRUE; break;
        case IDM_EDGE_INT_OFF:   g_cfg.edge_interval_min = 0;  save_cfg = TRUE; break;

        case IDM_BALLOON_TOGGLE:    g_cfg.show_balloon = !g_cfg.show_balloon; save_cfg = TRUE; break;
        case IDM_FULLSCREEN_TOGGLE: g_cfg.skip_fullscreen = !g_cfg.skip_fullscreen; save_cfg = TRUE; break;
        case IDM_AUTOSTART:         AutostartSetEnabled(!AutostartIsEnabled()); break;

        case IDM_OPEN_INI: {
            WCHAR ini[MAX_PATH];
            ConfigGetIniPath(ini, MAX_PATH);
            if (GetFileAttributesW(ini) == INVALID_FILE_ATTRIBUTES) ConfigSave(&g_cfg);
            ShellExecuteW(NULL, L"open", L"notepad.exe", ini, NULL, SW_SHOWNORMAL);
            break;
        }
        case IDM_RELOAD_INI:
            ConfigLoad(&g_cfg);
            ShowTrayBalloon(L"MemTrim", L"已重新加载 memtrim.ini 配置");
            break;

        case IDM_EXIT:
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            break;
        }
        if (save_cfg) ConfigSave(&g_cfg);
        return 0;
    }

    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        KillTimer(hwnd, TIMER_POLL_ID);
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        if (g_tray_icon) {
            DestroyIcon(g_tray_icon);
            g_tray_icon = NULL;
        }
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static int RunCliMode(const WCHAR *arg) {
    /* Attach parent console only if stdout isn't already redirected */
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!hOut || hOut == INVALID_HANDLE_VALUE) {
        AttachConsole(ATTACH_PARENT_PROCESS);
    }

    ConfigLoad(&g_cfg);
    EngineEnablePrivileges();

    if (_wcsicmp(arg, L"--enable-autostart") == 0) {
        BOOL ok = AutostartSetEnabled(TRUE);
        CliPrintW(ok ? L"Autostart enabled.\n" : L"Autostart failed.\n");
        return ok ? 0 : 1;
    }

    if (_wcsicmp(arg, L"--status") == 0) {
        MemorySnapshot s;
        EngineGetMemorySnapshot(&s);
        WCHAR buf[512];
        _snwprintf(buf, 512,
                   L"RAM: %lu%% (Used %.2f GB / Total %.2f GB, Free %.2f GB)\n"
                   L"Edge: %.1f MB (%lu processes) | Admin: %ls\n",
                   s.load_pct,
                   (double)s.used_phys_bytes / (1024.0 * 1024.0 * 1024.0),
                   (double)s.total_phys_bytes / (1024.0 * 1024.0 * 1024.0),
                   (double)s.avail_phys_bytes / (1024.0 * 1024.0 * 1024.0),
                   (double)s.edge_ws_bytes / (1024.0 * 1024.0),
                   s.edge_proc_count,
                   EngineIsElevated() ? L"YES" : L"NO");
        CliPrintW(buf);
        return 0;
    }

    CleanMode mode = CLEAN_MODE_ALL_MANUAL;
    if (_wcsicmp(arg, L"--once-edge") == 0) {
        mode = CLEAN_MODE_EDGE_FORCE;
    } else if (_wcsicmp(arg, L"--once-edge-idle") == 0) {
        mode = CLEAN_MODE_EDGE_IDLE;
    } else if (_wcsicmp(arg, L"--once-smart") == 0) {
        mode = CLEAN_MODE_SMART_AUTO;
    } else if (_wcsicmp(arg, L"--deep") == 0) {
        mode = CLEAN_MODE_DEEP_SYSTEM;
    }

    CleanResult res;
    EngineRunClean(mode, &g_cfg, &res);

    WCHAR buf[512];
    _snwprintf(buf, 512,
               L"Mode: %ls | Admin: %ls | KernelPurged: %ls\n"
               L"RAM: %lu%% -> %lu%% | Freed: %lld MB | Trimmed: %lu procs (Skipped: %lu)\n"
               L"Edge WS: %.1f MB -> %.1f MB (Reduced: %lld MB)\n",
               arg,
               res.is_admin ? L"YES" : L"NO",
               res.kernel_purged ? L"YES" : L"NO",
               res.before.load_pct, res.after.load_pct,
               res.freed_phys_bytes / (1024LL * 1024LL),
               res.trimmed_procs, res.skipped_procs,
               (double)res.before.edge_ws_bytes / (1024.0 * 1024.0),
               (double)res.after.edge_ws_bytes  / (1024.0 * 1024.0),
               res.edge_freed_bytes / (1024LL * 1024LL));
    CliPrintW(buf);
    return 0;
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR lpCmdLine, int nCmdShow) {
    (void)hPrev;
    (void)nCmdShow;

    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    BOOL replace_existing = FALSE;

    if (argv && argc >= 2) {
        if (_wcsicmp(argv[1], L"--status") == 0 ||
            _wcsicmp(argv[1], L"--enable-autostart") == 0 ||
            _wcsicmp(argv[1], L"--once") == 0 ||
            _wcsicmp(argv[1], L"--once-edge") == 0 ||
            _wcsicmp(argv[1], L"--once-edge-idle") == 0 ||
            _wcsicmp(argv[1], L"--once-smart") == 0 ||
            _wcsicmp(argv[1], L"--deep") == 0) {
            int rc = RunCliMode(argv[1]);
            LocalFree(argv);
            return rc;
        }
        if (_wcsicmp(argv[1], L"--replace") == 0) {
            replace_existing = TRUE;
        }
    }
    if (argv) LocalFree(argv);
    (void)lpCmdLine;

    /* Single-instance check (with short grace wait when elevating with --replace) */
    HANDLE hMutex = NULL;
    for (int tries = 0; tries < (replace_existing ? 20 : 1); tries++) {
        hMutex = CreateMutexW(NULL, TRUE, L"Local\\MemTrim_SingleInstance_Mutex_v1");
        if (hMutex && GetLastError() != ERROR_ALREADY_EXISTS) {
            break;
        }
        if (hMutex) {
            CloseHandle(hMutex);
            hMutex = NULL;
        }
        if (replace_existing) {
            HWND old_wnd = FindWindowW(L"MemTrimHiddenWindowClass", NULL);
            if (old_wnd) PostMessageW(old_wnd, WM_CLOSE, 0, 0);
            Sleep(150);
        }
    }
    if (!hMutex) {
        return 0; /* Already running */
    }

    ConfigLoad(&g_cfg);
    EngineEnablePrivileges();

    /* If elevated via "以管理员重启" and autostart was on, seamlessly upgrade it to an Admin Scheduled Task */
    if (replace_existing && EngineIsElevated() && AutostartIsEnabled()) {
        AutostartSetEnabled(TRUE);
    }

    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInst;
    wc.lpszClassName = L"MemTrimHiddenWindowClass";
    RegisterClassExW(&wc);

    g_wm_taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");

    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"MemTrim", 0,
                             0, 0, 0, 0, NULL, NULL, hInst, NULL);
    if (!g_hwnd) {
        CloseHandle(hMutex);
        return 1;
    }

    ZeroMemory(&g_nid, sizeof(g_nid));
    g_nid.cbSize           = sizeof(g_nid);
    g_nid.hWnd             = g_hwnd;
    g_nid.uID              = 1;
    g_nid.uCallbackMessage = WM_TRAYICON;

    EngineGetMemorySnapshot(&g_snap);
    UpdateTrayTooltipAndIcon(TRUE);

    ULONGLONG now = GetTickCount64();
    g_last_auto_clean_ms   = now;
    g_last_edge_clean_ms   = now;
    g_last_thresh_clean_ms = 0;

    /* Trim our own startup working set immediately */
    SetProcessWorkingSetSizeEx(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1, 0);
    SetTimer(g_hwnd, TIMER_POLL_ID, POLL_INTERVAL_MS, NULL);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    CloseHandle(hMutex);
    return 0;
}
