// Command-line options (SPEC.md sections 5.3.1 and 7).
#pragma once

#include <string>
#include <vector>

namespace tidy {

struct CommandLine {
    bool verbose = false;    // --verbose: debug-level logging
    bool headless = false;   // --headless: run the engine without a tray icon
    bool portable = false;   // --portable: keep data next to tidy.exe instead of %APPDATA%\Tidy
    std::wstring configPath; // --config <path>: use this config.json
    bool noThrottle = false; // --no-throttle: benchmark aid, disables EcoQoS and background mode
    std::vector<std::wstring> unknown; // arguments Tidy does not recognize; logged and ignored
};

// Parses argv as produced by CommandLineToArgvW. argv[0] (the program path)
// is skipped. Option names are matched case-insensitively.
CommandLine ParseCommandLine(int argc, const wchar_t* const* argv);

} // namespace tidy
