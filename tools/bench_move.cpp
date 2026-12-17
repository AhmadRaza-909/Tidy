// tidy_bench_move: SPEC.md section 10, benchmark 4 (development tool, not shipped).
//
// Moves files of several sizes with Tidy's own mover (MoveFileSafely):
//   same volume   rename (MoveFileExW)            -> time independent of size
//   other volume  copy + delete (MoveFileWithProgressW) -> time grows with size
// and prints one JSON line per size with median times.
//
//   tidy_bench_move <dir-on-volume-A> <dir-on-volume-B> [--sizes 1,100,1024] [--runs 3]
//
// --floor <dir> <count> measures the cheapest possible version of the file
// system calls Tidy makes for every small file (metadata query, exclusive
// open + information + close, same-volume rename) on this machine, for
// comparison with Tidy's own CPU time per file in bench_burst.ps1.
//
// --shell <dir> <count> measures what telling Explorer about one move costs:
// SHChangeNotify with SHCNE_DELETE + SHCNE_CREATE, with one SHCNE_RENAMEITEM,
// and with one SHCNE_UPDATEDIR for the folder (all SHCNF_PATHW | FLUSHNOWAIT).

#include "core/mover.h"
#include "core/path.h"
#include "core/win.h"

#include <shlobj.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::wstring Join(const std::wstring& dir, const std::wstring& name) {
    std::wstring path = dir;
    if (!path.empty() && path.back() != L'\\') {
        path.push_back(L'\\');
    }
    return path + name;
}

