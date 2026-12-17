# Architecture

Tidy is one process with three threads. The engine (`tidy_core`, a static library with
no UI code) owns two of them; the UI owns the main thread. SPEC.md section 3 is the
target design, and this document describes how the code implements it.

## Components

```
tidy.exe
 |-- src/main.cpp            wWinMain: single instance, log, config, engine, tray app
 |-- src/ui/                 (links user32, shell32, comctl32, ole32, dwmapi)
 |    |-- single_instance    named mutex + "ready" event, relaunch signal
 |    |-- tray_app           controller: hidden window, message loop, menu, hotkey,
 |    |                      window accounting, notifications, EngineBridge
 |    |-- tray_icon          Shell_NotifyIconW wrapper (GUID identity, fallback)
 |    |-- popup              status, recent moves with Undo/Show, suggestion, approvals
 |    |-- settings_window    modeless property sheet: Folders, Rules, Activity, General;
 |    |                      rule editor and cleanup task dialogs
 |    |-- wizard             first-run Aero wizard (folders, destinations, startup)
 |    |-- plan_dialog        dry-run list for "Organize existing files" and approvals
 |    |-- ui_util, strings   control helpers, STRINGTABLE access
 |    `-- resources.rc       dialog templates, icons, strings, manifest, version info
 `-- tidy_core.lib           (no UI code; links kernel32, shell32, ole32, uuid, advapi32)
      |-- engine             worker thread, wait loop, commands, folders, status
      |-- engine_pipeline    stability -> rules -> mover -> history, undo, approvals,
      |                      suggestions, scheduled cleanup
      |-- watcher            watcher thread: IOCP, ReadDirectoryChangesExW, decoding
      |-- shell_notify       tells Explorer about moves (SHChangeNotify) after each batch
      |-- priority           NormalPriorityScope: bookkeeping I/O outside background mode
      |-- event_queue        watcher -> worker hand-off (packed records, bounded)
      |-- pending            debounce set keyed by path (worker only)
      |-- scan               folder enumeration (overflow rescan, organize existing)
      |-- stability          "is the file finished and unlocked?"
      |-- rules, filters     compiled rules, exclusions, skip conditions
      |-- destination        templates ({Pictures}, {yyyy}, {domain}, ...) and checks
      |-- defaults           default rule set; known_folders: SHGetKnownFolderPath
      |-- mover              never-overwrite move, conflict names, cross-volume copy
      |-- history            history.jsonl: append, group commit, undo lookups
      |-- organize           dry-run plans for existing files
      |-- cleanup            Recycle Bin cleanup with preview (IFileOperation)
      |-- source_info        Zone.Identifier stream reader
      |-- config, json*      config.json load/validate/migrate/atomic save; JSON value,
      |                      parser (json_parse) and writer (json_write)
      |-- system             Run key, error text, hotkey parsing
      `-- log, paths, path,  queued rotating log; data folder; path helpers;
          cli, text          command line; UTF-8 and number formatting
