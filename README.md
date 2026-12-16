# Tidy

A very small, real-time file organizer for Windows 10 and 11. Tidy sits in the
notification area, watches folders such as Downloads with native file-change
notifications, waits until each new file is complete, and moves it to a folder chosen by
your rules. Every move can be undone.

It is written in C++20 against the Win32 API: one static `tidy.exe`, no installer, no
runtime, no administrator rights. [SPEC.md](SPEC.md) is the full specification.

> **Status: milestone M0 (setup).** The tray app, single-instance handling, logging and
> the build/test pipeline work. Watching and moving files arrive in M1 and M2.
> [docs/BENCHMARKS.md](docs/BENCHMARKS.md) has the current measurements.

## Build

Requirements: Windows 10 or 11 x64, and
[Visual Studio 2022 Build Tools](https://visualstudio.microsoft.com/downloads/#build-tools-for-visual-studio-2022)
with the **Desktop development with C++** workload. It includes MSVC, the Windows SDK,
CMake and Ninja.

From any PowerShell window in the repository folder:

```powershell
.\build.ps1
```

This builds the Release configuration and runs all tests. The executable is
`build\release\bin\tidy.exe`. Options: `-Config Debug`, `-NoTest`, `-Clean`. If scripts are
blocked on your PC, use `powershell -ExecutionPolicy Bypass -File .\build.ps1`.

`build.ps1` finds Visual Studio with `vswhere`, enters the x64 developer environment,
configures CMake with Ninja and builds. It then checks the executable (size limit,
static C runtime, core library free of UI code) and runs `ctest`.

Every push is also built and tested on GitHub Actions (`.github/workflows/windows.yml`).
Each run uploads `tidy.exe` as an artifact.

## Run

Double-click `tidy.exe`, or start it from a terminal:

| Option | Effect |
|---|---|
| `--portable` | keep data (log, and later config and history) next to `tidy.exe` instead of `%APPDATA%\Tidy` |
| `--verbose` | debug-level logging |
| `--headless` | run without a tray icon |

Starting `tidy.exe` while it is already running tells the running copy to show itself,
then exits. To quit, right-click the tray icon and choose **Exit**.

The log is `%APPDATA%\Tidy\tidy.log` (1 MB, plus one older file `tidy.log.1`).

Exit codes: `0` normal exit, or the running instance was signaled; `2` a running instance
did not respond within 5 seconds; `3` startup failed.

## Tests

- `build\<config>\bin\tidy_tests.exe [name-filter]`: unit tests (no UI).
- `tests\integration\*.ps1`: integration tests that start the real `tidy.exe` from a
  temporary folder with `--portable`. They skip themselves (ctest reports "skipped") when
  a Tidy is already running in your session.
- `tools\measure_idle.ps1 -Exe build\release\bin\tidy.exe -Seconds 600`: idle CPU,
  memory, handles and threads (SPEC.md section 10, benchmark 1).

## Repository layout

```
src/core/    tidy_core static library: engine, log, paths, ... (no UI code)
src/ui/      tray window, tray icon, single instance, resources and manifest
src/main.cpp entry point
tests/       unit tests and PowerShell integration tests
tools/       measurement scripts, test helpers, icon generator (development only)
docs/        ARCHITECTURE, WIN32_CALLS, OS_CONCEPTS, DECISIONS, BENCHMARKS
```

## License

MIT, see [LICENSE](LICENSE).
