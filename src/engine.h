#ifndef MEMTRIM_ENGINE_H
#define MEMTRIM_ENGINE_H

#include <windows.h>
#include "config.h"

typedef enum {
    CLEAN_MODE_SMART_AUTO      = 0, /* Trim idle processes (skip foreground/active/whitelist) + gentle standby */
    CLEAN_MODE_SMART_THRESHOLD = 1, /* Trim idle processes + full kernel cache/standby purge (when elevated) */
    CLEAN_MODE_EDGE_IDLE       = 2, /* Trim idle Edge/WebView2 processes only (gentle) */
    CLEAN_MODE_EDGE_FORCE      = 3, /* Trim all Edge/WebView2 processes immediately */
    CLEAN_MODE_ALL_MANUAL      = 4, /* Trim all non-critical processes (like PCL2) + gentle kernel purge */
    CLEAN_MODE_DEEP_SYSTEM     = 5  /* Full working set + modified list + standby list + file cache + combine (Admin) */
} CleanMode;

typedef struct {
    DWORD   load_pct;
    ULONGLONG total_phys_bytes;
    ULONGLONG avail_phys_bytes;
    ULONGLONG used_phys_bytes;
    ULONGLONG edge_ws_bytes;
    DWORD   edge_proc_count;
} MemorySnapshot;

typedef struct {
    MemorySnapshot before;
    MemorySnapshot after;
    LONGLONG freed_phys_bytes;     /* after.avail - before.avail (can be negative if another app allocated) */
    LONGLONG edge_freed_bytes;     /* before.edge_ws - after.edge_ws */
    DWORD    trimmed_procs;
    DWORD    skipped_procs;
    BOOL     kernel_purged;
    BOOL     is_admin;
} CleanResult;

BOOL EngineIsElevated(void);
void EngineEnablePrivileges(void);
void EngineGetMemorySnapshot(MemorySnapshot *snap);
void EngineRunClean(CleanMode mode, const MemTrimConfig *cfg, CleanResult *out);
BOOL EngineIsEdgeProcess(const WCHAR *proc_name);

#endif /* MEMTRIM_ENGINE_H */
