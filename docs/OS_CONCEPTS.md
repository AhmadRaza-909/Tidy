# Operating-system concepts in Tidy

Explanations for the lab report. Each section names the concept, shows where Tidy uses
it, and points to the code. Measured numbers are in docs/BENCHMARKS.md.

## 1. Kernel objects, handles and named-object namespaces (M0)

A mutex, an event, a thread or an open file is a **kernel object**: a structure in
kernel memory managed by the object manager. A process never touches it directly. It
holds a **handle**, an index into its own handle table, and every handle adds a
reference to the object. `CloseHandle` drops the reference; the object is destroyed when
the last reference goes away. That includes the implicit close when a process exits or
crashes.

Objects can have names in the object manager's namespace. Named objects created by
desktop applications live under `\Sessions\<n>\BaseNamedObjects`, one directory per
Windows session, which is what the `Local\` prefix selects. `Global\` would select the
machine-wide directory.

**In Tidy:** the single-instance guard (`src/ui/single_instance.cpp`) calls
`CreateMutexW(L"Local\\Tidy.Instance.{GUID}")`. If the name already exists, the call
opens the existing object and sets `ERROR_ALREADY_EXISTS`, so the second `tidy.exe`
knows it is second. Tidy never waits on the mutex; only its existence matters. A lock
file could be left behind by a crash and need cleanup logic. This mutex disappears with
the process, because the kernel closes all of a dead process's handles.

## 2. Waiting instead of polling, and why idle CPU is 0 % (M0)

Mutexes, events, threads, processes, waitable timers and (from M1) I/O completion ports
are **dispatcher objects**: they are either signaled or not. When a thread calls
`WaitForSingleObject` or `WaitForMultipleObjects` on objects that are not signaled, the
kernel puts it in the **waiting** state and removes it from the scheduler's ready
queues. A waiting thread is never chosen to run, so it uses no CPU time at all. When
another thread signals the object (`SetEvent`), the kernel moves the waiter back to
**ready**, and it runs when the scheduler picks it.

A polling loop (`while (!done) { Sleep(100); check(); }`) wakes up ten times a second
whether there is work or not. Each wake-up costs a context switch, keeps the CPU from
reaching deep idle states, and adds up to 100 ms of latency.

**In Tidy:** each thread has exactly one blocking point. The UI thread blocks in
`GetMessageW`, and the worker in `WaitForMultipleObjects({stop, logPending}, INFINITE)`
(`src/core/engine.cpp`).

**Measuring it.** `QueryThreadCycleTime` reads a per-thread cycle counter that the
kernel updates on every context switch. In the M0 CI measurement, both Tidy threads
used exactly **0 cycles** in a 60 s idle window: the scheduler never ran them. The
coarser `TotalProcessorTime` (what Task Manager uses) is charged per clock tick of about
15.6 ms, and it reads 0.0 ms. The few hundred thousand cycles the whole process did use
belong to Windows' own loader thread-pool threads, which exit after an idle timeout
(docs/BENCHMARKS.md).

## 3. Events: auto-reset, manual-reset, and the lost wake-up (M0)

- A **manual-reset** event stays signaled until someone calls `ResetEvent`. Every
  waiter is released. Tidy uses it for "stop" (the worker must see it on every later
  wait) and for the single-instance "ready" flag.
- An **auto-reset** event releases one waiter and then clears itself. Tidy uses it for
  "log lines are pending".

The classic bug with signaling is the **lost wake-up**: the consumer checks "queue
empty", the producer adds an item and signals, then the consumer starts waiting and
sleeps forever. Tidy's logger (`src/core/log.cpp`) avoids it in two ways. The producer
decides whether to signal ("queue was empty before my line") under the same lock the
consumer holds when it takes the whole queue. And because an event remembers that it
was signaled, a signal sent before the consumer starts waiting is not lost. The unit
test `Logger_SignalsPendingEventOnlyWhenQueueBecomesNonEmpty` checks the exact
behavior, and `Logger_ConcurrentWritersLoseNothing` writes 8,000 lines from four
threads with a concurrent flusher and counts them.

## 4. Slim reader/writer locks (M0)

Windows offers several mutual-exclusion tools:

| Tool | Kernel object? | Cost when uncontended | Cross-process |
|---|---|---|---|
| Mutex (`CreateMutexW`) | yes | system call | yes (named) |
| Critical section | lazily (an event for contention) | user-mode interlocked operation | no |
| SRW lock (`SRWLOCK`) | no | one interlocked operation | no |

An SRW lock is a single pointer-sized value. Acquiring a free lock is one atomic
compare-and-swap in user mode, with no system call. Only when there is contention does
the thread block in the kernel, using a keyed event. SRW locks also have a shared
(reader) mode. Tidy guards the log queue with one and never holds it during disk I/O, so
a thread that logs never waits for the disk (lock order: docs/ARCHITECTURE.md).

## 5. Thread priority and background mode (M0)

The scheduler picks the highest-priority ready thread. Besides CPU priority, Windows
schedules two other resources by priority: **I/O priority** (the order in which disk
requests are serviced) and **memory priority** (which pages are trimmed first when
memory is short). `SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN)`
lowers the thread's resource scheduling priorities: its file I/O gets very low priority
and its pages low memory priority. Foreground applications therefore get the disk first
while Tidy moves files. A thread can only put itself in background mode, which is why
the call is the first thing the worker does (`Engine::Run`). Benchmark 5 (M6) measures
the effect.

## 6. Window messages, broadcasts, UIPI and the foreground lock (M0)

Every thread that creates a window gets a **message queue**. `PostMessageW` puts a
message into the queue of the thread that owns the target window and returns at once.
That works across processes, which makes it the simplest IPC mechanism on the desktop.
`GetMessageW` blocks until a message arrives (section 2).

- **Broadcasts.** Explorer announces a new taskbar by broadcasting the registered
  message `TaskbarCreated` to all *top-level* windows. Message-only windows are not
  top-level, so they never hear it. Tidy therefore owns a hidden top-level window
  (DECISIONS.md D-002) and re-adds its tray icon when the message arrives.
- **User Interface Privilege Isolation (UIPI).** A process at a lower integrity level
  may not post most messages to a window of a higher-integrity process. If Tidy were
  ever started elevated, Explorer (medium integrity) could not deliver `TaskbarCreated`.
  `ChangeWindowMessageFilterEx` allows exactly the two messages Tidy needs.
- **Foreground lock.** Windows does not let a background process bring its window to
  the front, which stops programs from stealing focus. The process the user just
  started may set the foreground. A second `tidy.exe` hands that right to the running
  instance with `AllowSetForegroundWindow(pid)` before posting the "show" request.

## 7. Appending to a file, share modes and the system cache (M0)

`CreateFileW` takes both the **access** the caller wants and the **share mode** it
grants to others. A later open succeeds only if both sides agree. Tidy opens its log
with `FILE_APPEND_DATA` (append only, no overwrite of existing bytes) and shares it for
reading and deletion, not writing. You can watch the log with a text viewer while Tidy
runs, but a second writer is refused. M2 relies on the same mechanism in reverse:
opening a download with share mode 0 fails with `ERROR_SHARING_VIOLATION` while the
browser still has it open.

A synchronous `WriteFile` returns once the data is in the **system file cache**. The
cache manager's lazy writer flushes dirty pages to disk a little later. The data is safe
if Tidy crashes, because it is already in kernel memory, but not if the power fails
before the flush. `FlushFileBuffers` forces the flush and costs a disk round trip. The
log does not need that (D-007). The undo history in M3 will, because losing an undo
record is worse than a slower write.

Renaming a file on the same volume (`MoveFileExW`, used for log rotation) changes only
directory entries. It takes the same time for 1 KB or 1 GB, which is the core of the M2
"same-volume rename vs cross-volume copy" benchmark.

## 8. Process startup and memory accounting (M0)

When `CreateProcess` runs, the kernel creates the process object and stamps its
**creation time**. The loader then maps `tidy.exe` and its DLLs, runs their
initialization, starts the C runtime and finally calls `wWinMain`. Tidy reports startup
as *now minus creation time* (`GetProcessTimes`), so the number includes all of that.
M0 measures about 20 ms to "tray icon up" on the CI VM.

Three memory numbers matter, and they are often confused:

- **Working set:** all physical pages currently mapped into the process. This includes
  pages of system DLLs that are shared with every other process (about 6 MB of Tidy's
  7 MB).
- **Private working set:** only the resident pages that belong to Tidy alone. Task
  Manager shows this as "Memory", and SPEC.md's 8 MB budget applies to it. M0 measures
  under 1 MB.
- **Private bytes / commit:** private memory Tidy has reserved against the page file,
  resident or not.

Statically linking the C runtime (`/MT`) puts the CRT inside `tidy.exe`. Its code pages
are then shareable image pages, and there is no `vcruntime140.dll` to install.
`build.ps1` checks that no CRT DLL is imported.

## 9. Asynchronous I/O and I/O completion ports (M1)

Windows I/O is asynchronous at heart. Every request is an I/O Request Packet (IRP) that
travels down the driver stack, and a driver may complete it much later. A *synchronous*
`ReadFile` simply waits for that completion. With `FILE_FLAG_OVERLAPPED`, the call returns
immediately (`ERROR_IO_PENDING`) and the caller learns about completion later.

An **I/O completion port** is a kernel queue for those completions. Handles are
associated with the port (`CreateIoCompletionPort(handle, port, key, 0)`). When any I/O on
them finishes, the kernel queues a completion packet: bytes transferred, the
`OVERLAPPED` pointer and the handle's key. Threads block in `GetQueuedCompletionStatus`
until a packet arrives. The port also limits how many of its threads run at once (its
concurrency value), which is how servers avoid context-switch storms. Tidy uses
concurrency 1 and one thread.

**In Tidy (`src/core/watcher.cpp`):** each watched folder is a directory handle with one
outstanding `ReadDirectoryChangesW`. The file system driver (NTFS, ReFS, the SMB redirector)
keeps a notification list per handle. When a file in the folder is created, renamed,
resized or written, the driver copies a `FILE_NOTIFY_INFORMATION` record into the buffer
and completes the IRP. One watcher thread waits on the port for all folders at once, so 1
or 20 folders cost the same single thread. `PostQueuedCompletionStatus` lets other threads
put their own packets into the same queue (add folder, remove folder, stop). The watcher
therefore has exactly one place where it blocks.

**Extended records (M6).** `ReadDirectoryChangesExW` with
`ReadDirectoryNotifyExtendedInformation` makes the file system add each file's size,
last-write time and attributes to its record (`FILE_NOTIFY_EXTENDED_INFORMATION`). The
driver already has these values in memory when it reports the change, so asking for
them costs nothing extra. Before, the worker queried every changed file once per batch
with `GetFileAttributesExW`: one more trip through the I/O manager and the file-system
filter drivers per file, about 0.3 ms on the CI machines. A folder on a file system
without extended records (FAT, exFAT) falls back to the classic call (D-065).

**Buffer lifetime and cancellation.** The `OVERLAPPED` structure and the buffer belong to
the kernel until the request completes. Freeing them earlier corrupts memory. To stop
watching, Tidy calls `CancelIoEx`; the cancelled request still completes on the port
(with `ERROR_OPERATION_ABORTED`), and only then is the folder object freed.

**Overflow.** Between two reads, changes collect in a kernel buffer of the size passed to
the first call. If more changes arrive than fit, the details are thrown away, and the next
read completes with `ERROR_NOTIFY_ENUM_DIR` (or zero bytes). Tidy then rescans the folder
(FR-W5). A test reproduces this deterministically by suspending the idle watcher thread
while 1,000 files are created (DECISIONS.md D-025).

**Polling vs notification.** A polling organizer lists the folder every second. That costs
a directory enumeration per second, even when nothing changes, adds up to a second of
latency, and on a laptop prevents the CPU from staying in deep idle states. With
completion ports, an idle Tidy has no runnable thread and no armed timer. The M1 test
measures 0 CPU cycles on both engine threads over 2 s (docs/BENCHMARKS.md).

## 10. Timers and debouncing (M1)

A browser writes a download in thousands of small writes, and each write may produce a
notification. Tidy must act once, after the file is finished. The worker keeps one entry
per path (`PendingSet`). Every event pushes that entry's deadline to *now + quiet period*
(1.5 s by default). A **waitable timer** is armed for the earliest deadline only. When it
fires, every entry whose deadline has passed goes to the stability check. If nothing is
pending, the timer is cancelled, so an idle Tidy has no timer at all. A waitable timer is
a dispatcher object like an event (section 2). The worker waits on it together with
everything else in one `WaitForMultipleObjects` call, so there are no sleep loops and no
extra thread.

## 11. File sharing and locking: "is the download finished?" (M2)

Windows does not have advisory locks for whole files. Instead, every `CreateFileW` states
which access it wants (read, write, delete) and which access it **shares** with others.
The I/O manager checks each new open against every existing open of the same file. An
open is refused with `ERROR_SHARING_VIOLATION` if its access is not shared by an existing
handle, or if an existing handle's access is not allowed by the new open's share mode.
(Byte-range locks with `LockFileEx` also exist; they are a separate mechanism.)

Tidy turns this into a completeness test (`src/core/stability.cpp`). It opens the file
with `GENERIC_READ` and share mode **0**, which shares nothing. The open succeeds only if
no other handle has read, write or delete access. A browser still writing the download,
a copy still in progress, or an antivirus scanner reading it all hold such handles, so
the open fails and Tidy retries with exponential backoff (1.5 s, 3 s, 6 s, ... 60 s).
Handles opened only for attributes, such as Explorer reading the file size, do not count,
so they do not block Tidy.

The size/time comparison catches writers that open and close the file repeatedly: between
two bursts the file is momentarily unlocked, but its size has changed since the last event.

## 12. Moving a file: rename vs copy (M2)

On NTFS, a file's data lives in clusters described by its Master File Table record, and
a folder is an index of names pointing to MFT records. **Moving within a volume** only
removes the name from one index and adds it to another. It is one metadata transaction,
logged by the NTFS journal, and takes the same few microseconds for a 1 KB or a 100 GB
file. The file keeps its ID, security descriptor, alternate data streams and timestamps.

**Moving to another volume** cannot work like that, because MFT records are per volume.
`MoveFileWithProgressW` with `MOVEFILE_COPY_ALLOWED` creates a new file on the target,
copies every stream (including `Zone.Identifier`), attributes and timestamps, and then
deletes the source. Its cost grows with the file size. Tidy adds three safety points:
- `MOVEFILE_WRITE_THROUGH` makes the copy reach the disk before the source is deleted.
- The progress routine checks the size of the main data stream before the API deletes the
  source, and cancels on a mismatch (FR-M4).
- The routine also cancels when Tidy shuts down. A cancelled copy removes the partial
  target and keeps the source intact.

Both kinds of move are **create-if-absent**: without `MOVEFILE_REPLACE_EXISTING`, the call
fails if the target name exists. Tidy never passes that flag for user files, so "never
overwrite" is enforced by the file system itself rather than by a check that could race
with another program (DECISIONS.md D-034).

## 13. Crash-safe persistence (M3)

A file write passes through several layers before it is safe:
1. `WriteFile` copies the data into the **system file cache**. If Tidy crashes, the data is
   still written later.
2. The cache manager's lazy writer flushes dirty pages to the disk a few seconds later.
   `FlushFileBuffers` forces this flush (and the device's own write cache) for one file.
3. Only after the flush does the data survive a power loss.

Tidy uses three techniques:
- **Write to a temporary file, then rename** (config.json, stats.json). The new content is
  written to `config.json.tmp` and flushed. Then `MoveFileExW(..., MOVEFILE_REPLACE_EXISTING |
  MOVEFILE_WRITE_THROUGH)` swaps the name. NTFS logs the rename as one metadata transaction,
  so after any crash the name points to either the complete old file or the complete new
  one. This is the same idea databases call a commit point.
- **Append-only journal** (history.jsonl). Records are only ever added at the end
  (`FILE_APPEND_DATA`). A crash can at worst leave a partial last line, which the loader
  recognizes as invalid JSON and skips.
- **Group commit.** Flushing after every record would cost one disk round trip per moved file.
  Tidy flushes once per batch instead (DECISIONS.md D-040), trading at most one batch of
  undo records on a power cut for a much faster burst.

## 14. NTFS alternate data streams and the Mark of the Web (M3/M5)

An NTFS file can hold more than one stream of data. The unnamed stream is what programs
normally read. Named streams are addressed as `file.ext:name` and are invisible to Explorer
and `dir` (except `dir /r`). They are copied along with the file by `CopyFile`/`MoveFile`
across NTFS volumes, and lost when copying to FAT32.

When a browser saves a download, it calls the Windows Attachment Manager, which writes a
`Zone.Identifier` stream: a small INI text with `ZoneId=3` (Internet), the page the user was
on (`ReferrerUrl`) and the file's address (`HostUrl`). This is the "Mark of the Web" behind
SmartScreen and Office Protected View. Tidy reads it with an ordinary
`CreateFileW(L"...\\tool.zip:Zone.Identifier")` to support rules like "files from github.com
go to Documents\Dev" (FR-Z1/Z2). It reads the stream lazily, only for files that reach a
rule with a domain condition.

## 15. Working sets, trimming and why closed windows matter (M4)

A process's **working set** is the set of its virtual pages that are currently mapped to
physical memory. The memory manager adds pages on demand (page faults) and removes them
when memory is needed elsewhere or when asked. Removed pages that are still valid go to
the **standby list**; touching them again is a cheap "soft fault" with no disk I/O.

Opening the settings window loads common-controls code, creates list views, GDI objects
and heap allocations. When the window is destroyed, the heap memory is freed but its pages
can stay in the working set. Tidy calls `SetProcessWorkingSetSize(process, -1, -1)` after
the last window closes. That empties the working set, and only the pages Tidy actually
touches afterwards come back. Measured on CI: 1,284 KB idle, 1,720 KB with settings open,
404 KB after closing. The idle number is higher than the post-trim one because startup
code pages are still resident; the trim shows how little Tidy really needs while waiting.

## 16. Quality of service: EcoQoS and background mode together (M4)

Two independent mechanisms keep Tidy out of the way:
- **EcoQoS** (`SetProcessInformation(ProcessPowerThrottling, EXECUTION_SPEED)`) tells the
  Windows 11 scheduler that this process's work is not latency-sensitive. Its threads may
  run on efficiency cores at a lower clock, which saves energy. Tidy turns it off while one
  of its windows is open, so the UI stays responsive.
- **Background mode** (`THREAD_MODE_BACKGROUND_BEGIN`, section 5) lowers the worker
  thread's I/O and memory priority. Its file moves wait behind the user's foreground I/O.

Benchmark 5 (M6) measures their combined effect on a foreground task.

**What background mode costs (M6).** Background mode applies to *all* I/O the thread
issues, including tiny cached writes to Tidy's own files. In background mode, appending
one history line took 1.4 to 5 ms, against about 10 µs at normal priority, and setting a
normal priority hint on the file handle (`FileIoPriorityHintInfo`) did not change that.
Tidy therefore leaves background mode around its bookkeeping writes and returns to it
immediately (`NormalPriorityScope`, D-066). The work on user files keeps the low priority.

**Pacing (M6).** Priority only decides who runs when two threads want the CPU. On an
otherwise idle machine a burst of 1,000 files still kept the worker at 50 to 80 % of a
core for about a second. Tidy also limits itself: the worker may use 10 ms of CPU per
100 ms window, measured with its cycle counter (section 17), and files that are due wait
for the next window on the waitable timer (D-069). This is a duty cycle, not polling:
the timer is armed only while files are waiting.

## 17. CPU accounting: clock ticks vs cycle counters (M6)

Windows keeps two kinds of CPU accounting per thread:
- **CPU time** (`GetThreadTimes`, `GetProcessTimes`, .NET `TotalProcessorTime`, Task
  Manager's "CPU time"). The clock interrupt fires every 15.6 ms by default; at each tick
  the kernel charges the whole tick to whichever thread is running on that processor.
  The figure is a statistical sample, not a measurement.
- **Cycle time** (`QueryThreadCycleTime`, `QueryProcessCycleTime`). On every context
  switch the kernel reads the processor's time-stamp counter and adds the cycles the
  outgoing thread used. This is exact.

Sampling works well for threads that run for many ticks. It fails for work that is
*triggered by* the clock. Tidy's worker sleeps on a waitable timer; the timer expires at
a clock tick, the worker wakes right after the interrupt, moves one file in well under a
millisecond and blocks again long before the next tick. The sampler almost never sees
it running. Measured on CI (benchmark 2, 1,000 files one every 20 ms): the cycle
counters showed 2.7 billion cycles, 1,163 ms of CPU at the calibrated 2.33 million
cycles per ms; `TotalProcessorTime` reported **31 ms**, 37 times less. For the same
1,000 files created at once, where the worker runs continuously for seconds, both
methods agree (851 ms vs 859 ms).

The same effect lets a polling program look idle in Task Manager while it wakes up
hundreds of times per second. Tidy's benchmarks therefore report cycles, converted to
time with a calibration spin (`Get-CyclesPerMillisecond` in `tools/TidyTest.psm1`), and
show the tick-sampled figure next to it. The idle claim "0 cycles on Tidy's threads"
uses the exact counter, so it cannot be an artefact of sampling (DECISIONS.md D-062).

## 18. Shell notifications: why the desktop showed "ghost" icons (M6)

Two notification systems are involved when a file disappears from a folder that
Explorer shows:

1. **File-system notifications** come from the file-system driver, the same mechanism
   Tidy's watcher uses (section 9). Explorer's views can register for them through
   `SHChangeNotifyRegister` with `SHCNRF_InterruptLevel`. In practice, Explorer does not
   always pick up changes made by other programs this way: deleted files stay visible on
   the desktop until F5, a long-standing report
   ([example](https://stackoverflow.com/questions/9986869/force-the-icons-on-the-desktop-to-refresh-after-deleting-items-or-stop-an-item)).
2. **Shell notifications** are events that programs report explicitly with
   [`SHChangeNotify`](https://learn.microsoft.com/en-us/windows/win32/api/shlobj_core/nf-shlobj_core-shchangenotify)
   (`SHCNE_RENAMEITEM`, `SHCNE_DELETE`, `SHCNE_UPDATEDIR`, ...). Explorer's own file
   operations report changes this way, so files moved with Explorer do not leave
   stale icons behind.

Tidy used to rely on the first system only, and a user saw moved files stay on the
desktop until F5. Since M6 the worker sends one `SHCNE_RENAMEITEM` per move after each
batch, or a folder refresh for large batches (D-068). The integration test
`tests/integration/shell_notify.ps1` registers for *shell-level* notifications only. It
shows that a plain `MoveFileEx` produces none, while Tidy's move produces a rename from
the old path to the new one.

Two details matter for a background program:
- `SHCNF_FLUSHNOWAIT` starts delivery to Explorer but does not wait for it.
  `SHCNF_FLUSH` would block the worker whenever Explorer is busy or hung.
- Each call costs about 0.35 to 0.56 ms on the CI machines, because the shell converts
  both paths into item ID lists and passes the event to Explorer. One rename event costs
  half as much as a delete plus a create, and bursts are capped at 16 events per batch.
