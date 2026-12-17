#include "core/engine.h"

#include "core/path.h"
#include "core/paths.h"
#include "core/priority.h"
#include "core/scan.h"
#include "core/text.h"

#include <process.h>

#include <algorithm>

namespace tidy {
namespace {

constexpr wchar_t kTag[] = L"engine";

// Burst pacing (D-069): with throttling on, the worker may use at most
// kBudgetMs of CPU time in every kWindowMs window, measured with its exact
// cycle counter (QueryThreadCycleTime). When the budget is used up, files
// that are due wait on the waitable timer until the window ends. With the
// watcher thread's share on top, Tidy then stays under 15 % of one core
// during a burst, while a single file, or files arriving one at a time,
// never wait. Waiting for the disk does not count against the budget.
constexpr std::uint64_t kBudgetMs = 10;
constexpr std::uint64_t kWindowMs = 100;

std::uint64_t ThreadCycles() {
    ULONG64 cycles = 0;
    QueryThreadCycleTime(GetCurrentThread(), &cycles);
    return cycles;
}

// Cycle counter rate. On current processors the counter behind
// QueryThreadCycleTime ticks at the nominal clock rate, which Windows records
// at boot under CentralProcessor\0 "~MHz". 2 GHz if unknown (a smaller,
// stricter budget on faster processors).
std::uint64_t CyclesPerMs() {
    DWORD mhz = 0;
    DWORD size = sizeof(mhz);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                     L"~MHz", RRF_RT_REG_DWORD, nullptr, &mhz, &size) != ERROR_SUCCESS ||
        mhz < 100) {
        mhz = 2000;
    }
    return static_cast<std::uint64_t>(mhz) * 1000;
}

std::uint64_t Qpc() {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return static_cast<std::uint64_t>(now.QuadPart);
}

std::uint64_t NowFileTime() {
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    return FileTimeToU64(now.dwLowDateTime, now.dwHighDateTime);
}

std::uint64_t MicrosecondsSinceProcessStart() {
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) {
        return 0;
    }
    FILETIME now{};
    GetSystemTimePreciseAsFileTime(&now);
    const std::uint64_t start = FileTimeToU64(created.dwLowDateTime, created.dwHighDateTime);
    const std::uint64_t end = FileTimeToU64(now.dwLowDateTime, now.dwHighDateTime);
    return end > start ? (end - start) / 10 : 0;
}

std::wstring WithError(std::wstring message, unsigned long error) {
    message += L" (error ";
    AppendDecimal(message, error);
    message += L')';
    return message;
}

} // namespace

Engine::Engine(Logger& log, EngineOptions options)
    : log_(log), options_(std::move(options)), watcher_(queue_, options_.watchBufferBytes) {}

Engine::~Engine() {
    Stop();
}

