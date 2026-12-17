// What happens to a file after its quiet period (SPEC.md section 3 data flow):
// stability check -> rules -> destination -> move -> history.
// Also the commands that move files on request: undo and "organize existing".
#include "core/engine.h"

#include "core/config.h"
#include "core/destination.h"
#include "core/path.h"
#include "core/paths.h"
#include "core/priority.h"
#include "core/source_info.h"
#include "core/stability.h"
#include "core/text.h"

#include <algorithm>

namespace tidy {
namespace {

constexpr wchar_t kTag[] = L"engine";

std::uint64_t NowFileTime() {
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    return FileTimeToU64(now.dwLowDateTime, now.dwHighDateTime);
}

std::uint64_t QpcNow() {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return static_cast<std::uint64_t>(now.QuadPart);
}

void AppendMs(std::wstring& out, std::uint64_t microseconds) {
    AppendDecimal(out, microseconds / 1000);
    out += L'.';
    AppendDecimal(out, (microseconds % 1000) / 100);
    out += L" ms";
}

// Midnight today (local time) as a UTC FILETIME.
std::uint64_t StartOfLocalDay() {
    SYSTEMTIME local{};
    GetLocalTime(&local);
    local.wHour = local.wMinute = local.wSecond = local.wMilliseconds = 0;
    SYSTEMTIME utc{};
    FILETIME ft{};
    if (!TzSpecificLocalTimeToSystemTime(nullptr, &local, &utc) ||
        !SystemTimeToFileTime(&utc, &ft)) {
        return 0;
    }
    return FileTimeToU64(ft.dwLowDateTime, ft.dwHighDateTime);
}

bool Identify(const std::wstring& path, std::uint32_t& volume, std::uint64_t& index) {
    const HANDLE file = CreateFileW(ToExtendedPath(path).c_str(), FILE_READ_ATTRIBUTES,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                    OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    const BOOL ok = GetFileInformationByHandle(file, &info);
    CloseHandle(file);
    volume = info.dwVolumeSerialNumber;
    index = FileTimeToU64(info.nFileIndexLow, info.nFileIndexHigh);
    return ok != FALSE;
}

} // namespace

void Engine::ApplyAllSettings(const Settings& settings) {
    settings_ = settings;
    exclusions_.Set(settings_.exclusions);
    history_->SetLimit(settings_.historyLimit);
    std::shared_ptr<const RuleSet> compiled = RuleSet::Compile(settings_.rules);
    for (const std::wstring& problem : compiled->Problems()) {
        log_.Write(LogLevel::Warn, kTag, problem);
    }
    AcquireSRWLockExclusive(&statusLock_);
    rules_ = compiled;
    ruleProblems_ = compiled->Problems();
    ReleaseSRWLockExclusive(&statusLock_);
    ApplyFolders(settings_.folders);
    UpdateSuggestion();
    // Scheduled cleanup: armed only while some task is enabled and its preview
    // was confirmed, so an idle Tidy without cleanup has no timer at all.
    const bool anyCleanup =
        std::any_of(settings_.cleanup.begin(), settings_.cleanup.end(),
                    [](const CleanupTask& t) { return t.enabled && t.previewConfirmed; });
    if (!anyCleanup) {
        cleanupDueMs_ = PendingSet::kNever;
    } else if (cleanupDueMs_ == PendingSet::kNever) {
        cleanupDueMs_ = NowMs() + options_.cleanupStartDelayMs; // FR-C3: also on app start
    }
    PublishStatus();
}

bool Engine::RefuseWatchedFolder(const std::wstring& path) {
    if (protected_.IsProtected(path)) {
        log_.Write(LogLevel::Warn, kTag, L"refusing to watch a system folder: " + path);
        return true;
    }
    return false;
}

bool Engine::IgnoreCandidate(std::wstring_view path) {
    if (paused_) {
        return true; // picked up by the rescan on resume
    }
    // FR-W7 loop guard: a file Tidy itself just put here is not new.
    const auto it = recentlyMoved_.find(path);
    if (it == recentlyMoved_.end()) {
        return false;
    }
    if (it->second < NowMs()) {
        recentlyMoved_.erase(it);
        return false;
    }
    return true;
}

void Engine::RememberMoved(const std::wstring& path) {
    const std::uint64_t now = NowMs();
    if (recentlyMoved_.size() > 4096) {
        for (auto it = recentlyMoved_.begin(); it != recentlyMoved_.end();) {
            it = it->second < now ? recentlyMoved_.erase(it) : std::next(it);
        }
    }
    // Long enough for the notification of the move itself to arrive and be
    // debounced, short enough that a real later edit is processed normally.
    recentlyMoved_[path] = now + settings_.quietPeriodMs + 10000;
}

bool Engine::IsRestored(std::uint32_t volume, std::uint64_t fileIndex) const {
    return restored_.count({volume, fileIndex}) != 0;
}

std::uint64_t Engine::NextPipelineDeadlineMs() const {
    return std::min(paused_ ? pauseUntilMs_ : PendingSet::kNever, cleanupDueMs_);
}

CleanupPreview Engine::PreviewCleanupTask(const CleanupTask& task) const {
    return PreviewCleanup(task, knownFolders_, protected_, NowFileTime());
}

void Engine::RunCleanupNow(const CleanupTask& task) {
    Post([this, task]() {
        RunCleanupTask(task);
        Notify();
    });
}

void Engine::RunCleanupTask(const CleanupTask& task) {
    const CleanupPreview preview = PreviewCleanup(task, knownFolders_, protected_, NowFileTime());
    if (!preview.problem.empty()) {
        log_.Write(LogLevel::Warn, kTag, L"cleanup \"" + task.name + L"\": " + preview.problem);
        return;
    }
    const CleanupResult result =
        RunCleanup(preview, &cancelMoves_, [&](const CleanupItem& item, bool permanent) {
            history_->AddCleanup(item.path, task.name, item.size, permanent); // FR-C4
            historyDirty_ = true;
        });
    std::wstring message = L"cleanup \"" + task.name + L"\": ";
    AppendDecimal(message, result.recycled);
    message += L" to the Recycle Bin, ";
    AppendDecimal(message, result.deleted);
    message += L" deleted, ";
    AppendDecimal(message, result.skipped);
    message += L" skipped, ";
    AppendDecimal(message, result.bytes / 1024);
    message += L" KB freed";
    log_.Write(LogLevel::Info, kTag, message);
    history_->Sync();
    historyDirty_ = false;
}

void Engine::RunScheduledCleanup() {
    constexpr std::uint64_t kDayMs = 24ull * 3600ull * 1000ull;
    constexpr std::uint64_t kRetryMs = 10ull * 60ull * 1000ull;
    // "Once per day at idle": if the user is busy (or Tidy is paused), look
    // again in 10 minutes. A long timer, never a loop.
    const std::uint32_t idle = options_.userIdleSeconds ? options_.userIdleSeconds() : UINT32_MAX;
    if (paused_ || idle < 120) {
        cleanupDueMs_ = NowMs() + kRetryMs;
        return;
    }
    cleanupDueMs_ = NowMs() + kDayMs;
    for (const CleanupTask& task : settings_.cleanup) {
        // Only tasks the user enabled after seeing their preview (FR-C3).
        if (task.enabled && task.previewConfirmed) {
            RunCleanupTask(task);
        }
    }
}

void Engine::Pause(std::uint32_t minutes) {
    Post([this, minutes]() { SetPaused(true, minutes); });
}

void Engine::Resume() {
    Post([this]() { SetPaused(false, 0); });
}

void Engine::SetPaused(bool paused, std::uint32_t minutes) {
    if (paused) {
        if (!paused_) {
            pausedSinceFileTime_ = NowFileTime();
        }
        paused_ = true;
        pauseUntilMs_ = minutes != 0 ? NowMs() + static_cast<std::uint64_t>(minutes) * 60000
                                     : PendingSet::kNever;
        std::wstring message = L"paused";
        if (minutes != 0) {
            message += L" for ";
            AppendDecimal(message, minutes);
            message += L" minute(s)";
        }
        log_.Write(LogLevel::Info, kTag, message);
    } else {
        if (!paused_) {
            return;
        }
        paused_ = false;
        pauseUntilMs_ = PendingSet::kNever;
        log_.Write(LogLevel::Info, kTag, L"resumed");
        // Files that arrived during the pause produced no candidates.
        for (const FolderState& folder : folders_) {
            if (folder.available) {
                Rescan(folder, pausedSinceFileTime_);
            }
        }
    }
    const std::uint64_t untilFileTime =
        paused_ && minutes != 0 ? NowFileTime() + static_cast<std::uint64_t>(minutes) * 600000000ull
                                : 0;
    AcquireSRWLockExclusive(&statusLock_);
    pausedPublic_ = paused_;
    pausedUntilPublic_ = untilFileTime;
    ReleaseSRWLockExclusive(&statusLock_);
    Notify();
}

EngineStatus Engine::Status() const {
    EngineStatus status;
    AcquireSRWLockShared(&statusLock_);
    status.paused = pausedPublic_;
    status.pausedUntil = pausedUntilPublic_;
    status.pendingApprovals = approvals_.size();
    status.problems = ruleProblems_;
    ReleaseSRWLockShared(&statusLock_);
    for (const FolderStatus& folder : Folders()) {
        if (folder.available) {
            ++status.watching;
        } else {
            ++status.unavailable;
            std::wstring text = L"Folder not available: " + folder.path;
            status.problems.insert(status.problems.begin(), std::move(text));
        }
    }
    status.movedToday = MovedToday();
    return status;
}

EngineStats Engine::Stats() const {
    AcquireSRWLockShared(&statusLock_);
    const EngineStats copy = stats_;
    ReleaseSRWLockShared(&statusLock_);
    return copy;
}

std::shared_ptr<const RuleSet> Engine::Rules() const {
    AcquireSRWLockShared(&statusLock_);
    std::shared_ptr<const RuleSet> copy = rules_;
    ReleaseSRWLockShared(&statusLock_);
    return copy;
}

std::vector<std::wstring> Engine::RuleProblems() const {
    AcquireSRWLockShared(&statusLock_);
    std::vector<std::wstring> copy = ruleProblems_;
    ReleaseSRWLockShared(&statusLock_);
    return copy;
}

std::vector<HistoryEntry> Engine::RecentHistory(std::size_t count) const {
    return history_ ? history_->Recent(count) : std::vector<HistoryEntry>();
}

std::uint64_t Engine::MovedToday() const {
    return history_ ? history_->MovesSince(StartOfLocalDay()) : 0;
}

void Engine::Undo(std::uint64_t id) {
    Post([this, id]() { UndoNow(id); });
}

void Engine::UndoLast() {
    Post([this]() {
        if (const std::uint64_t id = history_->NewestUndoable(); id != 0) {
            UndoNow(id);
        }
    });
}

void Engine::UndoSince(std::uint32_t minutes) {
    Post([this, minutes]() {
        const std::uint64_t window = static_cast<std::uint64_t>(minutes) * 60ull * 10000000ull;
        const std::uint64_t now = NowFileTime();
        for (const std::uint64_t id : history_->UndoableSince(now > window ? now - window : 0)) {
            UndoNow(id);
        }
    });
}

void Engine::ClearHistory() {
    Post([this]() {
        history_->Clear();
        log_.Write(LogLevel::Info, kTag, L"history cleared");
        Notify();
    });
}

void Engine::OrganizeNow(std::vector<PlannedMove> plan) {
    Post([this, moves = std::move(plan)]() {
        std::wstring message = L"organizing ";
        AppendDecimal(message, moves.size());
        message += L" existing file(s)";
        log_.Write(LogLevel::Info, kTag, message);
        for (const PlannedMove& planned : moves) {
            if (WaitForSingleObject(stop_, 0) == WAIT_OBJECT_0) {
                break;
            }
            MovePlanned(planned);
        }
        history_->Sync();
        Notify();
    });
}

OrganizePlan Engine::PlanExisting(const Settings& settings) const {
    const std::shared_ptr<const RuleSet> compiled = RuleSet::Compile(settings.rules);
    return PlanOrganize(settings, *compiled, knownFolders_, protected_);
}

void Engine::PublishStatus() {
    Notify();
}

void Engine::OnUnmatched(const std::wstring& extension, const StableFile& info) {
    AcquireSRWLockExclusive(&statusLock_);
    ++stats_.unmatched;
    ReleaseSRWLockExclusive(&statusLock_);
    if (extension.empty() || !countedFiles_.insert({info.volumeSerial, info.fileIndex}).second) {
        return; // no extension, or this file was already counted
    }
    ++unmatchedCounts_[extension];
    statsDirty_ = true;
    UpdateSuggestion();
}

void Engine::UpdateSuggestion() {
    std::optional<Suggestion> best;
    for (const auto& [extension, count] : unmatchedCounts_) {
        if (count < settings_.suggestionThreshold || dismissedThisSession_.count(extension) != 0 ||
            std::find(settings_.dismissedSuggestions.begin(), settings_.dismissedSuggestions.end(),
                      extension) != settings_.dismissedSuggestions.end() ||
            (rules_ && rules_->CoversExtension(extension))) {
            continue;
        }
        if (!best || count > best->count) {
            best = Suggestion{extension, count};
        }
    }
    AcquireSRWLockExclusive(&statusLock_);
    const bool changed =
        best.has_value() != suggestion_.has_value() ||
        (best && (best->extension != suggestion_->extension || best->count != suggestion_->count));
    suggestion_ = best;
    ReleaseSRWLockExclusive(&statusLock_);
    if (changed) {
        Notify();
    }
}

std::optional<Suggestion> Engine::CurrentSuggestion() const {
    AcquireSRWLockShared(&statusLock_);
    std::optional<Suggestion> copy = suggestion_;
    ReleaseSRWLockShared(&statusLock_);
    return copy;
}

void Engine::DismissSuggestion(const std::wstring& extension) {
    Post([this, extension]() {
        dismissedThisSession_.insert(extension);
        UpdateSuggestion();
    });
}

void Engine::LoadStats() {
    if (options_.dataDir.empty()) {
        return;
    }
    std::string bytes;
    json::Value root;
    if (ReadWholeFile(JoinPath(options_.dataDir, L"stats.json"), bytes, 1u << 20) !=
            ERROR_SUCCESS ||
        !json::Parse(bytes, root) || !root.IsObject()) {
        return;
    }
    if (const json::Value* counts = root.Find(L"unmatched");
        counts != nullptr && counts->IsObject()) {
        for (std::size_t i = 0; i < counts->MemberCount(); ++i) {
            const std::int64_t n = counts->ValueAt(i).AsInt(0);
            if (n > 0 && n < 1000000) {
                unmatchedCounts_[counts->KeyAt(i)] = static_cast<std::uint32_t>(n);
            }
        }
    }
}

void Engine::SaveStatsIfDirty() {
    if (!statsDirty_ || options_.dataDir.empty()) {
        return;
    }
    statsDirty_ = false;
    json::Value counts = json::Value::MakeObject();
    for (const auto& [extension, count] : unmatchedCounts_) {
        counts.Set(extension, count);
    }
    json::Value root = json::Value::MakeObject();
    root.Set(L"version", 1);
    root.Set(L"unmatched", std::move(counts));
    std::string text;
    json::Serialize(root, text, true);
    WriteFileAtomically(JoinPath(options_.dataDir, L"stats.json"), text);
}

void Engine::AddApproval(PlannedMove move) {
    AcquireSRWLockExclusive(&statusLock_);
    const bool known = std::any_of(approvals_.begin(), approvals_.end(), [&](const PlannedMove& m) {
        return EqualsIgnoreCase(m.source, move.source);
    });
    if (!known) {
        approvals_.push_back(std::move(move));
    }
    ReleaseSRWLockExclusive(&statusLock_);
    if (!known) {
        Notify();
    }
}

std::vector<PlannedMove> Engine::PendingApprovals() const {
    AcquireSRWLockShared(&statusLock_);
    std::vector<PlannedMove> copy = approvals_;
    ReleaseSRWLockShared(&statusLock_);
    return copy;
}

void Engine::ApprovePending() {
    AcquireSRWLockExclusive(&statusLock_);
    std::vector<PlannedMove> moves;
    moves.swap(approvals_);
    ReleaseSRWLockExclusive(&statusLock_);
    OrganizeNow(std::move(moves));
}

void Engine::DismissPending() {
    AcquireSRWLockExclusive(&statusLock_);
    approvals_.clear();
    ReleaseSRWLockExclusive(&statusLock_);
    Notify();
}

void Engine::FlagRule(const CompiledRule& rule, const std::wstring& problem) {
    // FR-R4: flag and skip, never stop the pipeline. Logged once per problem.
    const std::wstring text = L"Rule \"" + rule.name + L"\": " + problem;
    AcquireSRWLockExclusive(&statusLock_);
    const bool known =
        std::find(ruleProblems_.begin(), ruleProblems_.end(), text) != ruleProblems_.end();
    if (!known) {
        ruleProblems_.push_back(text);
    }
    ReleaseSRWLockExclusive(&statusLock_);
    if (!known) {
        log_.Write(LogLevel::Warn, kTag, text);
        Notify();
    }
}

void Engine::ProcessFile(PendingFile& file) {
    FolderState* folder = FindFolder(file.folderId);
    if (folder == nullptr || !folder->available) {
        return;
    }
    if (!settings_.setupComplete) {
        return; // nothing moves before the first-run wizard is finished
    }

    const FileSnapshot atEvent{file.hasSnapshot, file.size, file.lastWrite};
    StableFile info;
    unsigned long error = ERROR_SUCCESS;
    const std::uint64_t checkStart = QpcNow();
    const Readiness readiness = CheckReady(file.path, atEvent, info, error);
    const std::uint64_t matchStart = QpcNow();
    stageTimes_.stability += matchStart - checkStart;
    switch (readiness) {
    case Readiness::Gone: {
        // Gone because the watched folder itself was renamed or deleted?
        const std::wstring folderPath = ToExtendedPath(folder->path);
        if (GetFileAttributesW(folderPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
            MarkUnavailable(*folder, ERROR_PATH_NOT_FOUND, true);
        }
        return;
    }
    case Readiness::Skip:
        return;
    case Readiness::Changed: {
        // Changed without a new event: take a new snapshot, wait again.
        file.hasSnapshot = true;
        file.size = info.size;
        file.lastWrite = info.lastWrite;
        AcquireSRWLockExclusive(&statusLock_);
        ++stats_.changedRechecks;
        ReleaseSRWLockExclusive(&statusLock_);
        const std::uint64_t due = NowMs() + settings_.quietPeriodMs;
        pending_.Reschedule(std::move(file), due);
        return;
    }
    case Readiness::InUse: {
        const std::uint32_t delay = InUseBackoffMs(file.attempts);
        if (delay == 0) {
            log_.Write(LogLevel::Info, kTag,
                       L"still in use, will try again when it changes: " + file.path);
            AcquireSRWLockExclusive(&statusLock_);
            ++stats_.gaveUpInUse;
            ReleaseSRWLockExclusive(&statusLock_);
            return;
        }
        ++file.attempts;
        AcquireSRWLockExclusive(&statusLock_);
        ++stats_.inUseRetries;
        ReleaseSRWLockExclusive(&statusLock_);
        const std::uint64_t due = NowMs() + delay;
        pending_.Reschedule(std::move(file), due);
        return;
    }
    case Readiness::Ready:
        break;
    }
    if (IsRestored(info.volumeSerial, info.fileIndex)) {
        return; // the user undid this move: leave the file alone
    }

    const std::wstring_view name = FileNameOf(file.path);
    const std::wstring extension = ToLowerInvariant(ExtensionOf(name));
    FileFacts facts;
    facts.name = name;
    facts.extension = extension;
    facts.size = info.size;
    facts.lastWrite = info.lastWrite;

    ZoneLookup source(file.path); // reads Zone.Identifier only if a rule needs it
    const CompiledRule* rule = rules_ ? rules_->Match(facts, NowFileTime(), &source) : nullptr;
    if (rule == nullptr) {
        OnUnmatched(extension, info);
        return;
    }

    TemplateValues values;
    values.folders = &knownFolders_;
    SetDateFromFileTime(values, info.lastWrite);
    values.extension = extension;
    std::wstring domain;
    if (rule->destination.find(L"{domain}") != std::wstring::npos) {
        domain = source.PrimaryDomain();
    }
    values.domain = domain;
    std::wstring destination;
    std::wstring problem;
    if (!ExpandDestination(rule->destination, values, destination, &problem)) {
        FlagRule(*rule, problem);
        return;
    }
    if (protected_.IsProtected(destination)) {
        FlagRule(*rule,
                 L"the destination is a Windows system folder; Tidy will not move files there.");
        return;
    }
    if (EqualsIgnoreCase(destination, ParentOf(file.path))) {
        return; // already where the rule wants it
    }
    if (settings_.askBeforeMoving) {
        AddApproval(PlannedMove{file.path, destination, rule->name, info.size});
        return;
    }

    MoveRequest request;
    request.source = file.path;
    request.destinationDir = destination;
    request.name.assign(name);
    request.expectedSize = info.size;
    request.duplicates = settings_.duplicates;
    request.cancel = &cancelMoves_;
    const std::uint64_t moveStart = QpcNow();
    stageTimes_.match += moveStart - matchStart;
    const MoveResult result = MoveFileSafely(request);
    const std::uint64_t recordStart = QpcNow();
    stageTimes_.move += recordStart - moveStart;
    OnMoved(file.path, rule->name, info.size, file.lastEventQpc, result, rule);
    stageTimes_.record += QpcNow() - recordStart;
}

void Engine::MovePlanned(const PlannedMove& planned) {
    // Explicit user request, but the same safety rules: complete, unlocked.
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(ToExtendedPath(planned.source).c_str(), GetFileExInfoStandard,
                              &data)) {
        return; // gone since the preview
    }
    FileSnapshot snapshot;
    snapshot.valid = true;
    snapshot.size = FileTimeToU64(data.nFileSizeLow, data.nFileSizeHigh);
    snapshot.lastWrite =
        FileTimeToU64(data.ftLastWriteTime.dwLowDateTime, data.ftLastWriteTime.dwHighDateTime);
    StableFile info;
    unsigned long error = 0;
    if (CheckReady(planned.source, snapshot, info, error) != Readiness::Ready) {
        log_.Write(LogLevel::Info, kTag, L"skipped (in use or changed): " + planned.source);
        return;
    }
    MoveRequest request;
    request.source = planned.source;
    request.destinationDir = planned.destinationDir;
    request.name.assign(FileNameOf(planned.source));
    request.expectedSize = info.size;
    request.duplicates = settings_.duplicates;
    request.cancel = &cancelMoves_;
    OnMoved(planned.source, planned.rule, info.size, 0, MoveFileSafely(request), nullptr);
}

void Engine::RecordMove(const std::wstring& from, const MoveResult& result,
                        const std::wstring& rule, std::uint64_t size) {
    NormalPriorityScope io(options_.throttle); // Tidy's own file (D-066)
    history_->AddMove(from, result.finalPath, rule, size);
    historyDirty_ = true;
}

void Engine::OnMoved(const std::wstring& from, const std::wstring& ruleName, std::uint64_t size,
                     std::uint64_t lastEventQpc, const MoveResult& result,
                     const CompiledRule* rule) {
    if (result.outcome == MoveOutcome::Moved) {
        const std::uint64_t historyStart = QpcNow();
        RememberMoved(result.finalPath);
        RecordMove(from, result, ruleName, size);
        const std::uint64_t shellStart = QpcNow();
        stageTimes_.history += shellStart - historyStart;
        shell_.Moved(from, result.finalPath);
        const std::uint64_t logStart = QpcNow();
        stageTimes_.shell += logStart - shellStart;
        std::wstring message =
            L"moved " + from + L" -> " + result.finalPath + L" [" + ruleName + L"] ";
        message += result.crossVolume ? L"copy+delete " : L"rename ";
        AppendMs(message, result.elapsedUs);
        if (lastEventQpc != 0) {
            message += L"; event_to_move_ms=";
            AppendDecimal(message, (QpcNow() - lastEventQpc) * 1000 / qpcFrequency_);
        }
        log_.Write(LogLevel::Info, kTag, message);
        if (result.verifyFailed) {
            log_.Write(LogLevel::Error, kTag,
                       L"size check after the copy failed for " + result.finalPath);
        }
        AcquireSRWLockExclusive(&statusLock_);
        ++stats_.moved;
        ReleaseSRWLockExclusive(&statusLock_);
        const std::uint64_t notifyStart = QpcNow();
        stageTimes_.log += notifyStart - logStart;
        Notify();
        stageTimes_.notify += QpcNow() - notifyStart;
        return;
    }
    if (result.outcome == MoveOutcome::SkippedDuplicate) {
        log_.Write(LogLevel::Info, kTag,
                   L"identical file already in the destination, left in place: " + from +
                       L" (same as " + result.finalPath + L")");
        AcquireSRWLockExclusive(&statusLock_);
        ++stats_.skippedDuplicates;
        ReleaseSRWLockExclusive(&statusLock_);
        return;
    }
    // FR-M5: log, leave the file in place, do not retry until it changes.
    std::wstring message = L"could not move " + from + L" (error ";
    AppendDecimal(message, result.error);
    message += L')';
    log_.Write(LogLevel::Warn, kTag, message);
    AcquireSRWLockExclusive(&statusLock_);
    ++stats_.failed;
    ReleaseSRWLockExclusive(&statusLock_);
    if (result.destinationProblem && rule != nullptr) {
        std::wstring problem = L"the destination folder cannot be used (error ";
        AppendDecimal(problem, result.error);
        problem += L").";
        FlagRule(*rule, problem);
    }
}

void Engine::UndoNow(std::uint64_t id) {
    HistoryEntry entry;
    if (!history_->Find(id, entry) || entry.kind != HistoryKind::Move ||
        entry.state != UndoState::Undoable) {
        return;
    }
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(ToExtendedPath(entry.to).c_str(), GetFileExInfoStandard, &data)) {
        // FR-H3: the file was moved or deleted since: not undoable, no error.
        history_->MarkNotUndoable(id);
        historyDirty_ = true;
        log_.Write(LogLevel::Info, kTag, L"cannot undo, the file is no longer at " + entry.to);
        Notify();
        return;
    }
    MoveRequest request;
    request.source = entry.to;
    request.destinationDir.assign(ParentOf(entry.from));
    request.name.assign(FileNameOf(entry.from));
    request.expectedSize = FileTimeToU64(data.nFileSizeLow, data.nFileSizeHigh);
    request.style = ConflictStyle::Restored; // original name taken: "a (restored).pdf"
    request.cancel = &cancelMoves_;
    const MoveResult result = MoveFileSafely(request);
    if (result.outcome != MoveOutcome::Moved) {
        std::wstring message = L"could not undo the move of " + entry.from + L" (error ";
        AppendDecimal(message, result.error);
        message += L')';
        log_.Write(LogLevel::Warn, kTag, message);
        return;
    }
    // The file is back in a watched folder: do not organize it again.
    RememberMoved(result.finalPath);
    shell_.Moved(entry.to, result.finalPath);
    std::uint32_t volume = 0;
    std::uint64_t index = 0;
    if (Identify(result.finalPath, volume, index)) {
        restored_.insert({volume, index});
    }
    history_->MarkUndone(id, result.finalPath);
    historyDirty_ = true;
    log_.Write(LogLevel::Info, kTag, L"undo: " + entry.to + L" -> " + result.finalPath);
    Notify();
}

} // namespace tidy
