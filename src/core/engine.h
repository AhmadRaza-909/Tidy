// The engine (SPEC.md section 3): owns the watcher thread and the worker
// thread and everything that runs on them.
//
//   watcher thread  ReadDirectoryChangesW completions -> EventQueue
//   worker thread   EventQueue -> PendingSet (debounce, waitable timer)
//                   -> ready file -> pipeline (stability, rules, move, history)
//
// The UI talks to the engine only through this class. Public methods are
// thread-safe: commands are queued and run on the worker between files,
// never in the middle of a move; queries return snapshots.
#pragma once

#include "core/cleanup.h"
#include "core/event_queue.h"
#include "core/filters.h"
#include "core/history.h"
#include "core/known_folders.h"
#include "core/log.h"
#include "core/mover.h"
#include "core/organize.h"
#include "core/pending.h"
#include "core/rules.h"
#include "core/settings.h"
#include "core/shell_notify.h"
#include "core/stability.h"
#include "core/watcher.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace tidy {

// Called by the engine on its worker thread whenever status, folders or
// history changed. Implementations must be cheap and thread-safe (the UI
// posts itself a window message).
class EngineObserver {
  public:
    virtual ~EngineObserver() = default;
    virtual void OnEngineChanged() = 0;
};

// A file whose quiet period has passed (M1 harness and tests).
struct ReadyFile {
    std::wstring path;
    std::uint32_t folderId = 0;
    std::uint32_t events = 0;
    std::uint64_t firstEventQpc = 0;
    std::uint64_t lastEventQpc = 0;
    std::uint64_t readyQpc = 0;
};

struct EngineOptions {
    std::wstring dataDir; // history.jsonl and stats.json live here; empty: in memory only
    unsigned long watchBufferBytes = Watcher::kDefaultBufferBytes;
    // If set, ready files are handed to this hook instead of the move
    // pipeline (console harness, watcher tests). Runs on the worker thread.
    std::function<void(const ReadyFile&)> readyHook;
    EngineObserver* observer = nullptr;
    bool throttle = true;                  // EcoQoS + background mode (M6 benchmark can disable)
    std::uint32_t retryIntervalMs = 60000; // FR-W6: unavailable folders are retried this often
    KnownFolders knownFolders;             // empty fields are resolved from the system
    // Seconds since the user's last input (the UI supplies GetLastInputInfo);
    // scheduled cleanup only runs when the user is idle (FR-C3).
    std::function<std::uint32_t()> userIdleSeconds;
    std::uint32_t cleanupStartDelayMs = 120000; // first run after startup
};

// Counters since Start (status line, tests, benchmarks).
struct EngineStats {
    std::uint64_t moved = 0;
    std::uint64_t failed = 0;
    std::uint64_t skippedDuplicates = 0;
    std::uint64_t unmatched = 0;
    std::uint64_t gaveUpInUse = 0;
    std::uint64_t inUseRetries = 0;    // exclusive open failed, checked again later
    std::uint64_t changedRechecks = 0; // size or time changed during the quiet period
    std::uint64_t overflows = 0;       // change buffer overflowed, folder rescanned
    std::uint64_t burstPauses = 0;     // pacing: work waited for the next 100 ms window (D-069)
};

// Snapshot for the tray tooltip, the popup status line and the tray icon state.
struct EngineStatus {
    bool paused = false;
    std::uint64_t pausedUntil = 0; // FILETIME (UTC); 0 = until resumed
    std::uint32_t watching = 0;    // folders being watched
    std::uint32_t unavailable = 0; // folders that are missing / offline
    std::uint64_t movedToday = 0;
    std::size_t pendingApprovals = 0;
    std::vector<std::wstring> problems; // rule problems and unavailable folders, plain text
};

// FR-D5: "You have 7 .epub files. Create a rule?"
struct Suggestion {
    std::wstring extension; // lower case, without dot
    std::uint32_t count = 0;
};

struct FolderStatus {
    std::uint32_t id = 0;
    std::wstring path;
    bool recursive = false;
    bool available = false;
    unsigned long error = 0; // why it is unavailable
};

class Engine {
  public:
    explicit Engine(Logger& log, EngineOptions options = {});
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // Starts the watcher and worker threads and applies `settings`.
    unsigned long Start(const Settings& settings);
    // Asks the worker to finish (an in-flight move completes or is
    // cancelled safely), joins both threads and flushes the log.
    void Stop(unsigned long timeoutMs = 5000);
    bool Running() const { return thread_ != nullptr; }

    // Hot reload (SPEC.md section 7): applied between files.
    void ApplySettings(const Settings& settings);
    // FR-W6: retry unavailable folders now (a volume arrived).
    void RetryUnavailableFolders();

    // Blocks until the initial folders have been opened (or timeout).
    bool WaitUntilWatching(unsigned long timeoutMs) const;
    std::vector<FolderStatus> Folders() const;

