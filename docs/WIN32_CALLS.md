# Win32 calls

Every operating-system call Tidy makes: where, why, and which OS concept it demonstrates.
Constraint 5 of the project requires this for `tidy_core`; UI calls are listed too, in
their own section. Updated with every milestone.

Concept tags used below: **[sync]** synchronization objects and waiting, **[thread]**
threads and scheduling, **[io]** file I/O and the cache manager, **[fs]** file system
semantics, **[ns]** object namespaces, handles and sessions, **[proc]** process startup
and accounting, **[mem]** memory, **[unicode]** text, **[shell]** shell and known
folders, **[win]** window manager and messages.

## tidy_core

### Synchronization and threads (`engine.cpp`, `log.cpp`)

| Call | Where | Why | Concept |
|---|---|---|---|
| `CreateEventW(nullptr, FALSE, FALSE, nullptr)` | `Logger::Logger` | Auto-reset "log lines pending" event. One `SetEvent` wakes exactly one waiter, then the event clears itself. | [sync] dispatcher objects, auto vs manual reset |
| `CreateEventW(nullptr, TRUE, FALSE, nullptr)` | `Engine::Start` | Manual-reset stop event: once set, it stays signaled, so the worker sees it on every later wait. | [sync] |
| `SetEvent` | `Logger::Write`, `Engine::Stop` | Signals the worker. The logger signals only on the empty to non-empty transition (DECISIONS D-006). | [sync] |
| `WaitForMultipleObjects(5, {stop, commands, queue, timer, log}, FALSE, INFINITE)` | `Engine::Run` | The worker's only blocking point. The scheduler takes the thread off the ready queue until an object is signaled, so idle CPU is 0. With `bWaitAll = FALSE` the lowest signaled index is reported first, so stop wins over everything else. | [sync] [thread] blocking vs polling |
| `WaitForSingleObject(thread, timeout)` | `Engine::Stop` | Joins the worker: a thread object becomes signaled when the thread exits. Bounded, so shutdown cannot hang. | [sync] [thread] |
| `AcquireSRWLockExclusive` / `ReleaseSRWLockExclusive` | `Logger` | Protects the queue and the file state. Slim reader/writer locks are pointer-sized and need no kernel object; an uncontended acquire is one interlocked instruction in user mode. | [sync] user-mode locks |
| `AcquireSRWLockShared` / `ReleaseSRWLockShared` | `Logger::DroppedLines` | Read-only access; several readers may hold the lock at once. | [sync] reader/writer locking |
| `_beginthreadex` (calls `CreateThread`) | `Engine::Start` | Creates the worker thread with the default stack (1 MB reserved, committed on demand). See D-008 for why not `CreateThread` directly. | [thread] thread creation, stack reservation |
| `SetThreadDescription` | `Engine::Run` | Names the thread `tidy-worker` (visible in Process Explorer and debuggers), so the thread budget in SPEC.md section 8 can be checked. | [thread] |
| `SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN)` | `Engine::Run` | Background mode. Microsoft documents it as lowering the thread's "resource scheduling priorities"; the visible effects are a very low I/O priority (its disk requests queue behind normal ones) and a low memory priority (its pages are trimmed first). Only a thread can put itself in background mode. The effect on foreground work is measured in benchmark 5 (M6). | [thread] scheduling, I/O and memory priority |
| `SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END)` ... `BEGIN` | `NormalPriorityScope` (`priority.h`) | Leaves background mode for the few microseconds of Tidy's own bookkeeping I/O (history line, group-commit flush, stats, log) and re-enters it at once. In background mode each small cached append waited 1.4 to 5 ms (D-066). | [thread] [io] I/O priority follows the thread |
| `QueryThreadCycleTime(GetCurrentThread())` | `Engine::BeginWork`, `EndWork`, `BudgetUsed` | Burst pacing: the worker's exact CPU cycles in the current 100 ms window, read from the processor's cycle counter at every context switch. At most 10 ms of CPU per window (D-069). | [thread] CPU accounting |
| `RegGetValueW(HKLM\HARDWARE\DESCRIPTION\System\CentralProcessor\0, "~MHz")` | `CyclesPerMs` (`engine.cpp`) | The processor's nominal clock rate, measured by Windows at boot, to turn the 10 ms budget into cycles. Read once at start. | [proc] hardware description in the registry |
| `CloseHandle` | everywhere | Releases a handle: removes the entry from the process handle table and drops a reference on the kernel object; the object is destroyed at zero references. | [ns] handles, reference counting |
| `GetLastError` / `SetLastError` | everywhere | Each thread has its own last-error value in its Thread Environment Block. | [thread] thread-local state |

