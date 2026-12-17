cmake_minimum_required(VERSION 3.21)

project(Tidy
    VERSION 0.1.0
    DESCRIPTION "Real-time file organizer for Windows"
    LANGUAGES CXX RC)

if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    message(FATAL_ERROR "Tidy is built with MSVC (cl.exe). Run build.ps1, which sets up the "
                        "Visual Studio developer environment for you.")
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(TIDY_BUILD_TESTS "Build unit and integration tests" ON)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Static CRT: /MT in Release, /MTd in Debug. No vcruntime/ucrt DLL dependency.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# CMake links ten Windows import libraries into every target by default.
# Keep only kernel32 and name every other library on the target that needs it,
# so the import tables show the real dependencies (tidy_tests, which links only
# tidy_core, must never import user32).
set(CMAKE_CXX_STANDARD_LIBRARIES "kernel32.lib")

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# ---------------------------------------------------------------------------
# Shared compiler and linker settings (SPEC.md section 2).
# cmake_minimum_required(3.21) makes CMP0092 and CMP0117 NEW, so CMake adds
# neither /W3 nor /GR by default; every warning and RTTI flag below is ours.
# ---------------------------------------------------------------------------
add_library(tidy_options INTERFACE)

set(TIDY_CXX_FLAGS
    /W4 /WX            # all level-4 warnings, as errors
    /permissive-       # standards conformance
    /utf-8             # source and execution character sets are UTF-8
    /Zc:__cplusplus
    /Zc:inline         # drop unreferenced COMDATs early
    /GR-               # no RTTI: Tidy never uses dynamic_cast or typeid
    /EHsc              # C++ exceptions only (MSVC STL requires them; see DECISIONS.md)
    /Gy /Gw            # function- and data-level COMDATs so /OPT:REF can drop unused code
)
target_compile_options(tidy_options INTERFACE
    "$<$<COMPILE_LANGUAGE:CXX>:${TIDY_CXX_FLAGS}>"
    "$<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CONFIG:Release>>:/GL>")

target_compile_definitions(tidy_options INTERFACE
    UNICODE _UNICODE           # W functions only
    WIN32_LEAN_AND_MEAN NOMINMAX
    _WIN32_WINNT=0x0A00 WINVER=0x0A00    # Windows 10 and later
    NTDDI_VERSION=0x0A000004)            # 1709 (RS3): ReadDirectoryChangesExW

target_link_options(tidy_options INTERFACE
    /WX
    "$<$<CONFIG:Release>:/LTCG;/OPT:REF;/OPT:ICF;/INCREMENTAL:NO>")

configure_file(src/version.h.in ${CMAKE_BINARY_DIR}/generated/version.h @ONLY)

# ---------------------------------------------------------------------------
# tidy_core: the engine. No UI code and no user32 dependency.
# ---------------------------------------------------------------------------
add_library(tidy_core STATIC
    src/core/cleanup.cpp
    src/core/cli.cpp
    src/core/config.cpp
    src/core/defaults.cpp
    src/core/destination.cpp
    src/core/engine.cpp
    src/core/engine_pipeline.cpp
    src/core/event_queue.cpp
    src/core/filters.cpp
    src/core/history.cpp
    src/core/json.cpp
    src/core/json_parse.cpp
    src/core/json_write.cpp
    src/core/known_folders.cpp
    src/core/log.cpp
    src/core/mover.cpp
    src/core/organize.cpp
    src/core/path.cpp
    src/core/paths.cpp
    src/core/pending.cpp
    src/core/rules.cpp
    src/core/scan.cpp
    src/core/shell_notify.cpp
    src/core/source_info.cpp
    src/core/stability.cpp
    src/core/system.cpp
    src/core/text.cpp
    src/core/watcher.cpp)
target_include_directories(tidy_core PUBLIC src ${CMAKE_BINARY_DIR}/generated)
target_link_libraries(tidy_core
    PRIVATE tidy_options
    PUBLIC shell32 ole32 uuid   # SHGetKnownFolderPath, CoTaskMemFree, FOLDERID_* GUIDs, IFileOperation
           advapi32)            # registry (start with Windows)
set_target_properties(tidy_core PROPERTIES
    STATIC_LIBRARY_OPTIONS "$<$<CONFIG:Release>:/LTCG>")

