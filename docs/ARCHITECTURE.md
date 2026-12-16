# Architecture

This document describes what exists now and marks what later milestones add.
SPEC.md section 3 is the target design.

## Components

```
tidy.exe
 |-- src/main.cpp           wWinMain: single-instance check, log, engine, tray app
 |-- src/ui/                (links user32, shell32, comctl32)
 |    |-- single_instance   named mutex + ready event, relaunch signal
 |    |-- tray_app          hidden top-level window, message loop, menu
 |    |-- tray_icon         Shell_NotifyIconW wrapper (GUID identity, fallback)
 |    |-- strings           STRINGTABLE access (LoadStringW)
 |    `-- resources.rc      manifest, icon, strings, version info
 `-- tidy_core.lib          (no UI code; links kernel32, shell32, ole32 only)
      |-- engine            worker thread and its wait loop
      |-- log               queued, rotating text log
      |-- paths             exe folder, data folder (SHGetKnownFolderPath)
      |-- cli               command-line options
      `-- text              number formatting, UTF-8, ordinal comparison
```

Planned for later milestones (SPEC.md section 3): `watcher` and `event_queue` (M1);
`stability`, `rules`, `defaults` and `mover` (M2); `config` and `history` (M3);
`cleanup` and `source_info` (M5).

### Interface between UI and core

The UI only uses:
- `tidy::Engine`: `Start()`, `Stop(timeoutMs)`. M1 to M3 add pause/resume, config reload and
  history queries here, behind the same small class.
- `tidy::AppLog()` and the `LogInfo/LogWarn/...` helpers.
- `tidy::ParseCommandLine`, `tidy::DataDirectory`, `tidy::EnsureDirectory`, `tidy::JoinPath`.

`build.ps1` enforces the "no UI in core" rule: `tidy_tests.exe` links only `tidy_core`,
and the build fails if it imports `USER32.dll` (DECISIONS.md D-010).

## Threads

| Thread | Created by | Blocks in | Does |
|---|---|---|---|
| UI (main) | the OS | `GetMessageW` | tray icon, menu, relaunch requests, session end |
| Worker | `Engine::Start` (`_beginthreadex`) | `WaitForMultipleObjects({stop, logPending})` | writes the log (M0); debounce, stability, rules, moves (M2) |
| Watcher (M1) | engine | `GetQueuedCompletionStatus` | re-arms `ReadDirectoryChangesW`, enqueues paths |

No thread ever polls or sleeps in a loop: each one blocks in a kernel wait until there
is work. The worker runs in `THREAD_MODE_BACKGROUND_BEGIN` (lowered resource
priorities: very low I/O priority, low memory priority) and names itself `tidy-worker`
for Process Explorer.

Windows adds short-lived thread-pool threads of its own (the parallel DLL loader at
startup). They are not Tidy's and exit on their own; in the M0 CI measurement, 5 threads
at startup became 2 within the 60 s idle window. `tools/measure_idle.ps1` lists every
thread with its name and CPU cycles.

## Startup and shutdown

```
wWinMain
  ParseCommandLine
  SingleInstance::Acquire --- Second --> wait "ready" (<= 5 s), FindWindowW,
        |                                PostMessageW(kMsgShowRequest), exit 0 (or 2)
        First
  OpenLog: DataDirectory -> EnsureDirectory -> Logger::Open(tidy.log)
  Engine::Start            (worker thread)
  TrayApp::Create          (window class, hidden window, UIPI filters, tray icon)
  SingleInstance::SignalReady
  log "ready: startup_us=... working_set_kb=... private_kb=..."
  TrayApp::Run             (message loop)
  ...
  Exit menu / WM_CLOSE -> DestroyWindow -> WM_DESTROY: remove icon, PostQuitMessage
  log "exiting", Engine::Stop (join worker, flush), Logger::Close
```

`WM_ENDSESSION` (sign-out or shutdown) stops the engine with a 2 s limit and flushes the
log before returning, because the process can be terminated any time after that.

## Data flow (current)

```
any thread --Write()--> [queue_ under queueLock_] --SetEvent(pending)--> worker
worker: WaitForMultipleObjects -> Flush(): swap buffers -> WriteFile(tidy.log)
```

Target data flow from M1 (SPEC.md section 3): `ReadDirectoryChangesW` completion → decode
→ coalescing queue → waitable-timer debounce → stability check → rules → move → history.

## Locking order

Acquire locks only in this order, never the reverse:

1. `Logger::ioLock_` (file handle, size, rotation; taken by `Flush`, `Open`, `Close`)
2. `Logger::queueLock_` (pending lines, drop counters; taken by `Write`, `Flush`, `DroppedLines`)

`Write()` takes only `queueLock_` and never does I/O while holding it, so logging cannot
block on the disk. No lock is held while calling into the window manager or the shell.
Later milestones extend this list (event queue, config snapshot, history).

## Kernel objects and handles (M0)

| Object | Count | Owner | Lifetime |
|---|---|---|---|
| Mutex `Local\Tidy.Instance.{...}` | 1 | `SingleInstance` | process |
| Event `Local\Tidy.Ready.{...}` (manual reset) | 1 | `SingleInstance` | process |
| Event: log pending (auto reset) | 1 | `Logger` | process |
| Event: engine stop (manual reset) | 1 | `Engine` | `Start` to `Stop` |
| Thread: worker | 1 | `Engine` | `Start` to `Stop` |
| File: `tidy.log` | 1 | `Logger` | `Open` to `Close` (briefly reopened on rotation) |

The count does not grow with activity. M1 adds one directory handle per watched folder
and one I/O completion port, matching the SPEC.md section 8 handle budget.

## Data locations

| Mode | Folder |
|---|---|
| default | `%APPDATA%\Tidy` (from `SHGetKnownFolderPath(FOLDERID_RoamingAppData)`) |
| `--portable` | the folder that contains `tidy.exe` |

M0 writes only `tidy.log` and `tidy.log.1` (1 MB each at most). `config.json`,
`history.jsonl` and `stats.json` arrive in M3.