unsigned long Engine::Start(const Settings& settings) {
    if (thread_ != nullptr) {
        return ERROR_SUCCESS;
    }
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    qpcFrequency_ = static_cast<std::uint64_t>(frequency.QuadPart);
    budgetCycles_ = kBudgetMs * CyclesPerMs();

    stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    commands_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    watching_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    // A synchronization (auto-reset) waitable timer: the worker's only clock.
    // Default resolution on purpose: it may fire up to one clock tick
    // (15.6 ms) late, which the latency budget allows; a high-resolution
    // timer would raise the clock interrupt rate during every quiet period
    // (D-064).
    timer_ = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
    if (stop_ == nullptr || commands_ == nullptr || watching_ == nullptr || timer_ == nullptr ||
        log_.PendingEvent() == nullptr || queue_.ReadyEvent() == nullptr) {
        const DWORD error = GetLastError();
        Stop();
        return error != ERROR_SUCCESS ? error : ERROR_INVALID_HANDLE;
    }
    if (options_.throttle) {
        SetEfficiencyMode(true);
    }
    // Resolved once: SHGetKnownFolderPath follows OneDrive/Group Policy redirection.
    const KnownFolders system = KnownFolders::FromSystem();
    knownFolders_ = options_.knownFolders;
    auto fill = [](std::wstring& mine, const std::wstring& theirs) {
        if (mine.empty()) {
            mine = theirs;
        }
    };
    fill(knownFolders_.downloads, system.downloads);
    fill(knownFolders_.desktop, system.desktop);
    fill(knownFolders_.documents, system.documents);
    fill(knownFolders_.pictures, system.pictures);
    fill(knownFolders_.videos, system.videos);
    fill(knownFolders_.music, system.music);
    protected_ = ProtectedLocations::FromSystem();
    cancelMoves_ = 0;
    history_ = std::make_unique<History>(
        options_.dataDir.empty() ? std::wstring() : JoinPath(options_.dataDir, L"history.jsonl"),
        settings.historyLimit);
    if (const unsigned long error = watcher_.Start(); error != ERROR_SUCCESS) {
        Stop();
        return error;
    }

    // The first command the worker runs: apply settings, open the folders.
    Post([this, initial = settings]() {
        if (const std::size_t skipped = history_->Load(); skipped != 0) {
            std::wstring message = L"history: skipped ";
            AppendDecimal(message, skipped);
            message += L" unreadable line(s)";
            log_.Write(LogLevel::Warn, kTag, message);
        }
        LoadStats();
        ApplyAllSettings(initial);
        std::wstring message = L"watching ";
        // Count from the worker's own state: the watcher thread's counter is
        // updated asynchronously and may not have caught up yet.
        const auto available = std::count_if(folders_.begin(), folders_.end(),
                                             [](const FolderState& f) { return f.available; });
        AppendDecimal(message, static_cast<std::uint64_t>(available));
        message += L" folder(s): startup_us=";
        AppendDecimal(message, MicrosecondsSinceProcessStart());
        log_.Write(LogLevel::Info, kTag, message);
        SetEvent(watching_);
    });

    const std::uintptr_t handle =
        _beginthreadex(nullptr, 0, &Engine::ThreadMain, this, 0, &threadId_);
    if (handle == 0) {
        const DWORD error = GetLastError();
        Stop();
        return error != ERROR_SUCCESS ? error : ERROR_NOT_ENOUGH_MEMORY;
    }
    thread_ = reinterpret_cast<HANDLE>(handle);
    return ERROR_SUCCESS;
}

void Engine::Stop(unsigned long timeoutMs) {
    bool clean = true;
    const bool wasRunning = thread_ != nullptr;
    if (thread_ != nullptr) {
        InterlockedExchange(&cancelMoves_, 1); // abort an in-flight cross-volume copy
        SetEvent(stop_);
        if (WaitForSingleObject(thread_, timeoutMs) == WAIT_OBJECT_0) {
            CloseHandle(thread_);
        } else {
            clean = false;
            log_.Write(LogLevel::Warn, kTag, L"worker thread did not stop in time");
        }
        thread_ = nullptr;
        threadId_ = 0;
    }
    if (clean) {
        watcher_.Stop();
        if (history_) {
            history_->Sync();
        }
        if (wasRunning) {
            LogSessionSummary();
        }
        for (HANDLE* h : {&stop_, &commands_, &watching_, &timer_}) {
            if (*h != nullptr) {
                CloseHandle(*h);
                *h = nullptr;
            }
        }
    }
    log_.Flush();
}

