# Benchmarks

Measured results, newest first within each section. Every number names its machine,
build and method. **CI** numbers come from a GitHub-hosted `windows-2022` VM (shared
hardware) and serve as regression checks. The numbers for the lab report (SPEC.md
section 10) must come from a real Windows 10/11 PC; see "How to measure" below.

## Summary against SPEC.md section 8

| Metric | Target | Latest | Where | Status |
|---|---|---|---|---|
| Idle CPU, window hidden | 0.0 % over 10 min | 0.0 ms CPU in 60 s (0.000 %) | CI, M0 | on track (10-min run pending, real PC) |
| Idle private working set | ≤ 8 MB | 968 KB | CI, M0 | on track |
| Memory with settings open | ≤ 25 MB | n/a | | M4 |
| Executable size | ≤ 1 MB (2 MB hard) | 175.0 KB (179,200 bytes) | CI, M0 Release | on track |
| Startup to watching | ≤ 100 ms | 20.6 ms to tray ready (not yet watching) | CI, M0 | on track; watching starts in M1 |
| Event to move (same volume) | quiet period + ≤ 50 ms | n/a | | M2 |
| Burst of 1,000 files | no loss, < 15 % CPU, ≤ 10 MB growth | n/a | | M1/M2 |
| Handles | constant | 123 at start and end of idle window | CI, M0 | constant |
| Threads | UI + watcher + worker | 2 after settling (UI + worker) | CI, M0 | on budget |

## M0 baseline (CI)

Run: GitHub Actions run `49897952838`, commit `a7dca55`, job "Release", 2026-12-16.
MSVC 19.44.35230 (VS 2022 17.14), Release (`/O2 /GL /LTCG /MT`).
Method: `tools/measure_idle.ps1 -Seconds 60` (5 s settle, then 60 s with no activity).

| Metric | Value |
|---|---|
| Executable size | 179,200 bytes (175.0 KB) |
| Startup to ready (process creation to tray icon up) | 20.6 ms |
| CPU time used in 60 s idle window | 0.0 ms (0.000 % of one core) |
| Private working set | 968 KB |
| Working set (including shared DLL pages) | 6,976 KB |
| Private bytes (commit) | 1,352 KB |
| Handles, start / end of window | 123 / 123 |
| Threads, start / end of window | 5 / 2 |

Startup time from the integration test runs: 18.3 ms and 20.6 ms (Release), 21.6 ms (Debug).

Notes:
- **Threads 5 then 2.** At startup Windows' parallel DLL loader runs a few thread-pool
  threads of its own; they exit after they have been idle for a while. After the window,
  only Tidy's UI thread and `tidy-worker` remain.
- **Handles (123).** Most of them belong to system DLLs (user32, shell32, combase): window
  station, desktop, registry keys, ALPC ports. Tidy's own objects are listed in
  docs/ARCHITECTURE.md. What matters for the budget is that the count stays constant.
- **Imports** (`dumpbin /imports`): KERNEL32 100 functions, USER32 25, SHELL32 3,
  COMCTL32 1, ole32 1. No CRT DLL (`/MT`). `tidy_tests.exe` (core only) imports KERNEL32,
  SHELL32 and ole32, and no USER32.
- The Debug build (`/MTd`, no optimization) is 1,848,832 bytes. It is not size-gated.

## How to measure on a real PC

1. Build: `.\build.ps1` (Release).
2. Close any running Tidy, then run
   `.\tools\measure_idle.ps1 -Exe build\release\bin\tidy.exe -Seconds 600` for the
   10-minute idle figure. Leave the PC idle during the run.
3. Paste the printed table into a new section here with the machine (CPU, RAM, disk,
   Windows build) and the commit hash.

Planned benchmark sections (SPEC.md section 10): event-to-move latency p50/p95/p99 for
1,000 files (M2); Tidy vs Python `watchdog` vs 1 s polling (M1/M6); same-volume vs
cross-volume move time by file size (M2/M6); EcoQoS and background-priority effect on a
foreground compile (M6).
