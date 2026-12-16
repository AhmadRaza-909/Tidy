// The one place tidy_core includes the Windows headers.
// UNICODE, WIN32_LEAN_AND_MEAN, NOMINMAX and _WIN32_WINNT are set by CMake
// (tidy_options), so every translation unit sees the same configuration.
#pragma once

#include <windows.h>
