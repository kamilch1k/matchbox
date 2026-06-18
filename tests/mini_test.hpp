// A ~60-line, zero-dependency test harness. Define cases with TEST(name){...},
// assert with CHECK / CHECK_EQ, and call mb_test::run() from main().
#pragma once

#include <cstdio>
#include <exception>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace mb_test {

struct Case {
    const char*           name;
    std::function<void()> fn;
};

inline std::vector<Case>& registry() {
    static std::vector<Case> cases;
    return cases;
}

struct Registrar {
    Registrar(const char* name, std::function<void()> fn) { registry().push_back({name, std::move(fn)}); }
};

struct Failure : std::exception {
    std::string msg;
    explicit Failure(std::string m) : msg(std::move(m)) {}
    const char* what() const noexcept override { return msg.c_str(); }
};

inline int run() {
    int passed = 0, failed = 0;
    for (const auto& c : registry()) {
        try {
            c.fn();
            std::printf("  ok   %s\n", c.name);
            ++passed;
        } catch (const std::exception& e) {
            std::printf("  FAIL %s\n         %s\n", c.name, e.what());
            ++failed;
        }
    }
    std::printf("\n%d passed, %d failed (%zu total)\n", passed, failed, registry().size());
    return failed == 0 ? 0 : 1;
}

} // namespace mb_test

#define TEST(name)                                                          \
    static void name();                                                     \
    static ::mb_test::Registrar registrar_##name(#name, name);              \
    static void name()

#define CHECK(cond)                                                                                  \
    do {                                                                                             \
        if (!(cond))                                                                                 \
            throw ::mb_test::Failure(std::string(__FILE__) + ":" + std::to_string(__LINE__) +        \
                                     "  CHECK failed: " #cond);                                      \
    } while (0)

#define CHECK_EQ(a, b)                                                                               \
    do {                                                                                             \
        auto _a = (a);                                                                               \
        auto _b = (b);                                                                               \
        if (!(_a == _b)) {                                                                           \
            std::ostringstream _os;                                                                  \
            _os << std::string(__FILE__) << ":" << __LINE__ << "  CHECK_EQ failed: " #a " == " #b    \
                << "  (" << +_a << " vs " << +_b << ")";                                             \
            throw ::mb_test::Failure(_os.str());                                                     \
        }                                                                                            \
    } while (0)
