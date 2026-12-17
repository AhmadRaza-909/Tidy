#include "check.h"
#include "test_util.h"

#include "core/log.h"
#include "core/text.h"

#include <atomic>
#include <string>
#include <thread>
#include <vector>

using tidy::Logger;
using tidy::LogLevel;
using tidytest::Contains;
using tidytest::CountOccurrences;
using tidytest::ReadAll;
using tidytest::TempDir;

TIDY_TEST(Logger_WritesTimestampLevelTagAndMessage) {
    TempDir temp;
    const std::wstring path = temp.File(L"tidy.log");
    Logger log;
    REQUIRE(log.Open(path) == ERROR_SUCCESS);
    log.Write(LogLevel::Info, L"test", L"hello");
    log.Flush();

    const std::string content = ReadAll(path);
    // "YYYY-MM-DD HH:MM:SS.mmm INFO  [test] hello\r\n"
    REQUIRE(content.size() == 23 + 21); // timestamp + " INFO  [test] hello\r\n"
    CHECK(content[4] == '-' && content[7] == '-' && content[10] == ' ');
    CHECK(content[13] == ':' && content[16] == ':' && content[19] == '.');
    CHECK(content.compare(23, std::string::npos, " INFO  [test] hello\r\n") == 0);
}

TIDY_TEST(Logger_DropsLinesBelowMinimumLevel) {
    TempDir temp;
    const std::wstring path = temp.File(L"tidy.log");
    Logger log;
    REQUIRE(log.Open(path) == ERROR_SUCCESS);
    log.Write(LogLevel::Debug, L"t", L"hidden");
    log.Write(LogLevel::Warn, L"t", L"shown");
    log.SetMinLevel(LogLevel::Debug);
    log.Write(LogLevel::Debug, L"t", L"now visible");
    log.Flush();

    const std::string content = ReadAll(path);
    CHECK(!Contains(content, "hidden"));
    CHECK(Contains(content, "WARN  [t] shown"));
    CHECK(Contains(content, "DEBUG [t] now visible"));
}

TIDY_TEST(Logger_WritesUtf8AndKeepsOneLinePerEntry) {
    TempDir temp;
    const std::wstring path = temp.File(L"tidy.log");
    Logger log;
    REQUIRE(log.Open(path) == ERROR_SUCCESS);
    log.Write(LogLevel::Info, L"t", L"caf\u00e9\r\nforged line");
    log.Flush();

    const std::string content = ReadAll(path);
    CHECK(Contains(content, "[t] caf\xC3\xA9  forged line\r\n"));
    CHECK(CountOccurrences(content, "\r\n") == 1);
}

TIDY_TEST(Logger_KeepsLinesQueuedUntilOpened) {
    TempDir temp;
    const std::wstring path = temp.File(L"tidy.log");
    Logger log;
    log.Write(LogLevel::Info, L"t", L"early");
    log.Flush(); // not open yet: nothing is lost
    REQUIRE(log.Open(path) == ERROR_SUCCESS);
    log.Flush();
    CHECK(Contains(ReadAll(path), "[t] early"));
}

TIDY_TEST(Logger_AppendsToExistingFile) {
    TempDir temp;
    const std::wstring path = temp.File(L"tidy.log");
    {
        Logger first;
        REQUIRE(first.Open(path) == ERROR_SUCCESS);
        first.Write(LogLevel::Info, L"t", L"one");
        first.Close();
    }
    Logger second;
    REQUIRE(second.Open(path) == ERROR_SUCCESS);
    second.Write(LogLevel::Info, L"t", L"two");
    second.Close();

    const std::string content = ReadAll(path);
    CHECK(Contains(content, "[t] one"));
    CHECK(Contains(content, "[t] two"));
    CHECK(content.find("[t] one") < content.find("[t] two"));
}