# ---------------------------------------------------------------------------
# tidy.exe: tray UI on top of tidy_core.
# ---------------------------------------------------------------------------
add_executable(tidy WIN32
    src/main.cpp
    src/ui/plan_dialog.cpp
    src/ui/popup.cpp
    src/ui/settings_window.cpp
    src/ui/single_instance.cpp
    src/ui/strings.cpp
    src/ui/tray_app.cpp
    src/ui/tray_icon.cpp
    src/ui/ui_util.cpp
    src/ui/wizard.cpp
    src/ui/resources.rc)
target_include_directories(tidy PRIVATE src/ui)
target_link_libraries(tidy PRIVATE tidy_options tidy_core user32 shell32 comctl32 ole32 advapi32 dwmapi)
# The application manifest is embedded by resources.rc, so the linker must not
# generate a second one. The Release map file feeds tools/map_summary.py (size
# breakdown in docs/BENCHMARKS.md); it does not change the executable.
target_link_options(tidy PRIVATE /MANIFEST:NO
    "$<$<CONFIG:Release>:/MAP:$<TARGET_FILE_DIR:tidy>/tidy.map>")

# ---------------------------------------------------------------------------
# Development tools (not shipped)
# ---------------------------------------------------------------------------
# tidy_watch: console harness for the watcher (M1), also the "Tidy" arm of the
# watcher comparison benchmark (tools/bench_watchers.ps1).
add_executable(tidy_watch tools/watch_console.cpp)
target_link_libraries(tidy_watch PRIVATE tidy_options tidy_core)

# tidy_bench_move: same-volume rename vs cross-volume copy with Tidy's mover
# (SPEC.md section 10, benchmark 4).
add_executable(tidy_bench_move tools/bench_move.cpp)
target_link_libraries(tidy_bench_move PRIVATE tidy_options tidy_core)

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(TIDY_BUILD_TESTS)
    enable_testing()

    add_executable(tidy_tests
        tests/check.cpp
        tests/test_cleanup.cpp
        tests/test_cli.cpp
        tests/test_config.cpp
        tests/test_destination.cpp
        tests/test_edge_cases.cpp
        tests/test_engine.cpp
        tests/test_engine_move.cpp
        tests/test_engine_pause.cpp
        tests/test_engine_undo.cpp
        tests/test_engine_watch.cpp
        tests/test_event_queue.cpp
        tests/test_filters.cpp
        tests/test_history.cpp
        tests/test_json.cpp
        tests/test_log.cpp
        tests/test_mover.cpp
        tests/test_organize.cpp
        tests/test_path.cpp
        tests/test_paths.cpp
        tests/test_pending.cpp
        tests/test_rules.cpp
        tests/test_source_info.cpp
        tests/test_stability.cpp
        tests/test_system.cpp
        tests/test_text.cpp
        tests/test_watcher.cpp)
    target_link_libraries(tidy_tests PRIVATE tidy_options tidy_core)
    add_test(NAME unit COMMAND tidy_tests)

    add_test(NAME single_instance
        COMMAND powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass
                -File ${CMAKE_SOURCE_DIR}/tests/integration/single_instance.ps1
                -Exe $<TARGET_FILE:tidy>)
    # Exit code 77: skipped because a real Tidy is already running in this session.
    set_tests_properties(single_instance PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77)

    add_test(NAME headless_move
        COMMAND powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass
                -File ${CMAKE_SOURCE_DIR}/tests/integration/headless_move.ps1
                -Exe $<TARGET_FILE:tidy>)
    set_tests_properties(headless_move PROPERTIES TIMEOUT 180 SKIP_RETURN_CODE 77)

    add_test(NAME ui_smoke
        COMMAND powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass
                -File ${CMAKE_SOURCE_DIR}/tests/integration/ui_smoke.ps1
                -Exe $<TARGET_FILE:tidy>)
    set_tests_properties(ui_smoke PROPERTIES TIMEOUT 180 SKIP_RETURN_CODE 77)

    add_test(NAME shell_notify
        COMMAND powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass
                -File ${CMAKE_SOURCE_DIR}/tests/integration/shell_notify.ps1
                -Exe $<TARGET_FILE:tidy>)
    set_tests_properties(shell_notify PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77)
endif()
