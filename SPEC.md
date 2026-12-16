# Tidy: Real-Time File Organizer for Windows
### Requirements Spec and Master Prompt for the AI Coding Agent

Working name: **Tidy** (`tidy.exe`). This file has two parts: the **Master Prompt** (paste it into your agent as the first message) and the **Full Specification** (the agent reads it, so keep this file in the repo root as `SPEC.md`).

---

# PART 1: MASTER PROMPT

~~~
You are a senior Windows systems engineer. Build "Tidy", an extremely lightweight,
highly optimized, real-time file organizer for Windows 10/11, following SPEC.md in this
repository exactly. SPEC.md is the source of truth; read all of it before writing code.

WHAT TIDY IS
A background tray app that watches folders such as Downloads (and optionally Desktop)
using native Windows file-change notifications, waits until each new file is complete and
unlocked, and moves it to the right destination according to rules. Destination folders
are fully customizable, and the app proposes smart defaults so it works well out of the
box. It has an undo log, optional scheduled cleanup, and a small, friendly tray UI that
can be hidden completely.

NON-NEGOTIABLE CONSTRAINTS
1. Pure native C++ (C++20, MSVC, CMake) calling the Win32 API directly. No Python, .NET,
   Qt, Electron, WebView2, or Boost at runtime. A single static exe with no installer
   required (static CRT, /MT).
2. Extreme efficiency: idle CPU 0.0% (fully event-driven; NO polling loops, NO Sleep-based
   loops), idle memory under 8 MB private working set with the window closed, exe under
   1 MB target, startup under 100 ms. Targets are in SPEC.md section 8; treat them as
   test-enforced requirements, not aspirations.
3. The core engine (watcher, stability check, rules, mover, history, config) lives in a
   static library `tidy_core` with NO UI dependency, so it is unit-testable. The UI lives
   separately and only calls the core through a small interface.
4. Safety first: never overwrite, never delete permanently, never touch files that are
   still being written, never move outside the watched-folder rules. Every move is logged
   and undoable.
5. Every OS call used in the core must be documented in docs/WIN32_CALLS.md (call, why,
   which OS concept it demonstrates). This is an Operating Systems lab project and the
   report is graded on OS understanding.

HOW TO WORK
- Follow the milestones M0 to M6 in SPEC.md section 12, in order. Finish and verify each
  milestone (build passes, tests pass, acceptance items checked) before starting the next.
- Before each milestone, state a short plan (files to create, APIs to use, risks). After
  it, report: what was built, how you verified it, measured numbers, open issues.
- Make small, logical commits with clear messages. Keep a running docs/DECISIONS.md with
  every non-obvious choice and its reason.
- Write tests as you go: unit tests for the rules engine, conflict naming, config parsing
  and history/undo; integration tests that create real temp folders and files.
- Measure, don't guess: record idle CPU, memory, latency and burst throughput as described
  in SPEC.md section 10 and save results to docs/BENCHMARKS.md.
- Do not add a dependency, framework or feature that is not in SPEC.md without asking me
  first and explaining the cost in binary size and memory.
- If a requirement is ambiguous or two requirements conflict, ask me one concise question
  with your recommended answer; do not stall, and do not silently guess on anything that
  could lose user files.
- Start now with milestone M0. Reply with your M0 plan first.
~~~

---

# PART 2: FULL SPECIFICATION

## 1. Goals and Non-Goals

**Goals**
- Automatically sort new files from watched folders into organized destinations, in real time.
- Be the lightest tool of its kind: no runtime, no polling, negligible RAM and CPU.
- Be friendly to non-technical users: sensible defaults, a first-run wizard, a preview before anything moves, one-click undo.
- Let users customize every destination folder and rule.
- Demonstrate OS concepts directly: asynchronous file-change notification (I/O completion ports), multithreading and synchronization, file sharing and locking, file system move semantics, NTFS alternate data streams, process startup and power management.

**Non-goals (do not build)**
- Cloud sync, content-based classification or AI/ML, file indexing or search, a Windows Service, cross-platform support, a browser extension, an installer with telemetry or accounts.

## 2. Technology Decisions (fixed)

