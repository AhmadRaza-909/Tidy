// What happens to a file after its quiet period (SPEC.md section 3 data flow):
// stability check -> rules -> destination -> move.
#include "core/engine.h"

#include "core/destination.h"
#include "core/path.h"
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

// Placeholder until Zone.Identifier support (M5): no download source known.
class NoSource final : public SourceLookup {
  public:
    const std::vector<std::wstring>& Domains() override { return empty_; }

  private:
    std::vector<std::wstring> empty_;
};

void AppendMs(std::wstring& out, std::uint64_t microseconds) {
    AppendDecimal(out, microseconds / 1000);
    out += L'.';
    AppendDecimal(out, (microseconds % 1000) / 100);
    out += L" ms";
}

} // namespace

void Engine::ApplyAllSettings(const Settings& settings) {
    settings_ = settings;
    exclusions_.Set(settings_.exclusions);
    std::shared_ptr<const RuleSet> compiled = RuleSet::Compile(settings_.rules);
    for (const std::wstring& problem : compiled->Problems()) {
        log_.Write(LogLevel::Warn, kTag, problem);
    }
    AcquireSRWLockExclusive(&statusLock_);
    rules_ = compiled;
    ruleProblems_ = compiled->Problems();
    ReleaseSRWLockExclusive(&statusLock_);
    ApplyFolders(settings_.folders);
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

std::uint64_t Engine::NextPipelineDeadlineMs() const {
    return PendingSet::kNever;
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

void Engine::PublishStatus() {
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
    switch (CheckReady(file.path, atEvent, info, error)) {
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
    case Readiness::Changed:
        // Changed without a new event: take a new snapshot, wait again.
        file.hasSnapshot = true;
        file.size = info.size;
        file.lastWrite = info.lastWrite;
        {
            const std::uint64_t due = NowMs() + settings_.quietPeriodMs;
            pending_.Reschedule(std::move(file), due);
        }
        return;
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
        const std::uint64_t due = NowMs() + delay;
        pending_.Reschedule(std::move(file), due);
        return;
    }
    case Readiness::Ready:
        break;
    }

    const std::wstring_view name = FileNameOf(file.path);
    const std::wstring extension = ToLowerInvariant(ExtensionOf(name));
    FileFacts facts;
    facts.name = name;
    facts.extension = extension;
    facts.size = info.size;
    facts.lastWrite = info.lastWrite;

    NoSource source;
    const CompiledRule* rule = rules_ ? rules_->Match(facts, NowFileTime(), &source) : nullptr;
    if (rule == nullptr) {
        AcquireSRWLockExclusive(&statusLock_);
        ++stats_.unmatched;
        ReleaseSRWLockExclusive(&statusLock_);
        return;
    }

    TemplateValues values;
    values.folders = &knownFolders_;
    SetDateFromFileTime(values, info.lastWrite);
    values.extension = extension;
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

    MoveRequest request;
    request.source = file.path;
    request.destinationDir = destination;
    request.name.assign(name);
    request.expectedSize = info.size;
    request.duplicates = settings_.duplicates;
    request.cancel = &cancelMoves_;
    const MoveResult result = MoveFileSafely(request);
    OnMoved(file, *rule, result);
}

void Engine::OnMoved(const PendingFile& file, const CompiledRule& rule, const MoveResult& result) {
    if (result.outcome == MoveOutcome::Moved) {
        RememberMoved(result.finalPath);
        std::wstring message =
            L"moved " + file.path + L" -> " + result.finalPath + L" [" + rule.name + L"] ";
        message += result.crossVolume ? L"copy+delete " : L"rename ";
        AppendMs(message, result.elapsedUs);
        if (file.lastEventQpc != 0) {
            message += L"; event_to_move_ms=";
            const std::uint64_t ticks = QpcNow() - file.lastEventQpc;
            AppendDecimal(message, ticks * 1000 / qpcFrequency_);
        }
        log_.Write(LogLevel::Info, kTag, message);
        if (result.verifyFailed) {
            log_.Write(LogLevel::Error, kTag,
                       L"size check after the copy failed for " + result.finalPath);
        }
        AcquireSRWLockExclusive(&statusLock_);
        ++stats_.moved;
        ReleaseSRWLockExclusive(&statusLock_);
        Notify();
        return;
    }
    if (result.outcome == MoveOutcome::SkippedDuplicate) {
        log_.Write(LogLevel::Info, kTag,
                   L"identical file already in the destination, left in place: " + file.path +
                       L" (same as " + result.finalPath + L")");
        AcquireSRWLockExclusive(&statusLock_);
        ++stats_.skippedDuplicates;
        ReleaseSRWLockExclusive(&statusLock_);
        return;
    }
    // FR-M5: log, leave the file in place, do not retry until it changes.
    std::wstring message = L"could not move " + file.path + L" (error ";
    AppendDecimal(message, result.error);
    message += L')';
    log_.Write(LogLevel::Warn, kTag, message);
    AcquireSRWLockExclusive(&statusLock_);
    ++stats_.failed;
    ReleaseSRWLockExclusive(&statusLock_);
    if (result.destinationProblem) {
        std::wstring problem = L"the destination folder cannot be used (error ";
        AppendDecimal(problem, result.error);
        problem += L").";
        FlagRule(rule, problem);
    }
}

} // namespace tidy
