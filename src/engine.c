#include "engine.h"
#include <tlhelp32.h>
#include <psapi.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#ifndef NT_SUCCESS
#define NT_SUCCESS(Status) (((LONG)(Status)) >= 0)
#endif

typedef LONG (NTAPI *PFN_NtSetSystemInformation)(
    ULONG SystemInformationClass,
    PVOID SystemInformation,
    ULONG SystemInformationLength
);

#define SYS_INFO_FILE_CACHE              21
#define SYS_INFO_MEMORY_LIST             80
#define SYS_INFO_COMBINE_PHYSICAL_MEMORY 130

#define MEM_CMD_EMPTY_WORKING_SETS              2
#define MEM_CMD_FLUSH_MODIFIED_LIST             3
#define MEM_CMD_PURGE_STANDBY_LIST              4
#define MEM_CMD_PURGE_LOW_PRIORITY_STANDBY_LIST 5

typedef struct {
    SIZE_T CurrentSize;
    SIZE_T PeakSize;
    ULONG  PageFaultCount;
    SIZE_T MinimumWorkingSet;
    SIZE_T MaximumWorkingSet;
    SIZE_T CurrentSizeIncludingTransitionInPages;
    SIZE_T PeakSizeIncludingTransitionInPages;
    ULONG  TransitionRePurposeCount;
    ULONG  Flags;
} MY_SYSTEM_FILECACHE_INFORMATION;

typedef struct {
    HANDLE    Handle;
    ULONG_PTR PagesCombined;
    ULONG     Flags;
} MY_MEMORY_COMBINE_INFORMATION_EX;

typedef struct {
    DWORD     pid;
    WCHAR     name[MAX_PATH];
    ULONGLONG cpu_time_1;
    ULONGLONG ws_bytes;
    BOOL      is_edge;
} ProcCandidate;

static ULONGLONG FileTimeToU64(const FILETIME *ft) {
    ULARGE_INTEGER uli;
    uli.LowPart = ft->dwLowDateTime;
    uli.HighPart = ft->dwHighDateTime;
    return uli.QuadPart;
}

static BOOL EnableSinglePrivilege(const WCHAR *priv_name) {
    HANDLE hToken = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &hToken)) {
        return FALSE;
    }
    LUID luid;
    if (!LookupPrivilegeValueW(NULL, priv_name, &luid)) {
        CloseHandle(hToken);
        return FALSE;
    }
    TOKEN_PRIVILEGES tp;
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Luid = luid;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;

    BOOL ok = AdjustTokenPrivileges(hToken, FALSE, &tp, sizeof(tp), NULL, NULL);
    DWORD err = GetLastError();
    CloseHandle(hToken);
    return ok && (err == ERROR_SUCCESS);
}

BOOL EngineIsElevated(void) {
    HANDLE hToken = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hToken)) {
        return FALSE;
    }
    TOKEN_ELEVATION elev;
    DWORD ret_len = 0;
    BOOL elevated = FALSE;
    if (GetTokenInformation(hToken, TokenElevation, &elev, sizeof(elev), &ret_len)) {
        elevated = (elev.TokenIsElevated != 0);
    }
    CloseHandle(hToken);
    return elevated;
}

void EngineEnablePrivileges(void) {
    EnableSinglePrivilege(SE_DEBUG_NAME);
    EnableSinglePrivilege(SE_PROF_SINGLE_PROCESS_NAME);
    EnableSinglePrivilege(SE_INCREASE_QUOTA_NAME);
}

BOOL EngineIsEdgeProcess(const WCHAR *proc_name) {
    if (!proc_name) return FALSE;
    return (_wcsicmp(proc_name, L"msedge.exe") == 0 ||
            _wcsicmp(proc_name, L"msedgewebview2.exe") == 0);
}

static BOOL QueryProcStats(DWORD pid, ULONGLONG *ws_out, ULONGLONG *cpu_out) {
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) return FALSE;

    BOOL ok = TRUE;
    if (ws_out) {
        PROCESS_MEMORY_COUNTERS pmc;
        ZeroMemory(&pmc, sizeof(pmc));
        pmc.cb = sizeof(pmc);
        if (GetProcessMemoryInfo(hProc, &pmc, sizeof(pmc))) {
            *ws_out = (ULONGLONG)pmc.WorkingSetSize;
        } else {
            *ws_out = 0;
            ok = FALSE;
        }
    }
    if (cpu_out) {
        FILETIME ftCreate, ftExit, ftKernel, ftUser;
        if (GetProcessTimes(hProc, &ftCreate, &ftExit, &ftKernel, &ftUser)) {
            *cpu_out = FileTimeToU64(&ftKernel) + FileTimeToU64(&ftUser);
        } else {
            *cpu_out = 0;
        }
    }
    CloseHandle(hProc);
    return ok;
}

