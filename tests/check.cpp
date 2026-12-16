#include "check.h"

#include <cstdio>
#include <cstring>

namespace tidytest {
namespace {

struct Entry {
    const char* name;
    TestFn fn;
};

// Constant-initialized (all zero) before any Registrar runs, so registration
// order across translation units does not matter.
constexpr int kMaxTests = 512;
Entry g_tests[kMaxTests];
int g_testCount = 0;
int g_failures = 0;

} // namespace

Registrar::Registrar(const char* name, TestFn fn) noexcept {
    if (g_testCount < kMaxTests) {
        g_tests[g_testCount++] = Entry{name, fn};
    }
}

void Fail(const char* file, int line, const char* expression) noexcept {
    ++g_failures;
    std::fprintf(stderr, "    FAILED %s(%d): %s\n", file, line, expression);
}

} // namespace tidytest

// Usage: tidy_tests [name-substring]
int main(int argc, char** argv) {
    using namespace tidytest;
    const char* filter = argc > 1 ? argv[1] : nullptr;
    int run = 0;
    int failedTests = 0;
    for (int i = 0; i < g_testCount; ++i) {
        const Entry& test = g_tests[i];
        if (filter != nullptr && std::strstr(test.name, filter) == nullptr) {
            continue;
        }
        ++run;
        const int before = g_failures;
        std::printf("[ RUN  ] %s\n", test.name);
        std::fflush(stdout);
        test.fn();
        const bool passed = g_failures == before;
        if (!passed) {
            ++failedTests;
        }
        std::printf("[ %s ] %s\n", passed ? "OK  " : "FAIL", test.name);
    }
    std::printf("\n%d test(s) run, %d failed, %d check(s) failed\n", run, failedTests, g_failures);
    if (run == 0) {
        std::printf("no tests matched\n");
        return 1;
    }
    return failedTests == 0 ? 0 : 1;
}