// One line per run for benchmarks and support: what the engine did and how
// often it had to wait or recover.
void Engine::LogSessionSummary() {
    const EngineStats s = Stats();
    std::wstring message = L"session: moved ";
    AppendDecimal(message, s.moved);
    message += L", failed ";
    AppendDecimal(message, s.failed);
    message += L", duplicates skipped ";
    AppendDecimal(message, s.skippedDuplicates);
    message += L", unmatched ";
    AppendDecimal(message, s.unmatched);
    message += L", in-use retries ";
    AppendDecimal(message, s.inUseRetries);
    message += L", changed rechecks ";
    AppendDecimal(message, s.changedRechecks);
    message += L", gave up (in use) ";
    AppendDecimal(message, s.gaveUpInUse);
    message += L", overflows ";
    AppendDecimal(message, s.overflows);
    message += L", burst pauses ";
    AppendDecimal(message, s.burstPauses);
    message += L", events dropped ";
    AppendDecimal(message, queue_.DroppedEvents());
    // Read after the worker has been joined, so the worker-only counters are final.
    const auto ms = [this](std::uint64_t ticks) { return ticks * 1000 / qpcFrequency_; };
    message += L"; worker ms: drain ";
    AppendDecimal(message, ms(stageTimes_.drain));
    message += L", snapshot ";
    AppendDecimal(message, ms(stageTimes_.snapshot));
    message += L", stability ";
    AppendDecimal(message, ms(stageTimes_.stability));
    message += L", match ";
    AppendDecimal(message, ms(stageTimes_.match));
    message += L", move ";
    AppendDecimal(message, ms(stageTimes_.move));
    message += L", record ";
    AppendDecimal(message, ms(stageTimes_.record));
    message += L" (history ";
    AppendDecimal(message, ms(stageTimes_.history));
    message += L", log ";
    AppendDecimal(message, ms(stageTimes_.log));
    message += L", notify ";
    AppendDecimal(message, ms(stageTimes_.notify));
    message += L"; history WriteFile ";
    AppendDecimal(message, history_ ? ms(history_->WriteTicks()) : 0);
    message += L"), shell ";
    AppendDecimal(message, ms(stageTimes_.shell));
    message += L" (";
    AppendDecimal(message, shell_.Sent());
    message += L" notifications)";
    message += L", flush ";
    AppendDecimal(message, ms(stageTimes_.flush));
    log_.Write(LogLevel::Info, kTag, message);
}

void Engine::ApplySettings(const Settings& settings) {
    Post([this, copy = settings]() { ApplyAllSettings(copy); });
}

void Engine::RetryUnavailableFolders() {
    Post([this]() { RetryDueFolders(true); });
}

bool Engine::WaitUntilWatching(unsigned long timeoutMs) const {
    return watching_ != nullptr && WaitForSingleObject(watching_, timeoutMs) == WAIT_OBJECT_0;
}

std::vector<FolderStatus> Engine::Folders() const {
    AcquireSRWLockShared(&statusLock_);
    std::vector<FolderStatus> copy = folderStatus_;
    ReleaseSRWLockShared(&statusLock_);
    return copy;
}

void Engine::SetEfficiencyMode(bool enabled) {
    if (!options_.throttle) {
        return; // --no-throttle (benchmarks): leave the default QoS alone
    }
    // EcoQoS (Windows 11; accepted and ignored by older Windows 10 builds):
    // the scheduler may run Tidy on efficiency cores at low clock speed.
    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    state.StateMask = enabled ? PROCESS_POWER_THROTTLING_EXECUTION_SPEED : 0;
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state));
}

void Engine::Post(std::function<void()> command) {
    AcquireSRWLockExclusive(&commandLock_);
    pendingCommands_.push_back(std::move(command));
    ReleaseSRWLockExclusive(&commandLock_);
    if (commands_ != nullptr) {
        SetEvent(commands_);
    }
}

unsigned __stdcall Engine::ThreadMain(void* self) {
    static_cast<Engine*>(self)->Run();
    return 0;
}

