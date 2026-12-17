# Benchmarks

Measured results, newest first within each section. Every number names its machine,
build and method. **CI** numbers come from a GitHub-hosted `windows-2022` VM (shared
hardware) and serve as regression checks. The numbers for the lab report (SPEC.md
section 10) must come from a real Windows 10/11 PC; see "How to measure" below.

## Summary against SPEC.md section 8

| Metric | Target | Latest | Where | Status |
|---|---|---|---|---|
| Idle CPU, window hidden | 0.0 % over 10 min | 0 cycles on Tidy's threads in 60 s | CI, M0 | on track (10-min run on a real PC pending) |
| Idle private working set | ≤ 8 MB | 968 KB | CI, M0 | on track |
| Memory with settings open | ≤ 25 MB | n/a | | M4 |
| Executable size | ≤ 1 MB (2 MB hard) | 175.0 KB (179,200 bytes) | CI, M0 Release | on track |
| Startup to watching | ≤ 100 ms | 14.7 to 21.9 ms to tray ready (not yet watching) | CI, M0 | on track; watching starts in M1 |
| Event to move (same volume) | quiet period + ≤ 50 ms | n/a | | M2 |
| Burst of 1,000 files | no loss, < 15 % CPU, ≤ 10 MB growth | n/a | | M1/M2 |
| Handles | constant | 123 at start and end of idle window | CI, M0 | constant |
| Threads | UI + watcher + worker | 2 after settling (UI + worker) | CI, M0 | on budget |

## M5 extras (CI)

Run `49920943051`, commit `5095701`, Release, 2026-12-16.

| Check | Result |
|---|---|
| Cleanup of 4 old files, one held open, one changed after the preview | 2 sent to the Recycle Bin, 2 skipped, 0 deleted permanently |
| Zone.Identifier rule (`github.com`) and `{domain}` token | downloaded file moved to `out\github.com\`, file without a stream left alone |
| Edge cases (SPEC.md 9): Unicode, `CON.txt`, `aux.txt`, watched folder deeper than 300 characters, files vanishing before their quiet period, symbolic link, renamed watched folder, `C:\Windows` as watched folder | all pass |
| Unit + engine tests | 152 run, 0 failed |
| `tidy.exe` size | 724,992 bytes (708.0 KB) |

## M4 UI (CI)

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

## M3 data (CI)

Run `49913094088`, commit `2c89481`, Release, 2026-12-16.

| Check | Result |
|---|---|
| Real `tidy.exe --headless`: browser-style download (`.crdownload`, then rename) | moved after completion; `event_to_move_ms=307` with a 300 ms quiet period (7 ms overhead; target ≤ 50 ms); the move itself 3.0 ms |
| Startup to watching (process creation to folders armed) | 11.1 ms |
| Corrupt `config.json` | set aside as `config.json.corrupt-20261216-214917`, defaults used, fresh file written |
| Unit + engine tests | 135 run, 0 failed (config, history, undo, organize, Zone.Identifier) |
| `tidy.exe` size | 519,680 bytes (507.5 KB) |
| `tidy.exe` idle 60 s | private working set 1,200 KB, handles 139 / 139, 3 threads |

## M2 engine (CI)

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

## M1 watcher (CI)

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

## M0 baseline (CI)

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

1. Build: `.\build.ps1` (Release).
2. Close any running Tidy, then run
   `.\tools\measure_idle.ps1 -Exe build\release\bin\tidy.exe -Seconds 600` for the
   10-minute idle figure. Leave the PC idle during the run.
3. Paste the printed tables into a new section here with the machine (CPU, RAM, disk,
   Windows build) and the commit hash.

Planned benchmark sections (SPEC.md section 10): event-to-move latency p50/p95/p99 for
1,000 files (M2); Tidy vs Python `watchdog` vs 1 s polling (M1/M6); same-volume vs
cross-volume move time by file size (M2/M6); EcoQoS and background-priority effect on a
foreground compile (M6).
