# Demo script

A 10 to 15 minute live demonstration for the lab presentation. It shows what Tidy does
for a user and the operating-system mechanisms behind each step. Everything runs in a
throw-away folder, so your real Downloads and settings are not touched.

## Before the demo

1. Build: `.\build.ps1` (or download the `tidy-exe` artifact from a green CI run).
2. Exit any running Tidy (tray icon > Exit). Only one Tidy runs per session.
3. Optional: open Task Manager (Details tab, add the "Memory (private working set)",
   "Threads" and "Handles" columns) and Sysinternals Process Explorer.
4. In a PowerShell window in the repository folder:
   `.\tools\demo.ps1 -Exe build\release\bin\tidy.exe`

The script copies `tidy.exe` to `%TEMP%\TidyDemo`, writes a `config.json` that watches
`%TEMP%\TidyDemo\Downloads`, starts Tidy with `--portable` and waits for Enter before each
step. It deletes the folder at the end. `-NoPause` runs it unattended; CI does that on
every push and fails if any step goes wrong.

## Steps

| # | What the audience sees | What to explain | Reference |
|---|---|---|---|
| 1 | A `report.pdf.crdownload` grows for 3 s, is renamed to `report.pdf`, and 1.5 s later appears in `Sorted\Documents`. | `ReadDirectoryChangesW` on an I/O completion port reports the rename; partial-download names are ignored; the 1.5 s quiet period is a waitable timer, not a sleep loop. | OS_CONCEPTS 9, 10 |
| 2 | `photo.png` is held open without sharing for 6 s. It stays in Downloads, then moves a moment after it is released. | "Is it finished?" is answered by the file system: an exclusive open (share mode 0) fails with a sharing violation while another handle is open. Retries back off 1.5 s, 3 s, 6 s, ... | OS_CONCEPTS 11 |
| 3 | A second `report.pdf` becomes `report (1).pdf`; the first is untouched. | No `MOVEFILE_REPLACE_EXISTING`: the file system itself refuses to replace, so a race cannot overwrite. | OS_CONCEPTS 12, D-034 |
| 4 | `tool.zip` with a `Zone.Identifier` stream goes to `Sorted\From github.com`. | NTFS alternate data streams; the browser's Mark of the Web records the source; a rename keeps the stream. | OS_CONCEPTS 14 |
| 5 | 300 files appear at once; all 300 are sorted. | One completion port and one worker handle any number of files; events are coalesced per path; an overflow would trigger a rescan. | OS_CONCEPTS 9, BENCHMARKS |
| 6 | Click the tray icon: the popup lists recent moves with Undo. Undo one. Then Settings > Activity. | `history.jsonl` with group commit; undo moves back without overwriting (`(restored)` names on conflict). | OS_CONCEPTS 13 |
| 7 | Tray menu > Hide tray icon. Press Ctrl+Alt+T: the popup returns and offers to show the icon. | `RegisterHotKey` works without any window being visible; a relaunch finds the running instance through a named mutex and posts it a message. | OS_CONCEPTS 1, 6 |
| 8 | The script prints Tidy's private working set, threads, handles, and the CPU cycles each thread uses in 10 idle seconds. `tidy-worker` and `tidy-watcher` show 0; threads that start in `ntdll.dll` are Windows thread-pool threads, not Tidy's. | Three threads all blocked in kernel waits; EcoQoS and background mode; working-set trim after windows close. | OS_CONCEPTS 2, 15, 16 |

## Optional extras

- **Cross-volume move.** In Settings > Rules, point a rule at a folder on another drive
  (a USB stick works). The rule editor warns that moves will be copies; the log line
  shows `copy+delete` instead of `rename`, and the time grows with the file size
  (BENCHMARKS.md, benchmark 4).
- **First-run wizard.** Delete `%TEMP%\TidyDemo\config.json` while Tidy is not running
  and start `%TEMP%\TidyDemo\tidy.exe --portable`: the three-page wizard appears and
  nothing moves until it is finished.
- **Corrupt settings.** Write garbage into `config.json` and start Tidy: the file is
  kept as `config.json.corrupt-<time>`, defaults are used, and the problem is logged.
- **Idle proof.** In Process Explorer, open Tidy's Threads tab: `tidy-worker` and
  `tidy-watcher` show no cycles delta while nothing happens. Or run
  `.\tools\measure_idle.ps1 -Exe build\release\bin\tidy.exe -Seconds 60`.
- **Organize existing files.** Put a few files into the demo Downloads folder while
  Tidy is paused (tray menu > Pause), then tray menu > Organize existing files: a
  preview lists every planned move before anything happens.