void Engine::Run() noexcept {
    SetThreadDescription(GetCurrentThread(), L"tidy-worker");
    if (options_.throttle) {
        // Very low I/O priority and low memory priority for all file work.
        // Only a thread can put itself into background mode.
        if (!SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN)) {
            log_.Write(LogLevel::Warn, kTag,
                       WithError(L"could not enter background mode", GetLastError()));
        }
    }
    log_.Write(LogLevel::Debug, kTag, L"worker thread started");

    const HANDLE waits[] = {stop_, commands_, queue_.ReadyEvent(), timer_, log_.PendingEvent()};
    constexpr DWORD kWaitCount = static_cast<DWORD>(sizeof(waits) / sizeof(waits[0]));
    for (;;) {
        ArmTimer();
        // The worker's only blocking point. Lower indexes win when several
        // objects are signaled, so stop and commands come first.
        const DWORD result = WaitForMultipleObjects(kWaitCount, waits, FALSE, INFINITE);
        if (result == WAIT_OBJECT_0) {
            break;
        }
        BeginWork();
        switch (result) {
        case WAIT_OBJECT_0 + 1:
            RunCommands();
            break;
        case WAIT_OBJECT_0 + 2:
            DrainEvents();
            break;
        case WAIT_OBJECT_0 + 3:
            timerDeadlineMs_ = 0; // fired: force ArmTimer to program the next deadline
            break;
        case WAIT_OBJECT_0 + 4:
            break; // log lines; flushed below
        default:
            log_.Write(LogLevel::Error, kTag, WithError(L"worker wait failed", GetLastError()));
            log_.Flush();
            return;
        }
        RetryDueFolders(false);
        ProcessDue();
        const std::uint64_t shellStart = Qpc();
        shell_.Flush(); // Explorer hears about this iteration's moves
        stageTimes_.shell += Qpc() - shellStart;
        {
            NormalPriorityScope io(options_.throttle); // Tidy's own log, not user files
            log_.Flush();
        }
        EndWork();
    }
    shell_.Flush();
    log_.Write(LogLevel::Debug, kTag, L"worker thread stopping");
    log_.Flush();
}

void Engine::BeginWork() {
    workStartCycles_ = ThreadCycles();
    const std::uint64_t now = NowMs();
    if (now - paceWindowStartMs_ >= kWindowMs) {
        paceWindowStartMs_ = now; // a new window with a full budget
        paceWorkCycles_ = 0;
    }
}

void Engine::EndWork() {
    paceWorkCycles_ += ThreadCycles() - workStartCycles_;
    workStartCycles_ = 0;
    if (options_.throttle && BudgetUsed() &&
        pending_.NextDueMs() < paceWindowStartMs_ + kWindowMs) {
        RestUntilNextWindow(); // files are due before the window ends: they wait for the next
    }
}

void Engine::RestUntilNextWindow() {
    const std::uint64_t resume = paceWindowStartMs_ + kWindowMs;
    if (resume > paceResumeMs_ && resume > NowMs()) {
        paceResumeMs_ = resume;
        AcquireSRWLockExclusive(&statusLock_);
        ++stats_.burstPauses;
        ReleaseSRWLockExclusive(&statusLock_);
    }
}

bool Engine::BudgetUsed() const {
    const std::uint64_t current = workStartCycles_ != 0 ? ThreadCycles() - workStartCycles_ : 0;
    return paceWorkCycles_ + current >= budgetCycles_;
}

void Engine::RunCommands() {
    std::vector<std::function<void()>> commands;
    AcquireSRWLockExclusive(&commandLock_);
    commands.swap(pendingCommands_);
    ReleaseSRWLockExclusive(&commandLock_);
    for (auto& command : commands) {
        command();
    }
}

void Engine::ArmTimer() {
    // While paused, pending files keep their place but must not wake the worker.
    std::uint64_t deadline = paused_ ? PendingSet::kNever : pending_.NextDueMs();
    if (deadline != PendingSet::kNever && options_.throttle) {
        deadline = std::max(deadline, paceResumeMs_); // burst pacing: wait for the next window
    }
    for (const FolderState& folder : folders_) {
        if (!folder.available) {
            deadline = std::min(deadline, folder.retryAtMs);
        }
    }
    deadline = std::min(deadline, NextPipelineDeadlineMs());
    if (deadline == timerDeadlineMs_) {
        return;
    }
    timerDeadlineMs_ = deadline;
    if (deadline == PendingSet::kNever) {
        CancelWaitableTimer(timer_); // nothing scheduled: sleep until an event arrives
        return;
    }
    const std::uint64_t now = NowMs();
    LARGE_INTEGER due{};
    // Negative = relative time in 100 ns units.
    due.QuadPart = deadline > now ? -static_cast<LONGLONG>((deadline - now) * 10000) : -1;
    SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE);
}