### Files (`log.cpp`, `paths.cpp`)

| Call | Where | Why | Concept |
|---|---|---|---|
| `CreateFileW(path, FILE_APPEND_DATA \| FILE_READ_ATTRIBUTES \| SYNCHRONIZE, FILE_SHARE_READ \| FILE_SHARE_DELETE, OPEN_ALWAYS)` | `Logger::OpenFileLocked` | Opens the log for append only: without `FILE_WRITE_DATA`, every write lands at end of file. The share mode lets other programs read the log and delete or rename it while it is open, but not write to it. | [io] access rights, share modes, append semantics |
| `GetFileSizeEx` | `Logger::OpenFileLocked` | Current size, to decide when to rotate. Needs `FILE_READ_ATTRIBUTES`. | [io] |
| `WriteFile` (synchronous) | `Logger::WriteLocked` | Copies the batch into the system file cache; the cache manager's lazy writer flushes it to disk later. Tidy deliberately does not call `FlushFileBuffers` for the log (D-007). | [io] write-back caching |
| `MoveFileExW(log, log.1, MOVEFILE_REPLACE_EXISTING)` | `Logger::RotateLocked` | Rotation. On the same volume a rename changes only directory entries, so it costs the same for a 1 KB or a 1 GB file. Replacing is allowed only because `tidy.log.1` is Tidy's own file. | [fs] rename is a metadata operation |
| `CreateDirectoryW` | `EnsureDirectory` | Creates the data folder (one level). `ERROR_ALREADY_EXISTS` is success only if the existing entry is a directory. | [fs] |
| `GetFileAttributesW` | `EnsureDirectory` | Distinguishes an existing folder from a file with the same name. | [fs] file attributes |
| `GetModuleFileNameW(nullptr, ...)` | `ExecutableDirectory` | Path of `tidy.exe` from the loader's module list, for `--portable`. Grows the buffer for long paths. | [proc] loader data |

### Shell, time and text

| Call | Where | Why | Concept |
|---|---|---|---|
| `SHGetKnownFolderPath(FOLDERID_RoamingAppData)` | `DataDirectory` | Finds `%APPDATA%` the supported way, including folder redirection; never a hard-coded `C:\Users\...` path (FR-D1). | [shell] known folders |
| `CoTaskMemFree` | `DataDirectory` | Frees the string the shell allocated with the COM task allocator. Called even on failure, as documented. | [mem] allocator ownership across APIs |
| `GetSystemTimePreciseAsFileTime` | `LocalNow` | UTC time in 100 ns units with sub-microsecond precision (plain `GetSystemTimeAsFileTime` ticks at the timer interrupt, about 15.6 ms). | [proc] system time sources |
| `FileTimeToSystemTime`, `SystemTimeToTzSpecificLocalTime` | `LocalNow` | Converts to local calendar time using the current time-zone rules, including daylight saving time. | [proc] time zones |
| `WideCharToMultiByte(CP_UTF8)` | `AppendUtf8` | Windows paths are UTF-16; the log is UTF-8. Unpaired surrogates (legal in NTFS names) become U+FFFD. | [unicode] |
| `CompareStringOrdinal(..., TRUE)` | `EqualsIgnoreCase` | Case-insensitive comparison with the OS's ordinal upper-case table, the same rule NTFS uses for file names; independent of the user's locale. | [unicode] [fs] case-insensitive names |

