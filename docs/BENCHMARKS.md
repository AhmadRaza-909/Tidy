# Benchmarks

Measured results for SPEC.md sections 8 and 10. Unless a row says otherwise, every number
comes from **CI run [50144479774](https://github.com/AhmadRaza-909/Tidy/actions/runs/50144479774)**
(commit `1c3400c`, Release build). That run used a GitHub-hosted `windows-2022` VM: AMD EPYC
9V74 with 2 cores / 4 logical processors, 16 GB RAM, Windows Server 2022 (build 20348),
Microsoft Defender real-time protection off, Python 3.13.17, watchdog 7.1.1.

These are shared VMs, and the processor changes between runs (D-060). Treat the numbers as
reproducible orders of magnitude, not as a desktop PC's figures. "How to measure on a real
PC" at the end explains how to get those.

## Summary against SPEC.md section 8

| Metric | Target | Measured | Status |
|---|---|---|---|
| Idle CPU, window hidden, 10 min | 0.0 % | 1.88 million cycles in 600 s for the whole process (0.73 ms of CPU, 0.00012 % of one core); **0 cycles** on `tidy-worker`, `tidy-watcher` and the UI thread | met |
| Idle CPU, settings window open, 10 min | (not specified) | 5.5 million cycles (2.1 ms, 0.00036 %); worker and watcher 0 cycles | |
| Idle private working set, window closed | ≤ 8 MB | 1,184 KB | met |
| Memory with settings window open | ≤ 25 MB | 1,636 KB; 432 KB after closing it | met |
| Executable size | ≤ 1 MB (2 MB hard limit) | 735,744 bytes (718.5 KB) | met |
| Startup to watching | ≤ 100 ms | 24.0 ms to tray ready (process creation to `ready:`); watching starts before that | met |
| Event to move, same volume, small file | quiet period + ≤ 50 ms | +13 ms at p50, +141 ms at p99 (1,000 files one every 20 ms; the previous run: +5 / +20 ms) | met at p50; p99 varies with the VM's disk (see 2) |
| Burst of 1,000 files | all processed, no event loss, CPU < 15 % of one core, peak memory growth ≤ 10 MB | 1,000 / 1,000 moved, 0 events dropped, 0 overflows; **12.5 %** of one core while Tidy had work; +1,508 KB private bytes | met |
| Handles | constant | 152 at start and end of the 10-minute idle run | met |
| Threads | UI + watcher + worker | 3 of Tidy's own (`tidy-worker`, `tidy-watcher`, UI); Windows thread-pool threads come and go (4 to 6 in total) | met |

## 1. Idle CPU and memory over 10 minutes

`tools/measure_idle.ps1 -Seconds 600`, after a 5 s settle, no file activity. CPU from the
cycle counters (OS_CONCEPTS.md section 17); the tick-sampled figure Task Manager uses
reads 0.0 ms in both runs.

![Private working set](charts/memory.svg)

| Metric | Window hidden | Settings window open |
|---|---|---|
| CPU cycles, whole process, 600 s | 1,883,518 (0.727 ms) | 5,521,386 (2.133 ms) |
| Cycles on `tidy-worker` / `tidy-watcher` | 0 / 0 | 0 / 0 |
| Cycles on the UI thread | 0 | 418,392 (the open property sheet) |
| Private working set | 1,184 KB | 1,636 KB (432 KB after closing) |
| Private bytes (commit) | 1,620 KB | 2,280 KB |
| Handles start / end | 152 / 152 | 203 / 202 |
| Threads start / end | 6 / 4 | 6 / 5 |
| Startup to ready | 24.0 ms | 24.9 ms |

The remaining cycles belong to Windows thread-pool threads (their start address is in
`ntdll.dll`), which the loader and the shell create and which exit on their own.

## 2. Event-to-move latency and the 1,000-file burst

`tools/bench_burst.ps1` runs the real `tidy.exe --portable --headless` with a rule that
moves `*.txt` to another folder on the same volume, quiet period 1.5 s.

![Burst CPU](charts/burst-cpu.svg)

| | Burst, default | Burst, `--no-throttle` | One file every 20 ms, default |
|---|---|---|---|
| Moved / left in source | 1,000 / 0 | 1,000 / 0 | 1,000 / 0 |
| First file created to last file moved | 4,799 ms | 2,147 ms | 32,968 ms |
| event_to_move p50 / p95 / p99 | 2,661 / 4,382 / 4,575 ms | 1,557 / 1,580 / 1,585 ms | 1,513 / 1,564 / 1,641 ms |
| Beyond the quiet period, p50 / p99 | 1,161 / 3,075 ms (queueing) | 57 / 85 ms | **13 / 141 ms** |
| Tidy CPU, cycle counters | 414 ms | 367 ms | 1,551 ms |
| Tidy CPU, tick-sampled | 109 ms | 344 ms | 359 ms |
| CPU while Tidy had work | **12.5 %** of one core | 56.7 % | 4.9 % |
| Private bytes growth (peak) | 1,508 KB | 1,464 KB | 1,112 KB |
| Pacing waits | 29 | 0 | 0 |
| Overflows / dropped events | 0 / 0 | 0 / 0 | 0 / 0 |

How to read it:
- **The 50 ms budget applies to a single file.** Files that arrive one at a time are moved
  13 ms after their quiet period at the median. In a burst, files wait in line, and with
  pacing (D-069) the line moves at 10 ms of CPU per 100 ms. The burst latency is therefore
  a queueing figure. SPEC.md sets no target for it; it sets the CPU target, which pacing
  meets.
- **p99 of +141 ms** in the one-at-a-time run comes from the history flush
  (`FlushFileBuffers` once per batch). On this VM it took 10.4 ms per flush, 10.4 s for
  1,000 files, and a file arriving during a slow flush waits for it. The run before
  ([50142477063](https://github.com/AhmadRaza-909/Tidy/actions/runs/50142477063), AMD EPYC
  9V45) measured +5 / +20 ms with the same code apart from the pacing budget.
- **Where the time goes** (engine `session:` line, default burst, wall ms for 1,000 files):
  move 432, flush 379, stability 39, shell notifications 38 (77 calls), record 36
  (history 21, log 3, UI 11), drain 4, match 4, snapshot 0.

### The file-system floor on the same VM

`tidy_bench_move --floor` makes the cheapest version of the calls Tidy must make for each
small file, in a tight loop (benchmark step 2d):

| Call, per file (1,000 files) | Time |
|---|---|
| `GetFileAttributesExW` | 17.4 µs |
| Exclusive `CreateFileW` + `GetFileInformationByHandle` + `CloseHandle` | 17.5 µs |
| `MoveFileExW`, same volume | 711.9 µs |
| Total | 746.8 µs wall, 482,264 cycles (0.19 ms of CPU) |

So these calls alone cost about 186 ms of CPU per 1,000 files on this VM. Tidy's burst used
414 ms including the watcher thread, the history, the log and the shell notifications.

### M6 optimization log

Each change was measured with the stage timings from D-071, in the same job as its A/B
counterpart.

| Change | Measured before | After | Run |
|---|---|---|---|
| Snapshot from `ReadDirectoryChangesExW` records (D-065) | snapshot stage 296 to 309 ms per 1,000 files | 0 ms, 0 changed rechecks | 49935658496 → 50135266234 |
| Per-handle I/O priority hint on Tidy's files | history `WriteFile` 1,453 ms per 1,000 lines | 1,397 ms (no effect, reverted) | 50135266234 |
| Bookkeeping writes outside background mode (D-066) | history `WriteFile` 1,397 to 4,977 ms | 8 to 11 ms | 50137880850 |
| One `SHCNE_RENAMEITEM` per move instead of DELETE + CREATE (D-068) | 1,224 µs per move | 562 µs (final run: 793 → 394 µs) | 50140493003 |
| Pacing by worker CPU cycles (D-069) | 30 to 83 % of one core while working | 11 to 12.5 % | 50140493003, 50144479774 |
| Partial-download sibling check only for empty files (D-063) | 4 failed lookups per file | 0 for files with data | |
| Mover: rename first, no pre-checks (D-067) | volume resolution + folder and name checks per move | one `MoveFileExW` in the common case | |

### Telling Explorer about a move

Step 2e, 500 moves, `SHCNF_PATHW | SHCNF_FLUSHNOWAIT`:

| Notification per move | Time |
|---|---|
| `SHCNE_DELETE` + `SHCNE_CREATE` | 792.8 µs |
| `SHCNE_RENAMEITEM` (used) | 394.4 µs |
| `SHCNE_UPDATEDIR` for the folder (bursts of more than 16 moves) | 359.4 µs |

`tests/integration/shell_notify.ps1` passes on build 20348 and build 26100. A plain
`MoveFileEx` produces 0 shell-level notifications. Tidy's move produces
`SHCNE_RENAMEITEM` from `in\report.pdf` to `out\report.pdf`.

## 3. Tidy vs Python watchdog vs polling every second

`tools/bench_watchers.ps1`: each watcher gets an empty folder. Each one idles for 20 s, then
sees 200 files created 50 ms apart. Latency runs from the file's creation time to the
watcher's notification.

![Detection latency](charts/watchers.svg)

![Idle cost](charts/watchers-idle.svg)

| Watcher | Files seen | Latency p50 / p95 / p99 | Idle 20 s: CPU cycles | CPU total (tick-sampled) | Peak working set | Private bytes |
|---|---|---|---|---|---|---|
| Tidy (`ReadDirectoryChangesExW` + IOCP) | 200 / 200 | 0.2 / 7.1 / 8.5 ms | **0** | 15.6 ms | 7,636 KB | 1,572 KB |
| Python watchdog, timeout 1 s (default) | 200 / 200 | 517 / 1,002 / 1,016 ms | 4.68 million (1.81 ms) | 62.5 ms | 18,528 KB | 12,904 KB |
| Python watchdog, timeout 0.05 s | 200 / 200 | 62.8 / 63.1 / 65.3 ms | 59.4 million (23.1 ms) | 109.4 ms | 18,420 KB | 12,888 KB |
| Python, list folder every 1 s | 200 / 200 | 516 / 952 / 1,002 ms | 10.3 million (4.0 ms) | 31.2 ms | 13,684 KB | 7,864 KB |

Why watchdog is slow even though it uses the same Windows API: on Windows, watchdog 7.1.1
collects change buffers for its `timeout` (1 s by default) after the first one arrives,
and only then dispatches the batch (D-061). Its latency is spread evenly between 0 and 1 s.
A shorter timeout fixes the latency, but then watchdog wakes 20 times per second while
nothing happens: 59 million cycles in 20 idle seconds, against Tidy's 0. Tidy's own memory
here is the `tidy_watch` console harness; the real `tidy.exe` idles at 1,184 KB.

## 4. Same-volume vs cross-volume move, by file size

`tidy_bench_move %TEMP% %RUNNER_TEMP%` (C: and D:), Tidy's own `MoveFileSafely`, median of 3.

![Move time by size](charts/move-size.svg)

| Size | Same volume (rename) | Other volume (copy + delete) | Throughput |
|---|---|---|---|
| 1 MB | 0.193 ms | 1.1 ms | 880 MB/s |
| 100 MB | 0.235 ms | 400.9 ms | 249 MB/s |
| 1,024 MB | 0.274 ms | 4,099.5 ms | 250 MB/s |

The rename takes the same time for 1 MB and 1 GB because only directory entries change.
The copy grows linearly with size, limited by the VM's disk (OS_CONCEPTS.md section 12).

## 5. Effect on a foreground task

`tools/bench_foreground.ps1 -CompileDir build/fg`. The foreground task is a clean rebuild of
`tidy_core` with cl.exe on all cores, run while Tidy moves 1,000 files of 1 MB to the other
volume. Each scenario ran 5 times, interleaved; the table shows medians.

| Scenario | Rebuild time | Change | Tidy finished after | All 5 rebuilds (ms) |
|---|---|---|---|---|
| Tidy idle | 7,307 ms | | | 7,373, 7,242, 7,276, 7,350, 7,307 |
| Tidy organizing, default (EcoQoS, background mode, pacing) | 7,887 ms | +7.9 % | 17,057 ms | 8,446, 7,746, 7,887, 7,666, 8,201 |
| Tidy organizing, `--no-throttle` | 8,223 ms | +12.5 % | 8,599 ms | 8,030, 10,277, 8,289, 8,223, 7,887 |

With its defaults, Tidy slowed the rebuild by 7.9 % instead of 12.5 %. In exchange, it took
twice as long to finish its own work.

Caveats:
- Earlier runs with only two passes did not show a consistent difference between the two
  modes, so this measurement is noisy.
- The VM has no efficiency cores. EcoQoS therefore cannot move Tidy to slower cores here,
  and the effect comes from background I/O priority and pacing.
- On a Windows 11 PC with a hybrid processor, the difference should be measured again.

## Executable size and imports

`tidy.exe` is 735,744 bytes. In the linker map (`tools/map_summary.py`), code is 484 KB:
`tidy_core` 54 %, the UI 24 %, the static C runtime 19 %, the C++ library 2 %. Data and
resources are 212 KB, of which the dialog templates, icons and strings take 74 KB. Imports
are KERNEL32 (140 functions), USER32 59, SHELL32 10, ADVAPI32 5, ole32 4, COMCTL32 2 and
dwmapi 1. There is no C runtime DLL.

## Earlier milestones

Numbers recorded while each milestone was built, kept for the history of the project.
Later changes supersede them, for example the M0 summary's "on track" entries.

### M5 extras (CI)

Run `49920943051`, commit `5095701`, Release, 2026-12-16.

| Check | Result |
|---|---|
| Cleanup of 4 old files, one held open, one changed after the preview | 2 sent to the Recycle Bin, 2 skipped, 0 deleted permanently |
| Zone.Identifier rule (`github.com`) and `{domain}` token | downloaded file moved to `out\github.com\`, file without a stream left alone |
| Edge cases (SPEC.md 9): Unicode, `CON.txt`, `aux.txt`, watched folder deeper than 300 characters, files vanishing before their quiet period, symbolic link, renamed watched folder, `C:\Windows` as watched folder | all pass |
| Unit + engine tests | 152 run, 0 failed |
| `tidy.exe` size | 724,992 bytes (708.0 KB) |

### M4 UI (CI)

Run `49918964830`, commit `1fdaa38`, Release, 2026-12-16, from `tests/integration/ui_smoke.ps1`
and `tools/measure_idle.ps1 -Seconds 60`.

| Check | Result | Target |
|---|---|---|
| Private working set, idle (no window) | 1,284 KB | ≤ 8 MB |
| Private working set, settings window open | 1,720 KB | ≤ 25 MB |
| Private working set after closing settings (trimmed) | 404 KB | back to baseline |
| First run without config | wizard "Set up Tidy" appears; config waits for setup; exiting with the wizard open ends the process with code 0 | |
| Relaunch while running | running instance shows its popup (1 popup window visible) | FR-U4 |
| Idle 60 s, window hidden | 0 cycles on `tidy-worker` and `tidy-watcher`; 3 threads; handles 152 / 152 | 0.0 % CPU |
| Startup to tray ready | 27.2 ms | ≤ 100 ms |
| `tidy.exe` size | 704,512 bytes (688.0 KB) | ≤ 1 MB |

### M3 data (CI)

Run `49913094088`, commit `2c89481`, Release, 2026-12-16.

| Check | Result |
|---|---|
| Real `tidy.exe --headless`: browser-style download (`.crdownload`, then rename) | moved after completion; `event_to_move_ms=307` with a 300 ms quiet period (7 ms overhead; target ≤ 50 ms); the move itself 3.0 ms |
| Startup to watching (process creation to folders armed) | 11.1 ms |
| Corrupt `config.json` | set aside as `config.json.corrupt-20261216-214917`, defaults used, fresh file written |
| Unit + engine tests | 135 run, 0 failed (config, history, undo, organize, Zone.Identifier) |
| `tidy.exe` size | 519,680 bytes (507.5 KB) |
| `tidy.exe` idle 60 s | private working set 1,200 KB, handles 139 / 139, 3 threads |

### M2 engine (CI)

Run `49909658185`, commit `e8bac41`, Release, 2026-12-16, from `tidy_tests` output.

| Check | Result |
|---|---|
| Rule matching, default rule set | 0.25 µs per file (target: well under 1 ms) |
| 1,000 files created and organized (quiet period 500 ms) | all 1,000 moved, 0 failed; 2,620 ms from first file created to last file moved |
| Cross-volume move, 3 MB (C: temp to D:) | 4.9 ms (Debug 5.4 ms) |
| Browser rename (`.crdownload` to final name), Firefox placeholder + `.part`, file held open, name conflict, destination inside the watched folder | all pass (moved only when complete; nothing overwritten; moved exactly once) |
| `tidy.exe` size | 392,704 bytes (383.5 KB; `std::wregex` for regex rules accounts for most of the growth) |
| `tidy.exe` idle 60 s | 3 threads, handles 138 / 138, private working set 1,028 KB, startup 21.1 ms |

The burst test's process CPU figure (2.4 s) includes the test thread that creates the 1,000
files, so it is not Tidy's own cost. The SPEC.md section 8 burst budget is measured
against the real `tidy.exe` in M6 (`tools/bench_burst.ps1`).

### M1 watcher (CI)

Run `49907416568`, commit `8755984`, Release, 2026-12-16. From `tidy_tests` output and
`tools/measure_idle.ps1 -Seconds 60`.

| Check | Result |
|---|---|
| 1,000 files created in a tight loop, quiet period 500 ms | 1,000 ready, 0 missing, 0 duplicates, 0 events dropped by the queue |
| 1,000 files created while the watcher thread was suspended (forced overflow) | kernel reported the overflow; the rescan found all 1,000 |
| Engine threads idle for 2 s (`QueryThreadCycleTime`) | worker 0 cycles, watcher 0 cycles |
| Deleted watched folder | watch ends with error 5; folder marked unavailable; recovers on retry, and the file created while it was away is found |
| `tidy.exe` idle 60 s | 3 threads after settling (UI, worker, watcher), handles 129 / 129, private working set 992 KB, startup 20.6 ms |
| `tidy.exe` size | 249,344 bytes (243.5 KB) |

### M0 baseline (CI)

Run: GitHub Actions run `49900201047`, commit `08b203e`, job "Release", 2026-12-16.
MSVC 19.44.35230 (VS 2022 17.14), Release (`/O2 /GL /LTCG /MT`).
Method: `tools/measure_idle.ps1 -Seconds 60` (5 s settle, then 60 s with no activity).

| Metric | Value |
|---|---|
| Executable size | 179,200 bytes (175.0 KB) |
| Startup to ready (process creation to tray icon up) | 20.4 ms |
| CPU cycles, whole process, 60 s idle window | 679,142 |
| CPU cycles on Tidy's two threads (UI, `tidy-worker`) | 0 and 0 |
| CPU time, tick-sampled (`TotalProcessorTime`) | 0.0 ms (0.000 % of one core) |
| Private working set | 968 KB |
| Working set (including shared DLL pages) | 7,032 KB at startup (from the `ready:` line) |
| Private bytes (commit) | 1,352 KB |
| Handles, start / end of window | 123 / 123 |
| Threads, start / end of window | 5 / 2 |

Per-thread cycles in the idle window (`QueryThreadCycleTime`):

| Thread | Name | Cycles in window | Present |
|---|---|---|---|
| 7120 | (UI thread, unnamed) | 0 | start and end |
| 5404 | tidy-worker | 0 | start and end |
| 1264, 2852, 7824 | (Windows thread-pool threads) | exited during the window | start only |

**Reading the idle numbers.** Tidy's UI thread and worker did not execute a single
instruction during the 60 seconds: both stayed blocked in `GetMessageW` and
`WaitForMultipleObjects`. The whole-process figure (about 0.7 million cycles, roughly
0.2 ms on a 3 GHz core) therefore belongs to the three thread-pool threads that the
Windows loader created at startup and that exited during the window. The same pattern
shows in three consecutive runs (512,928, 830,570 and 679,142 cycles). The tick-sampled
CPU time used by Task Manager and `typeperf` shows 0.0 ms.

**Startup.** Ready times measured from process creation, across the M0 CI runs: 14.7,
15.2, 17.6, 18.3, 20.4, 20.6, 21.9 ms (Release) and 21.6, 22.7 ms (Debug). This covers
image loading, DLL initialization, CRT startup, creating the log, the worker thread and
the window, and adding the tray icon.

**Second launch (single instance).** The second `tidy.exe` lived 7.1 ms from process
creation to exit, kernel timestamps (Debug: 7.5 ms). In that time it found the mutex,
waited on the ready event, found the window and posted the request. The first instance
logged the request about 100 ms after the second launch started. That delay is the test
harness starting the process, which `Process.Start` adds.

Notes:
- **Handles (123).** Most belong to system DLLs (user32, shell32, combase): window
  station, desktop, registry keys, ALPC ports. Tidy's own objects are listed in
  docs/ARCHITECTURE.md. What matters for the budget is that the count stays constant.
- **Imports** (`dumpbin /imports`): KERNEL32 100 functions, USER32 25, SHELL32 3,
  COMCTL32 1, ole32 1. No CRT DLL (`/MT`). `tidy_tests.exe` (core only) imports KERNEL32,
  SHELL32 and ole32, and no USER32.
- The Debug build (`/MTd`, no optimization) is 1,848,832 bytes. It is not size-gated.
- The CI artifact `tidy-exe` (zipped `tidy.exe`) is 79,586 bytes.

## How to measure on a real PC

1. Build: `.\build.ps1` (Release). Close any running Tidy.
2. Idle, 10 minutes each:
   `.\tools\measure_idle.ps1 -Exe build\release\bin\tidy.exe -Seconds 600`, then the same
   command with `-OpenSettings`. Leave the PC alone during the runs.
3. Burst and latency: `.\tools\bench_burst.ps1 -Exe build\release\bin\tidy.exe`, then again
   with `-IntervalMs 20`, and again with `-TidyArgs --no-throttle`.
4. Watchers: `pip install watchdog`, then
   `.\tools\bench_watchers.ps1 -TidyWatch build\release\bin\tidy_watch.exe`.
5. Move by size: `build\release\bin\tidy_bench_move.exe C:\temp D:\temp` (two volumes).
6. Foreground impact: configure a scratch build folder with `cmake -S . -B build\fg -G Ninja`
   in a developer shell, then run
   `.\tools\bench_foreground.ps1 -Exe build\release\bin\tidy.exe -OtherVolumeDir D:\temp -CompileDir build\fg`.
7. Paste the printed tables into a new section here, with the machine (CPU, RAM, disk,
   Windows build) and the commit. `python tools\make_charts.py` redraws the charts from
   `docs/charts/bench-data.json`.