    // Process-wide EcoQoS (execution speed throttling) on or off; the UI
    // turns it off while one of its windows is open.
    void SetEfficiencyMode(bool enabled);

    // FR-U2 Pause: 0 minutes = until Resume(). While paused, new files are
    // ignored; on resume, files that arrived meanwhile are picked up by a rescan.
    void Pause(std::uint32_t minutes);
    void Resume();
    EngineStatus Status() const;

    // History and undo (FR-H1 to FR-H3). Undo runs on the worker.
    std::vector<HistoryEntry> RecentHistory(std::size_t count) const;
    std::uint64_t MovedToday() const;
    void Undo(std::uint64_t id);
    void UndoLast();
    void UndoSince(std::uint32_t minutes);
    void ClearHistory();

    // "Ask before moving" mode: matched files wait here for the user.
    std::vector<PlannedMove> PendingApprovals() const;
    void ApprovePending(); // moves them all (still checked for completeness)
    void DismissPending(); // forgets them; the files stay where they are

    // FR-D4: move a confirmed dry-run plan (each file is still checked for
    // being complete and unlocked first).
    void OrganizeNow(std::vector<PlannedMove> plan);
    // Dry run with the current settings and rules (any thread).
    OrganizePlan PlanExisting(const Settings& settings) const;

    // FR-D5 learning suggestions (counters persisted in stats.json).
    std::optional<Suggestion> CurrentSuggestion() const;
    void DismissSuggestion(const std::wstring& extension); // for this session; the UI also saves it

    // FR-C: cleanup preview (any thread) and an explicit run (worker).
    CleanupPreview PreviewCleanupTask(const CleanupTask& task) const;
    void RunCleanupNow(const CleanupTask& task);

    EngineStats Stats() const;
    std::shared_ptr<const RuleSet> Rules() const;   // snapshot of the compiled rules
    std::vector<std::wstring> RuleProblems() const; // FR-R4: rules flagged as not working
    const KnownFolders& KnownFolderPaths() const { return knownFolders_; }

    unsigned long WorkerThreadId() const { return threadId_; }
    unsigned long WatcherThreadId() const { return watcher_.ThreadId(); }
    std::uint64_t EventsDropped() const { return queue_.DroppedEvents(); }

  private:
    struct FolderState {
        std::uint32_t id = 0;
        WatchedFolder config;
        std::wstring path; // normalized
        bool available = false;
        unsigned long error = 0;
        unsigned long volumeSerial = 0;
        std::uint64_t armedFileTime = 0;    // when the current watch started
        std::uint64_t unavailableSince = 0; // FILETIME; 0 while available
        std::uint64_t retryAtMs = PendingSet::kNever;
    };

    static unsigned __stdcall ThreadMain(void* self);
    void Run() noexcept;
    void Post(std::function<void()> command);
    void RunCommands();
    void ArmTimer();

    // Folders (engine.cpp)
    void ApplyFolders(const std::vector<WatchedFolder>& folders);
    void OpenFolder(FolderState& folder);
    void MarkUnavailable(FolderState& folder, unsigned long error, bool stopWatch);
    void RetryDueFolders(bool force);
    void Rescan(const FolderState& folder, std::uint64_t sinceFileTime);
    FolderState* FindFolder(std::uint32_t id);
    void PublishFolders();

    // Events (engine.cpp)
    void DrainEvents();
    void OnCandidate(std::wstring_view path, std::uint32_t folderId, std::uint64_t qpc,
                     const EventInfo& info);
    void ProcessDue();
    void ProcessReady(PendingFile& file);

    // Pipeline (engine_pipeline.cpp)
    void ApplyAllSettings(const Settings& settings);
    bool IgnoreCandidate(std::wstring_view path);
    std::uint64_t NextPipelineDeadlineMs() const;
    void ProcessFile(PendingFile& file);
    bool RefuseWatchedFolder(const std::wstring& path);
    void FlagRule(const CompiledRule& rule, const std::wstring& problem);
    void OnMoved(const std::wstring& from, const std::wstring& ruleName, std::uint64_t size,
                 std::uint64_t lastEventQpc, const MoveResult& result, const CompiledRule* rule);
    void OnUnmatched(const std::wstring& extension, const StableFile& info);
    void AddApproval(PlannedMove move);
    void RememberMoved(const std::wstring& path);
    void PublishStatus();
    void UndoNow(std::uint64_t id);
    void MovePlanned(const PlannedMove& planned);
    void RecordMove(const std::wstring& from, const MoveResult& result, const std::wstring& rule,
                    std::uint64_t size);
    bool IsRestored(std::uint32_t volume, std::uint64_t fileIndex) const;
    void SetPaused(bool paused, std::uint32_t minutes);
    void LoadStats();
    void SaveStatsIfDirty();
    void UpdateSuggestion();
    void RunScheduledCleanup();
    void RunCleanupTask(const CleanupTask& task);