### Watching folders (`watcher.cpp`, M1)

| Call | Where | Why | Concept |
|---|---|---|---|
| `CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 1)` | `Watcher::Start` | Creates the completion port: a kernel queue of finished I/O requests. Concurrency 1: one thread services it. | [io] I/O completion ports |
| `CreateFileW(dir, FILE_LIST_DIRECTORY, FILE_SHARE_READ \| FILE_SHARE_WRITE \| FILE_SHARE_DELETE, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS \| FILE_FLAG_OVERLAPPED)` | `Watcher::Add` | Opens the folder itself. `BACKUP_SEMANTICS` is required for directory handles; `OVERLAPPED` makes every I/O on the handle asynchronous; full sharing lets the user rename or delete the folder while Tidy watches it. | [io] asynchronous handles, [fs] share modes |
| `GetFileInformationByHandle` | `Watcher::Add` | Confirms it is a directory and records the volume serial number (used for same-volume detection in M2). | [fs] |
| `CreateIoCompletionPort(dir, port, key, 0)` | `Watcher::Add` | Associates the folder handle with the port; its completions arrive with the folder as completion key. | [io] |
| `PostQueuedCompletionStatus` | `Add`, `Remove`, `Stop` | Hands folders and control requests to the watcher thread through the same queue as I/O completions, so the thread has one blocking point. | [io] [sync] |
| `ReadDirectoryChangesExW(dir, buffer, 64 KB, recursive, FILE_NAME \| SIZE \| LAST_WRITE [\| DIR_NAME], nullptr, &overlapped, nullptr, ReadDirectoryNotifyExtendedInformation)` | `Watcher::Arm` | Asks the file system to report changes. Returns at once; the result completes later on the port. Between calls the file system keeps changes in an internal buffer of the same size. The extended records (`FILE_NOTIFY_EXTENDED_INFORMATION`) also carry each file's size, last-write time and attributes, which saves the worker one metadata query per file (D-065). Windows 10 1709 and later. | [io] asynchronous notification, [fs] change notification in the FS driver |
| `ReadDirectoryChangesW` (same arguments) | `Watcher::Arm` | Fallback per folder when the file system rejects the extended class (FAT, exFAT, some network redirectors): classic `FILE_NOTIFY_INFORMATION` records with name and action only. | [io] [fs] |
| `GetQueuedCompletionStatus(port, ..., INFINITE)` | `Watcher::Run` | The watcher's only blocking point. The thread uses no CPU until a read completes or a control packet arrives. `ERROR_NOTIFY_ENUM_DIR` or 0 bytes means the buffer overflowed (FR-W5). | [io] [thread] |
| `CancelIoEx(dir, &overlapped)` | `Remove`, `Stop` | Cancels the pending read; the cancellation itself completes on the port (`ERROR_OPERATION_ABORTED`), and only then is the buffer freed. | [io] I/O cancellation and buffer lifetime |
| `QueryPerformanceCounter` | `Watcher::OnCompletion` | Timestamps each completion for latency measurements, once per completion rather than per record. | [proc] high-resolution time |

### Worker scheduling (`engine.cpp`, M1)