TIDY_TEST(Logger_RotatesAndKeepsTwoBoundedFiles) {
    TempDir temp;
    const std::wstring path = temp.File(L"tidy.log");
    const std::wstring rotated = path + L".1";
    constexpr std::uint64_t kMax = 300;
    Logger log;
    REQUIRE(log.Open(path, kMax) == ERROR_SUCCESS);
    for (int i = 0; i < 40; ++i) {
        std::wstring message = L"line ";
        tidy::AppendDecimal(message, static_cast<std::uint64_t>(i), 2);
        log.Write(LogLevel::Info, L"t", message);
        log.Flush();
    }
    log.Close();

    REQUIRE(tidytest::Exists(rotated));
    CHECK(tidytest::FileSize(path) <= kMax);
    CHECK(tidytest::FileSize(rotated) <= kMax);

    const std::string current = ReadAll(path);
    const std::string previous = ReadAll(rotated);
    CHECK(Contains(current, "[t] line 39"));   // newest line is in the live file
    CHECK(!Contains(previous, "[t] line 00")); // .1 was replaced by later rotations
    CHECK(!Contains(current, "[t] line 00"));
    CHECK(CountOccurrences(current, "\r\n") + CountOccurrences(previous, "\r\n") < 40);
}

TIDY_TEST(Logger_DropsLinesWhenQueueIsFullAndSaysSo) {
    TempDir temp;
    const std::wstring path = temp.File(L"tidy.log");
    Logger log;
    REQUIRE(log.Open(path) == ERROR_SUCCESS);
    const std::wstring big(1000, L'x');
    const std::size_t lines = Logger::kMaxQueuedBytes / 1000 + 50;
    for (std::size_t i = 0; i < lines; ++i) {
        log.Write(LogLevel::Info, L"t", big); // no Flush: the queue fills up
    }
    CHECK(log.DroppedLines() > 0);
    log.Flush();
    CHECK(Contains(ReadAll(path), "[log] log queue was full;"));
}

TIDY_TEST(Logger_SignalsPendingEventOnlyWhenQueueBecomesNonEmpty) {
    Logger log;
    const HANDLE pending = log.PendingEvent();
    REQUIRE(pending != nullptr);
    CHECK(WaitForSingleObject(pending, 0) == WAIT_TIMEOUT);

    log.Write(LogLevel::Info, L"t", L"a");
    CHECK(WaitForSingleObject(pending, 0) == WAIT_OBJECT_0); // auto-reset: consumed here

    log.Write(LogLevel::Info, L"t", L"b"); // queue already non-empty: no new signal
    CHECK(WaitForSingleObject(pending, 0) == WAIT_TIMEOUT);

    TempDir temp;
    REQUIRE(log.Open(temp.File(L"tidy.log")) == ERROR_SUCCESS);
    log.Flush();
    log.Write(LogLevel::Info, L"t", L"c");
    CHECK(WaitForSingleObject(pending, 0) == WAIT_OBJECT_0);
}

TIDY_TEST(Logger_ConcurrentWritersLoseNothing) {
    TempDir temp;
    const std::wstring path = temp.File(L"tidy.log");
    Logger log;
    REQUIRE(log.Open(path) == ERROR_SUCCESS);

    constexpr int kWriters = 4;
    constexpr int kLinesEach = 2000;
    std::atomic<bool> done{false};
    std::thread flusher([&] {
        while (!done.load()) {
            WaitForSingleObject(log.PendingEvent(), 10);
            log.Flush();
        }
    });
    std::vector<std::thread> writers;
    for (int w = 0; w < kWriters; ++w) {
        writers.emplace_back([&log, w] {
            for (int i = 0; i < kLinesEach; ++i) {
                std::wstring message = L"w";
                tidy::AppendDecimal(message, static_cast<std::uint64_t>(w));
                message += L' ';
                tidy::AppendDecimal(message, static_cast<std::uint64_t>(i));
                log.Write(LogLevel::Info, L"t", message);
            }
        });
    }
    for (std::thread& t : writers) {
        t.join();
    }
    done.store(true);
    flusher.join();
    log.Flush();

    const std::string content = ReadAll(path);
    CHECK(log.DroppedLines() == 0);
    CHECK(CountOccurrences(content, "\r\n") == static_cast<std::size_t>(kWriters * kLinesEach));
    CHECK(CountOccurrences(content, " INFO  [t] w") ==
          static_cast<std::size_t>(kWriters * kLinesEach));
    CHECK(Contains(content, "[t] w3 1999\r\n"));
}