bool CreateTestFile(const std::wstring& path, std::uint64_t megabytes) {
    const HANDLE file = CreateFileW(tidy::ToExtendedPath(path).c_str(), GENERIC_WRITE, 0, nullptr,
                                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    constexpr DWORD kChunk = 1024 * 1024;
    auto buffer = std::make_unique<char[]>(kChunk);
    for (DWORD i = 0; i < kChunk; ++i) {
        buffer[i] = static_cast<char>(i * 31); // not all zeros: no sparse shortcuts
    }
    bool ok = true;
    for (std::uint64_t i = 0; i < megabytes && ok; ++i) {
        DWORD written = 0;
        ok = WriteFile(file, buffer.get(), kChunk, &written, nullptr) && written == kChunk;
    }
    FlushFileBuffers(file); // the source is on disk before timing starts
    CloseHandle(file);
    return ok;
}

double MedianMs(std::vector<std::uint64_t> us) {
    if (us.empty()) {
        return 0;
    }
    std::sort(us.begin(), us.end());
    return static_cast<double>(us[us.size() / 2]) / 1000.0;
}

// Moves `from` into `dir` and returns the elapsed time, or 0 on failure.
std::uint64_t TimedMove(const std::wstring& from, const std::wstring& dir, std::uint64_t size,
                        bool& crossVolume, std::wstring& landed) {
    tidy::MoveRequest request;
    request.source = from;
    request.destinationDir = dir;
    request.name.assign(tidy::FileNameOf(from));
    request.expectedSize = size;
    const tidy::MoveResult result = tidy::MoveFileSafely(request);
    if (result.outcome != tidy::MoveOutcome::Moved) {
        std::fwprintf(stderr, L"move failed: error %lu\n", result.error);
        return 0;
    }
    crossVolume = result.crossVolume;
    landed = result.finalPath;
    return result.elapsedUs;
}

std::uint64_t Now() {
    LARGE_INTEGER value{};
    QueryPerformanceCounter(&value);
    return static_cast<std::uint64_t>(value.QuadPart);
}

int RunFloor(const std::wstring& dir, int count) {
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    const std::wstring in = Join(dir, L"tidy-floor-in");
    const std::wstring out = Join(dir, L"tidy-floor-out");
    tidy::CreateDirectoryTree(in);
    tidy::CreateDirectoryTree(out);
    std::vector<std::wstring> names;
    for (int i = 0; i < count; ++i) {
        std::wstring name = L"floor-";
        name += std::to_wstring(i);
        name += L".txt";
        const HANDLE file = CreateFileW(Join(in, name).c_str(), GENERIC_WRITE, 0, nullptr,
                                        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            WriteFile(file, "burst", 5, &written, nullptr);
            CloseHandle(file);
        }
        names.push_back(std::move(name));
    }
    std::uint64_t attrsTicks = 0;
    std::uint64_t openTicks = 0;
    std::uint64_t renameTicks = 0;
    ULONG64 cycles0 = 0;
    QueryThreadCycleTime(GetCurrentThread(), &cycles0);
    for (const std::wstring& name : names) {
        const std::wstring from = tidy::ToExtendedPath(Join(in, name));
        const std::wstring to = tidy::ToExtendedPath(Join(out, name));
        const std::uint64_t t0 = Now();
        WIN32_FILE_ATTRIBUTE_DATA data{};
        GetFileAttributesExW(from.c_str(), GetFileExInfoStandard, &data);
        const std::uint64_t t1 = Now();
        const HANDLE file =
            CreateFileW(from.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            BY_HANDLE_FILE_INFORMATION info{};
            GetFileInformationByHandle(file, &info);
            CloseHandle(file);
        }
        const std::uint64_t t2 = Now();
        MoveFileExW(from.c_str(), to.c_str(), 0);
        const std::uint64_t t3 = Now();
        attrsTicks += t1 - t0;
        openTicks += t2 - t1;
        renameTicks += t3 - t2;
    }
    ULONG64 cycles1 = 0;
    QueryThreadCycleTime(GetCurrentThread(), &cycles1);
    const std::uint64_t cycles = cycles1 - cycles0;
    for (const std::wstring& name : names) {
        DeleteFileW(tidy::ToExtendedPath(Join(out, name)).c_str());
    }
    RemoveDirectoryW(tidy::ToExtendedPath(in).c_str());
    RemoveDirectoryW(tidy::ToExtendedPath(out).c_str());
    const double us = 1e6 / static_cast<double>(frequency.QuadPart) / count;
    std::fwprintf(stdout,
                  L"{\"files\":%d,\"attributes_us\":%.1f,\"exclusive_open_us\":%.1f,"
                  L"\"rename_us\":%.1f,\"total_us\":%.1f,\"cycles_per_file\":%.0f}\n",
                  count, static_cast<double>(attrsTicks) * us, static_cast<double>(openTicks) * us,
                  static_cast<double>(renameTicks) * us,
                  static_cast<double>(attrsTicks + openTicks + renameTicks) * us,
                  static_cast<double>(cycles) / count);
    return 0;
}

int RunShell(const std::wstring& shortDir, int count) {
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    // %TEMP% is often an 8.3 path; Tidy's folders come from the folder picker
    // or SHGetKnownFolderPath in long form, so measure with long names.
    std::wstring dir(32768, L'\0');
    const DWORD length =
        GetLongPathNameW(shortDir.c_str(), dir.data(), static_cast<DWORD>(dir.size()));
    dir.resize(length != 0 && length < dir.size() ? length : 0);
    if (dir.empty()) {
        dir = shortDir;
    }
    const std::wstring a = Join(dir, L"tidy-shell-a");
    const std::wstring b = Join(dir, L"tidy-shell-b");
    tidy::CreateDirectoryTree(a);
    tidy::CreateDirectoryTree(b);
    constexpr UINT kFlags = SHCNF_PATHW | SHCNF_FLUSHNOWAIT;
    std::uint64_t pairTicks = 0;
    std::uint64_t renameTicks = 0;
    std::uint64_t folderTicks = 0;
    for (int pass = 0; pass < 3; ++pass) {
        for (int i = 0; i < count; ++i) {
            std::wstring name = L"shell-";
            name += std::to_wstring(i);
            name += L".txt";
            const std::wstring from = Join(pass == 1 ? b : a, name);
            const std::wstring to = Join(pass == 1 ? a : b, name);
            if (pass == 0) {
                const HANDLE file = CreateFileW(from.c_str(), GENERIC_WRITE, 0, nullptr,
                                                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (file != INVALID_HANDLE_VALUE) {
                    CloseHandle(file);
                }
            }
            MoveFileExW(from.c_str(), to.c_str(), 0);
            const std::uint64_t t0 = Now();
            if (pass == 0) {
                SHChangeNotify(SHCNE_DELETE, kFlags, from.c_str(), nullptr);
                SHChangeNotify(SHCNE_CREATE, kFlags, to.c_str(), nullptr);
                pairTicks += Now() - t0;
            } else if (pass == 1) {
                SHChangeNotify(SHCNE_RENAMEITEM, kFlags, from.c_str(), to.c_str());
                renameTicks += Now() - t0;
            } else {
                SHChangeNotify(SHCNE_UPDATEDIR, kFlags, b.c_str(), nullptr);
                folderTicks += Now() - t0;
            }
        }
    }
    for (int i = 0; i < count; ++i) {
        std::wstring name = L"shell-";
        name += std::to_wstring(i);
        name += L".txt";
        DeleteFileW(Join(a, name).c_str());
        DeleteFileW(Join(b, name).c_str());
    }
    RemoveDirectoryW(a.c_str());
    RemoveDirectoryW(b.c_str());
    const double us = 1e6 / static_cast<double>(frequency.QuadPart) / count;
    std::fwprintf(stdout,
                  L"{\"moves\":%d,\"delete_create_us\":%.1f,\"renameitem_us\":%.1f,"
                  L"\"updatedir_us\":%.1f}\n",
                  count, static_cast<double>(pairTicks) * us, static_cast<double>(renameTicks) * us,
                  static_cast<double>(folderTicks) * us);
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc >= 4 && std::wstring_view(argv[1]) == L"--shell") {
        return RunShell(tidy::NormalizeFolderPath(argv[2]), std::max(1, _wtoi(argv[3])));
    }
    if (argc >= 4 && std::wstring_view(argv[1]) == L"--floor") {
        return RunFloor(tidy::NormalizeFolderPath(argv[2]), std::max(1, _wtoi(argv[3])));
    }
    if (argc < 3) {
        std::fwprintf(stderr,
                      L"usage: tidy_bench_move <dirA> <dirB> [--sizes 1,100,1024] [--runs 3]\n");
        return 2;
    }
    const std::wstring dirA = tidy::NormalizeFolderPath(argv[1]);
    const std::wstring dirB = tidy::NormalizeFolderPath(argv[2]);
    std::vector<std::uint64_t> sizes = {1, 100, 1024};
    int runs = 3;
    for (int i = 3; i + 1 < argc; ++i) {
        const std::wstring_view arg = argv[i];
        if (arg == L"--sizes") {
            sizes.clear();
            std::wstring list = argv[++i];
            std::size_t start = 0;
            while (start < list.size()) {
                std::size_t comma = list.find(L',', start);
                if (comma == std::wstring::npos) {
                    comma = list.size();
                }
                sizes.push_back(
                    static_cast<std::uint64_t>(_wtoi64(list.substr(start, comma - start).c_str())));
                start = comma + 1;
            }
        } else if (arg == L"--runs") {
            runs = std::max(1, _wtoi(argv[++i]));
        }
    }
    const std::wstring sameA = Join(dirA, L"tidy-bench-same");
    const std::wstring other = Join(dirB, L"tidy-bench-other");
    tidy::CreateDirectoryTree(sameA);
    tidy::CreateDirectoryTree(other);

    for (const std::uint64_t mb : sizes) {
        const std::wstring source = Join(dirA, L"tidy-bench-" + std::to_wstring(mb) + L"MB.bin");
        if (!CreateTestFile(source, mb)) {
            std::fwprintf(stderr, L"cannot create %llu MB test file\n",
                          static_cast<unsigned long long>(mb));
            return 1;
        }
        const std::uint64_t bytes = mb * 1024 * 1024;
        std::vector<std::uint64_t> same;
        std::vector<std::uint64_t> cross;
        bool sameWasCross = false;
        bool crossWasCross = false;
        std::wstring current = source;
        for (int r = 0; r < runs; ++r) {
            std::wstring landed;
            // Rename within volume A and back.
            const std::uint64_t t1 = TimedMove(current, sameA, bytes, sameWasCross, landed);
            same.push_back(t1);
            current = landed;
            TimedMove(current, dirA, bytes, sameWasCross, landed);
            current = landed;
            // Copy + delete to volume B and back.
            const std::uint64_t t2 = TimedMove(current, other, bytes, crossWasCross, landed);
            cross.push_back(t2);
            current = landed;
            bool ignored = false;
            TimedMove(current, dirA, bytes, ignored, landed);
            current = landed;
        }
        DeleteFileW(tidy::ToExtendedPath(current).c_str());
        const double crossMs = MedianMs(cross);
        std::fwprintf(
            stdout,
            L"{\"size_mb\":%llu,\"runs\":%d,\"same_volume_ms\":%.3f,\"same_was_rename\":%ls,"
            L"\"cross_volume_ms\":%.1f,\"cross_was_copy\":%ls,\"cross_mb_per_s\":%.0f}\n",
            static_cast<unsigned long long>(mb), runs, MedianMs(same),
            sameWasCross ? L"false" : L"true", crossMs, crossWasCross ? L"true" : L"false",
            crossMs > 0 ? static_cast<double>(mb) * 1000.0 / crossMs : 0.0);
        std::fflush(stdout);
    }
    RemoveDirectoryW(tidy::ToExtendedPath(sameA).c_str());
    RemoveDirectoryW(tidy::ToExtendedPath(other).c_str());
    return 0;
}