void EngineGetMemorySnapshot(MemorySnapshot *snap) {
    ZeroMemory(snap, sizeof(*snap));

    MEMORYSTATUSEX ms;
    ZeroMemory(&ms, sizeof(ms));
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        snap->load_pct         = ms.dwMemoryLoad;
        snap->total_phys_bytes = ms.ullTotalPhys;
        snap->avail_phys_bytes = ms.ullAvailPhys;
        snap->used_phys_bytes  = (ms.ullTotalPhys >= ms.ullAvailPhys)
                                 ? (ms.ullTotalPhys - ms.ullAvailPhys) : 0;
    }

    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) return;

    PROCESSENTRY32W pe;
    ZeroMemory(&pe, sizeof(pe));
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(hSnap, &pe)) {
        do {
            if (EngineIsEdgeProcess(pe.szExeFile)) {
                ULONGLONG ws = 0;
                if (QueryProcStats(pe.th32ProcessID, &ws, NULL)) {
                    snap->edge_ws_bytes += ws;
                }
                snap->edge_proc_count++;
            }
        } while (Process32NextW(hSnap, &pe));
    }
    CloseHandle(hSnap);
}

static BOOL TrimProcessWorkingSet(DWORD pid) {
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_SET_QUOTA, FALSE, pid);
    if (!hProc) {
        hProc = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_SET_QUOTA, FALSE, pid);
    }
    if (!hProc) return FALSE;

    BOOL ok = SetProcessWorkingSetSizeEx(hProc, (SIZE_T)-1, (SIZE_T)-1, 0);
    if (!ok) {
        ok = EmptyWorkingSet(hProc);
    }
    CloseHandle(hProc);
    return ok;
}

static BOOL RunKernelPurge(BOOL deep) {
    HMODULE hNtdll = GetModuleHandleW(L"ntdll.dll");
    if (!hNtdll) return FALSE;

    PFN_NtSetSystemInformation pNtSetSysInfo =
        (PFN_NtSetSystemInformation)(void *)GetProcAddress(hNtdll, "NtSetSystemInformation");
    if (!pNtSetSysInfo) return FALSE;

    BOOL any_ok = FALSE;

    if (deep) {
        /* 1. Flush system file cache working set */
        MY_SYSTEM_FILECACHE_INFORMATION sfc;
        ZeroMemory(&sfc, sizeof(sfc));
        sfc.MinimumWorkingSet = (SIZE_T)-1;
        sfc.MaximumWorkingSet = (SIZE_T)-1;
        if (NT_SUCCESS(pNtSetSysInfo(SYS_INFO_FILE_CACHE, &sfc, sizeof(sfc)))) {
            any_ok = TRUE;
        }

        /* 2. Empty working sets (kernel-wide) */
        ULONG cmd = MEM_CMD_EMPTY_WORKING_SETS;
        if (NT_SUCCESS(pNtSetSysInfo(SYS_INFO_MEMORY_LIST, &cmd, sizeof(cmd)))) {
            any_ok = TRUE;
        }

        /* 3. Flush modified page list */
        cmd = MEM_CMD_FLUSH_MODIFIED_LIST;
        if (NT_SUCCESS(pNtSetSysInfo(SYS_INFO_MEMORY_LIST, &cmd, sizeof(cmd)))) {
            any_ok = TRUE;
        }

        /* 4. Purge full standby list */
        cmd = MEM_CMD_PURGE_STANDBY_LIST;
        if (NT_SUCCESS(pNtSetSysInfo(SYS_INFO_MEMORY_LIST, &cmd, sizeof(cmd)))) {
            any_ok = TRUE;
        }
    } else {
        /* Gentle mode: only purge low-priority standby list */
        ULONG cmd = MEM_CMD_PURGE_LOW_PRIORITY_STANDBY_LIST;
        if (NT_SUCCESS(pNtSetSysInfo(SYS_INFO_MEMORY_LIST, &cmd, sizeof(cmd)))) {
            any_ok = TRUE;
        }
    }

    /* Memory page combining (Win10/11, zero disk I/O) */
    MY_MEMORY_COMBINE_INFORMATION_EX combine;
    ZeroMemory(&combine, sizeof(combine));
    if (NT_SUCCESS(pNtSetSysInfo(SYS_INFO_COMBINE_PHYSICAL_MEMORY, &combine, sizeof(combine)))) {
        any_ok = TRUE;
    }

    return any_ok;
}

static BOOL IsAlwaysSkipSystemName(const WCHAR *name) {
    return (_wcsicmp(name, L"System") == 0 ||
            _wcsicmp(name, L"Registry") == 0 ||
            _wcsicmp(name, L"Memory Compression") == 0 ||
            _wcsicmp(name, L"Idle") == 0);
}

