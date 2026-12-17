#include "core/cli.h"

#include "core/text.h"

namespace tidy {

CommandLine ParseCommandLine(int argc, const wchar_t* const* argv) {
    CommandLine result;
    for (int i = 1; i < argc; ++i) {
        const std::wstring_view arg = argv[i] ? argv[i] : L"";
        if (EqualsIgnoreCase(arg, L"--verbose")) {
            result.verbose = true;
        } else if (EqualsIgnoreCase(arg, L"--headless")) {
            result.headless = true;
        } else if (EqualsIgnoreCase(arg, L"--portable")) {
            result.portable = true;
        } else if (EqualsIgnoreCase(arg, L"--no-throttle")) {
            result.noThrottle = true;
        } else if (EqualsIgnoreCase(arg, L"--config")) {
            if (i + 1 < argc && argv[i + 1] != nullptr) {
                result.configPath = argv[++i];
            } else {
                result.unknown.emplace_back(L"--config (missing path)");
            }
        } else {
            result.unknown.emplace_back(arg);
        }
    }
    return result;
}

} // namespace tidy