std::uint64_t Engine::NowMs() const {
    const std::uint64_t ticks = Qpc();
    return (ticks / qpcFrequency_) * 1000 + (ticks % qpcFrequency_) * 1000 / qpcFrequency_;
}

void Engine::Notify() {
    if (options_.observer != nullptr) {
        options_.observer->OnEngineChanged();
    }
}

// ---------------------------------------------------------------------------
// Folders
// ---------------------------------------------------------------------------

void Engine::ApplyFolders(const std::vector<WatchedFolder>& wanted) {
    std::vector<FolderState> next;
    std::vector<bool> kept(folders_.size(), false);
    std::vector<std::size_t> fresh;
    for (const WatchedFolder& folder : wanted) {
        if (!folder.enabled) {
            continue;
        }
        const std::wstring path = NormalizeFolderPath(folder.path);
        if (path.empty()) {
            log_.Write(LogLevel::Warn, kTag, L"ignoring invalid watched folder: " + folder.path);
            continue;
        }
        if (RefuseWatchedFolder(path)) {
            continue;
        }
        const bool duplicate = std::any_of(next.begin(), next.end(), [&](const FolderState& f) {
            return EqualsIgnoreCase(f.path, path);
        });
        if (duplicate) {
            continue;
        }
        bool reused = false;
        for (std::size_t i = 0; i < folders_.size(); ++i) {
            if (!kept[i] && EqualsIgnoreCase(folders_[i].path, path) &&
                folders_[i].config.recursive == folder.recursive) {
                kept[i] = true;
                FolderState state = std::move(folders_[i]);
                state.config = folder;
                next.push_back(std::move(state));
                reused = true;
                break;
            }
        }
        if (!reused) {
            FolderState state;
            state.id = nextFolderId_++;
            state.config = folder;
            state.path = path;
            fresh.push_back(next.size());
            next.push_back(std::move(state));
        }
    }
    for (std::size_t i = 0; i < folders_.size(); ++i) {
        if (!kept[i]) {
            if (folders_[i].available) {
                watcher_.Remove(folders_[i].id);
            }
            pending_.RemoveFolder(folders_[i].id);
            log_.Write(LogLevel::Info, kTag, L"stopped watching " + folders_[i].path);
        }
    }
    folders_ = std::move(next);
    for (const std::size_t index : fresh) {
        OpenFolder(folders_[index]);
    }
    PublishFolders();
}

void Engine::OpenFolder(FolderState& folder) {
    unsigned long serial = 0;
    const unsigned long error =
        watcher_.Add(WatchSpec{folder.id, folder.path, folder.config.recursive}, &serial);
    if (error != ERROR_SUCCESS) {
        MarkUnavailable(folder, error, false);
        return;
    }
    const std::uint64_t since = folder.unavailableSince;
    folder.available = true;
    folder.error = 0;
    folder.volumeSerial = serial;
    folder.armedFileTime = NowFileTime();
    folder.retryAtMs = PendingSet::kNever;
    folder.unavailableSince = 0;
    log_.Write(LogLevel::Info, kTag,
               std::wstring(L"watching ") + folder.path +
                   (folder.config.recursive ? L" (with subfolders)" : L""));
    if (since != 0) {
        // FR-W6: the folder is back; pick up what arrived while it was away.
        Rescan(folder, since);
    }
    PublishFolders();
    Notify();
}

void Engine::MarkUnavailable(FolderState& folder, unsigned long error, bool stopWatch) {
    if (stopWatch && folder.available) {
        watcher_.Remove(folder.id);
    }
    folder.available = false;
    folder.error = error;
    if (folder.unavailableSince == 0) {
        folder.unavailableSince = NowFileTime();
    }
    // Retried on a long timer (never a tight loop) or when a volume arrives.
    folder.retryAtMs = NowMs() + options_.retryIntervalMs;
    pending_.RemoveFolder(folder.id);
    log_.Write(LogLevel::Warn, kTag,
               WithError(L"folder unavailable, will retry: " + folder.path, error));
    PublishFolders();
    Notify();
}