    void Notify();
    void LogSessionSummary();
    // Burst pacing (engine.cpp, D-069): time the worker spends per window.
    void BeginWork();
    void EndWork();
    bool BudgetUsed() const;
    void RestUntilNextWindow();
    std::uint64_t NowMs() const;

    Logger& log_;
    EngineOptions options_;
    EventQueue queue_;
    Watcher watcher_;

    HANDLE thread_ = nullptr;
    unsigned threadId_ = 0;
    HANDLE stop_ = nullptr;     // manual reset
    HANDLE commands_ = nullptr; // auto reset
    HANDLE timer_ = nullptr;    // waitable timer: next debounce deadline or folder retry
    HANDLE watching_ = nullptr; // manual reset: initial folders opened

    SRWLOCK commandLock_ = SRWLOCK_INIT;
    std::vector<std::function<void()>> pendingCommands_; // guarded by commandLock_

    mutable SRWLOCK statusLock_ = SRWLOCK_INIT;
    std::vector<FolderStatus> folderStatus_; // guarded by statusLock_

    // Worker thread only:
    Settings settings_;
    Exclusions exclusions_;
    std::vector<FolderState> folders_;
    std::uint32_t nextFolderId_ = 1;
    PendingSet pending_;
    std::vector<PendingFile*> touched_; // entries touched by the current drain
    std::uint32_t batch_ = 0;
    std::vector<PendingFile> due_;
    std::uint64_t timerDeadlineMs_ = PendingSet::kNever;
    std::uint64_t qpcFrequency_ = 1;

    KnownFolders knownFolders_; // set before the worker starts; read-only afterwards
    ProtectedLocations protected_;
    std::shared_ptr<const RuleSet> rules_; // written by the worker under statusLock_
    std::unordered_map<std::wstring, std::uint64_t, PathKeyHash, PathKeyEqual> recentlyMoved_;
    std::vector<std::wstring> ruleProblems_; // guarded by statusLock_
    std::vector<PlannedMove> approvals_;     // guarded by statusLock_
    EngineStats stats_;                      // guarded by statusLock_
    volatile long cancelMoves_ = 0;          // set by Stop(): aborts a cross-volume copy
    std::unique_ptr<History> history_;       // internally synchronized
    std::set<std::pair<std::uint32_t, std::uint64_t>> restored_; // files put back by undo (worker)
    bool historyDirty_ = false; // worker: Sync() at the end of the batch
    bool paused_ = false;       // worker; mirrored in pausedPublic_
    std::uint64_t pauseUntilMs_ = PendingSet::kNever;
    std::uint64_t pausedSinceFileTime_ = 0;
    bool pausedPublic_ = false;                             // guarded by statusLock_
    std::map<std::wstring, std::uint32_t> unmatchedCounts_; // worker; persisted in stats.json
    std::set<std::pair<std::uint32_t, std::uint64_t>> countedFiles_; // worker: count each file once
    std::set<std::wstring> dismissedThisSession_;                    // worker
    bool statsDirty_ = false;                                        // worker
    std::uint64_t cleanupDueMs_ = PendingSet::kNever;                // worker
    std::optional<Suggestion> suggestion_;                           // guarded by statusLock_
    std::uint64_t pausedUntilPublic_ = 0;                            // guarded by statusLock_

    // Worker-only: time per pipeline stage in QueryPerformanceCounter ticks,
    // reported by the session summary (where does a burst spend its time?).
    struct StageTimes {
        std::uint64_t drain = 0;     // decoding events, debounce bookkeeping
        std::uint64_t snapshot = 0;  // size and time at the last event
        std::uint64_t stability = 0; // CheckReady after the quiet period
        std::uint64_t match = 0;     // rules and destination
        std::uint64_t move = 0;      // MoveFileSafely
        std::uint64_t record = 0;    // all of OnMoved, which is:
        std::uint64_t history = 0;   //   the history line (and loop-guard entry)
        std::uint64_t log = 0;       //   the log line and counters
        std::uint64_t notify = 0;    //   the UI notification
        std::uint64_t shell = 0;     // SHChangeNotify calls (moves and batch flushes)
        std::uint64_t flush = 0;     // history group commit
    };
    StageTimes stageTimes_;
    std::uint64_t budgetCycles_ = 0;      // pacing: CPU cycles allowed per window
    std::uint64_t workStartCycles_ = 0;   // worker: cycle count when the iteration began, 0 if idle
    std::uint64_t paceWindowStartMs_ = 0; // worker
    std::uint64_t paceWorkCycles_ = 0;    // worker: CPU cycles used in the current window
    std::uint64_t paceResumeMs_ = 0;      // worker: due files wait until then
    ShellNotifier shell_; // worker: tells Explorer about moves (no ghost desktop icons)
};

} // namespace tidy