| Area | Decision | Reason |
|---|---|---|
| Language | C++20, MSVC (Visual Studio 2022 Build Tools) | Native performance and direct Win32 access |
| Build | CMake + Ninja or MSBuild; `/O2 /GL /LTCG /MT /W4 /WX`, `/Gy /Gw`, linker `/OPT:REF /OPT:ICF` | Small, fast binary with no CRT DLL dependency |
| UI | Native Win32 with Common Controls v6 (manifest), tray icon via `Shell_NotifyIconW` | Lowest memory; Qt, .NET and WebView2 cost tens of MB |
| Core API usage | Direct Win32 calls (`wchar_t` / `W` functions only) | OS-lab credit and speed |
| Avoid in hot paths | `iostream`, `std::regex` (unless a regex rule is configured), `std::filesystem`, locale facets, exceptions across threads | Binary size and allocation overhead |
| Config | JSON file, parsed by a small vendored single-header parser or a custom one (under about 400 lines) | Human-editable, small |
| Tests | Lightweight framework (Catch2 single header, doctest, or plain asserts) plus PowerShell integration scripts | Keeps the repo lean |

Optional development aid: a throwaway Python prototype or script may be used only for generating test files and benchmark comparisons (in `tools/`), never in the shipped app.

## 3. Architecture

```
tidy.exe
 |-- UI thread: message loop, tray icon, popup, settings window
 |-- Watcher thread: I/O completion port, one overlapped ReadDirectoryChangesW per watched folder
 |-- Worker thread: delay queue (waitable timer), stability check, rule match, move, history
 `-- tidy_core (static lib, no UI code)
      |-- watcher      : directory handles, IOCP, event decoding, overflow recovery
      |-- event_queue  : coalescing + debounce, keyed by full path
      |-- stability    : "is this file finished and unlocked?"
      |-- rules        : conditions, matching, destination templates
      |-- defaults     : known-folder discovery, default rule set, suggestions
      |-- mover        : move, conflict naming, same/cross-volume handling
      |-- history      : append-only log + undo
      |-- cleanup      : scheduled cleanup to Recycle Bin (opt-in)
      |-- source_info  : Zone.Identifier (download source) reader
      `-- config       : load, validate, atomic save, hot reload
```

Data flow: `ReadDirectoryChangesW` completion → decode `FILE_NOTIFY_INFORMATION` → push candidate path into the coalescing queue → worker waits on a waitable timer until the debounce time expires → stability check → rules evaluation → destination resolution → move → history record → optional tray notification.

Threading rules:
- No busy-waiting. Block on `GetQueuedCompletionStatus`, `WaitForMultipleObjects`, `CONDITION_VARIABLE` or waitable timers only.
- The watcher thread does no file I/O beyond re-arming the watch and enqueueing; it must never be blocked by moving files.
- Shared state is protected with `SRWLOCK` or lock-free single-producer queues; document the locking order in `docs/ARCHITECTURE.md`.
- The worker thread runs in background mode (`THREAD_MODE_BACKGROUND_BEGIN`) so moving files never competes with the user's foreground work.

## 4. Functional Requirements

### 4.1 Watching
- **FR-W1** Watch one or more folders. Defaults: Downloads enabled; Desktop available but **off by default** (moving desktop items surprises users). Users can add any folder.
- **FR-W2** Non-recursive by default; per-folder "include subfolders" option.
- **FR-W3** Use `FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE` (add `DIR_NAME` only if subfolders are enabled). Use a 64 KB buffer per folder and always re-arm the watch immediately after a completion.
- **FR-W4** Treat `FILE_ACTION_ADDED`, `FILE_ACTION_RENAMED_NEW_NAME` and `FILE_ACTION_MODIFIED` as candidates. Browsers write `name.crdownload` / `.part` and then **rename** to the final name, so rename events are essential.
- **FR-W5** Handle buffer overflow (`ERROR_NOTIFY_ENUM_DIR` / zero bytes returned) by doing one directory rescan of that folder.
- **FR-W6** Survive a watched folder being deleted, renamed, on a removed drive or offline network share: mark it "unavailable" in the UI, retry when the volume reappears (use device-arrival notification or a long-interval waitable timer, never a tight loop).
- **FR-W7** Ignore events caused by Tidy's own moves (do not re-process a file placed into a watched folder by Tidy).