void EngineRunClean(CleanMode mode, const MemTrimConfig *cfg, CleanResult *out) {
    ZeroMemory(out, sizeof(*out));
    out->is_admin = EngineIsElevated();
    EngineGetMemorySnapshot(&out->before);

    DWORD self_pid = GetCurrentProcessId();
    DWORD fg_pid = 0;
    HWND hFg = GetForegroundWindow();
    if (hFg) {
        GetWindowThreadProcessId(hFg, &fg_pid);
    }

    BOOL edge_only   = (mode == CLEAN_MODE_EDGE_IDLE || mode == CLEAN_MODE_EDGE_FORCE);
    BOOL check_idle  = (mode == CLEAN_MODE_SMART_AUTO || mode == CLEAN_MODE_SMART_THRESHOLD || mode == CLEAN_MODE_EDGE_IDLE);
    BOOL respect_wl  = (mode == CLEAN_MODE_SMART_AUTO || mode == CLEAN_MODE_SMART_THRESHOLD || mode == CLEAN_MODE_EDGE_IDLE);
    BOOL respect_fg  = (check_idle && cfg && cfg->skip_foreground);
    ULONGLONG edge_min_ws = (cfg && cfg->edge_min_ws_mb > 0)
                            ? ((ULONGLONG)cfg->edge_min_ws_mb * 1024ULL * 1024ULL)
                            : (20ULL * 1024ULL * 1024ULL);

    /* Collect candidate processes */
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap != INVALID_HANDLE_VALUE) {
        size_t cap = 256;
        size_t count = 0;
        ProcCandidate *list = (ProcCandidate *)calloc(cap, sizeof(ProcCandidate));

        PROCESSENTRY32W pe;
        ZeroMemory(&pe, sizeof(pe));
        pe.dwSize = sizeof(pe);
        if (list && Process32FirstW(hSnap, &pe)) {
            do {
                if (pe.th32ProcessID == 0 || pe.th32ProcessID == 4 || pe.th32ProcessID == self_pid) {
                    continue;
                }
                if (IsAlwaysSkipSystemName(pe.szExeFile)) {
                    continue;
                }

                BOOL is_edge = EngineIsEdgeProcess(pe.szExeFile);
                if (edge_only && !is_edge) {
                    continue;
                }
                if (respect_fg && fg_pid != 0 && pe.th32ProcessID == fg_pid) {
                    out->skipped_procs++;
                    continue;
                }
                if (respect_wl && cfg && ConfigIsWhitelisted(cfg, pe.szExeFile)) {
                    out->skipped_procs++;
                    continue;
                }

                if (count >= cap) {
                    size_t new_cap = cap * 2;
                    ProcCandidate *tmp = (ProcCandidate *)realloc(list, new_cap * sizeof(ProcCandidate));
                    if (!tmp) break;
                    list = tmp;
                    cap = new_cap;
                }

                ProcCandidate *c = &list[count];
                ZeroMemory(c, sizeof(*c));
                c->pid = pe.th32ProcessID;
                wcsncpy(c->name, pe.szExeFile, MAX_PATH - 1);
                c->is_edge = is_edge;
                if (check_idle) {
                    QueryProcStats(c->pid, &c->ws_bytes, &c->cpu_time_1);
                }
                count++;
            } while (Process32NextW(hSnap, &pe));
        }
        CloseHandle(hSnap);

        /* Sample CPU activity over 180ms for idle-only modes so active apps/tabs don't stutter */
        if (list && count > 0 && check_idle) {
            Sleep(180);
        }

        if (list) {
            for (size_t i = 0; i < count; i++) {
                ProcCandidate *c = &list[i];
                if (check_idle) {
                    if (c->is_edge && c->ws_bytes < edge_min_ws) {
                        out->skipped_procs++;
                        continue;
                    }
                    ULONGLONG cpu2 = 0;
                    if (QueryProcStats(c->pid, NULL, &cpu2)) {
                        /* Skip processes actively consuming CPU (> ~1ms during 180ms window) */
                        if (cpu2 > c->cpu_time_1 + 10000ULL) {
                            out->skipped_procs++;
                            continue;
                        }
                    }
                }
                if (TrimProcessWorkingSet(c->pid)) {
                    out->trimmed_procs++;
                } else {
                    out->skipped_procs++;
                }
            }
            free(list);
        }
    }

    /* Kernel memory list purge (if elevated and mode allows) */
    if (out->is_admin) {
        if (mode == CLEAN_MODE_DEEP_SYSTEM || mode == CLEAN_MODE_SMART_THRESHOLD) {
            out->kernel_purged = RunKernelPurge(TRUE);
        } else if (mode == CLEAN_MODE_SMART_AUTO || mode == CLEAN_MODE_ALL_MANUAL) {
            out->kernel_purged = RunKernelPurge(FALSE);
        }
    }

    /* Trim our own process working set to keep footprint tiny */
    SetProcessWorkingSetSizeEx(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1, 0);

    /* Short pause so OS counters reflect released pages accurately */
    Sleep(120);
    EngineGetMemorySnapshot(&out->after);

    out->freed_phys_bytes = (LONGLONG)out->after.avail_phys_bytes - (LONGLONG)out->before.avail_phys_bytes;
    out->edge_freed_bytes = (LONGLONG)out->before.edge_ws_bytes   - (LONGLONG)out->after.edge_ws_bytes;
}
