# MemTrim

极简、超轻量的 Windows 后台内存优化托盘工具（纯 C / Win32，单文件 ~100 KB，常驻内存 < 1 MB）。

专治 **Windows 系统缓存膨胀** 与 **Microsoft Edge / WebView2 多标签页内存堆积**，不卡前台、不打扰游戏。

## 特性

- **极低自身开销**：原生 C 编译，零运行库依赖，常驻工作集仅 ~0.4 MB。
- **动态数字托盘图标**：实时显示物理内存占用百分比（绿 <65% / 黄 65–79% / 红 ≥80%）。
- **智能进程修剪（不卡前台）**：
  - 自动清理时采样 CPU 活跃度，仅修剪空闲进程的工作集（`SetProcessWorkingSetSizeEx` / `EmptyWorkingSet`）。
  - 自动跳过当前前台窗口进程与 `memtrim.ini` 白名单进程。
  - 针对长期保留几十个标签页的 Edge，默认每 5 分钟修剪空闲的 `msedge.exe` / `msedgewebview2.exe` 子进程（工作集 ≥ 20 MB）。
- **系统内核级缓存清理（管理员模式）**：
  - 通过 `NtSetSystemInformation` 清理低优先级 / 完整 Standby List、Modified Page List、系统文件缓存并触发物理内存页合并（Page Combining）。
  - 右键点「以管理员重启」后，若已开启开机自启，会自动升级为 Windows 计划任务（`HIGHEST`），开机静默提权无 UAC 弹窗。
- **护盘与免打扰**：
  - **全屏游戏/视频免打扰**：通过 `SHQueryUserNotificationState` 检测全屏独占/忙碌状态，自动暂停后台定时清理。
  - **低占用跳过**：总内存占用低于 40% 时自动跳过定时清理，减少无效分页。

## 使用方法

1. 从 [Releases](../../releases) 下载 `MemTrim.exe`（或自行用 `build.bat` 编译）。
2. 双击 `MemTrim.exe` 启动，右下角托盘出现内存占比数字图标。
3. **双击图标**：立即一键清理全系统 + Edge。
4. **右键图标**：
   - 手动触发全系统 / 仅 Edge / 系统深度清理
   - 切换自动策略、阈值、定时、全屏免打扰、开机自启
   - 打开 `memtrim.ini` 自定义白名单与参数

### 命令行参数（可选）

```bash
MemTrim.exe --status          # 查看当前系统与 Edge 内存占用
MemTrim.exe --once            # 执行一次全系统 + Edge 清理并退出
MemTrim.exe --once-edge       # 仅清理全部 Edge 进程并退出
MemTrim.exe --once-edge-idle  # 仅清理空闲 Edge 进程并退出
MemTrim.exe --once-smart      # 执行一次智能空闲清理并退出
MemTrim.exe --deep            # 执行一次深度系统缓存清理（需管理员）
```

## 自行编译

需要 MinGW-w64 (`gcc`)：

```bat
build.bat
```

## 原理说明

- 进程工作集修剪：`SetProcessWorkingSetSizeEx(hProcess, -1, -1, 0)` / `EmptyWorkingSet`
- 系统内存列表清理：`NtSetSystemInformation`（`SystemMemoryListInformation`、`SystemFileCacheInformation`、`SystemCombinePhysicalMemoryInformation`）
- 全屏状态检测：`SHQueryUserNotificationState`