### 4.2 Stability check ("is the file done?")
- **FR-S1** Debounce: wait until no event for that path has arrived for a configurable quiet period (default 1500 ms).
- **FR-S2** Skip known temporary patterns: `*.crdownload`, `*.part`, `*.partial`, `*.download`, `*.tmp`, `~$*`, `.~lock*`, `desktop.ini`, `thumbs.db`.
- **FR-S3** Confirm the file is complete: it opens successfully with `dwShareMode = 0` (exclusive) **and** its size and last-write time are unchanged across two checks. `ERROR_SHARING_VIOLATION` means "still in use, retry later" with exponential backoff (1.5 s, 3 s, 6 s, up to a cap of about 60 s, then give up quietly and retry on the next event).
- **FR-S4** Skip directories, reparse points (symlinks, junctions), and files with `HIDDEN` or `SYSTEM` attributes. Skip shortcuts (`.lnk`, `.url`) by default, especially on the Desktop.

### 4.3 Rules
- **FR-R1** A rule has: name, enabled flag, one or more conditions, a destination template, and an order. **First matching rule wins**; rules can be reordered by drag or up/down buttons.
- **FR-R2** Conditions (all must match within a rule): extension list; filename glob (`Screenshot*`); optional regex (compiled once at config load); size min/max; file age (modified more than N days ago); source domain (from Zone.Identifier, see 4.7).
- **FR-R3** Destination templates support tokens: `{yyyy}`, `{MM}`, `{dd}`, `{ext}`, `{domain}`, e.g. `%USERPROFILE%\Pictures\Screenshots\{yyyy}-{MM}`. Environment variables and known-folder names (`{Documents}`, `{Pictures}`, `{Videos}`, `{Music}`, `{Downloads}`) are expanded.
- **FR-R4** Destination folders are created on demand (recursively). A rule whose destination cannot be created or written is flagged in the UI and skipped, never crashing the pipeline.
- **FR-R5** A global **exclusions** list (folders and patterns never touched).
- **FR-R6** Rules evaluate in well under 1 ms per file; precompile extensions into a hash set and globs into a simple matcher at load time.