| Call | Where | Why | Concept |
|---|---|---|---|
| `CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS)` | `Engine::Start` | A synchronization (auto-reset) timer object: the worker's only clock. | [sync] waitable timers |
| `SetWaitableTimer(timer, -relative100ns, 0, ...)` / `CancelWaitableTimer` | `Engine::ArmTimer` | Armed for the earliest deadline only (next debounce expiry or folder retry); cancelled when nothing is pending, so an idle Tidy has no timer at all. | [sync] [thread] timer-driven instead of polling |
| `WaitForMultipleObjects({stop, commands, queue, timer, log})` | `Engine::Run` | One wait for everything the worker reacts to. | [sync] |
| `SetProcessInformation(ProcessPowerThrottling, EXECUTION_SPEED)` | `Engine::SetEfficiencyMode` | EcoQoS: lets Windows 11 run Tidy on efficiency cores at low clock speed. The UI turns it off while a window is open (M4). | [proc] power management, quality of service |
| `GetFileAttributesExW` | `Engine::DrainEvents` | Size and last-write time at the latest event (first of FR-S3's two checks), only when the event did not carry them (classic records); one call per touched path per batch, not per event. | [fs] metadata from the cache |
| `SHChangeNotify(SHCNE_RENAMEITEM, SHCNF_PATHW \| SHCNF_FLUSHNOWAIT, old, new)`, `SHChangeNotify(SHCNE_UPDATEDIR, ...)` | `ShellNotifier::Flush` (`shell_notify.cpp`) | Tells Explorer about Tidy's moves after each batch, so views of the source folder (most visibly the desktop) drop the item at once instead of showing it until F5. One rename notification per move for up to 16 moves, then one folder refresh per affected folder. `FLUSHNOWAIT` starts delivery without waiting for Explorer (D-068). | [shell] shell change notifications vs file-system notifications |
| `FindFirstFileExW(FindExInfoBasic, FIND_FIRST_EX_LARGE_FETCH)`, `FindNextFileW`, `FindClose` | `scan.cpp` | Rescans after an overflow or when a folder returns. Basic info skips the 8.3 name; large fetch asks for bigger batches. Reparse points are never followed. | [fs] directory enumeration |
| `GetProcessTimes` | `Engine::Start` command | "watching ... startup_us=" log line: time from process creation to watching. | [proc] |

### Stability check (`stability.cpp`, M2)

| Call | Why | Concept |
|---|---|---|
| `GetFileAttributesExW` | Attributes (skip directories, reparse points, hidden, system), size and last-write time without opening the file. | [fs] metadata |
| `CreateFileW(path, GENERIC_READ, 0 /* share mode */, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT)` | Exclusive open: fails with `ERROR_SHARING_VIOLATION` while another process has the file open for reading, writing or deleting. This is how Tidy knows a download or copy is still running (FR-S3). | [fs] share modes as a locking protocol |
| `GetFileInformationByHandle` | Size and time from the open handle (second check), plus volume serial and the file ID (stable across renames; used for undo in M3). | [fs] file identity |
| `GetFileAttributesW(path + ".part")` ... | Detects partial-download siblings (Firefox placeholder, D-029); only for empty files, the only ones that can be placeholders (D-063). | [fs] |

### Moving (`mover.cpp`, `destination.cpp`, M2)

| Call | Why | Concept |
|---|---|---|
| `CreateDirectoryW` (recursive, `\\?\` paths) | Creates destination folders on demand (FR-R4), when a move reports `ERROR_PATH_NOT_FOUND`. `SHCreateDirectoryExW` is limited to `MAX_PATH`, so Tidy walks the path itself. | [fs] |
| `GetVolumePathNameW` | Volume containing a path, mount-point aware: the "on another drive" warning in the rule editor (FR-M1, FR-D6). | [fs] volumes and mount points |
| `MoveFileExW(src, dst, 0)` | Tried first for every move (D-067). Same volume: a rename. Only directory entries change, the data is not touched, so the time does not depend on file size. Without `MOVEFILE_REPLACE_EXISTING` an existing target makes it fail with `ERROR_ALREADY_EXISTS`: never overwrite (FR-M2), and the next free name is tried. Without `MOVEFILE_COPY_ALLOWED`, another volume makes it fail with `ERROR_NOT_SAME_DEVICE`, changing nothing. | [fs] rename is a metadata operation, atomic create-if-absent |
| `MoveFileWithProgressW(src, dst, CopyProgress, ctx, MOVEFILE_COPY_ALLOWED \| MOVEFILE_WRITE_THROUGH)` | Other volume: the system copies all streams (data, `Zone.Identifier`, attributes, timestamps), flushes, then deletes the source. The progress routine verifies the size of stream 1 and can return `PROGRESS_CANCEL` (shutdown, size mismatch), which deletes the partial copy and keeps the source (FR-M4). | [fs] copy + delete across volumes, alternate data streams |
| `CreateFileW(FILE_FLAG_SEQUENTIAL_SCAN)`, `ReadFile`, `GetFileSizeEx` | Byte-wise duplicate comparison; the sequential hint lets the cache manager read ahead. | [io] cache read-ahead |
| `ExpandEnvironmentStringsW` | `%USERPROFILE%` and other variables in destination templates (FR-R3). | [proc] environment block |
| `GetFullPathNameW` | Normalizes user-entered folders (`.`, `..`, `/`). | [fs] Win32 path normalization |
| `SystemTimeToTzSpecificLocalTime` | `{yyyy}-{MM}` in local time from the file's UTC time stamp. | [proc] time zones |
| `GetVolumeInformationW` | Read-only volume check for FR-D6 warnings. | [fs] volume flags |
| `SHGetKnownFolderPath(FOLDERID_Downloads ... FOLDERID_Music, KF_FLAG_DONT_VERIFY)` | Known folders including OneDrive/Group Policy redirection (FR-D1); `FOLDERID_Windows`, `ProgramFiles*`, `ProgramData` for the protected-location list. | [shell] known folders |
| `LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE / LOWERCASE)` | Language-independent case mapping for extensions and globs. | [unicode] |

### Persistence: config, history, stats (`config.cpp`, `history.cpp`, M3)

| Call | Why | Concept |
|---|---|---|
| `CreateFileW(".tmp", GENERIC_WRITE, 0, CREATE_ALWAYS)`, `WriteFile`, `FlushFileBuffers` | Writes the new config completely and forces it to disk before it replaces the old one. | [io] durability, write-back cache |
| `MoveFileExW(tmp, config.json, MOVEFILE_REPLACE_EXISTING \| MOVEFILE_WRITE_THROUGH)` | Atomic replace: the directory entry switches from the old file to the new one in one step, so a crash leaves either version, never a half-written file. `WRITE_THROUGH` flushes the rename. The only use of `REPLACE_EXISTING` besides the log, and only for Tidy's own files. | [fs] atomic rename as a commit point |
| `MoveFileExW(config.json, config.json.corrupt-..., 0)` | Sets an unreadable config aside without risk of replacing anything. | [fs] |
| `CreateFileW(history.jsonl, FILE_APPEND_DATA, FILE_SHARE_READ \| FILE_SHARE_DELETE, OPEN_ALWAYS)` + `WriteFile` | Append-only journal: each record is one write at end of file. | [io] append semantics |
| `FlushFileBuffers(history)` | Once per batch of moves (group commit, D-040). | [io] durability vs throughput |
| `CreateFileW(GENERIC_READ, FILE_SHARE_READ \| WRITE \| DELETE, FILE_FLAG_SEQUENTIAL_SCAN)`, `GetFileSizeEx`, `ReadFile` | Loads config and history without blocking other readers or writers. | [io] |
| `SystemTimeToFileTime`, `FileTimeToSystemTime`, `TzSpecificLocalTimeToSystemTime` | ISO 8601 UTC timestamps in history; "files organized today" from local midnight. | [proc] time |

### Undo and download source (`engine_pipeline.cpp`, `source_info.cpp`, M3)

| Call | Why | Concept |
|---|---|---|
| `CreateFileW(path, FILE_READ_ATTRIBUTES, all sharing)` + `GetFileInformationByHandle` | (volume serial, file ID) of a restored file: identifies the file itself, independent of its name (D-042). | [fs] file IDs / MFT reference numbers |
| `CreateFileW("<file>:Zone.Identifier", GENERIC_READ)`, `ReadFile` | Opens the `Zone.Identifier` alternate data stream that the Attachment Manager writes on downloads (FR-Z1). | [fs] NTFS alternate data streams |

### Cleanup (`cleanup.cpp`, M5)

| Call | Why | Concept |
|---|---|---|
| `CoInitializeEx(COINIT_APARTMENTTHREADED)` / `CoUninitialize` (worker, for the duration of a run) | `IFileOperation` is an apartment-threaded COM object. | [shell] COM apartments |
| `SHCreateItemFromParsingName` | Turns a path into an `IShellItem` for the shell's file operations. | [shell] shell namespace |
| `CoCreateInstance(CLSID_FileOperation)`, `SetOperationFlags(FOF_NO_UI \| FOF_ALLOWUNDO \| FOFX_RECYCLEONDELETE)`, `DeleteItem`, `PerformOperations` | Sends a file to the Recycle Bin without UI. | [shell] [fs] the Recycle Bin is a per-volume hidden folder (`$Recycle.Bin`) |
| `IFileOperation::Advise` + `IFileOperationProgressSink::PreDeleteItem / PostDeleteItem` | Refuses any item that would be destroyed instead of recycled; confirms recycling (D-055). | [shell] |
| `GetTempPathW`, `GetLongPathNameW` | Identifies the user's temp folder, the only place permanent deletion is allowed. | [fs] 8.3 vs long names |
| `DeleteFileW` | Permanent deletion, temp folder only, after the user opted in. | [fs] |
| `GetLastInputInfo` (UI, passed to the engine) | "At idle": the daily cleanup waits until the user has not used keyboard or mouse for 2 minutes. | [win] session input state |

## tidy.exe (UI and startup)

### UI windows (`popup.cpp`, `settings_window.cpp`, `wizard.cpp`, `plan_dialog.cpp`, M4)

| Call | Why | Concept |
|---|---|---|
| `CreateDialogParamW`, `DialogBoxParamW`, `PropertySheetW(PSH_MODELESS / PSH_AEROWIZARD)` | Windows from dialog templates; modeless popup and settings, modal rule editor, dry-run list and wizard. | [win] dialog manager, modal loops |
| `IsDialogMessageW`, `PropSheet_IsDialogMessage`, `PropSheet_GetCurrentPageHwnd` | Keyboard navigation for modeless windows in the main message loop; a modeless sheet is destroyed by its owner once it has no current page. | [win] |
| `Shell_NotifyIconGetRect`, `CalculatePopupWindowPosition`, `GetMonitorInfoW` | Anchors the popup next to the tray icon inside the work area. | [win] multi-monitor |
| `Shell_NotifyIconW(NIM_MODIFY, NIF_ICON \| NIF_TIP / NIF_INFO)` | Icon state (active, paused, attention), tooltip and balloons with `NIIF_RESPECT_QUIET_TIME`. | [shell] |
| `RegisterHotKey(MOD_CONTROL \| MOD_ALT \| MOD_NOREPEAT, 'T')` / `WM_HOTKEY` | Global popup toggle that works with the tray icon hidden (FR-U4). | [win] system-wide input |
| `WM_DEVICECHANGE` (`DBT_DEVICEARRIVAL`) | Broadcast to all top-level windows when a volume arrives; Tidy retries unavailable folders (FR-W6). | [win] [proc] Plug and Play notifications |
| `SetProcessWorkingSetSize(GetCurrentProcess(), -1, -1)` | After the last window closes: removes as many pages as possible from the working set; they are soft-faulted back if touched (FR-U3). | [mem] working set trimming |
| `IFileOpenDialog` (`CoCreateInstance(CLSID_FileOpenDialog)`, `FOS_PICKFOLDERS`), `CoInitializeEx(COINIT_APARTMENTTHREADED)` | Folder picker; COM is initialized on the UI thread only when first needed. | [shell] COM apartments |
| `SHOpenFolderAndSelectItems`, `ILCreateFromPathW`, `ShellExecuteW` | "Show in folder" and "Open config folder". | [shell] |
| `DwmSetWindowAttribute(DWMWA_USE_IMMERSIVE_DARK_MODE)`, `RegGetValueW(AppsUseLightTheme)` | Dark title bar when Windows uses the dark app theme (D-046). | [win] Desktop Window Manager |
| `GetDateFormatEx`, `GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT)` | Activity times in the user's regional format. | [unicode] locales |
| `MessageBoxW` | Only after a user action (hide tray icon, confirmations, errors), never unsolicited. | [win] |
| `MonitorFromPoint(MONITOR_DEFAULTTONEAREST)` | Fallback popup position (no tray icon, hotkey): the monitor under the cursor. | [win] multi-monitor |
| Dialog controls: `GetDlgItem`, `SetDlgItemTextW`, `GetDlgItemInt` / `SetDlgItemInt`, `CheckDlgButton` / `IsDlgButtonChecked`, `SendDlgItemMessageW`, `EnableWindow`, `MapDialogRect`, `EndDialog` | Reading and writing the controls of the dialog templates. `MapDialogRect` converts dialog units to pixels so list columns scale with the font and DPI. | [win] dialog manager |
| List views (`ListView_InsertColumn`, `_InsertItem`, `_SetItemText`, `_GetItem`, `_SetCheckState` / `_GetCheckState`, `_SetExtendedListViewStyle(LVS_EX_CHECKBOXES \| LVS_EX_FULLROWSELECT)`, `LVN_ITEMCHANGED`) | Rules, folders, cleanup tasks, activity and dry-run plans. These are `SendMessageW(LVM_*)` macros from comctl32 v6. | [win] common controls |
| Property sheets (`PropSheet_Changed`, `_PressButton`, `_SetWizButtons`, `_SetCurSel`, `GetParent(page)`) | Enables Apply when a draft changes, drives the wizard's Back/Next/Finish buttons. Each page is a child of the sheet window. | [win] |

### Start with Windows and errors (`system.cpp`, M4)

| Call | Why | Concept |
|---|---|---|
| `RegCreateKeyExW(HKCU\...\Run)`, `RegSetValueExW`, `RegDeleteValueW`, `RegGetValueW` | Per-user auto-start: Explorer starts every program listed there at sign-in. HKCU needs no administrator rights. | [proc] registry, per-user configuration |
| `GetModuleFileNameW` | The command line stored in the Run key. | [proc] |
| `FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM)` | The system's text for an error code, shown in the "details" line below a plain explanation. | [proc] |

### Single instance (`single_instance.cpp`)

| Call | Why | Concept |
|---|---|---|
| `CreateEventW(nullptr, TRUE, FALSE, L"Local\\Tidy.Ready.{...}")` | Named manual-reset "ready" event; created before the mutex so a second launch always has it. | [ns] named objects, [sync] |
| `CreateMutexW(nullptr, FALSE, L"Local\\Tidy.Instance.{...}")` | Existence check: `ERROR_ALREADY_EXISTS` means another instance runs in this session. `Local\` maps to `\Sessions\<n>\BaseNamedObjects`. | [ns] object manager namespace, sessions |
| `ResetEvent` | Clears a "ready" state left over from a previous instance. | [sync] |
| `WaitForSingleObject(ready, 5000)` | Second launch waits for the first instance's window instead of polling. | [sync] |
| `FindWindowW(class, nullptr)` | Finds the first instance's hidden top-level window. | [win] window manager |
| `GetWindowThreadProcessId`, `AllowSetForegroundWindow(pid)` | Passes the user's foreground right to the running instance, so its popup (M4) can come to the front. | [win] foreground lock |
| `PostMessageW(hwnd, kMsgShowRequest)` | Asynchronous cross-process message into the first instance's message queue. | [win] message queues, IPC |

### Window and message loop (`tray_app.cpp`)

| Call | Why | Concept |
|---|---|---|
| `RegisterWindowMessageW(L"TaskbarCreated")` | Gets the system-wide message number Explorer broadcasts when the taskbar is created. | [win] registered messages |
| `RegisterClassExW`, `CreateWindowExW(WS_EX_TOOLWINDOW, ..., WS_POPUP)` | Hidden top-level window (not message-only, see D-002). | [win] |
| `ChangeWindowMessageFilterEx(MSGFLT_ALLOW)` | Lets `TaskbarCreated` and the relaunch message through User Interface Privilege Isolation if Tidy ever runs elevated. | [win] UIPI, integrity levels |
| `GetMessageW`, `TranslateMessage`, `DispatchMessageW` | The UI thread's blocking message loop: zero CPU while no message arrives. | [win] [thread] |
| `SetWindowLongPtrW` / `GetWindowLongPtrW(GWLP_USERDATA)` | Associates the C++ object with its window. | [win] |
| `DefWindowProcW`, `DestroyWindow`, `PostQuitMessage` | Default handling and orderly shutdown. | [win] |
| `CreatePopupMenu`, `AppendMenuW`, `TrackPopupMenuEx`, `DestroyMenu`, `GetSystemMetrics(SM_MENUDROPALIGNMENT)` | Tray context menu, aligned for right-to-left settings. | [win] |
| `SetForegroundWindow` + `PostMessageW(WM_NULL)` | Documented requirement for tray menus so they close when the user clicks elsewhere. | [win] foreground activation |
| `WM_QUERYENDSESSION` / `WM_ENDSESSION` handling | Never blocks shutdown; flushes the log before the session ends. | [proc] session shutdown |

### Tray icon (`tray_icon.cpp`)

| Call | Why | Concept |
|---|---|---|
| `Shell_NotifyIconW(NIM_DELETE / NIM_ADD / NIM_SETVERSION)` with `NIF_GUID`, `NOTIFYICON_VERSION_4` | Adds the icon with a stable identity; version 4 gives keyboard-accessible callbacks with anchor coordinates. | [shell] notification area |
| `FindWindowW(L"Shell_TrayWnd")` | Tells "no taskbar yet" apart from "GUID refused" (D-003). | [win] |
| `LoadIconMetric(LIM_SMALL)` (comctl32) | DPI-correct small icon from the embedded `.ico`. | [win] DPI scaling |
| `LoadIconW(nullptr, IDI_APPLICATION)`, `DestroyIcon` | Fallback icon; only icons Tidy loaded itself are destroyed. | [win] GDI/USER object lifetime |
| `LoadStringW(hinst, id, &ptr, 0)` | Points directly at the string in the mapped image; no copy, no buffer. | [mem] memory-mapped images, resources |

### Process startup and accounting (`main.cpp`)

| Call | Why | Concept |
|---|---|---|
| `GetCommandLineW`, `CommandLineToArgvW`, `LocalFree` | The command line stored in the process parameters block, split with the standard quoting rules. | [proc] process parameters |
| `GetProcessTimes(GetCurrentProcess())` | Creation time stamped by the kernel when the process object was created; startup time = now minus that (D-015). | [proc] process accounting |
| `GetProcessMemoryInfo` (`K32GetProcessMemoryInfo`) | Working set (resident pages, including shared DLL pages) and private usage (commit charge) at startup. | [mem] working set vs commit |
| `__ImageBase` (linker symbol) | The module's load address is its `HINSTANCE`; no `GetModuleHandle` call. | [proc] PE images |
| `GetLastInputInfo`, `GetTickCount` | Seconds since the last keyboard or mouse input in this session (both are tick counts in milliseconds), supplied to the engine for "cleanup at idle". Called only when a cleanup task is due. | [win] [proc] session input state |
