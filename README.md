# Tidy

A very small, real-time file organizer for Windows 10 and 11. Tidy sits in the
notification area, watches folders such as Downloads with native file-change
notifications, waits until each new file is complete, and moves it to a folder chosen by
your rules. Every move can be undone.

It is written in C++20 against the Win32 API: one static `tidy.exe` of about 700 KB, no
installer, no runtime, no administrator rights. [SPEC.md](SPEC.md) is the full
specification; [docs/BENCHMARKS.md](docs/BENCHMARKS.md) has the measurements.

## What it does

- **Watches** Downloads (and any other folders you add, optionally with subfolders) with
  `ReadDirectoryChangesExW` on an I/O completion port. It uses no CPU while nothing happens.
- **Waits until a file is finished.** A file is moved only after 1.5 s without changes
  and only if it can be opened exclusively. Browser downloads (`.crdownload`, `.part`,
  `.partial`, `.download`) are left alone until the browser renames them.
- **Moves by rules.** Conditions are extensions, name patterns, a regular expression,
  size, age and the website a file was downloaded from (its `Zone.Identifier` stream).
  Destinations are templates such as `{Pictures}\Screenshots\{yyyy}-{MM}`. Out of the
  box, nine rules sort images, screenshots, documents, installers, archives, disk images,
  videos, audio and e-books into your own (also OneDrive-redirected) folders.
- **Never overwrites and never deletes.** A name conflict gives `report (1).pdf`. Moves
  across drives copy, check the size, then remove the original. Optional duplicate
  detection compares contents byte by byte.
- **Undo.** Every move is logged in `history.jsonl`. Undo one move, the last move, or
  everything from the last N minutes.
- **Preview first.** "Organize existing files" shows what would move before anything
  moves. "Ask before moving" collects matches until you approve them.
- **Optional cleanup** of old files to the Recycle Bin, once a day while you are away
  from the PC. It is off by default and runs only after you have seen its preview.
- **Suggestions.** After 5 files of an extension without a rule, Tidy offers to create one.
- **Stays out of the way.** File work runs at background priority and is paced to 10 ms
  of CPU per 100 ms during large bursts. Explorer is told about every move, so the
  desktop and open folder windows update without pressing F5.
- **Hide the tray icon** completely. Start `tidy.exe` again, or press Ctrl+Alt+T, to open
  the popup, which has a button to show the icon again.

## Build

Requirements: Windows 10 (version 1709 or later) or Windows 11, x64, and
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

Every push is built and tested on GitHub Actions (`.github/workflows/windows.yml`): Release
and Debug on Windows Server 2022 (build 20348), and the same Release binaries on Windows
Server 2025 (build 26100, the Windows 11 24H2 kernel). Each run uploads `tidy.exe` as an
artifact. Commits with `[bench]` in the message also run the benchmarks.

## Run

Double-click `tidy.exe`. On first start a three-page wizard asks which folders to watch,
shows where files will go, and offers to start Tidy with Windows. Nothing moves before
the wizard is finished.

Click the tray icon for the popup (status, recent moves with undo, pause). Right-click it
for the menu: Open, Pause, Organize existing files, Settings, Hide tray icon, Exit. The
settings window has four tabs: Folders, Rules, Activity and General.

| Option | Effect |
|---|---|
| `--portable` | keep all data next to `tidy.exe` instead of `%APPDATA%\Tidy` |
| `--config <path>` | use this `config.json` |
| `--verbose` | debug-level logging |
| `--headless` | run without a tray icon or windows (tests, benchmarks) |
| `--no-throttle` | disable EcoQoS and background mode (benchmark 5 only) |

Starting `tidy.exe` while it is already running tells the running copy to show its popup,
then exits.

Exit codes: `0` normal exit, or the running instance was signaled; `2` a running instance
did not respond within 5 seconds; `3` startup failed.

### Data

All files live in `%APPDATA%\Tidy` (or next to `tidy.exe` with `--portable`):

| File | Contents |
|---|---|
| `config.json` | settings and rules; human-editable, reloaded when saved from the settings window. An unreadable file is renamed to `config.json.corrupt-<time>` and defaults are used. |
| `history.jsonl` | one line per move, for undo (last 1,000 kept) |
| `stats.json` | counters for suggestions |
| `tidy.log`, `tidy.log.1` | log, 1 MB each at most |

## Tests and benchmarks

- `build\<config>\bin\tidy_tests.exe [name-filter]`: unit and engine tests (no UI), with
  real temporary folders for the watcher, mover, history and edge cases.
- `tests\integration\*.ps1`: start the real `tidy.exe` from a temporary folder with
  `--portable` (single instance, headless move with config recovery, UI smoke test with
  memory budgets, Explorer notifications for moves). They skip themselves (ctest reports "skipped") when a Tidy is already
  running in your session.
- `tools\`: benchmark scripts for SPEC.md section 10 (`measure_idle.ps1`,
  `bench_burst.ps1`, `bench_watchers.ps1`, `bench_foreground.ps1`, `tidy_bench_move.exe`)
  and the Python baselines they compare against. [docs/BENCHMARKS.md](docs/BENCHMARKS.md)
  explains how to run them on your PC.
- [docs/DEMO.md](docs/DEMO.md): a 10-minute demonstration script.

## Documentation

| Document | Contents |
|---|---|
| [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) | components, threads, data flow, locking order, handles |
| [docs/WIN32_CALLS.md](docs/WIN32_CALLS.md) | every Windows API call: what, why, which OS concept |
| [docs/OS_CONCEPTS.md](docs/OS_CONCEPTS.md) | the operating-system concepts behind Tidy, for the lab report |
| [docs/DECISIONS.md](docs/DECISIONS.md) | decision log |
| [docs/BENCHMARKS.md](docs/BENCHMARKS.md) | measured results against SPEC.md section 8 |

## Repository layout

```
src/core/    tidy_core static library: watcher, event queue, stability, rules, defaults,
             mover, history, cleanup, source_info, config, engine (no UI code)
src/ui/      tray app, popup, settings, wizard, dialogs, strings, resources, manifest
src/main.cpp entry point
tests/       unit tests and PowerShell integration tests
tools/       benchmark scripts, Python baselines, console harness, icon generator
docs/        architecture, Win32 calls, OS concepts, decisions, benchmarks, demo
```

## License

MIT, see [LICENSE](LICENSE).
