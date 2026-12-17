# Decision log

Every non-obvious choice, with its reason. Newest milestone at the bottom.
Format: **D-NNN Title** (milestone), then decision, reason, and consequences.

## M0 Setup

### D-001 Builds and tests run on GitHub Actions `windows-2022` (M0)
- **Decision:** All builds and tests run on GitHub-hosted `windows-2022` runners (Visual Studio 2022, MSVC 19.44). `build.ps1` is the same script developers run locally.
- **Reason:** The agent's development sandbox is Linux with no Windows SDK or MSVC. `windows-latest` and `windows-2025` moved to Visual Studio 2026 in June 2026 ([GitHub changelog](https://blog.github.com/changelog/2026-05-14-github-actions-upcoming-image-migrations/)), and SPEC.md section 2 fixes VS 2022, so the image is pinned.
- **Consequence:** CI measurements come from a shared VM and are regression checks only. The report's numbers (SPEC.md section 10) must be measured on a real Windows 10/11 PC with `tools/measure_idle.ps1`. Anything that needs a visible desktop (seeing the tray icon) is checked by hand.

### D-002 Hidden top-level window instead of a message-only window (M0)
- **Decision:** The UI thread owns a hidden top-level `WS_POPUP` window with `WS_EX_TOOLWINDOW`. It is never shown.
- **Reason:** Message-only windows (`HWND_MESSAGE` parent) receive no broadcast messages, so they never get `TaskbarCreated` and the tray icon would not come back after an Explorer restart (FR-U1). `FindWindowW` also does not enumerate them, and a second launch must find the running instance (FR-U4).
- **Cost:** One extra entry in the window manager's top-level list; no visible effect.

### D-003 Tray icon identity: GUID first, numeric ID as fallback (M0)
- **Decision:** Add the icon with `NIF_GUID`. Before adding, `NIM_DELETE` the GUID (clears an icon left by a crashed instance). If `NIM_ADD` still fails while the taskbar exists, fall back to a numeric `uID` for this run and log it.
- **Reason:** The shell binds a GUID icon to the full path of the executable that first registered it. A moved or copied `tidy.exe` (likely with `--portable`) is refused. Without the fallback, the icon would never appear. If the taskbar does not exist yet (Tidy started before Explorer at sign-in), Tidy keeps the GUID and waits for `TaskbarCreated`.
- **Cost:** With the fallback, Windows does not remember that copy's icon position.