### 4.4 Moving
- **FR-M1** Move with `MoveFileExW`. Same volume: a metadata-only rename, effectively instant. Different volume: copy then delete (`MOVEFILE_COPY_ALLOWED`); for files above a size threshold (default 64 MB) use `MoveFileWithProgressW` so it can be cancelled on shutdown. Detect same vs different volume using the volume serial number or `GetVolumePathNameW`, and expose it in the UI ("this destination is on another drive, moves will be slower").
- **FR-M2** Never overwrite. On a name conflict, auto-rename to `name (1).ext`, `name (2).ext`, and so on. Optionally compare size and hash if the existing file has the same name and size, and treat identical content as a duplicate (configurable: keep, rename, or skip).
- **FR-M3** Support long paths (`\\?\` prefix handling, long-path-aware manifest).
- **FR-M4** On cross-volume moves, verify size after copy before the source is removed (the API handles it, but confirm and log failures).
- **FR-M5** On failure (access denied, disk full, path too long), log the reason, leave the file in place, and do not retry endlessly.

### 4.5 History and Undo
- **FR-H1** Append every successful move to `%APPDATA%\Tidy\history.jsonl` as one JSON line: timestamp, original path, new path, rule name, size.
- **FR-H2** The UI shows recent activity (default last 50) with an **Undo** button per entry plus "Undo last move" and "Undo all from the last N minutes".
- **FR-H3** Undo moves the file back to its original location. If the original name is now taken, restore with a `(restored)` suffix. If the file no longer exists at the recorded destination, mark the entry as "not undoable" without error.
- **FR-H4** Cap history at a configurable size (default 1,000 entries) with simple compaction when the file grows past the cap. Writes must be append-only and crash-safe.

### 4.6 Scheduled cleanup (opt-in, off by default)
- **FR-C1** Cleanup tasks: a folder, a pattern, and a minimum age (for example, `%TEMP%`, `*`, older than 7 days; or Downloads installers older than 30 days).
- **FR-C2** Cleanup **never deletes permanently**: files go to the Recycle Bin through `IFileOperation` (`FOFX_RECYCLEONDELETE`) except for `%TEMP%` where an explicit "delete permanently" option may be offered with a warning.
- **FR-C3** Show a **preview** (what would be removed and how much space it frees) before the first run and on request. Run on a waitable timer (once per day at idle) and on app start; skip files in use.
- **FR-C4** Log cleanup actions in the same history view (not undoable if permanent; Recycle Bin items are restorable through Windows).

### 4.7 Source-website rules (stretch, planned for M5)
- **FR-Z1** Read the `:Zone.Identifier` alternate data stream (`CreateFileW` on `path:Zone.Identifier`) and parse `HostUrl` and `ReferrerUrl` to extract the domain.
- **FR-Z2** Allow rules like "files from `github.com` go to `Documents\Dev`". If the stream is missing (not every file has one), the condition simply does not match.

### 4.8 Smart defaults and suggestions (key usability requirement)
- **FR-D1 Known folders:** resolve locations with `SHGetKnownFolderPath` (Downloads, Desktop, Documents, Pictures, Videos, Music). Never hard-code `C:\Users\...`; handle OneDrive-redirected folders correctly.
- **FR-D2 Default rule set** (all editable, all enabled in the wizard only after the user confirms):

| Rule | Matches | Default destination |
|---|---|---|
| Screenshots | name `Screenshot*` / `Screen Shot*`, image extensions | `{Pictures}\Screenshots\{yyyy}-{MM}` |
| Images | jpg, jpeg, png, gif, webp, heic, bmp, svg, tiff | `{Pictures}\Downloaded Images` |
| Documents | pdf, doc, docx, ppt, pptx, xls, xlsx, txt, rtf, odt, csv, md | `{Documents}\Downloaded Documents` |
| Installers | exe, msi, msix, appx, msp | `{Downloads}\Installers` |
| Archives | zip, rar, 7z, tar, gz, bz2, xz | `{Downloads}\Archives` |
| Disk images | iso, img, vhd, vhdx | `{Downloads}\Disk Images` |
| Videos | mp4, mkv, avi, mov, webm, wmv | `{Videos}\Downloaded Videos` |
| Audio | mp3, wav, flac, m4a, aac, ogg | `{Music}\Downloaded Audio` |
| Ebooks | epub, mobi, azw3 | `{Documents}\Ebooks` |

  Installers, Archives and Disk images default to staying inside Downloads (same volume, cheap, non-surprising).
- **FR-D3 First-run wizard** (3 screens at most): (1) choose folders to watch (Downloads pre-checked, Desktop unchecked); (2) review suggested rules with a **live preview count** from a fast one-time scan ("Found 142 PDFs, 37 images, 9 installers"), each destination editable with a folder picker; (3) choose startup behavior (start with Windows: on by default, show tray icon: on). A **Skip, use defaults** button finishes the wizard immediately.
- **FR-D4 Organize existing files:** a button, not automatic. It shows a dry-run list (file → destination) and requires confirmation.
- **FR-D5 Learning suggestions:** keep a persisted counter per extension for files that matched no rule. When one extension reaches a threshold (default 5 files), show a single quiet notification or a badge in the popup: "You have 7 `.epub` files. Create a rule?" with one-click accept (pre-filled with a suggested destination) or "Don't ask again for this type".
- **FR-D6 Destination sanity checks** in the UI: warn if the destination is inside a watched folder (loop risk, allowed only for different subfolders and guarded by FR-W7), on a different drive (slower), read-only, or in a system location (block `C:\Windows`, `C:\Program Files`, and so on).
- **FR-D7 Reset to defaults** is available per rule and globally.

## 5. User Interface Requirements

**Choice:** a **tray icon plus a small popup window**, plus a compact settings window. This is the most user-friendly form for a background tool: it stays out of the way, and a single click shows status.

### 5.1 Tray icon
- **FR-U1** Single icon with a state indicator: active, paused, error/attention. Use `NIF_GUID` so Windows keeps its tray position across restarts, and re-add the icon on the `TaskbarCreated` message (Explorer restart).
- **FR-U2** **Left click** opens the small popup (about 380 x 460, anchored near the tray, closes when focus is lost). **Right click** opens a context menu: Open Tidy, Pause (submenu: 30 min, 1 hour, until I resume), Organize existing files…, Settings, Hide tray icon, Exit.

### 5.2 Popup
- Status line ("Watching 2 folders, 14 files organized today"), big **Pause/Resume** toggle, last 5 moves each with **Undo** and "Show in folder", a "rule suggestion" banner when available, and an **Open Settings** button.

### 5.3 Settings window (single window with 4 tabs)
- **Folders:** watched folders with enable toggle, add (folder picker), remove, include-subfolders.
- **Rules:** ordered list with enable toggles; edit dialog with friendly fields (file types as checkable groups plus custom extensions, name contains, size, age, destination picker with token chips); reorder; "Reset to defaults"; per-rule "Test with a file name" box.
- **Activity:** history list with Undo, search/filter, "Clear history".
- **General:** start with Windows, quiet period, notifications (off/summary/each move; default **off**), ask-before-moving mode, cleanup tasks, global hotkey, language/units, "Hide tray icon", "Open config folder", reset all.

### 5.3.1 Hiding
- **FR-U3** Closing any window only hides it; the app keeps running. When a window is closed, **destroy it** and trim the working set (`SetProcessWorkingSetSize(h, -1, -1)`) so memory returns to baseline. Windows are created lazily on demand.
- **FR-U4** "Hide tray icon" removes the icon entirely while the engine keeps running. It must stay recoverable: launching `tidy.exe` again (single-instance mutex) tells the running instance to show its popup, and a configurable global hotkey (default `Ctrl+Alt+T`, via `RegisterHotKey`) toggles the popup. Show a one-time confirmation explaining how to bring it back.
- **FR-U5** Optional `--headless` flag and "no UI" mode that runs the engine from config only.

### 5.4 UX quality bar
- Per-monitor DPI awareness (v2), follows the system light/dark theme where practical (best-effort), full keyboard navigation, screen-reader-friendly labels, no modal dialogs during normal operation, all strings in one resource table (ready for localization), friendly error messages (never raw Win32 error codes alone: show the plain explanation plus the code in a details expander).
- Never steal focus. Notifications are off by default; the app is silent unless the user opts in.

## 6. Windows API Reference (core must call these directly)

| Area | APIs |
|---|---|
| Watching | `CreateFileW` (`FILE_LIST_DIRECTORY`, `FILE_FLAG_BACKUP_SEMANTICS \| FILE_FLAG_OVERLAPPED`), `CreateIoCompletionPort`, `ReadDirectoryChangesW`, `GetQueuedCompletionStatus`, `CancelIoEx` |
| Stability / locking | `CreateFileW` with `dwShareMode = 0`, `GetFileAttributesExW`, `GetFileInformationByHandle` (size, times, volume serial) |
| Moving | `MoveFileExW`, `MoveFileWithProgressW`, `CreateDirectoryW` / `SHCreateDirectoryExW`, `GetVolumePathNameW` |
| Known folders | `SHGetKnownFolderPath`, `ExpandEnvironmentStringsW` |
| Source info | `CreateFileW` on `path:Zone.Identifier`, `ReadFile` |
| Timing / sync | `CreateWaitableTimerExW`, `SetWaitableTimer`, `WaitForMultipleObjects`, `SRWLOCK`, `CONDITION_VARIABLE` |
| Recycle Bin | `IFileOperation` (`CoCreateInstance`, `FOFX_RECYCLEONDELETE`) |
| Tray / UI | `Shell_NotifyIconW` (`NOTIFYICONDATAW`, `NIF_GUID`, `NIF_INFO`), `RegisterWindowMessageW(L"TaskbarCreated")`, `IFileOpenDialog` (`FOS_PICKFOLDERS`), `RegisterHotKey` |
| Single instance | `CreateMutexW`, `FindWindowW` / `PostMessageW` |
| Auto-start | `RegCreateKeyExW` / `RegSetValueExW` on `HKCU\Software\Microsoft\Windows\CurrentVersion\Run` |
| Power / priority | `SetThreadPriority(THREAD_MODE_BACKGROUND_BEGIN)`, `SetProcessInformation(ProcessPowerThrottling)` (EcoQoS), `SetProcessWorkingSetSize` |
| Persistence | `MoveFileExW` with `MOVEFILE_REPLACE_EXISTING \| MOVEFILE_WRITE_THROUGH` for atomic config save |
| Shutdown | handle `WM_QUERYENDSESSION` / `WM_ENDSESSION`: flush history and cancel I/O quickly |

## 7. Data and Configuration

- Location: `%APPDATA%\Tidy\` containing `config.json`, `history.jsonl`, `stats.json` (extension counters for suggestions).
- `config.json` has a `"version"` field and a migration path; unknown keys are preserved; invalid values fall back to defaults with a visible warning rather than a crash.
- **Atomic save:** write `config.json.tmp`, then replace the real file with `MoveFileExW`. Never leave a half-written config.
- **Hot reload:** the UI saves, then signals the engine (event or posted message); no restart needed. Engine applies changes between files, never mid-move.
- Provide `--config <path>` and `--portable` (store data next to the exe) options.
- Logging: a small rotating text log (max 1 MB, 2 files) at level `info`; `--verbose` enables debug. Logging must be off the hot path (queued, written by the worker).

## 8. Performance Budget (test-enforced)

| Metric | Target | How measured |
|---|---|---|
| Idle CPU (no events, window hidden) | 0.0% over 10 minutes | Performance Monitor / `typeperf` |
| Idle private working set, window closed | ≤ 8 MB | Task Manager "Memory" + `GetProcessMemoryInfo` |
| Memory with settings window open | ≤ 25 MB | same |
| Executable size | ≤ 1 MB target, 2 MB hard limit | file size |
| Startup to watching | ≤ 100 ms | timestamp log |
| Event to move completed (same volume, small file) | quiet period + ≤ 50 ms | timestamped log |
| Burst of 1,000 files created at once | all processed correctly, no event loss, CPU under 15% of one core, peak memory growth ≤ 10 MB | integration test |
| Handles | constant: about 1 per watched folder plus a fixed number for the engine | Process Explorer |
| Threads | UI + watcher + worker only (no thread-per-file) | Process Explorer |

Optimization rules: no per-event heap churn where avoidable (pre-sized buffers, reuse `std::wstring` capacity, small-string-friendly structures); no logging or UI calls on the watcher thread; precompute everything possible at config load; drop to EcoQoS and background I/O priority while idle or processing; avoid linking unused CRT/STL pieces; check the final binary with `dumpbin /imports` and keep imports minimal.

## 9. Safety and Edge Cases

- Never overwrite or permanently delete (except the explicit opt-in `%TEMP%` cleanup option).
- Skip: directories, reparse points, hidden/system files, files in use, shortcuts, files matching exclusions.
- Refuse to operate inside protected locations (`C:\Windows`, `C:\Program Files*`, `C:\ProgramData` root) as a destination or watched folder.
- Loop guard: a destination inside a watched folder must not cause re-processing; moved files are tagged in a short-lived "recently moved" set.
- Handle files whose names change mid-detection (browser rename), names with Unicode, trailing dots/spaces, reserved names (`CON`, `NUL`, ...), and paths over 260 characters.
- Disk full, access denied, antivirus scanning delays, files vanishing between events, network drives disconnecting: log and continue; never crash, never spin.
- Exit cleanly: cancel pending I/O, finish or abort the in-flight move safely, flush history.
- Run as a **normal user**; never require Administrator.

## 10. Testing and Benchmarking

**Unit tests (no Win32 UI):** rule matching (extensions, globs, regex, size, age), destination token expansion, conflict renaming, config validation and migration, history append and undo logic, default-rule generation for redirected known folders.

**Integration tests (real temp directories):** file appears then renames (browser simulation); file held open by another process then released; burst of 1,000 files; same-volume vs cross-volume move; conflict names; undo; folder deleted while watched; buffer overflow recovery (flood with events, verify rescan); long paths; Unicode names.

**Benchmarks (required for the lab report), saved to `docs/BENCHMARKS.md`:**
1. Idle CPU and memory over 10 minutes (window hidden, window open).
2. Event-to-move latency distribution (p50, p95, p99) for 1,000 files.
3. Comparison: Tidy (`ReadDirectoryChangesW` + IOCP) vs a Python `watchdog` baseline vs a naive polling loop (every 1 s): CPU, memory, latency.
4. Same-volume vs cross-volume move time by file size (1 MB, 100 MB, 1 GB), showing the rename-vs-copy difference.
5. Effect of EcoQoS and background priority on foreground task impact (for example, a compile running while 1,000 files are organized).

## 11. Repository Structure

```
tidy/
  CMakeLists.txt
  SPEC.md                 (this file)
  src/
    core/                 watcher, event_queue, stability, rules, defaults,
                          mover, history, cleanup, source_info, config
    ui/                   tray, popup, settings, wizard, dialogs, strings, resources.rc, manifest
    main.cpp
  tests/                  unit + integration tests
  tools/                  bench scripts, test-file generators, watchdog/polling baselines
  docs/
    ARCHITECTURE.md       threads, data flow, locking order
    WIN32_CALLS.md        every OS call: what, why, which OS concept
    OS_CONCEPTS.md        explanations written for the lab report
    DECISIONS.md          running decision log
    BENCHMARKS.md         measured results with charts
```

## 12. Milestones (8 weeks)

| Milestone | Weeks | Deliverables | Acceptance |
|---|---|---|---|
| **M0 Setup** | Days 1-3 | Repo, CMake, flags, skeleton tray exe, single-instance mutex, logging, CI-style build script | Builds clean at `/W4 /WX`; tray icon appears; second launch signals first |
| **M1 Watcher** | 1-2 | IOCP watcher, event decoding, coalescing queue with debounce, console test harness | Detects create/rename/modify; zero CPU idle; overflow rescan works; 1,000-file burst loses nothing |
| **M2 Engine** | 3 | Stability check, rules engine, defaults table, mover with conflict handling, same/cross-volume logic | Browser-style `.crdownload` rename handled; locked file waits then moves; no overwrites; unit tests green |
| **M3 Data** | 4 | Config load/save/hot reload, known-folder defaults, history + undo, first-run scan for suggestions | Redirected OneDrive folders resolved; undo restores correctly; config corruption recovers |
| **M4 UI** | 5-6 | Tray, popup, settings tabs, rule editor, first-run wizard, hide mode + hotkey, auto-start | Everything in section 5 works; memory returns to baseline when windows close; usable by a non-technical person without docs |
| **M5 Extras and hardening** | 7 | Scheduled cleanup (Recycle Bin), Zone.Identifier source rules, learning suggestions, volume-removal and long-path hardening | Cleanup preview correct; source-domain rule works; all edge cases in section 9 covered by tests |
| **M6 Optimize and document** | 8 | Optimization pass, all benchmarks, docs, report-ready charts, final demo script | All targets in section 8 met or deviations explained; docs complete |

## 13. Definition of Done (final checklist)

- [ ] Builds from a clean checkout with one documented command; no warnings at `/W4 /WX`
- [ ] Single static `tidy.exe`, no runtime dependencies, no admin rights needed
- [ ] All performance targets in section 8 measured and recorded
- [ ] Browser downloads (Chrome, Edge, Firefox) are moved only after completion
- [ ] Destinations fully customizable, with sensible defaults and a working first-run wizard
- [ ] Preview before bulk actions; undo works for every logged move
- [ ] Tray icon can be hidden and recovered (relaunch and hotkey)
- [ ] No file is ever overwritten or permanently deleted without explicit opt-in
- [ ] Unit and integration tests pass; behavior verified on Windows 10 and 11
- [ ] `docs/WIN32_CALLS.md`, `OS_CONCEPTS.md`, `ARCHITECTURE.md`, `DECISIONS.md`, `BENCHMARKS.md` complete
- [ ] Lab-report material ready: same-volume rename vs cross-volume copy, IOCP vs polling, exclusive-open file locking, Zone.Identifier streams, EcoQoS effects

## 14. Questions the Agent Should Ask Me Only If Needed

1. Is Visual Studio 2022 Build Tools installed, or should the build use another MSVC setup?
2. Should the GUI follow the system dark mode in v1 or ship light-only first?
3. Is a Python GUI wrapper ever required by the course? (Default: no. Everything stays native C++ for the efficiency targets.)