void Engine::RetryDueFolders(bool force) {
    const std::uint64_t now = NowMs();
    for (FolderState& folder : folders_) {
        if (!folder.available && (force || folder.retryAtMs <= now)) {
            OpenFolder(folder);
        }
    }
}

void Engine::Rescan(const FolderState& folder, std::uint64_t sinceFileTime) {
    // Only files created or changed since `since` (minus a 2 s margin): a
    // rescan must never organize files that were already there before
    // (FR-D4 makes that an explicit user action).
    constexpr std::uint64_t kMargin = 2ull * 10000000ull;
    const std::uint64_t threshold = sinceFileTime > kMargin ? sinceFileTime - kMargin : 0;
    const std::uint64_t qpc = Qpc();
    std::uint64_t count = 0;
    const std::uint32_t id = folder.id;
    const unsigned long error =
        ForEachFile(folder.path, folder.config.recursive, [&](const ScannedFile& file) {
            if (std::max(file.creationTime, file.lastWriteTime) >= threshold) {
                EventInfo info;
                info.valid = true;
                info.size = file.size;
                info.lastWrite = file.lastWriteTime;
                info.attributes = file.attributes;
                OnCandidate(file.path, id, qpc, info);
                ++count;
            }
            return true;
        });
    std::wstring message = L"rescanned " + folder.path + L": ";
    AppendDecimal(message, count);
    message += L" candidate(s)";
    log_.Write(error == ERROR_SUCCESS ? LogLevel::Info : LogLevel::Warn, kTag,
               error == ERROR_SUCCESS ? message : WithError(message, error));
}

Engine::FolderState* Engine::FindFolder(std::uint32_t id) {
    for (FolderState& folder : folders_) {
        if (folder.id == id) {
            return &folder;
        }
    }
    return nullptr;
}

void Engine::PublishFolders() {
    std::vector<FolderStatus> status;
    status.reserve(folders_.size());
    for (const FolderState& folder : folders_) {
        status.push_back(FolderStatus{folder.id, folder.path, folder.config.recursive,
                                      folder.available, folder.error});
    }
    AcquireSRWLockExclusive(&statusLock_);
    folderStatus_.swap(status);
    ReleaseSRWLockExclusive(&statusLock_);
}

// ---------------------------------------------------------------------------
// Events
// ---------------------------------------------------------------------------

void Engine::DrainEvents() {
    const std::uint64_t drainStart = Qpc();
    ++batch_;
    touched_.clear();
    std::vector<std::pair<std::uint32_t, std::uint32_t>> failed;
    queue_.Drain([&](const RawEvent& event) {
        switch (event.kind) {
        case EventKind::Candidate:
            OnCandidate(event.path, event.folderId, event.qpcTicks, event.info);
            break;
        case EventKind::Overflow:
            if (FolderState* folder = FindFolder(event.folderId); folder && folder->available) {
                AcquireSRWLockExclusive(&statusLock_);
                ++stats_.overflows;
                ReleaseSRWLockExclusive(&statusLock_);
                log_.Write(LogLevel::Warn, kTag,
                           L"change buffer overflowed, rescanning " + folder->path);
                Rescan(*folder, folder->armedFileTime);
            }
            break;
        case EventKind::FolderFailed:
            failed.emplace_back(event.folderId, event.detail);
            break;
        }
    });
    const std::uint64_t snapshotStart = Qpc();
    stageTimes_.drain += snapshotStart - drainStart;
    // Size and time at the latest event: the first of the two checks FR-S3
    // asks for. Usually the event itself carried them (extended records);
    // otherwise one metadata query per touched path per batch, not per event.
    for (PendingFile* file : touched_) {
        if (file->snapshotFromEvent) {
            continue;
        }
        WIN32_FILE_ATTRIBUTE_DATA data{};
        const std::wstring extended = ToExtendedPath(file->path);
        file->hasSnapshot =
            GetFileAttributesExW(extended.c_str(), GetFileExInfoStandard, &data) != FALSE;
        if (file->hasSnapshot) {
            file->size = FileTimeToU64(data.nFileSizeLow, data.nFileSizeHigh);
            file->lastWrite = FileTimeToU64(data.ftLastWriteTime.dwLowDateTime,
                                            data.ftLastWriteTime.dwHighDateTime);
        }
    }
    touched_.clear();
    stageTimes_.snapshot += Qpc() - snapshotStart;
    for (const auto& [id, error] : failed) {
        if (FolderState* folder = FindFolder(id); folder && folder->available) {
            MarkUnavailable(*folder, error, false); // the watcher already ended this watch
        }
    }
}