### D-004 Single instance: named mutex plus a named "ready" event (M0)
- **Decision:** `CreateMutexW(L"Local\\Tidy.Instance.{GUID}")`; `ERROR_ALREADY_EXISTS` means another instance is running. The ready event (manual reset) is created *before* the mutex; the first instance sets it after its window exists. A second launch waits on it for up to 5 s, then `FindWindowW` + `AllowSetForegroundWindow` + `PostMessageW(kMsgShowRequest)`.
- **Reason:** The mutex is only used for its existence (it is never waited on), so it cannot be abandoned. The kernel deletes it when the last handle closes, even after a crash, unlike a lock file. Creating the event first guarantees the second process always has something to wait on, so there is no polling loop for the window. `Local\` is the session namespace: each signed-in user gets an independent Tidy.
- **Details:** The first instance `ResetEvent`s the ready event, because a previous instance's event can outlive it while another process still holds a handle. `ERROR_ACCESS_DENIED` from `CreateMutexW` (mutex created by an elevated instance) also counts as "already running".
- **Exit codes:** `0` signaled the running instance (or normal exit), `2` running instance did not respond within 5 s, `3` startup failed.
- **Known gap:** A launch during the few milliseconds while the old instance is destroying its window gets exit code 2. Launching again works.

### D-005 A second launch touches nothing (M0)
- **Decision:** The single-instance check is the first thing `wWinMain` does. A second process never opens the log or the data folder.
- **Reason:** The running instance holds the log open without `FILE_SHARE_WRITE`, and the second process has nothing useful to log. It also keeps the relaunch path fast (measured in the integration test).

### D-006 Logger: byte queue, swap buffers, event on empty to non-empty (M0)
- **Decision:** `Write()` formats the line as UTF-8 directly into a `std::string` queue under an exclusive `SRWLOCK`, then calls `SetEvent` only if the queue was empty. `Flush()` swaps the queue with a second buffer under the lock and writes outside it. Both buffers keep their capacity, so steady-state logging does not allocate.
- **Reason:** SPEC.md section 7 requires logging off the hot path and written by the worker. Signaling only on the empty-to-non-empty transition saves a system call per line. It cannot lose a wake-up, because the check and the swap happen under the same lock.
- **Bounds:** The queue is capped at 512 KB. Extra lines are counted and dropped, and the next flush writes "N line(s) dropped". A stalled disk cannot make Tidy's memory grow.
- **Lock order:** `ioLock_` (file, rotation) before `queueLock_`. `Write()` takes only `queueLock_`, so writers never wait for disk I/O.

### D-007 Log file details (M0)
- **Decision:** `CreateFileW` with `FILE_APPEND_DATA` (no `FILE_WRITE_DATA`), `FILE_SHARE_READ | FILE_SHARE_DELETE`, `OPEN_ALWAYS`. Local time with milliseconds. CR and LF inside messages become spaces. Rotation at 1 MB: close, `MoveFileExW(tidy.log, tidy.log.1, MOVEFILE_REPLACE_EXISTING)`, reopen. No `FlushFileBuffers`.
- **Reason:** Append-only access means every write lands at end of file. Readers can watch the log while Tidy runs, and users can delete it. One entry per line keeps the log parseable even when a file name is hostile. Replacing `tidy.log.1` is the only "overwrite" in Tidy, and it is Tidy's own file, never a user file. The log is diagnostic: data written with `WriteFile` is in the system cache and survives a Tidy crash. It only needs `FlushFileBuffers` to survive a power loss, and that costs a disk flush per batch. The history log (M3) has different rules: it must be crash-safe.
- **Failure handling:** If rotation's rename fails (another program holds the file without delete sharing), Tidy keeps appending and retries on the next flush. If the file cannot be opened at all, lines are discarded and Tidy keeps running.

### D-008 `_beginthreadex` instead of `CreateThread` (M0)
- **Decision:** The worker thread is started with `_beginthreadex`.
- **Reason:** Microsoft's `CreateThread` documentation says threads that use the C runtime should be started with `_beginthreadex`. It calls `CreateThread` internally, so the OS concept is the same. The thread names itself (`SetThreadDescription(L"tidy-worker")`) so Process Explorer can confirm the thread budget in SPEC.md section 8.

### D-009 RTTI off, C++ exceptions on but never crossing threads (M0)
- **Decision:** Compile with `/GR-` and `/EHsc`. Thread entry points (`Engine::Run`) and the window procedure handler are `noexcept`.
- **Reason:** Tidy never uses `dynamic_cast` or `typeid`, so RTTI data is dead weight. Turning exceptions off (`_HAS_EXCEPTIONS=0`) is not a supported configuration of the MSVC STL. With `noexcept` boundaries, an exception (in practice only `std::bad_alloc`) terminates the process at the boundary instead of crossing a thread or a Win32 callback. This is the SPEC.md rule "no exceptions across threads".
- **Follow-up:** The binary-size effect of each size flag is measured together in the M6 optimization pass.

### D-010 Explicit import libraries (M0)
- **Decision:** `CMAKE_CXX_STANDARD_LIBRARIES` is set to `kernel32.lib` only. Every other library is named on the target that needs it. `build.ps1` fails if `tidy_tests.exe`, which links only `tidy_core`, imports `USER32.dll`.
- **Reason:** CMake links ten system libraries into every target by default, which hides real dependencies. With this check, "tidy_core has no UI dependency" (constraint 3) is verified by every build. `tidy_core` does import `SHELL32.dll` and `ole32.dll`, for `SHGetKnownFolderPath` and `CoTaskMemFree` (SPEC.md section 6 puts known folders in the core).

### D-011 Own minimal test harness (M0)
- **Decision:** `tests/check.h` and `tests/check.cpp`, about 100 lines: self-registering `TIDY_TEST`, `CHECK`, `REQUIRE`, and an optional name filter.
- **Reason:** SPEC.md allows plain asserts. Vendoring doctest or Catch2 would need a download the build environment could not make, and the harness covers everything M0 needs. If later milestones need generators or richer reporting, switching is a mechanical change.

### D-012 `--portable` stores data in the exe's own folder (M0)
- **Decision:** With `--portable`, the data folder is the directory that contains `tidy.exe` (not a subfolder).
- **Reason:** SPEC.md section 7 says "store data next to the exe". Integration tests use this to keep each run in its own temp folder, away from the real `%APPDATA%\Tidy`.

### D-013 Placeholder icon generated by a development script (M0)
- **Decision:** `tools/make_icon.py` draws the placeholder icon (blue rounded square with a white check, 16/20/24/32/48 px, 32-bit with alpha). The generated `src/ui/icons/tidy.ico` (19 KB) is committed, so building never needs Python.
- **Reason:** M0 needs an icon to prove the tray works. SPEC.md allows Python only in `tools/` as a development aid; this script is never part of the shipped app. The final active/paused/attention icons come in M4.
- **Icon loading:** `LoadIconMetric(LIM_SMALL)` from Common Controls v6 picks the right size for the DPI and scales down from the next larger image. This adds a `COMCTL32.dll` import; the settings UI needs that DLL in M4 anyway.

### D-014 Manifest embedded through the resource script (M0)
- **Decision:** `resources.rc` embeds `tidy.manifest` as resource 1 (`RT_MANIFEST`), and the linker runs with `/MANIFEST:NO`.
- **Reason:** One manifest file under source control, no `mt.exe` merge step. It declares Common Controls v6, Windows 10/11 compatibility, `PerMonitorV2` DPI awareness, `longPathAware`, and `asInvoker` (never elevate).

### D-015 Startup time is measured from process creation (M0)
- **Decision:** The `ready:` log line reports `startup_us` = now − the process creation time from `GetProcessTimes`.
- **Reason:** The kernel stamps the creation time when it creates the process object, so the number includes image loading, DLL initialization and CRT startup. It covers everything the user waits for, not just Tidy's own code. In M0 "ready" means the tray icon is up. From M1 on it will mean "watching".

### D-016 No printf-family formatting in the app (M0)
- **Decision:** Numbers are formatted by `AppendDecimal`, UTF-16 to UTF-8 by `WideCharToMultiByte`, and option names compared with `CompareStringOrdinal`.
- **Reason:** SPEC.md section 2 avoids iostream and locale facets. `std::to_wstring` and `swprintf` pull in the CRT's formatting engine. Ordinal, case-insensitive comparison is also what the file system uses, so later path and extension matching (M2) behaves the same as NTFS.

### D-017 Integration tests isolate themselves (M0)
- **Decision:** Each PowerShell test copies `tidy.exe` to a fresh temp folder and runs it with `--portable`. If a real Tidy is already running in the session, the test exits with code 77, which ctest reports as "skipped".
- **Reason:** Without this, running the tests on a developer's PC would write into their real `%APPDATA%\Tidy`. Worse, the single-instance mutex would send the test's launches to their running Tidy. The copied exe also exercises D-003's GUID fallback path.

## M1 Watcher

### D-018 Directories are opened on the worker, reads are issued on the watcher (M1)
- **Decision:** `Watcher::Add` (worker thread) calls `CreateFileW` on the folder, associates the handle with the completion port and posts the folder to the watcher thread, which issues every `ReadDirectoryChangesW`.
- **Reason:** Opening a folder on an offline network share can block for tens of seconds. If the watcher thread did it, every other folder's notifications would wait. Issuing all reads from the one long-lived watcher thread keeps ownership simple: a `Folder` is freed only on that thread, and only after its last read has completed (an `OVERLAPPED` must stay valid until then).

### D-019 Two buffers per folder, re-armed before decoding (M1)
- **Decision:** Each folder has two 64 KB buffers. When a read completes, the next read goes into the other buffer, and only then is the completed one decoded.
- **Reason:** FR-W3 says re-arm immediately. The kernel also keeps changes that arrive between reads in its own buffer, but that buffer has the same size, so the shorter the gap, the fewer overflows. Memory cost: 128 KB per watched folder, of which only the touched pages become resident.

### D-020 Watcher-to-worker queue is one reusable buffer of records (M1)
- **Decision:** `EventQueue` stores events as packed records in a `std::vector<wchar_t>`. The worker swaps the whole vector out under the lock. The queue is capped at 4 MB; beyond that, a folder's further events become a single "overflow" marker.
- **Reason:** SPEC.md section 8 asks for no per-event heap churn. The watcher only appends to an already-sized buffer, and the vectors keep their capacity across swaps. The cap turns a stalled worker into a rescan instead of unbounded memory growth: memory is bounded and nothing is lost, because the rescan finds the files.

### D-021 Rescans only pick up recent files (M1)
- **Decision:** After an overflow, a rescan considers files whose creation or last-write time is at most 2 s before the watch was armed. After an unavailable folder returns, the cut-off is the moment it became unavailable.
- **Reason:** A rescan must never organize files that were in the folder before Tidy started; FR-D4 makes that an explicit user action. **Limitation:** a file moved into the folder (rename on the same volume keeps old timestamps) while the change buffer overflowed is not picked up until it changes again.

### D-022 Debounce keys fold ASCII case only (M1)
- **Decision:** `PathKeyHash`/`PathKeyEqual` compare ASCII letters case-insensitively and other characters exactly. Lookups are heterogeneous (C++20), so a lookup never allocates.
- **Reason:** The watcher always reports the same spelling for the same file, so full Unicode case folding is not needed for de-duplication, and per-event `LCMapStringEx` calls plus key copies would be per-event allocations.

### D-023 Monotonic millisecond clock from QueryPerformanceCounter (M1)
- **Decision:** Debounce deadlines use QPC converted to milliseconds; the waitable timer is armed with a relative due time for the earliest deadline only, and cancelled when nothing is pending. Deadlines are taken with a 1 ms tolerance.
- **Reason:** `GetTickCount64` advances in ~15.6 ms steps, so a timer could fire "early" relative to it and cause an extra wake-up. With nothing pending, no timer is armed at all, which is what makes the idle measurement exactly 0 cycles.

### D-024 Watcher thread runs at normal priority (M1)
- **Decision:** Only the worker enters background mode. The watcher thread keeps normal priority (process-wide EcoQoS still applies).
- **Reason:** The watcher's only job is to drain kernel buffers quickly enough to avoid overflow; it does no file I/O. Lowering it would trade overflows (and rescans) for nothing.

### D-025 Overflow is tested by suspending the idle watcher thread (M1)
- **Decision:** Tests force a buffer overflow by `SuspendThread` on the watcher while it is blocked in `GetQueuedCompletionStatus`, creating 1,000+ files, then `ResumeThread`.
- **Reason:** Overflow depends on timing and is otherwise not reproducible. A thread blocked in a kernel wait holds no user-mode locks, so suspending it there is safe. CI shows the kernel reports the overflow, and the rescan then finds every file.

### D-026 Deleted watched folder reports ERROR_ACCESS_DENIED (M1)
- **Observation:** When the watched folder is deleted, the pending read completes with error 5 (`ERROR_ACCESS_DENIED`, from `STATUS_DELETE_PENDING`). The watch handle is closed *before* the failure is reported, because a deleted folder disappears only when its last handle closes; otherwise re-creating it immediately would fail.

## M2 Engine

### D-027 The two stability checks are "at the last event" and "after the quiet period" (M2)
- **Decision:** FR-S3's two size/time checks are taken (1) when the worker drains the event batch that last touched the file, and (2) when the quiet period has passed, together with the exclusive open. A difference means the file changed without an event; Tidy waits another quiet period.
- **Reason:** SPEC.md section 8 budgets "quiet period + ≤ 50 ms" from event to move. A second check a fixed delay after the first would add that delay to every file. The quiet period already separates the two checks.

### D-028 Exclusive open uses GENERIC_READ with share mode 0 (M2)
- **Decision:** `CreateFileW(path, GENERIC_READ, 0, ..., OPEN_EXISTING)`; the handle is closed before the move.
- **Reason:** With share mode 0 the open fails if *any* existing handle has read, write or delete access, so a browser or antivirus that still has the file open is detected. Handles opened only for attributes (Explorer thumbnails) do not block it. The handle must be closed before `MoveFileExW`, which needs its own `DELETE` access; the window between close and move is microseconds, and a writer re-opening in it would make the move fail (and be retried on the next event), never corrupt data.

### D-029 Firefox placeholders: a partial-download sibling means "in use" (M2)
- **Decision:** A file is not ready while `<name>.part`, `.crdownload`, `.partial` or `.download` exists next to it.
- **Reason:** Firefox creates an empty file under the final name when a download starts and writes the data to `<name>.part`, then replaces the placeholder at the end. Without this check Tidy would move the empty placeholder after 1.5 s. Tested in `EngineMove_FirefoxPlaceholderWaitsForThePartFile`.

### D-030 Rules without conditions are refused (M2)
- **Decision:** A rule must have at least one condition (extension, pattern, regex, size, age or domain), a destination, and min ≤ max size; otherwise it is disabled and listed as a problem.
- **Reason:** A rule with no conditions would move every file from the watched folders. Refusing it is the safe interpretation of FR-R2.

### D-031 Template dates come from the file's last-write time (M2)
- **Decision:** `{yyyy}`, `{MM}`, `{dd}` use the file's last-write time in local time, not the time of the move.
- **Reason:** For newly downloaded files the two are the same. For "Organize existing files" (FR-D4) the file's own date is what users expect (`Screenshots\2025-11` for a screenshot taken in November).

### D-032 Duplicate handling: keep (default), rename, skip (M2)
- **Decision:** FR-M2's three options. **keep** does not compare and gives a conflicting name a number. **rename** compares, and moves identical content as `name (duplicate).ext`. **skip** compares, and leaves identical content where it is. Comparison is byte by byte, and only runs when the existing file has the same name and size.
- **Reason:** A hash of both files costs the same full read as a direct comparison, can collide, and cannot stop early. Byte comparison gives the same answer exactly and stops at the first difference.

### D-033 Cross-volume moves always use MoveFileWithProgressW (M2)
- **Decision:** Every move to another volume goes through `MoveFileWithProgressW(MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH)` with a progress routine, not only files above 64 MB.
- **Reason:** The routine is called once per copied chunk, so its cost is negligible for small files. In exchange, every cross-volume move can be cancelled on shutdown, and every one is verified: when stream 1 (the main data stream) is complete, its size must equal the size seen by the stability check, or the routine cancels before the API deletes the source (FR-M4). `WRITE_THROUGH` makes the API flush the copy before deleting the source. After the move, the destination size is checked again and a mismatch is logged as an error. The 64 MB threshold in SPEC.md is therefore not needed as a setting.

### D-034 Never overwrite: enforced by the file system (M2)
- **Decision:** No move or rename in Tidy passes `MOVEFILE_REPLACE_EXISTING` (the only exception is Tidy's own log and, in M3, its own config/history files). Conflict names are pre-checked with `GetFileAttributesW`, but the real guard is that the move fails with `ERROR_ALREADY_EXISTS` if another program creates the name in between; Tidy then tries the next number.
- **Reason:** A check-then-act sequence alone has a race. Relying on the file system's atomic "create only if absent" semantics removes it.

### D-035 Gone file + missing folder = folder unavailable (M2)
- **Decision:** If a due file has disappeared and its watched folder no longer exists at its path, the folder is marked unavailable and retried later.
- **Reason:** A *renamed* watched folder keeps delivering events (the handle follows the folder), but every path built from the old name is wrong. This detects it without an extra system call per event.

### D-036 Same-volume detection by volume path (M2)
- **Decision:** `SameVolume` compares `GetVolumePathNameW` of the source and of the nearest existing ancestor of the destination. A move that still fails with `ERROR_NOT_SAME_DEVICE` falls back to the cross-volume path.
- **Reason:** Volume mount points make "same drive letter" wrong (`C:\Mount\Disk2` is another volume). The volume serial number from the stability check is a cheaper comparison but serials can collide between volumes; the path comparison is exact and runs once per move.

## M3 Data

### D-037 An unreadable config.json is renamed aside, never deleted (M3)
- **Decision:** If `config.json` is not valid JSON (or not an object), it is renamed to `config.json.corrupt-YYYYMMDD-HHMMSS` (without `REPLACE_EXISTING`), defaults are used, a fresh `config.json` with `setupComplete: false` is written, and a warning is logged and shown.
- **Reason:** "Config corruption recovers" (M3) without losing what the user had: they can open the set-aside file and copy their rules back. With `setupComplete: false`, a recovered config moves nothing until the user confirms the setup again.

### D-038 Unknown keys are kept at every level (M3)
- **Decision:** Every object read from config.json (top level, each folder, rule and cleanup task) keeps its unknown keys in an `extra` object, written back after the known keys on save.
- **Reason:** SPEC.md section 7. A newer Tidy, or a user's own annotations, survive being edited by this version.

### D-039 Config version and migration (M3)
- **Decision:** `"version": 1` is current. A file without a version is treated as version 0 (the pre-release draft schema with `"watch": [paths]` and `"quietMs"`) and migrated; a higher version is loaded with a warning and its unknown fields preserved.
- **Reason:** SPEC.md asks for a migration path. Version 0 gives the migration code a real, tested case.

### D-040 History uses group commit (M3)
- **Decision:** Each history record is one `WriteFile` with `FILE_APPEND_DATA`; `FlushFileBuffers` runs once per batch of moves (end of `ProcessDue`, after organize/undo commands, and at shutdown), not once per record.
- **Reason:** FR-H4 requires crash-safe, append-only writes. After `WriteFile` returns, a record survives a crash of Tidy (it is in the system cache); `FlushFileBuffers` makes it survive a power loss. A flush per record would cost one disk round trip per file, which multiplies the time of a 1,000-file burst; one flush per batch is the classic database "group commit". **Trade-off:** a power cut during a batch can lose the undo records of that batch (the files are moved but not listed). A torn last line is skipped on load.

### D-041 History compaction at twice the cap (M3)
- **Decision:** The file is rewritten (atomically, via `.tmp` + replace) when it holds more than `2 × historyLimit + 100` lines, keeping the newest `historyLimit` entries with their undo state folded in.
- **Reason:** FR-H4 "simple compaction". Rewriting at every append past the cap would be O(n) per move; this threshold makes compaction amortized O(1).

### D-042 Undone files are left alone for the rest of the session (M3)
- **Decision:** After an undo, the restored file's (volume serial, file ID) pair is remembered; the pipeline skips that file until Tidy restarts. It also goes into the "recently moved" set so the undo move itself does not trigger processing.
- **Reason:** Without this, undoing a move from Downloads would bring the file back into a watched folder and Tidy would move it again 1.5 s later. The file ID survives renames, so renaming the restored file does not make Tidy pick it up either. After a restart the file is only processed if it changes.

### D-043 "Ask before moving" queues matches in memory (M3)
- **Decision:** With `askBeforeMoving`, a matched file becomes a pending approval (source, destination, rule) instead of being moved. "Move all" runs them through the same path as "Organize existing files", which re-checks each file for completeness first.
- **Reason:** One code path for every user-confirmed move. The queue is not persisted: after a restart, the files are still where they were, and their next change (or "Organize existing files") brings them back.

### D-044 Organize existing files re-checks every file (M3)
- **Decision:** A confirmed plan is executed file by file on the worker with a fresh stability check (exclusive open, partial-download siblings) before each move.
- **Reason:** The preview may be minutes old; a file may have started being written since. The same safety rules apply to explicit requests.

### D-045 Zone.Identifier: referrer first for {domain} (M3/M5)
- **Decision:** Rule domain conditions match either the `ReferrerUrl` or the `HostUrl` domain (suffix match: `github.com` matches `gist.github.com`). The `{domain}` token uses the referrer if present, otherwise the host.
- **Reason:** Downloads are often served from CDNs (`objects.githubusercontent.com`) while the user was on `github.com`; the referrer is what people mean by "files from GitHub".

## M4 UI

### D-046 Light theme with a dark title bar when Windows is dark (M4, SPEC.md 14 Q2)
- **Decision:** v1 ships the standard (light) common controls. When Windows apps use the dark theme (`AppsUseLightTheme = 0`), Tidy's windows get a dark title bar through the documented `DwmSetWindowAttribute(DWMWA_USE_IMMERSIVE_DARK_MODE)`.
- **Reason:** SPEC.md 5.4 asks for system theme "where practical (best-effort)". Dark mode for Win32 common controls (list views, property sheets) relies on undocumented uxtheme entry points that change between Windows builds; that risk is not worth it for a tool whose windows are open for seconds. This answers SPEC.md section 14 question 2 without blocking the work.

### D-047 Every window is a dialog template (M4)
- **Decision:** Popup, settings pages, rule editor, wizard pages and the dry-run list are `DIALOGEX` resources; settings is a modeless property sheet, the wizard an Aero wizard (`PSH_AEROWIZARD`).
- **Reason:** Templates give keyboard navigation (Tab, mnemonics, Enter/Esc), screen-reader names from the label preceding each control, automatic per-monitor DPI scaling for `PerMonitorV2` processes, and keep every string in resources for localization (SPEC.md 5.4). A property sheet provides OK/Cancel/Apply and tab switching for free.

### D-048 Settings edit a draft; one save per OK/Apply (M4)
- **Decision:** The sheet works on a copy of the settings. Each page writes its controls into the draft on `PSN_APPLY`; the first page to apply posts one `kMsgSaveSettings` to the controller, which saves `config.json` atomically and hot-reloads the engine. Cancel discards the draft. Immediate actions (Undo, Clear history, Organize existing files) do not wait for OK.
- **Reason:** SPEC.md 7 hot reload ("UI saves, then signals the engine"); a sheet with four pages would otherwise write the file four times.

### D-049 The popup is destroyed when it loses focus (M4)
- **Decision:** `WM_ACTIVATE(WA_INACTIVE)` destroys the popup; every window is created on demand and destroyed when closed. When the last window closes, `SetProcessWorkingSetSize(-1, -1)` trims the working set and EcoQoS is switched back on; while any window is open, EcoQoS is off so the UI responds at full speed.
- **Reason:** FR-U2 (closes when focus is lost) and FR-U3 (memory returns to baseline). Measured on CI: idle 1,284 KB private working set, settings open 1,720 KB, after closing 404 KB.

### D-050 "Start with Windows" is written only on an explicit change (M4)
- **Decision:** The Run key is set or removed when the wizard finishes or the checkbox changes, never at startup.
- **Reason:** A portable copy, a test run or a second user account must not silently register itself; the registry should reflect a user decision.

### D-051 Notifications are coalesced and off by default (M4)
- **Decision:** Engine changes reach the UI as one posted message at a time (`EngineBridge` sets a flag until the message is handled). "Each move" shows a balloon for the newest move of a batch; "summary" shows one balloon 10 s after the last move of a burst. Balloons use `NIIF_RESPECT_QUIET_TIME | NIIF_NOSOUND`.
- **Reason:** SPEC.md 5.4 (silent unless the user opts in, never steal focus). A burst of 1,000 moves must not produce 1,000 window messages or balloons.

### D-052 Nested modal loops and exit (M4)
- **Decision:** `WM_DESTROY` of the hidden window cancels an open wizard, and every modal helper (wizard, dry-run dialog, message boxes) re-posts `WM_QUIT` after it returns if Tidy is exiting.
- **Reason:** A modal loop's `GetMessage` can consume the `WM_QUIT` posted by `PostQuitMessage`; the main loop would then wait forever. Found by the single-instance integration test (Tidy started without a config, so the wizard was open when the test sent `WM_CLOSE`).

### D-053 Popup position from the shell (M4)
- **Decision:** `Shell_NotifyIconGetRect` gives the icon's rectangle; `CalculatePopupWindowPosition(TPM_WORKAREA | TPM_VERTICAL)` places the popup next to it, flipping to stay on screen and off the taskbar. With the icon hidden, the popup opens at the corner of the work area under the mouse.
- **Reason:** Works for any taskbar edge, multiple monitors and DPI, with the same logic Windows uses for menus.

### D-054 One language for now (M4)
- **Decision:** The General tab has a language selector with English only. All strings, including dialog texts, are in `resources.rc`; a translation adds a `LANGUAGE` block, not code.
- **Reason:** SPEC.md 5.3 lists "language/units"; shipping a second language is out of scope for the lab, but the structure is ready. Sizes are shown in KB/MB/GB with 1024 steps, as Explorer does.

## M5 Extras and hardening

### D-055 Cleanup: one IFileOperation per file, recycle-only progress sink (M5)
- **Decision:** Each file is sent to the Recycle Bin with its own `IFileOperation` (`FOF_NO_UI | FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE`). A progress sink returns an error from `PreDeleteItem` when the flags lack `TSF_DELETE_RECYCLE_IF_POSSIBLE`, i.e. when the shell would destroy the file instead (no Recycle Bin on that drive, file larger than the bin). `PostDeleteItem` confirms recycling only when a new Recycle Bin item was created.
- **Reason:** FR-C2 "never deletes permanently". Refusing an item in `PreDeleteItem` cancels the rest of the same operation, so batching would let one unrecyclable file stop the whole run; per-file operations cost a little time on a background thread once a day.

### D-056 Cleanup runs only after a confirmed preview, at idle, and arms no timer otherwise (M5)
- **Decision:** A task runs unattended only if it is enabled *and* its preview was confirmed (`previewConfirmed`); changing its folder, pattern, age, recursion or the permanent option clears the confirmation. The daily run waits until the user has been idle for 2 minutes (`GetLastInputInfo`, supplied by the UI so `tidy_core` stays free of user32), otherwise it looks again in 10 minutes. The cleanup timer is armed only while such a task exists; with no task (the default) an idle Tidy has no timer. Files changed since the preview, or in use (exclusive open fails), are skipped.
- **Reason:** FR-C3 (preview before the first run, once a day at idle, also on start, skip files in use) without adding wake-ups for users who never enable cleanup.

### D-057 Permanent deletion is honoured only for the temp folder itself (M5)
- **Decision:** `deletePermanently` takes effect only if the task's expanded folder is the user's temporary folder (`GetTempPathW`, compared also by long name because %TEMP% often uses the 8.3 form). Subfolders of %TEMP% and any other folder are always recycled. The UI asks for confirmation when the option is turned on. Permanent removals are logged in history as "deleted", not undoable (FR-C4).
- **Reason:** FR-C2 allows the exception "for %TEMP%" only; interpreting it narrowly is the safe choice.

### D-058 Learning suggestions count each file once (M5)
- **Decision:** An unmatched file increments its extension's counter only the first time its (volume, file ID) is seen in a session; counters persist in `stats.json` (atomic save at the end of each batch). A suggestion appears when a counter reaches `suggestionThreshold` (default 5), the extension is not covered by any rule, and it has not been dismissed. "Create rule" adds `"<EXT> files" -> {Downloads}\<EXT> files`; "Don't ask again" stores the extension in `dismissedSuggestions`.
- **Reason:** FR-D5. A file that stays in Downloads and is edited would otherwise count again on every save.

### D-059 Known limitation: safe removal of a drive with a watched folder (M5)
- **Decision:** Tidy reacts to removed and returning volumes (the watch fails and is retried on `DBT_DEVICEARRIVAL` or every 60 s), but it does not register for `DBT_DEVTYP_HANDLE` query-remove notifications.
- **Reason:** Those notifications require a window handle per directory handle, which would pull user32 into `tidy_core` or add plumbing between the threads. Consequence: "Safely remove hardware" may report the drive as in use while Tidy watches a folder on it; pausing Tidy or unchecking the folder releases it. Recorded for the report.

## M6 Optimize and document

### D-060 Benchmarks run as a separate CI job (M6)
- **Decision:** The `bench` job in `.github/workflows/windows.yml` runs the SPEC.md section 10 benchmarks on `windows-2022` for commits whose message contains `[bench]`. `[bench-quick]` skips the two 10-minute idle runs. Every benchmark step runs even if an earlier one failed, and each writes its table to the job summary.
- **Reason:** The full job takes about 45 minutes, too long for every push. A `workflow_dispatch` trigger would need the workflow on the default branch first.
- **Consequence:** The numbers come from shared GitHub VMs, and the processor changes from run to run (AMD EPYC 7763, AMD EPYC 9V74 and Intel Xeon Platinum 8573C were seen, all 2 cores / 4 threads). Every table in BENCHMARKS.md names its run. Python 3.13 and watchdog are installed only in that job and never in the build.

### D-061 Watcher comparison: one harness for all three watchers (M6)
- **Decision:** Benchmark 3 runs Tidy's real engine in `tidy_watch` with a quiet period of 0. It reports the time from a file's creation time to the moment the watcher thread saw the event. The Python baselines report `time.time_ns()` in their callback minus the file's creation time. All three count each file once, at its first notification. Watchdog runs twice: with its default 1 s timeout and with 0.05 s.
- **Reason:** On Windows, watchdog 7.1.1 collects change buffers for `timeout` seconds after the first one arrives and only then dispatches them (`get_events` in `watchdog/observers/winapi.py`). Its 0 to 1 s latency is therefore a batching choice, not a limit of `ReadDirectoryChangesW`. The second run separates the two effects. With a 0.05 s timeout, watchdog's latency drops to about 63 ms, but it then wakes 20 times per second while idle. The idle cycle counts in BENCHMARKS.md show this.

### D-062 CPU is measured with cycle counters (M6)
- **Decision:** The benchmarks report CPU from `QueryProcessCycleTime` / `QueryThreadCycleTime`, converted to milliseconds with a calibration spin (`Get-CyclesPerMillisecond`). The tick-sampled `TotalProcessorTime` is shown next to it.
- **Reason:** Tick sampling charges whole 15.6 ms clock ticks to whichever thread is running. It misses short, timer-triggered work almost completely. For 1,000 files arriving one at a time, the cycle counters showed 1,163 ms of CPU while `TotalProcessorTime` showed 31 ms (OS_CONCEPTS.md section 17).

### D-063 Partial-download siblings are checked only for empty files (M6)
- **Decision:** The stability check looks for `<name>.part`, `.crdownload`, `.partial` and `.download` (D-029) only when the file is empty.
- **Reason:** The check exists for Firefox's placeholder, which is always empty. A file with data cannot be a placeholder; if it is still being written, the exclusive open already fails. This saves four failed name lookups per file. A test keeps a complete file with a stale `.part` next to it, and that file is moved.

### D-064 The worker's timer keeps default resolution (M6)
- **Decision:** `CREATE_WAITABLE_TIMER_HIGH_RESOLUTION` was considered and not used.
- **Reason:** A default-resolution timer may fire up to one clock tick (15.6 ms) late. The measured overhead beyond the quiet period, for files arriving one at a time, is 4 to 15 ms at p50 across runs, within the 50 ms budget. The p99 (20 to 141 ms) depends on the VM's disk flush, not on the timer. [Microsoft's documentation](https://learn.microsoft.com/en-us/windows-hardware/drivers/kernel/high-resolution-timers) notes that high-resolution timers make clock interrupts occur at a higher rate, at least temporarily, which costs power. That would happen during every quiet period.

### D-065 The first stability snapshot comes from the change records (M6)
- **Decision:** The watcher uses `ReadDirectoryChangesExW` with `ReadDirectoryNotifyExtendedInformation`. Each `FILE_NOTIFY_EXTENDED_INFORMATION` record carries the file's size, last-write time and attributes. The worker uses them as the "size and time at the last event" snapshot (FR-S3) and drops directories at once. Rescans use the values from the directory listing. If a file system rejects the extended class (FAT, exFAT, some network redirectors), that folder falls back to `ReadDirectoryChangesW`, and the worker queries the metadata itself as before.
- **Measured:** The snapshot stage fell from 296 to 309 ms per 1,000 files to 0, with 0 "changed" rechecks: the values in the records match what `GetFileAttributesExW` reports afterwards (test `Watcher_EventsCarrySizeAndLastWriteTime`).
- **Consequence:** `tidy.exe` needs Windows 10 version 1709 (October 2017) or later (`NTDDI_VERSION=NTDDI_WIN10_RS3`). Extended records are larger (about 88 bytes plus the name, against 12), so a 64 KB buffer holds about a third as many events. The 1,000-file bursts still had 0 overflows.

### D-066 Tidy's own files are written at normal priority (M6)
- **Decision:** `NormalPriorityScope` (`src/core/priority.h`) takes the worker out of background mode (`THREAD_MODE_BACKGROUND_END`) around Tidy's own bookkeeping I/O: the history line for each move, the group-commit flush with the stats save, and the log flush. It returns to `THREAD_MODE_BACKGROUND_BEGIN` immediately afterwards. Stability checks, moves and copies of user files keep very low I/O and memory priority.
- **Measured:** In background mode, each cached, appending `WriteFile` of one history line took 1.4 to 5 ms (1,397 to 4,977 ms per 1,000 lines). With `--no-throttle` the same lines took 7 to 11 ms in total. Setting `FileIoPriorityHintInfo` to normal on Tidy's own handles changed nothing (1,397 ms), so the delay follows the thread, not the handle, and that change was reverted. With the scope, the 1,000 lines take 8 to 11 ms in the default mode as well.

### D-067 The mover tries the rename first (M6)
- **Decision:** `MoveFileSafely` no longer resolves both volumes with `GetVolumePathNameW`, checks that the destination folder exists, or tests names before moving. It calls `MoveFileExW` without `MOVEFILE_COPY_ALLOWED`. `ERROR_NOT_SAME_DEVICE` switches to the copy path, `ERROR_PATH_NOT_FOUND` creates the destination folder once and retries, and `ERROR_ALREADY_EXISTS` tries the next free name.
- **Reason:** The file system makes these checks itself, atomically. Checking first cost several path lookups per file and still left a race. Duplicate detection, which must compare contents, still runs before the move. The settings window still shows "on another drive" from `CheckDestination` (FR-M1).

### D-068 Explorer is told about every move (M6)
- **Problem:** A user saw "ghost" icons on the desktop after Tidy moved files away. They disappeared only after pressing F5. Explorer learns about changes from its own file-system monitoring, which coalesces events and can miss changes made by other programs.
- **Decision:** After each batch, the worker sends one `SHChangeNotify(SHCNE_RENAMEITEM, SHCNF_PATHW | SHCNF_FLUSHNOWAIT, old, new)` per move, for up to 16 moves. Views of the source folder drop the item, and views of the destination add it. For larger batches it sends one `SHCNE_UPDATEDIR` per affected folder instead. Undo is reported the same way. `SHCNF_FLUSHNOWAIT` starts delivery without waiting for Explorer, so a hung Explorer cannot stall the worker.
- **Measured:** One `SHCNE_RENAMEITEM` costs 0.39 to 0.56 ms per move on CI. `SHCNE_DELETE` plus `SHCNE_CREATE` cost 0.79 to 1.22 ms, and one `SHCNE_UPDATEDIR` costs 0.36 to 0.50 ms.
- **Evidence:** `tests/integration/shell_notify.ps1` registers for shell-level notifications only (`SHCNRF_ShellLevel`). A plain `MoveFileEx` by the test produces none. Tidy's move produces the notification from the old path to the new one.
- **Not tested:** Whether the icon visibly disappears from a real desktop.

### D-069 Bursts are paced to 10 ms of worker CPU per 100 ms (M6)
- **Measured:** Before pacing, a burst of 1,000 files cost 0.71 to 0.86 s of CPU on the CI VMs. Same-volume renames alone take 0.34 to 0.65 ms each there (benchmark 2d), which puts a floor of 0.34 to 0.65 s under any organizer. At full speed, that was 30 to 83 % of one core while Tidy had work, against the 15 % budget.
- **Decision:** With throttling on (the default), the worker may use at most 10 ms of CPU in each 100 ms window. It measures this with its own cycle counter, converted with the processor's nominal clock rate from the registry (`~MHz`), or 2 GHz if that is missing. When the budget is used up, due files wait for the next window on the waitable timer. Waiting for the disk does not count against the budget. A single file uses about 1 ms, so files that arrive one at a time never wait. `--no-throttle` turns pacing off (benchmark A/B).
- **Result:** 12.5 % of one core while working in the final run (12 ms budget: 15.3 %, so the budget was lowered to 10 ms to leave room for the watcher thread). Without pacing, 56.7 % in the same run.
- **Consequence:** A 1,000-file burst finishes several seconds later (4.8 s instead of 2.1 s from first file to last move). Organize-existing runs as one command and is not paced: the user asked for it after seeing a preview.

### D-070 JSON code split into value, parser and writer (M6)
- **Decision:** `json_parse.cpp` (367 lines) holds the parser, `json_write.cpp` (166 lines) the writer, and `json.cpp` (105 lines) the `Value` type.
- **Reason:** SPEC.md section 2 asks for a custom parser of "under about 400 lines". The former single 610-line file mixed all three. Behaviour is unchanged, and the same tests cover it.

### D-071 Session summary and stage timing (M6)
- **Decision:** On exit, the engine logs one `session:` line. It lists the counters (moved, failed, in-use retries, changed rechecks, overflows, pacing waits, dropped events) and the wall time per pipeline stage, measured with `QueryPerformanceCounter` around each stage.
- **Reason:** `tools/bench_burst.ps1` uses this line to show where a burst spends its time. Each measurement is two counter reads per stage, about 50 ns. This instrumentation found the background-mode write delay (D-066) and the cost of the shell notifications (D-068).
- **Related:** The UI's move-notification check now reads one history entry per engine change instead of fifty. During a burst it runs once per batch.
