// Minimal test harness: self-registering tests, CHECK and REQUIRE.
// Small on purpose (see docs/DECISIONS.md); tests run as plain functions.
#pragma once

namespace tidytest {

using TestFn = void (*)();

struct Registrar {
    Registrar(const char* name, TestFn fn) noexcept;
};

void Fail(const char* file, int line, const char* expression) noexcept;

} // namespace tidytest

#define TIDY_TEST(name)                                                                            \
    static void name();                                                                            \
    static const ::tidytest::Registrar name##_registrar{#name, &name};                             \
    static void name()

// Records a failure and continues.
#define CHECK(expr) ((expr) ? (void)0 : ::tidytest::Fail(__FILE__, __LINE__, #expr))

// Records a failure and returns from the test.
#define REQUIRE(expr)                                                                              \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            ::tidytest::Fail(__FILE__, __LINE__, #expr);                                           \
            return;                                                                                \
        }                                                                                          \
    } while (false)