```

### Interface between UI and core

The UI calls the core through `tidy::Engine`, plus a few pure functions that touch no
engine state: `SaveConfig`, `DefaultSettings` / `DefaultRules` / `DefaultRuleNamed`,
`ExpandDestination` and `CheckDestination` (rule editor checks), `NormalizeFolderPath`,
`ParseHotkey` / `FormatHotkey`, `FriendlyError` and the log helpers. Engine methods are
thread-safe:

- **Commands** (`ApplySettings`, `Pause`, `Undo`, `OrganizeNow`, `ApprovePending`,
  `RunCleanupNow`, ...) are queued under `commandLock_` and run on the worker between
  files, never in the middle of a move.
- **Queries** (`Status`, `RecentHistory`, `PendingApprovals`, `CurrentSuggestion`,
  `Folders`, `Stats`) return copies taken under `statusLock_` or the history lock.
- **Notifications** go the other way through `EngineObserver::OnEngineChanged`, called on
  the worker. The UI's `EngineBridge` posts one `kMsgEngineChanged` message to the hidden
  window and suppresses further posts until the UI has handled it
  (`InterlockedExchange`), so a burst of 1,000 moves costs one UI refresh.

`build.ps1` enforces "no UI in core": `tidy_tests.exe` links only `tidy_core`, and the
build fails if it imports `USER32.dll` (D-010).

## Threads

| Thread | Created by | Blocks in | Does |
|---|---|---|---|
| UI (main) | the OS | `GetMessageW` | tray icon, menu, popup, settings, wizard, hotkey, relaunch requests, device and session messages |
| `tidy-watcher` | `Watcher::Start` (`_beginthreadex`) | `GetQueuedCompletionStatus(INFINITE)` | re-arms `ReadDirectoryChangesExW`, decodes `FILE_NOTIFY_EXTENDED_INFORMATION` (name, size, time, attributes), pushes into the event queue |
| `tidy-worker` | `Engine::Start` (`_beginthreadex`) | `WaitForMultipleObjects({stop, commands, queueReady, timer, logPending}, INFINITE)` | opens folders, debounce, stability check, rules, moves, history, undo, cleanup, log writes |

No thread polls or sleeps in a loop. Each blocks in a kernel wait until there is work,
which is why the idle CPU cycle count of both engine threads is exactly 0
(docs/BENCHMARKS.md). There is no thread per file or per folder: one completion port
serves every watched folder.

The worker runs in `THREAD_MODE_BACKGROUND_BEGIN` (very low I/O priority, low memory
priority) and the process uses EcoQoS while no window is open (D-024, D-049,
OS_CONCEPTS.md section 16). It leaves background mode only around Tidy's own
bookkeeping writes (D-066), and paces itself to 10 ms of CPU per 100 ms during bursts
(D-069). The watcher thread does no file I/O beyond re-arming, never logs and never
waits for the worker, so a slow move can never delay event collection.

Windows adds short-lived thread-pool threads of its own (the parallel DLL loader at
startup, COM and the shell while a window is open). They are not Tidy's and exit on
their own. `tools/measure_idle.ps1` lists every thread with its name and CPU cycles.

## Data flow

```
 file system change
        |
        v
 [kernel] ReadDirectoryChangesExW completes into the I/O completion port
        |
 watcher thread: GetQueuedCompletionStatus
        |  re-arm first (second 64 KB buffer), then decode the filled buffer
        |  FILE_ACTION_ADDED / RENAMED_NEW_NAME / MODIFIED -> Candidate
        |  (with the file's size, last-write time and attributes)
        |  overflow (0 bytes, ERROR_NOTIFY_ENUM_DIR)        -> Overflow
        |  watch ended (folder deleted, drive removed)       -> FolderFailed
        v
 EventQueue::Push  (append packed record under lock_; SetEvent(ready) if it was empty)
        |
 worker thread: WaitForMultipleObjects -> DrainEvents (swap buffers, decode)
        |  name filters (partial downloads such as .crdownload, shortcuts,
        |  exclusions, recently moved by Tidy, paused), directories dropped
        |  -> PendingSet::Touch (due = now + quiet period; a new event for the
        |  same path pushes it out); size and time from the event are the first
        |  stability snapshot (queried only for classic records)
        |  Overflow / folder back -> Rescan(files changed since the watch was armed)
        v
 waitable timer fires at the earliest due time -> ProcessDue
        |  pacing: at most 10 ms of worker CPU per 100 ms window; the rest of a
        |  large batch waits for the next window
        |
 stability: not a directory, reparse point, hidden or system file; size and time
        |  unchanged since the last event; no .part/.crdownload sibling; exclusive
        |  open (share mode 0) succeeds
        |  in use -> back into PendingSet with backoff 1.5 s .. 60 s (7 attempts)
        v
 rules: first enabled rule whose conditions all match (extension, name, regex,
        |  size, age, Zone.Identifier domain) -> expand destination template
        |  no match -> count the extension for suggestions
        |  "ask before moving" -> approvals list, UI asks
        v
 mover: MoveFileExW (same volume, rename) or MoveFileWithProgressW (copy, verify
        |  size, delete source); never MOVEFILE_REPLACE_EXISTING; conflict -> "a (1).pdf"
        v
 history.jsonl append (one FlushFileBuffers per batch, both at normal I/O
 priority), recently-moved set (loop guard), log line, EngineObserver -> UI refresh
        |
 end of the batch: SHChangeNotify(SHCNE_RENAMEITEM) per move, or SHCNE_UPDATEDIR
 per folder for more than 16 moves, so Explorer's views update at once
```

Commands from the UI enter the same loop through `commands_`, so a settings change, an
undo or an "organize now" plan never runs concurrently with a move.

Timers: the worker owns one waitable timer. `ArmTimer` programs it for the earliest of
the next debounce deadline (no earlier than the next pacing window), the next in-use
retry, the next unavailable-folder retry (60 s, FR-W6), the end of a timed pause and
the next scheduled cleanup. When none of these exists, the timer is not armed at all.

## Locking order

Locks are SRW locks. Only one pair is ever nested, and always in this order:

1. `Logger::ioLock_` (file handle, size, rotation; taken by `Flush`, `Open`, `Close`)
2. `Logger::queueLock_` (pending lines, drop counters; taken by `Write`, `Flush`)

Every other lock is a leaf: code holding it calls nothing that takes another lock, does
no I/O and does not log.

| Lock | Guards | Taken by |
|---|---|---|
| `EventQueue::lock_` | pending record buffer, overflow ids, drop counter | watcher (`Push`), worker (`TakeAll`) |
| `Engine::commandLock_` | queued commands | any thread (`Post`), worker (`RunCommands`) |
| `Engine::statusLock_` | folder status, rules snapshot, rule problems, approvals, stats, pause state, suggestion | worker (writes), UI (queries) |
| `History::lock_` | in-memory history and the file handle | worker (append, sync, undo), UI (`RecentHistory`) |

`ShellNotifier`, `PendingSet` and the pacing counters belong to the worker alone and
need no lock.

`Logger::Write` takes only `queueLock_` and never does I/O while holding it, so logging
cannot block on the disk; the worker writes the queued lines. No lock is held while
calling into the window manager, the shell or the observer.

## Startup and shutdown

```
wWinMain
  ParseCommandLine
  SingleInstance::Acquire --- Second --> wait "ready" (<= 5 s), FindWindowW,
        |                                PostMessageW(kMsgShowRequest), exit 0 (or 2)
        First
  OpenLog: DataDirectory -> EnsureDirectory -> Logger::Open(tidy.log)
  KnownFolders::FromSystem, LoadConfig (recover / migrate / first-run defaults)
  Engine::Start: events, waitable timer, Watcher::Start (port + watcher thread),
                 worker thread -> opens folders, logs "watching N folder(s)"
  TrayApp::Create: window class, hidden window, UIPI filters, tray icon, hotkey,
                   wizard if setup is not complete
  SingleInstance::SignalReady
  log "ready: startup_us=... working_set_kb=... private_kb=..."
  TrayApp::Run (message loop)
  ...
  Exit menu / WM_CLOSE -> DestroyWindow -> WM_DESTROY: close windows, remove icon,
                          PostQuitMessage
  log "exiting", Engine::Stop: set stop (cancels an in-flight cross-volume copy),
                 join worker, Watcher::Stop (CancelIoEx, wait for every completion),
                 sync history, flush log
```

`WM_ENDSESSION` (sign-out or shutdown) stops the engine with a 2 s limit and flushes the
log before returning, because the process can be terminated any time after that.

## Kernel objects and handles

| Object | Count | Owner | Lifetime |
|---|---|---|---|
| Mutex `Local\Tidy.Instance.{...}` | 1 | `SingleInstance` | process |
| Event `Local\Tidy.Ready.{...}` (manual reset) | 1 | `SingleInstance` | process |
| Event: log pending (auto reset) | 1 | `Logger` | process |
| Events: stop (manual), commands (auto), watching (manual) | 3 | `Engine` | `Start` to `Stop` |
| Event: queue ready (auto reset) | 1 | `EventQueue` | engine |
| Waitable timer | 1 | `Engine` | `Start` to `Stop` |
| I/O completion port | 1 | `Watcher` | `Start` to `Stop` |
| Threads: worker, watcher | 2 | `Engine`, `Watcher` | `Start` to `Stop` |
| Directory handle (`FILE_FLAG_OVERLAPPED`) | 1 per available watched folder | `Watcher` | until removed or failed |
| File: `tidy.log` | 1 | `Logger` | process (briefly reopened on rotation) |
| File: `history.jsonl` (append) | 1 | `History` | from the first move |

Files being checked or moved are opened and closed within one step. The count does not
grow with activity, which matches the SPEC.md section 8 handle budget; the benchmarks
record the total handle count at the start and end of each idle window.

## Memory

Steady-state allocations are bounded and reused: the watcher's two 64 KB buffers per
folder, the event queue's two record buffers (capped at 4 MB of UTF-16, after which a
folder gets one overflow marker), the pending set (one entry per file in its quiet
period), the log queue (capped at 512 KB), the in-memory history (`historyLimit`
entries) and the shell notifier's queue (16 moves and 32 folders per batch). Windows are created when opened and destroyed when closed; after the last one
closes, `SetProcessWorkingSetSize(-1, -1)` trims the working set (FR-U3, D-049).

## Data locations

| Mode | Folder |
|---|---|
| default | `%APPDATA%\Tidy` (from `SHGetKnownFolderPath(FOLDERID_RoamingAppData)`) |
| `--portable` | the folder that contains `tidy.exe` |
| `--config <path>` | `config.json` at that path; other files stay in the data folder |

Files: `config.json` (atomic save: `.tmp`, `FlushFileBuffers`, `MoveFileExW` with
`MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH`), `history.jsonl`, `stats.json`,
`tidy.log`, `tidy.log.1`. These are Tidy's own files and the only ones it ever replaces.
