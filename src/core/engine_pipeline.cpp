// What happens to a file after its quiet period. M1: watching only; the
// stability check, rules and mover are added in M2.
#include "core/engine.h"

namespace tidy {

void Engine::ApplyAllSettings(const Settings& settings) {
    settings_ = settings;
    exclusions_.Set(settings_.exclusions);
    ApplyFolders(settings_.folders);
}

bool Engine::IgnoreCandidate(std::wstring_view) {
    return false;
}

std::uint64_t Engine::NextPipelineDeadlineMs() const {
    return PendingSet::kNever;
}

void Engine::ProcessFile(PendingFile& file) {
    log_.Write(LogLevel::Debug, L"engine", L"ready: " + file.path);
}

} // namespace tidy
