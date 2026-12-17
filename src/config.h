#ifndef MEMTRIM_CONFIG_H
#define MEMTRIM_CONFIG_H

#include <windows.h>

#define MAX_WHITELIST_LEN 2048

typedef struct {
    BOOL auto_enabled;
    int  threshold_pct;       /* Trigger smart clean when RAM% >= threshold_pct (0 = disabled) */
    int  min_auto_pct;        /* Skip periodic auto clean when RAM% < min_auto_pct (0 = disabled) */
    int  interval_min;        /* Periodic smart clean interval in minutes (0 = disabled) */
    int  edge_interval_min;   /* Periodic idle Edge-only trim interval in minutes (0 = disabled) */
    int  edge_min_ws_mb;      /* Only trim idle Edge processes with WorkingSet >= this MB */
    BOOL show_balloon;        /* Show tray balloon after manual/auto clean */
    BOOL skip_foreground;     /* Skip foreground window process during smart/auto clean */
    BOOL skip_fullscreen;     /* Pause auto clean during fullscreen games/videos */
    WCHAR whitelist[MAX_WHITELIST_LEN]; /* Comma-separated process names (case-insensitive) */
} MemTrimConfig;

void ConfigGetIniPath(WCHAR *buf, DWORD buf_chars);
void ConfigSetDefaults(MemTrimConfig *cfg);
void ConfigLoad(MemTrimConfig *cfg);
void ConfigSave(const MemTrimConfig *cfg);
BOOL ConfigIsWhitelisted(const MemTrimConfig *cfg, const WCHAR *proc_name);

BOOL AutostartIsEnabled(void);
BOOL AutostartSetEnabled(BOOL enable);

#endif /* MEMTRIM_CONFIG_H */
