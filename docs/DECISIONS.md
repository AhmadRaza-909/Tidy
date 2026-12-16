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