void Engine::OnCandidate(std::wstring_view path, std::uint32_t folderId, std::uint64_t qpc,
                         const EventInfo& info) {
    FolderState* folder = FindFolder(folderId);
    if (folder == nullptr || !folder->available) {
        return;
    }
    if (info.valid && (info.attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return; // FR-S4: folders are never organized (recursive watches report them)
    }
    const std::wstring_view name = FileNameOf(path);
    if (IsTemporaryName(name) || (settings_.skipShortcuts && IsShortcutName(name)) ||
        exclusions_.Excludes(path, name) || IgnoreCandidate(path)) {
        return;
    }
    PendingFile& file = pending_.Touch(path, folderId, NowMs(), settings_.quietPeriodMs, qpc);
    file.snapshotFromEvent = info.valid;
    if (info.valid) {
        file.hasSnapshot = true;
        file.size = info.size;
        file.lastWrite = info.lastWrite;
    }
    if (file.batch != batch_) {
        file.batch = batch_;
        touched_.push_back(&file);
    }
}

void Engine::ProcessDue() {
    if (NowMs() >= cleanupDueMs_) {
        RunScheduledCleanup();
    }
    if (paused_ && NowMs() >= pauseUntilMs_) {
        SetPaused(false, 0); // a timed pause ran out
    }
    if (paused_) {
        return;
    }
    if (options_.throttle && NowMs() < paceResumeMs_) {
        return; // burst pacing: this window's budget is used up
    }
    due_.clear();
    pending_.TakeDue(NowMs() + 1, due_);
    for (std::size_t i = 0; i < due_.size(); ++i) {
        if (WaitForSingleObject(stop_, 0) == WAIT_OBJECT_0) {
            return; // shutting down; the rest is dropped (nothing was touched yet)
        }
        if (options_.throttle && i > 0 && BudgetUsed()) {
            // Budget used up: the rest of the batch keeps its place and
            // continues in the next window (ArmTimer programs the timer).
            RestUntilNextWindow();
            for (std::size_t j = i; j < due_.size(); ++j) {
                pending_.Reschedule(std::move(due_[j]), paceResumeMs_);
            }
            break;
        }
        ProcessReady(due_[i]);
    }
    due_.clear();
    NormalPriorityScope io(options_.throttle && (historyDirty_ || statsDirty_));
    if (historyDirty_) {
        const std::uint64_t flushStart = Qpc();
        history_->Sync(); // group commit: one flush per batch of moves
        historyDirty_ = false;
        stageTimes_.flush += Qpc() - flushStart;
    }
    SaveStatsIfDirty();
}

void Engine::ProcessReady(PendingFile& file) {
    if (options_.readyHook) {
        ReadyFile ready;
        ready.path = file.path;
        ready.folderId = file.folderId;
        ready.events = file.events;
        ready.firstEventQpc = file.firstEventQpc;
        ready.lastEventQpc = file.lastEventQpc;
        ready.readyQpc = Qpc();
        options_.readyHook(ready);
        return;
    }
    ProcessFile(file);
}

} // namespace tidy
